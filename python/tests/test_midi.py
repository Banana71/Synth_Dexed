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
- SysEx: parameter change, 1 voice bulk load (checksum ok, broken,
  chunked delivery), bank bulk validation, foreign vendor, oversized
  message, aborted message
"""

from pathlib import Path

import numpy as np
import pytest

from synth_dexed import Dexed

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
    """Wrap a 155-byte packed voice (128 voice bytes + 27 function
    bytes) into a 163-byte DX7 1-voice bulk dump. The byte count 155 is
    transmitted as a 7-bit MSB/LSB pair (0x01 0x1B), like the hardware
    does."""
    header = bytes([0xF0, 0x43, 0x00, 0x00, 0x01, 0x1B])
    return header + bytes(packed_voice) + bytes([syx_checksum(packed_voice), 0xF7])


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
    packed = bank_data[6:6 + 128] + bytes(27)  # voice 0, zero-padded
    synth.process_midi(voice_dump(packed))

    assert synth.get_last_sysex_status() == 100
    voice = bytes(synth.get_voice_data())
    assert voice[145:155] == packed[118:128]  # patch name carried over


def test_sysex_voice_bulk_checksum_error_keeps_voice(synth, bank_data):
    before = bytes(synth.get_voice_data())
    packed = bank_data[6:6 + 128] + bytes(27)
    dump = bytearray(voice_dump(packed))
    dump[-2] ^= 0x01  # corrupt the checksum

    synth.process_midi(bytes(dump))
    assert synth.get_last_sysex_status() == -7
    assert bytes(synth.get_voice_data()) == before


def test_sysex_parameter_change(synth):
    # F0 43 <sub> <group|addr-high> <addr-low> <value> F7: address 134
    # (128 + 6) is the algorithm (DEXED_VOICE_OFFSET + DEXED_ALGORITHM)
    synth.process_midi(bytes([0xF0, 0x43, 0x00, 0x01, 0x06, 12, 0xF7]))
    assert synth.get_last_sysex_status() == 300 + 134
    assert synth.get_voice_data()[134] == 12


def test_sysex_parameter_change_clamps_address(synth):
    # address 255 must be clamped into the 156-byte voice data instead
    # of writing past it
    synth.process_midi(bytes([0xF0, 0x43, 0x00, 0x01, 0x7F, 99, 0xF7]))
    assert synth.get_last_sysex_status() == 300 + 255
    assert synth.get_voice_data()[155] == 99  # clamped to the last element


def test_sysex_bank_bulk_validated(synth, bank_data):
    assert synth.process_midi(bank_data) == 1
    assert synth.get_last_sysex_status() == 200

    corrupt = bytearray(bank_data)
    corrupt[200] ^= 0x01  # break a voice byte, still 7 bit data
    synth.process_midi(bytes(corrupt))
    assert synth.get_last_sysex_status() == -10


def test_sysex_arriving_in_chunks(synth, bank_data):
    packed = bank_data[6:6 + 128] + bytes(27)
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
