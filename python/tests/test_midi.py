"""MIDI input processing tests for Dexed.processMidi / process_midi.

Everything here goes through the central MIDI dispatcher: note and
controller interaction happens exclusively by feeding raw MIDI bytes,
like a sketch would with Serial1.readBytes() or usbMIDI.

Covered:

- note on/off and note on with velocity 0
- running status, messages split across buffers, stray data bytes
- interleaved system real-time bytes (clock, active sensing)
- CC: sustain pedal, all notes off, all sound off, mod wheel, breath,
  foot, aftertouch, portamento time / on-off
- pitch bend through the MIDI parser (pitch measured via FFT peak)
- channel filter (omni vs. fixed channel)
- SysEx: parameter change (voice and function parameters), 1 voice bulk
  load as real VCED dump (checksum ok, broken, chunked delivery),
  dump request with 1-voice dump answer (round trip), bank bulk
  validation, foreign vendor, oversized message, aborted message,
  DX7II-only formats (ACED/AMEM/PMEM) rejected
"""

from pathlib import Path

import numpy as np
import pytest
from Synth_Dexed_Demo import (
    CC_ALL_NOTES_OFF,
    CC_FILTER_CUTOFF,
    CC_FILTER_RESONANCE,
    CC_SOSTENUTO,
    CC_SUSTAIN,
    Dexed,
)
from Synth_Dexed_Demo.demo import pack_voice_dump, unpack_voice

SR = 44100
CHUNK = 128

# A real DX7 bank bulk dump (32 voices, 4104 bytes) from the repo tools
BANK_SYX = Path(__file__).resolve().parents[2] / "tools" / "sysex" / "test.syx"


# ---------------------------------------------------------------------
# MIDI byte builders
# ---------------------------------------------------------------------

def note_on(pitch, vel, ch=0):
    return bytes([0x90 | ch, pitch, vel])


def note_off(pitch, vel=64, ch=0):
    return bytes([0x80 | ch, pitch, vel])


def cc(num, value, ch=0):
    return bytes([0xB0 | ch, num, value])


def bend(lsb, msb, ch=0):
    return bytes([0xE0 | ch, lsb, msb])


def syx_checksum(data):
    """DX7 bulk checksum: low 7 bits of the negated sum."""
    return -(sum(data)) & 0x7F


def voice_dump(packed_voice):
    """Build a 163-byte DX7 1-voice bulk dump (VCED) message from a
    128-byte packed bank voice: the voice is unpacked into the 155-byte
    VCED data block first, like the hardware transmits its edit buffer.
    The byte count 155 is transmitted as a 7-bit MSB/LSB pair
    (0x01 0x1B), the checksum covers the 155 data bytes."""
    voice = unpack_voice(packed_voice)
    header = bytes([0xF0, 0x43, 0x00, 0x00, 0x01, 0x1B])
    return header + voice + bytes([syx_checksum(voice), 0xF7])


# ---------------------------------------------------------------------
# Rendering / measurement helpers (same conventions as test_controllers)
# ---------------------------------------------------------------------

def render_seconds(dexed, seconds):
    n = int(seconds * SR)
    chunks = []
    done = 0
    while done < n:
        c = min(CHUNK, n - done)
        chunks.append(dexed.render(c))
        done += c
    return np.concatenate(chunks)


def rms(audio):
    x = np.asarray(audio, dtype=np.float64)
    return float(np.sqrt(np.mean(x * x))) * 32768


def f0(audio, sr=SR):
    """Fundamental frequency via FFT peak with quadratic interpolation."""
    x = np.asarray(audio, dtype=np.float64) * np.hanning(len(audio))
    spec = np.abs(np.fft.rfft(x))
    k = int(np.argmax(spec))
    if 0 < k < len(spec) - 1:
        a, b, c = spec[k - 1], spec[k], spec[k + 1]
        denom = a - 2.0 * b + c
        dk = 0.5 * (a - c) / denom if abs(denom) > 1e-12 else 0.0
    else:
        dk = 0.0
    return (k + dk) * sr / len(audio)


def cents_between(f1, f2):
    return 1200.0 * np.log2(f2 / f1)


@pytest.fixture
def synth():
    """Fresh Dexed with INIT VOICE, settled pending voice refresh."""
    d = Dexed(16, SR)
    d.render(CHUNK)  # consume the pending voice refresh (engine quirk)
    d.set_compressor(False)  # these tests assert linear engine behaviour
    return d


@pytest.fixture(scope="module")
def bank_data():
    data = BANK_SYX.read_bytes()
    assert len(data) == 4104
    return data


# ---------------------------------------------------------------------
# Notes
# ---------------------------------------------------------------------

def test_note_on_off(synth):
    assert synth.process_midi(note_on(60, 100)) == 1
    audio = render_seconds(synth, 0.3)
    assert rms(audio) > 100.0

    synth.process_midi(note_off(60))
    tail = render_seconds(synth, 0.6)
    assert rms(tail) < rms(audio) * 0.2


def test_note_on_velocity_zero_is_note_off(synth):
    synth.process_midi(note_on(60, 100))
    render_seconds(synth, 0.05)
    assert synth.get_num_notes_playing() == 1

    synth.process_midi(note_on(60, 0))
    render_seconds(synth, 0.5)
    assert synth.get_num_notes_playing() == 0


def test_running_status_and_split_buffers(synth):
    # status byte split from its data bytes across calls
    assert synth.process_midi(bytes([0x90])) == 0
    assert synth.process_midi(bytes([60])) == 0
    assert synth.process_midi(bytes([100])) == 1
    assert synth.get_num_notes_playing() == 1

    # running status: two more note ons without a status byte
    assert synth.process_midi(bytes([64, 100, 67, 100])) == 2
    assert synth.get_num_notes_playing() == 3


def test_realtime_bytes_are_ignored_anywhere(synth):
    # clock / active sensing sprinkled into a note on and its running status
    stream = bytes([0x90, 0xF8, 60, 0xFE, 100, 0xF8, 64, 0xFF, 100])
    assert synth.process_midi(stream) == 2
    assert synth.get_num_notes_playing() == 2


def test_stray_data_bytes_are_dropped(synth):
    assert synth.process_midi(bytes([0x43, 0x24, 0x90, 60, 100])) == 1
    assert synth.get_num_notes_playing() == 1


def test_unimplemented_messages_are_parsed_harmlessly(synth):
    # poly aftertouch and program change are parsed but not used
    assert synth.process_midi(bytes([0xA0, 60, 100])) == 1
    assert synth.process_midi(bytes([0xC0, 5])) == 1
    assert synth.get_num_notes_playing() == 0


# ---------------------------------------------------------------------
# Controllers
# ---------------------------------------------------------------------

def test_controller_values_reach_the_engine(synth):
    synth.process_midi(cc(1, 88))
    assert synth.get_mod_wheel() == 88
    synth.process_midi(cc(2, 44))
    assert synth.get_breath_controller() == 44
    synth.process_midi(cc(4, 22))
    assert synth.get_foot_controller() == 22
    synth.process_midi(bytes([0xD0, 77]))  # channel aftertouch
    assert synth.get_aftertouch() == 77


def test_portamento_ccs(synth):
    synth.process_midi(cc(5, 40))  # portamento time
    assert synth.get_portamento_time() == 40
    assert synth.get_portamento_mode() == 1  # a non-zero time enables it
    synth.process_midi(cc(65, 0))  # portamento switch off
    assert synth.get_portamento_mode() == 0


def test_sustain_pedal_holds_and_releases(synth):
    synth.process_midi(cc(64, 127))
    synth.process_midi(note_on(60, 100))
    render_seconds(synth, 0.05)

    synth.process_midi(note_off(60))
    held = render_seconds(synth, 0.2)
    assert rms(held) > 100.0  # still sounding under sustain
    assert synth.get_num_notes_playing() == 1

    synth.process_midi(cc(64, 0))  # pedal up releases the held note
    tail = render_seconds(synth, 0.6)
    assert rms(tail) < rms(held) * 0.05


def test_all_notes_off_and_all_sound_off(synth):
    synth.process_midi(note_on(60, 100) + note_on(64, 100))
    render_seconds(synth, 0.05)
    assert synth.get_num_notes_playing() == 2

    synth.process_midi(cc(123, 0))  # all notes off
    render_seconds(synth, 0.05)
    assert synth.get_num_notes_playing() == 0

    synth.process_midi(note_on(60, 100) + note_on(64, 100))
    render_seconds(synth, 0.05)
    synth.process_midi(cc(120, 0))  # all sound off
    render_seconds(synth, 0.05)
    assert synth.get_num_notes_playing() == 0
    assert rms(render_seconds(synth, 0.05)) < 5.0


# ---------------------------------------------------------------------
# Channel filter
# ---------------------------------------------------------------------

def test_midi_channel_filter(synth):
    assert synth.get_midi_channel() == 0  # omni

    synth.set_midi_channel(5)
    assert synth.get_midi_channel() == 5

    synth.process_midi(note_on(60, 100, ch=0))  # channel 1: filtered out
    render_seconds(synth, 0.05)
    assert synth.get_num_notes_playing() == 0

    synth.process_midi(note_on(60, 100, ch=4))  # channel 5
    render_seconds(synth, 0.05)
    assert synth.get_num_notes_playing() == 1


# ---------------------------------------------------------------------
# Pitch bend
# ---------------------------------------------------------------------

def test_pitch_bend_through_midi(synth):
    synth.set_pitchbend_range(2)  # a DX7 function setting, not MIDI
    synth.process_midi(note_on(60, 100))
    base = f0(render_seconds(synth, 0.3))

    synth.process_midi(bend(0x00, 0x40))  # center
    center = f0(render_seconds(synth, 0.3))
    assert abs(cents_between(base, center)) < 20.0

    synth.process_midi(bend(0x7F, 0x7F))  # full up
    up = f0(render_seconds(synth, 0.3))
    assert abs(cents_between(base, up) - 200.0) < 25.0


# ---------------------------------------------------------------------
# SysEx
# ---------------------------------------------------------------------

def test_sysex_voice_bulk_load(synth, bank_data):
    packed = bank_data[6:6 + 128]  # voice 0
    synth.process_midi(voice_dump(packed))

    assert synth.get_last_sysex_status() == 100
    voice = bytes(synth.get_voice_data())
    assert voice[145:155] == packed[118:128]  # patch name carried over
    # the unpacked VCED block arrived 1:1 in the engine's voice data
    assert voice[0:155] == unpack_voice(packed)


def test_sysex_voice_bulk_checksum_error_keeps_voice(synth, bank_data):
    before = bytes(synth.get_voice_data())
    packed = bank_data[6:6 + 128]
    dump = bytearray(voice_dump(packed))
    dump[-2] ^= 0x01  # corrupt the checksum

    synth.process_midi(bytes(dump))
    assert synth.get_last_sysex_status() == -7
    assert bytes(synth.get_voice_data()) == before


def test_sysex_parameter_change(synth):
    # F0 43 1n <group|addr-high> <addr-low> <value> F7: address 134
    # (128 + 6) is the algorithm (DEXED_VOICE_OFFSET + DEXED_ALGORITHM)
    synth.process_midi(bytes([0xF0, 0x43, 0x10, 0x01, 0x06, 12, 0xF7]))
    assert synth.get_last_sysex_status() == 300 + 134
    assert synth.get_voice_data()[134] == 12


def test_sysex_parameter_change_needs_substatus(synth):
    # the same 7-byte message with sub-status 0 (bulk) is malformed:
    # a bulk message of this length is no valid VCED dump
    synth.process_midi(bytes([0xF0, 0x43, 0x00, 0x01, 0x06, 12, 0xF7]))
    assert synth.get_last_sysex_status() == -3
    assert synth.get_voice_data()[134] != 12


def test_sysex_parameter_change_clamps_address(synth):
    # address 255 must be clamped into the 156-byte voice data instead
    # of writing past it
    synth.process_midi(bytes([0xF0, 0x43, 0x10, 0x01, 0x7F, 99, 0xF7]))
    assert synth.get_last_sysex_status() == 300 + 255
    assert synth.get_voice_data()[155] == 99  # clamped to the last element


def test_sysex_function_parameter_change(synth):
    # group 2 carries the 14 function parameters (64..77); the status is
    # the parameter number itself. The parameter number sits in the 4th
    # data byte, the group byte 0x08 encodes group 2 with no address high
    # bits
    synth.process_midi(bytes([0xF0, 0x43, 0x10, 0x08, 0x41, 5, 0xF7]))
    assert synth.get_last_sysex_status() == 65  # pitch bend range
    assert synth.get_pitchbend_range() == 5

    synth.process_midi(bytes([0xF0, 0x43, 0x10, 0x08, 0x45, 42, 0xF7]))
    assert synth.get_last_sysex_status() == 69  # portamento time
    assert synth.get_portamento_time() == 42

    synth.process_midi(bytes([0xF0, 0x43, 0x10, 0x08, 0x42, 60, 0xF7]))
    assert synth.get_last_sysex_status() == 66  # pitch bend step
    assert synth.get_pitchbend_step() == 12  # 60 clamps to the max

    synth.process_midi(bytes([0xF0, 0x43, 0x10, 0x08, 0x40, 30, 0xF7]))
    assert synth.get_last_sysex_status() == 64  # master tune
    assert synth.get_master_tune() == -20  # 50 = center


def test_sysex_function_parameter_change_unknown(synth):
    # function parameter numbers outside 64..77 are rejected
    synth.process_midi(bytes([0xF0, 0x43, 0x10, 0x08, 0x00, 99, 0xF7]))
    assert synth.get_last_sysex_status() == -4


def test_sysex_dump_request(synth, bank_data):
    # load voice 7, then request it back the way an editor would
    packed = bank_data[6 + 7 * 128:6 + 8 * 128]
    synth.process_midi(voice_dump(packed))
    assert synth.get_last_sysex_status() == 100

    assert synth.process_midi(bytes([0xF0, 0x43, 0x2D, 0x00, 0xF7])) == 1
    assert synth.get_last_sysex_status() == 500

    # the answer is a complete VCED dump on the requesting device number
    answer = synth.get_voice_sysex()
    assert len(answer) == 163
    assert answer[0] == 0xF0 and answer[1] == 0x43
    assert answer[2] == 0x0D  # bulk dump, device 13 (0x2D request)
    assert answer[3] == 0x00 and answer[4] == 0x01 and answer[5] == 0x1B
    assert answer[-1] == 0xF7
    assert answer[-2] == syx_checksum(answer[6:161])

    # round trip: the dump of another instance loads the same voice
    other = Dexed(16, SR)
    other.process_midi(answer)
    assert other.get_last_sysex_status() == 100
    assert bytes(other.get_voice_data()) == bytes(synth.get_voice_data())


def test_sysex_dump_request_unsupported_format(synth):
    # only the 1-voice (VCED, format 0x00) request is answered
    synth.process_midi(bytes([0xF0, 0x43, 0x20, 0x09, 0xF7]))
    assert synth.get_last_sysex_status() == -14  # 32-voice bank request

    synth.process_midi(bytes([0xF0, 0x43, 0x20, 0x05, 0xF7]))
    assert synth.get_last_sysex_status() == -13  # ACED is DX7II-only

    # a 5-byte message with a bulk sub-status is not a dump request
    synth.process_midi(bytes([0xF0, 0x43, 0x00, 0x00, 0xF7]))
    assert synth.get_last_sysex_status() == -11


def test_sysex_dx7ii_formats_rejected(synth):
    before = bytes(synth.get_voice_data())

    # ACED (DX7II additional voice data, 73 bytes)
    aced = bytes([0xF0, 0x43, 0x00, 0x05, 0x00, 0x49]) + bytes(73)
    aced = aced[:-1] + bytes([syx_checksum(aced[6:-1]), 0xF7])
    synth.process_midi(aced)
    assert synth.get_last_sysex_status() == -13

    # AMEM (DX7II packed additional voices, 1120 bytes)
    amem = bytes([0xF0, 0x43, 0x00, 0x06, 0x08, 0x60]) + bytes(1120)
    amem = amem[:-1] + bytes([syx_checksum(amem[6:-1]), 0xF7])
    synth.process_midi(amem)
    assert synth.get_last_sysex_status() == -13

    # PMEM (DX7II performances, 1632 bytes + classification name)
    pmem = (bytes([0xF0, 0x43, 0x00, 0x7E, 0x0C, 0x6A])
            + b"LM  8973PM" + bytes(1632))
    pmem = pmem[:-1] + bytes([syx_checksum(pmem[6:-1]), 0xF7])
    synth.process_midi(pmem)
    assert synth.get_last_sysex_status() == -13

    # the DX7II performance parameter change (format 0x19) as well
    synth.process_midi(bytes([0xF0, 0x43, 0x10, 0x19, 0x4D, 0x00, 0x00, 0xF7]))
    assert synth.get_last_sysex_status() == -13

    assert bytes(synth.get_voice_data()) == before


def test_sysex_bank_bulk_validated(synth, bank_data):
    assert synth.process_midi(bank_data) == 1
    assert synth.get_last_sysex_status() == 200

    corrupt = bytearray(bank_data)
    corrupt[200] ^= 0x01  # break a voice byte, still 7 bit data
    synth.process_midi(bytes(corrupt))
    assert synth.get_last_sysex_status() == -10


def test_sysex_arriving_in_chunks(synth, bank_data):
    packed = bank_data[6:6 + 128]
    dump = voice_dump(packed)
    messages = 0
    for i in range(0, len(dump), 7):
        messages += synth.process_midi(dump[i:i + 7])

    assert messages == 1
    assert synth.get_last_sysex_status() == 100
    voice = bytes(synth.get_voice_data())
    assert voice[145:155] == packed[118:128]


def test_sysex_foreign_vendor_ignored(synth):
    # universal system exclusive (GM enable), not a Yamaha dump
    synth.process_midi(bytes([0xF0, 0x7E, 0x00, 0x09, 0x01, 0xF7]))
    assert synth.get_last_sysex_status() == -2


def test_sysex_oversized_discarded(synth):
    junk = bytes([0xF0, 0x43]) + bytes(5000) + bytes([0xF7])
    before = bytes(synth.get_voice_data())

    assert synth.process_midi(junk) == 1  # the EOX completes (and drops) it
    assert synth.get_last_sysex_status() == -12
    assert bytes(synth.get_voice_data()) == before

    # the parser still works afterwards
    synth.process_midi(note_on(60, 100))
    render_seconds(synth, 0.05)
    assert synth.get_num_notes_playing() == 1


def test_channel_message_aborts_open_sysex(synth):
    # a status byte while a SysEx is open: the malformed SysEx is
    # dropped silently, the note on is processed normally
    assert synth.process_midi(bytes([0xF0, 0x43])) == 0
    assert synth.process_midi(note_on(60, 100)) == 1
    render_seconds(synth, 0.05)
    assert synth.get_num_notes_playing() == 1
    assert synth.get_last_sysex_status() == 0  # never completed


# ---------------------------------------------------------------------
# SDEX voice extension block + bank send/receive
# ---------------------------------------------------------------------

def test_sdex_voice_extra_roundtrip(synth, bank_data):
    packed = bank_data[6:6 + 128]
    synth.process_midi(voice_dump(packed))
    synth.set_voice_data_element(155, 0x15)  # operator enable 0b010101

    msg = synth.get_voice_extra_sysex()
    assert len(msg) == 11
    assert msg[0] == 0xF0 and msg[1] == 0x43
    assert msg[3] == 0x7D and msg[4:6] == bytes([0x00, 0x03])
    assert msg[6] == 1  # SDEX layout version
    assert msg[7] == 0x15 and msg[8] == 0  # op enable + reserved
    assert msg[-2] == syx_checksum(msg[6:9]) and msg[-1] == 0xF7

    other = Dexed(16, SR)
    other.process_midi(voice_dump(packed))
    other.process_midi(msg)
    assert other.get_last_sysex_status() == 600
    assert other.get_voice_data()[155] == 0x15
    # the 155 VCED bytes were not touched
    assert bytes(other.get_voice_data()[0:155]) == unpack_voice(packed)


def test_sdex_extra_order_independent(bank_data):
    # the block may arrive before or after its VCED: data[155] survives
    # a VCED load (loadVoiceParameters only copies 155 bytes)
    packed = bank_data[6:6 + 128]
    a, b = Dexed(16, SR), Dexed(16, SR)
    a.render(CHUNK)
    b.render(CHUNK)

    a.process_midi(voice_dump(packed))
    a.process_midi(a.get_voice_extra_sysex())
    b.process_midi(b.get_voice_extra_sysex())
    b.process_midi(voice_dump(packed))

    assert a.get_voice_data()[155] == b.get_voice_data()[155] == 0x3f
    assert bytes(a.get_voice_data()) == bytes(b.get_voice_data())


def test_sdex_unknown_version_rejected(synth):
    before = bytes(synth.get_voice_data())
    bad = bytes([0xF0, 0x43, 0x00, 0x7D, 0x00, 0x03, 0x02, 0x3F, 0x00])
    bad += bytes([syx_checksum(bad[6:9]), 0xF7])  # version 2

    synth.process_midi(bad)
    assert synth.get_last_sysex_status() == -15
    assert bytes(synth.get_voice_data()) == before  # nothing applied


def test_sdex_checksum_error_rejected(synth):
    msg = bytearray(synth.get_voice_extra_sysex())
    msg[-2] ^= 0x01  # corrupt the checksum
    synth.process_midi(bytes(msg))
    assert synth.get_last_sysex_status() == -16


def test_bank_send_and_receive(synth, bank_data):
    voice156 = unpack_voice(bank_data[6:6 + 128]) + bytes([0x3f])
    voices = np.frombuffer(bytes(voice156), dtype=np.uint8).reshape(1, 156)
    dump = synth.get_bank_sysex(voices)

    assert len(dump) == 4104
    assert dump[:6] == bytes([0xF0, 0x43, 0x00, 0x09, 0x20, 0x00])
    assert dump[-1] == 0xF7
    assert dump[-2] == syx_checksum(dump[6:6 + 4096])
    # slots 1..31 are zero filled like an uninitialized bank
    assert dump[6 + 128:6 + 4096] == bytes(4096 - 128)

    assert synth.process_midi(dump) == 1
    assert synth.get_last_sysex_status() == 200
    assert synth.has_bank_dump()
    assert synth.get_bank_dump() == dump[6:6 + 4096]
    assert not synth.has_bank_dump()


def test_pack_bank_dump_reproduces_the_original_bank(synth, bank_data):
    from Synth_Dexed_Demo.demo import pack_bank_dump

    voices = [bank_data[6 + v * 128:6 + (v + 1) * 128] for v in range(32)]
    rebuilt = pack_bank_dump(voices)
    assert rebuilt == bank_data  # byte-identical to the TX81Z dump
    assert synth.process_midi(rebuilt) == 1
    assert synth.get_last_sysex_status() == 200


def test_bank_voice_extraction(synth, bank_data):
    # voice 7 of the real bank, extracted without loading anything
    packed = synth.get_bank_voice(bank_data, 7)
    assert len(packed) == 128
    assert packed == bank_data[6 + 7 * 128:6 + 8 * 128]
    assert bytes(packed[118:128]) == b"INIT VOICE"

    # the bare payload form (no header/checksum available, trusted)
    assert synth.get_bank_voice(bank_data[6:6 + 4096], 7) == packed

    # the extracted voice loads through the dispatcher as usual
    synth.process_midi(pack_voice_dump(packed))
    assert synth.get_last_sysex_status() == 100
    assert bytes(synth.get_voice_data()[145:155]) == b"INIT VOICE"


def test_bank_voice_extraction_validates(synth, bank_data):
    # a broken header or checksum is rejected (-2 -> RuntimeError)
    for corrupt in (b"\xF0\x43\x00\x0A" + bank_data[4:],
                    bank_data[:-1] + bytes([0xF0]),
                    bytearray(bank_data[:4102]) + bytes([bank_data[4102] ^ 1, 0xF7])):
        with pytest.raises(RuntimeError, match="bank bulk dump"):
            synth.get_bank_voice(bytes(corrupt), 0)

    # wrong size / index out of range
    with pytest.raises(RuntimeError, match="4104-byte"):
        synth.get_bank_voice(bank_data[:100], 0)
    with pytest.raises(RuntimeError, match="0..31"):
        synth.get_bank_voice(bank_data, 32)


# ---------------------------------------------------------------------
# CC mapping (set_cc_mapping / get_cc_mapping)
# ---------------------------------------------------------------------

DEFAULT_CC_MAP = {
    "CC_MOD_WHEEL": 1,
    "CC_BREATH": 2,
    "CC_FOOT": 4,
    "CC_PORTAMENTO_TIME": 5,
    "CC_SUSTAIN": 64,
    "CC_PORTAMENTO_MODE": 65,
    "CC_SOSTENUTO": 66,
    "CC_FILTER_CUTOFF": 74,
    "CC_FILTER_RESONANCE": 71,
    "CC_ALL_SOUND_OFF": 120,
    "CC_RESET_ALL_CONTROLLERS": 121,
    "CC_ALL_NOTES_OFF": 123,
}


def test_cc_defaults(synth):
    import Synth_Dexed_Demo
    for name, cc in DEFAULT_CC_MAP.items():
        assert synth.get_cc_mapping(getattr(Synth_Dexed_Demo, name)) == cc, name


def release(synth, chunks=8):
    """render past the (short) release so silent voices drop out"""
    for _ in range(chunks):
        synth.render(CHUNK)
    return synth.get_num_notes_playing()


def test_cc_remapped_control_reaches_the_engine(synth, bank_data):
    # move sustain to CC 21, then drive it through process_midi
    synth.set_cc_mapping(CC_SUSTAIN, 21)
    assert synth.get_cc_mapping(CC_SUSTAIN) == 21

    synth.process_midi(cc(21, 127))
    synth.process_midi(note_on(60, 100))
    render_seconds(synth, 0.05)
    synth.process_midi(note_off(60))
    held = render_seconds(synth, 0.2)
    assert synth.get_num_notes_playing() == 1  # CC 21 now holds the note
    assert rms(held) > 100.0

    synth.process_midi(cc(21, 0))  # pedal up releases the held note
    assert release(synth) == 0

    # the old CC 64 is unmapped now and must do nothing
    synth.process_midi(cc(64, 127))
    synth.process_midi(note_on(60, 100))
    render_seconds(synth, 0.05)
    synth.process_midi(note_off(60))
    assert release(synth) == 0


def test_cc_mapping_moves_conflicts(synth):
    # a CC can only be mapped once: mapping it to a second control takes
    # it away from the first
    synth.set_cc_mapping(CC_SUSTAIN, 21)
    synth.set_cc_mapping(CC_SOSTENUTO, 21)
    assert synth.get_cc_mapping(CC_SOSTENUTO) == 21
    assert synth.get_cc_mapping(CC_SUSTAIN) == 0


def test_cc_unmap_and_filter_ccs(synth):
    # 0 = unmapped: the control is ignored
    synth.set_cc_mapping(CC_ALL_NOTES_OFF, 0)
    assert synth.get_cc_mapping(CC_ALL_NOTES_OFF) == 0
    synth.process_midi(note_on(60, 100))
    render_seconds(synth, 0.05)
    synth.process_midi(cc(123, 0))  # no longer routed
    assert synth.get_num_notes_playing() == 1

    # the filter is on the standard "sound controller" numbers: cutoff
    # 74, resonance 71 - audibly the cutoff sweeps the brightness
    assert synth.get_cc_mapping(CC_FILTER_CUTOFF) == 74
    assert synth.get_cc_mapping(CC_FILTER_RESONANCE) == 71
    synth.process_midi(note_on(60, 100))
    render_seconds(synth, 0.1)
    bright = rms(render_seconds(synth, 0.4))
    synth.process_midi(cc(74, 0))  # cutoff closed
    dark = rms(render_seconds(synth, 0.4))
    assert dark < bright * 0.5, "cutoff CC must darken the tone"
    synth.process_midi(cc(74, 127))
    assert rms(render_seconds(synth, 0.4)) > dark  # open again
