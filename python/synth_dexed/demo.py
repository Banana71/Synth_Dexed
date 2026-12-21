#!/usr/bin/env python3
"""Synth_Dexed demo program.

Renders a short audio program (~120 s) that demonstrates the Python
bindings:

  1. init voice    - the plain single-operator INIT VOICE patch
  2. piano         - the DX7 "FM PIANO" patch with melody and chords
                     (the only section that uses it)
  3. engines       - the same phrase on every engine (MSFA / MKI / OPL)
  4. filter        - cutoff sweep over an arpeggio (PluginFx,
                     integer Q24 fixed point math)
  5. compressor    - same chords with the compressor off and on
                     (integer Q24 fixed point math)
  6. output stage  - the DX7 voice DAC quantization, A/B'd off/on/off/on
                     over the same phrase (quiet, so the grain is
                     audible)
  7. velocity      - dense chords and a 16 voice wall at full MIDI
                     velocity (127), output stage off and on
  8. portamento    - the same phrase with portamento off, on and as
                     glissando (semitone quantized glide)
  9. controllers   - pitch bend, sustain pedal, transpose, mod wheel
                     (amp tremolo + pitch vibrato) and aftertouch
 10. waveforms     - the eight TX81Z operator waveforms plus a user
                     uploaded square table, one held tone each
 11. mono          - mono mode: legato state transfer vs polyphonic
                     attacks, keyup fallback, mono + portamento
 12. unison        - unison stack: 1 / 2 / 4 / 8 detuned voices per
                     note, defaults and a wide custom spread

The FM PIANO patch is only used for the piano section. Every other
section plays a voice from patches/RitCh1.syx (a TX81Z all dump whose
last message is a 32 voice DX7 bank). The bank is read through the
central MIDI dispatcher: the raw bank bulk message goes into
process_midi() for validation, and every voice is loaded by feeding a
1-voice bulk dump through process_midi(), exactly like the hardware
receiving SysEx (see get_bank() / load_voice_sysex() below).

The result is written as a 16 bit mono WAV file and can also be
obtained directly: programmatically through render_demo() (which
returns the float32 samples) or on stdout with --stdout (for piping
into aplay/ffplay/sox). With --play nothing is rendered to a buffer
or file first: every section is streamed to the default audio device
(PyAudio) as it is rendered.

Usage:

    python -m synth_dexed.demo                     # render demo.wav
    python -m synth_dexed.demo -o out.wav          # choose output file
    python -m synth_dexed.demo --play             # stream to audio device
    python -m synth_dexed.demo --stdout | aplay   # WAV bytes on stdout
    python -m synth_dexed.demo --engine MKI        # one engine only
    python -m synth_dexed.demo --section filter    # one section only
    python -m synth_dexed.demo --bank other.syx    # another patch bank

Engine note
-----------
The engine evaluates pending voice refreshes (load_init_voice(),
load_voice(), refresh_voice()) lazily inside the *next* render() call
and thereby resets running voices to EG segment 2. A note started
right after loading a voice would lose its attack phase. Therefore
always render a short buffer between loading a voice and the first
keydown (prepare_voice() below). On hardware the audio interrupt
provides this gap naturally.
"""

from __future__ import annotations

import argparse
import math
import sys
import wave
from pathlib import Path

import numpy as np

try:
    from synth_dexed import Dexed
except ImportError as exc:
    sys.exit(
        f"Cannot import the synth_dexed package ({exc}).\n"
        "Build and install it first:\n"
        "    cd python && pip install -e .[dev]"
    )

SAMPLE_RATE = 44100
CHUNK = 128            # samples per render() call
SECTION_GAP = 1.2      # seconds of silence between sections
PEAK_TARGET = 0.9      # output is scaled down if it exceeds this
PHASE_GAP = 1.0        # seconds of silence between A/B phases

# DX7 bank with 32 voices used by every section except the piano one
# (a TX81Z all dump whose last message is a 4104 byte, 32 voice bank
# in DX7 bulk format; the voices are loaded through the MIDI SysEx
# path, see get_bank() / load_voice_sysex() below)
PATCH_BANK = Path(__file__).resolve().parents[2] / "patches" / "RitCh1.syx"

ENGINES = (("MSFA", 0), ("MKI", 1), ("OPL", 2))
SECTION_ORDER = ("init", "piano", "engines", "filter", "compressor", "output_stage",
                 "velocity", "portamento", "controllers", "waveforms", "mono", "unisono")

# DX7 "FM PIANO" voice, 156 bytes. The last byte is the operator
# enable mask; loadVoiceParameters() only consumes the first 155
# bytes, but the binding expects the full DX7 format.
FM_PIANO = bytes((
    95, 29, 20, 50, 99, 95, 0, 0, 41, 0, 19, 0, 0, 3, 0, 6, 79, 0, 1, 0, 14,  # OP6
    95, 20, 20, 50, 99, 95, 0, 0, 0, 0, 0, 0, 0, 3, 0, 0, 99, 0, 1, 0, 0,    # OP5
    95, 29, 20, 50, 99, 95, 0, 0, 0, 0, 0, 0, 0, 3, 0, 6, 89, 0, 1, 0, 7,    # OP4
    95, 20, 20, 50, 99, 95, 0, 0, 0, 0, 0, 0, 0, 3, 0, 2, 99, 0, 1, 0, 7,    # OP3
    95, 50, 35, 78, 99, 75, 0, 0, 0, 0, 0, 0, 0, 3, 0, 7, 58, 0, 14, 0, 7,   # OP2
    96, 25, 25, 67, 99, 75, 0, 0, 0, 0, 0, 0, 0, 3, 0, 2, 99, 0, 1, 0, 10,   # OP1
    94, 67, 95, 60, 50, 50, 50, 50,       # pitch EG rates + levels
    4, 6, 0,                              # algorithm, feedback, osc sync
    34, 33, 0, 0, 0, 4,                   # LFO speed, delay, depths, sync, wave
    3, 24,                                # pitch mod sensitivity, transpose
    70, 77, 45, 80, 73, 65, 78, 79, 0, 0,  # name ("FM-PIANO")
    0x3F,                                 # operator enable mask
))
assert len(FM_PIANO) == 156, "FM_PIANO must have exactly 156 bytes"


def sec(t: float) -> int:
    """Seconds -> samples."""
    return int(round(t * SAMPLE_RATE))


def prepare_voice(dexed: Dexed, voice: bytes | None = None) -> None:
    """Load a patch and consume the pending voice refresh.

    Rendering a short buffer here is important: the engine applies
    pending refreshes inside the next render() call, which would reset
    a voice started immediately afterwards to EG segment 2 (no attack
    phase). See the module docstring.
    """
    if voice is None:
        dexed.load_init_voice()
    else:
        dexed.load_voice(voice)
    dexed.render(CHUNK)  # consume the refresh while no key is held


# ----------------------------------------------------------------------
# Patch bank (patches/RitCh1.syx), read through the MIDI SysEx path
# ----------------------------------------------------------------------

def voice_name(packed: bytes) -> str:
    """10 character patch name of a packed 128 byte bank voice."""
    return packed[118:128].decode("latin1").rstrip()


def find_bank_message(data: bytes, path: Path) -> bytes:
    """Return the 4104 byte DX7 bank bulk dump message inside a .syx
    file (RitCh1.syx is a TX81Z all dump whose last message is a 32
    voice bank in DX7 bulk format: F0 43 <ch> 09 20 00 <4096> <c> F7)."""
    for i in range(len(data) - 4104 + 1):
        if (data[i] == 0xF0 and data[i + 1] == 0x43
                and (data[i + 3] & 0x7F) == 0x09
                and ((data[i + 4] << 7) | data[i + 5]) == 4096):
            return data[i:i + 4104]
    sys.exit(f"no 32 voice DX7 bank bulk dump found in {path}")


_bank_cache: dict[str, list[bytes]] = {}


def get_bank(dexed: Dexed, path: Path | str | None = None) -> list[bytes]:
    """Read the 32 voice patch bank once per run and validate it through
    the central MIDI dispatcher: the raw bank bulk message goes into
    process_midi() and must be accepted by the engine (status 200,
    checksum verified there). Returns the 32 packed voices (128 bytes
    each), in bank order."""
    path = Path(path or PATCH_BANK)
    key = str(path)
    if key not in _bank_cache:
        if not path.exists():
            sys.exit(f"patch bank not found: {path}")
        bank_message = find_bank_message(path.read_bytes(), path)
        dexed.process_midi(bank_message)
        status = dexed.get_last_sysex_status()
        if status != 200:
            sys.exit(f"bank dump in {path} rejected by the synth "
                     f"(last sysex status {status})")
        _bank_cache[key] = [bank_message[6 + v * 128:6 + (v + 1) * 128]
                            for v in range(32)]
    return _bank_cache[key]


def pack_voice_dump(packed: bytes) -> bytes:
    """Wrap a 128 byte packed voice into a 163 byte DX7 1-voice bulk
    dump message (the trailing 27 function bytes are zero and ignored
    by the engine)."""
    voice = bytes(packed) + bytes(27)  # 155 byte data block
    checksum = -(sum(voice)) & 0x7F
    return (bytes((0xF0, 0x43, 0x00, 0x00, 0x01, 0x1B)) + voice
            + bytes((checksum, 0xF7)))


def load_voice_sysex(dexed: Dexed, packed: bytes) -> str:
    """Load one voice by feeding a 1-voice bulk dump through the central
    MIDI dispatcher (processMidi), like the hardware receiving SysEx.
    Returns the patch name. Does not render: a pending voice refresh is
    consumed by the next render call."""
    dexed.process_midi(pack_voice_dump(packed))
    status = dexed.get_last_sysex_status()
    if status != 100:
        sys.exit(f"voice bulk dump rejected by the synth "
                 f"(last sysex status {status})")
    return voice_name(packed)


def prepare_bank_voice(dexed: Dexed, packed: bytes) -> str:
    """load_voice_sysex() plus the pending-refresh gap (the same pattern
    as prepare_voice() above). Returns the patch name."""
    name = load_voice_sysex(dexed, packed)
    dexed.render(CHUNK)
    return name


def render_program(dexed: Dexed, events: list, n_samples: int) -> np.ndarray:
    """Render n_samples, firing (time_in_samples, callable) events.

    Events are quantised to render() chunk boundaries (~2.9 ms).
    """
    events = sorted(events, key=lambda e: e[0])
    out = np.zeros(n_samples, dtype=np.float32)
    pos = idx = 0
    while pos < n_samples:
        end = min(pos + CHUNK, n_samples)
        while idx < len(events) and events[idx][0] < end:
            events[idx][1]()
            idx += 1
        out[pos:end] = dexed.render(end - pos)
        pos = end
    return out


def ramp(t0: float, t1: float, fn, v0: float, v1: float, cast=float) -> list:
    """Cosine-eased parameter ramp fn(v) between t0 and t1 (seconds).

    cast converts the interpolated value to the parameter type
    (e.g. int for the MIDI-scaled controllers).
    """
    n = max(2, int((t1 - t0) * SAMPLE_RATE / CHUNK))
    events = []
    for i in range(n + 1):
        x = 0.5 - 0.5 * math.cos(math.pi * i / n)
        v = cast(v0 + (v1 - v0) * x)
        t = t0 + (t1 - t0) * i / n
        events.append((sec(t), lambda v=v: fn(v)))
    return events


# ----------------------------------------------------------------------
# Sections: each function returns (title, float32 audio)
# ----------------------------------------------------------------------

def notes(dexed: Dexed, events: list):
    """Return an on(t, pitch, dur, vel) closure that appends key events."""

    def on(t: float, pitch: int, dur: float, vel: int = 100) -> None:
        events.append((sec(t), lambda p=pitch, v=vel: dexed.keydown(p, v)))
        events.append((sec(t + dur), lambda p=pitch: dexed.keyup(p)))

    return on


def sec_init(dexed: Dexed):
    dexed.set_engine_type(0)  # MSFA
    dexed.set_gain(1.0)
    dexed.set_compressor(False)
    dexed.set_filter_cutoff(1.0)
    dexed.set_filter_resonance(0.0)
    prepare_voice(dexed)  # INIT VOICE: single operator sine

    events = []
    on = notes(dexed, events)
    motif = (60, 64, 67, 72, 76, 72, 67, 64)
    step = 0.42
    for i, p in enumerate(motif):
        on(i * step, p, step * 0.9)
    return "init voice (single operator sine)", render_program(dexed, events, sec(len(motif) * step + 2.0))


def sec_piano(dexed: Dexed):
    prepare_voice(dexed, FM_PIANO)

    events = []
    on = notes(dexed, events)
    melody = ((0.0, 60), (0.4, 64), (0.8, 67), (1.2, 72), (1.6, 76),
              (2.4, 74), (3.2, 71), (4.0, 67))
    for t, p in melody:
        on(t, p, 1.2)
    for p in (48, 55, 60, 64):  # closing chord
        on(5.6, p, 2.4)
    return "FM piano, melody + chord", render_program(dexed, events, sec(10.0))


def sec_engine(dexed: Dexed, name: str, engine_id: int):
    dexed.set_engine_type(engine_id)
    voice = prepare_bank_voice(dexed, get_bank(dexed)[0])  # FM-Rhodes

    events = []
    on = notes(dexed, events)
    phrase = (60, 64, 67, 72, 67, 64)
    step = 0.35
    for i, p in enumerate(phrase):
        on(i * step, p, step * 1.8)  # overlapping notes
    return f"engine {name} (voice '{voice}')", render_program(dexed, events, sec(len(phrase) * step + 2.0))


def sec_filter(dexed: Dexed):
    dexed.set_engine_type(0)  # MSFA
    voice = prepare_bank_voice(dexed, get_bank(dexed)[6])  # Leadharp
    dexed.set_filter_resonance(0.65)

    events = []
    on = notes(dexed, events)
    arp = (48, 55, 60, 63, 67, 63, 60, 55)
    step = 0.21
    n_arp = 36
    for i in range(n_arp):
        on(i * step, arp[i % len(arp)], step * 0.9)

    # cutoff 1.0 (open) -> 0.05 (dark) -> 1.0, cosine eased
    events += ramp(0.0, 3.8, dexed.set_filter_cutoff, 1.0, 0.05)
    events += ramp(3.8, 7.4, dexed.set_filter_cutoff, 0.05, 1.0)

    def reset_filter():
        dexed.set_filter_cutoff(1.0)
        dexed.set_filter_resonance(0.0)

    events.append((sec(7.5), reset_filter))
    return f"filter sweep, voice '{voice}' (resonance 0.65)", render_program(dexed, events, sec(8.2))


def sec_compressor(dexed: Dexed):
    voice = prepare_bank_voice(dexed, get_bank(dexed)[29])  # STRINGS M2

    events = []
    on = notes(dexed, events)
    chord = (53, 57, 60, 65)
    for hit in range(10):
        t = hit * 0.62
        for p in chord:
            on(t, p, 0.28)

    events.append((sec(3.1), lambda: dexed.set_compressor(True)))
    return f"compressor A/B, voice '{voice}' (off -> on)", render_program(dexed, events, sec(7.0))


def sec_output_stage(dexed: Dexed):
    """DX7 voice output stage ("4 bit compression"), A/B'd by phrase.

    The stage quantizes every voice sample through the DX7's floating
    point DAC format (12 bit mantissa + scale exponent, per voice,
    before the mix - see src/output_stage.h). Level and envelope are
    preserved; what changes is the precision, the subtle quantization
    grain the original hardware adds. The same phrase is played off,
    on, off, on so the difference can be compared directly. Quiet,
    sustained notes make the grain easiest to hear.
    """
    dexed.set_compressor(False)
    dexed.set_output_stage(False)
    voice = prepare_bank_voice(dexed, get_bank(dexed)[27])  # St Pad  4c

    phrase = (60, 64, 67, 72, 67)
    step = 0.42
    dur = 0.38
    item = len(phrase) * step + 1.2  # phrase + pause for the release tail

    events = []
    on = notes(dexed, events)
    t = 0.2
    for state in (False, True, False, True):
        events.append((sec(t + 0.35), lambda s=state: dexed.set_output_stage(s)))
        for i, p in enumerate(phrase):
            on(t + 0.7 + i * step, p, dur, vel=50)
        t += item
    return f"DX7 output stage A/B, voice '{voice}' (off on off on)", render_program(dexed, events, sec(t + 1.0))


def sec_velocity(dexed):
    """Full MIDI velocity (127) with the output stage on.

    The loudest case for the output stage: dense chords at velocity
    127 push the summed voices towards the 2^19 pcm window. With the
    DX7 voice DAC quantization engaged (per voice, level preserving)
    the peaks stay inside int16 - the section renders the same chord
    wall output stage off and on so the level can be compared directly.

    Note: the engine places a full velocity voice at ~1/16 of the pcm
    window (the DX7 voice frame headroom, see Dexed::getSamples()), so
    the walls fit without clipping; the gain 0.75 keeps a little extra
    margin for the low register walls, which carry the most energy.
    """
    dexed.set_compressor(False)
    dexed.set_output_stage(False)
    dexed.set_portamento(0, 0, 0)
    dexed.set_gain(0.75)

    voice = get_bank(dexed)[10]  # FATSYNTH A
    events = []
    on = notes(dexed, events)
    t = 0.2
    events.append((sec(t), lambda: load_voice_sysex(dexed, voice)))
    t += 0.6

    # dense chord walls, everything at full velocity
    chord_low = (36, 43, 48, 55, 60, 64, 67, 72)
    chord_high = (60, 64, 67, 72, 76, 79, 84, 88)
    for state in (False, True):
        events.append((sec(t - 0.3),
                       lambda s=state: dexed.set_output_stage(s)))
        # low wall: one bar, all voices at once
        for p in chord_low:
            on(t, p, 1.6, vel=127)
        # rolling high wall: staggered entries, still 8 voices
        for i, p in enumerate(chord_high):
            on(t + 1.8 + i * 0.12, p, 1.0, vel=127)
        t += 5.2  # phase + a full second of silence to separate them

    # final: the maximum case - 16 voices at once, velocity 127
    events.append((sec(t - 0.3), lambda: dexed.set_output_stage(True)))
    chord16 = (36, 40, 44, 48, 52, 56, 60, 64, 68, 72, 76, 80, 84, 88, 92, 96)
    for i, p in enumerate(chord16):
        on(t + i * 0.02, p, 2.2, vel=127)
    t += 3.2

    events.append((sec(t), lambda: dexed.set_gain(1.0)))  # reset for the next sections

    return f"velocity 127, voice '{voice_name(voice)}', output stage off / on / 16 voices", \
        render_program(dexed, events, sec(t + 0.8))


def sec_unison(dexed):
    """Unison stack: several detuned voices per note.

    The same note is played with 1 (off), 2, 4 and 8 unison voices -
    each detuned by its own cent offset (symmetric defaults that grow
    with the voice count) - and finally with a wide custom spread.
    The detuned voices beat against each other, which fattens the
    tone the more voices are stacked.
    """
    dexed.set_compressor(False)
    dexed.set_output_stage(False)
    dexed.set_portamento(0, 0, 0)
    voice = prepare_bank_voice(dexed, get_bank(dexed)[15])  # JUNO 106

    events = []
    on = notes(dexed, events)
    t = 0.3

    passes = (
        (1, None),                                   # unison off (reference)
        (2, None),                                   # +- 8 cents
        (4, None),                                   # -12/-4/+4/+12
        (8, None),                                   # -20 .. +20
        (8, (-25, -18, -11, -4, 4, 11, 18, 25)),     # wide custom spread
    )
    for voices, detunes in passes:
        if detunes is None:
            events.append((sec(t - 0.4),
                           lambda n=voices: dexed.set_unison(n)))
        else:
            events.append((sec(t - 0.4),
                           lambda n=voices, d=detunes: dexed.set_unison(n, list(d))))
        on(t, 60, 1.0, vel=110)
        on(t + 1.2, 67, 1.0, vel=110)
        t += 3.2

    events.append((sec(t - 0.4), lambda: dexed.set_unison(1)))
    return f"unison stack, voice '{voice}': 1 / 2 / 4 / 8 voices / wide detune", \
        render_program(dexed, events, sec(t + 1.0))


def sec_waveforms(dexed: Dexed):
    """TX81Z operator waveforms, one held tone per shape.

    Every pass plays the same sustained note; between passes the
    operator waveform of the whole voice switches through the eight
    TX81Z shapes (sine, sin^2, half sine, ... and the four "even"
    variants at double phase) and finally a user uploaded square
    table. The timbre change per shape is directly comparable
    because pitch, level and envelope stay identical.
    """
    dexed.set_compressor(False)
    dexed.set_output_stage(False)
    dexed.set_portamento(0, 0, 0)
    dexed.set_unison(1)
    voice = prepare_bank_voice(dexed, get_bank(dexed)[7])  # Synclavier

    names = ("sine", "sin^2", "half sine", "sin^2 half",
             "even sine", "even sin^2", "even half sine", "even sin^2 half")

    # user waveform: one square period as a 256 point Q30 table
    n = 256
    square = [1.0 if i < n // 2 else -1.0 for i in range(n)]

    events = []
    t = 0.3
    dur = 1.3

    # reference: plain sine (waveform 0 everywhere)
    events.append((sec(t - 0.4),
                   lambda: [dexed.set_waveform(op, 0) for op in range(6)]))
    on = notes(dexed, events)
    on(t, 60, dur, vel=80)
    on(t + 0.5, 64, dur - 0.5, vel=80)
    t += dur + PHASE_GAP

    for wf, name in enumerate(names[1:], start=1):
        events.append((sec(t - 0.4),
                       lambda w=wf: [dexed.set_waveform(op, w) for op in range(6)]))
        on(t, 60, dur, vel=80)
        on(t + 0.5, 64, dur - 0.5, vel=80)
        t += dur + PHASE_GAP

    # custom table (square) on all operators
    events.append((sec(t - 0.4),
                   lambda: [dexed.set_custom_wave(op, square) for op in range(6)]))
    on(t, 60, dur, vel=80)
    on(t + 0.5, 64, dur - 0.5, vel=80)
    t += dur + PHASE_GAP

    # back to plain sines for the sections that follow
    events.append((sec(t - 0.4),
                   lambda: [dexed.set_waveform(op, 0) for op in range(6)]))
    return (f"TX81Z waveforms, voice '{voice}': sine / sin^2 / half / even / custom square",
            render_program(dexed, events, sec(t + 1.0)))


def sec_mono(dexed):
    """Mono mode: one voice, legato state transfer, note priority.

    The same overlapping phrase is played polyphonic (every note gets
    its own full attack) and monophonic (a new note overtakes the
    running voice and inherits its envelope level - the classic mono
    synth legato). Then detached mono notes (full attack again), the
    keyup fallback to the highest held note, and a portamento glide
    between legato notes.
    """
    dexed.set_compressor(False)
    dexed.set_output_stage(False)
    dexed.set_portamento(0, 0, 0)
    voice = prepare_bank_voice(dexed, get_bank(dexed)[17])  # Mooger Low

    events = []
    on = notes(dexed, events)
    t = 0.3

    # 1) polyphonic baseline: overlapping notes, each with its own
    #    full attack (two voices briefly sounding together)
    on(t, 60, 1.0)
    on(t + 0.7, 64, 1.0)
    on(t + 1.6, 67, 1.0)
    t += 3.2

    # 2) monophonic legato: the same phrase - a new note overtakes the
    #    running voice and inherits its envelope level (no re-attack)
    events.append((sec(t - 0.4), lambda: dexed.set_mono_mode(True)))
    on(t, 60, 1.0)
    on(t + 0.7, 64, 1.0)
    on(t + 1.6, 67, 1.0)
    t += 3.2

    # 3) detached mono notes: previous key released before the next
    #    strike, so every note gets its full attack again
    on(t, 60, 0.8)
    on(t + 1.1, 64, 0.8)
    on(t + 2.2, 67, 0.8)
    t += 3.4

    # 4) keyup fallback: hold 60, add 64 (legato up), release 64 -
    #    the voice falls back to 60 without a re-attack
    on(t, 60, 2.2)
    on(t + 0.7, 64, 1.2)
    t += 2.8

    # 5) mono lead with portamento: the glide follows the legato notes
    events.append((sec(t - 0.4), lambda: dexed.set_portamento(1, 0, 70)))
    on(t, 48, 1.2)
    on(t + 0.8, 55, 1.2)
    on(t + 1.6, 60, 1.2)
    t += 3.2

    events.append((sec(t), lambda: dexed.set_mono_mode(False)))
    events.append((sec(t), lambda: dexed.set_portamento(0, 0, 0)))
    return f"mono mode, voice '{voice}': poly / legato / detached / fallback / glide", \
        render_program(dexed, events, sec(t + 1.0))


def sec_portamento(dexed):
    """Portamento and glissando, A/B'd between passes.

    Every pass plays the same ascending phrase; the first pass has
    portamento off, the second glides continuously to the next note
    and the third quantizes the glide to whole semitones (glissando).
    """
    dexed.set_compressor(False)
    dexed.set_output_stage(False)
    dexed.set_portamento(0, 0, 0)  # off
    voice = prepare_bank_voice(dexed, get_bank(dexed)[20])  # Mini-Moog

    events = []
    on = notes(dexed, events)
    t = 0.3

    phrase = (48, 55, 60, 67)
    step = 1.3
    # NOTE: setPortamento enables the glide whenever portamento_time > 0,
    # even with mode 0 - the "off" pass must pass time = 0 as well
    for mode, gliss, ptime in ((0, 0, 0), (1, 0, 90), (1, 1, 90)):
        events.append((sec(t - 0.6),
                       lambda m=mode, g=gliss, p=ptime: dexed.set_portamento(m, g, p)))
        for i, pnote in enumerate(phrase):
            on(t + i * step, pnote, step * 0.85, vel=90)
        t += len(phrase) * step + 1.0  # phrase + pause between passes
    return f"portamento, voice '{voice}': off / glide / glissando", render_program(dexed, events, sec(t + 0.8))


def sec_controllers(dexed: Dexed):
    dexed.set_compressor(False)
    dexed.set_output_stage(False)
    dexed.set_portamento(0, 0, 0)  # the portamento section leaves it on
    voice = prepare_bank_voice(dexed, get_bank(dexed)[12])  # JUPITER 8
    dexed.set_pitchbend_range(2)

    events = []
    on = notes(dexed, events)

    # 1) held note with pitch bend: down two semitones and back up
    on(0.0, 60, 4.2)
    events += ramp(0.6, 2.0, dexed.set_pitchbend, 0, -8192, cast=int)
    events += ramp(2.0, 3.4, dexed.set_pitchbend, -8192, 8191, cast=int)
    events += ramp(3.4, 4.2, dexed.set_pitchbend, 8191, 0, cast=int)

    # 2) sustain pedal: key up while pedal is down keeps the note
    #    (while the pedal is held, get_num_notes_playing() stays at 2)
    events.append((sec(5.0), lambda: dexed.set_sustain(True)))
    on(5.2, 64, 0.8)
    on(7.4, 67, 0.8)  # second note on top while the first still sustains
    events.append((sec(8.4), lambda: dexed.set_sustain(False)))

    # 3) transpose: +12 semitones, motif, then back
    events.append((sec(10.0), lambda: dexed.set_transpose(36)))  # +12
    motif = (60, 64, 67, 72)
    for i, p in enumerate(motif):
        on(10.2 + i * 0.4, p, 0.36)
    events.append((sec(12.2), lambda: dexed.set_transpose(24)))  # back to normal

    # 4) mod wheel and aftertouch on the FM piano: the mod wheel first
    #    tremolos the level (amp target), then bends it (pitch target,
    #    vibrato), then aftertouch takes over the amp. The piano decays,
    #    so every step gets a fresh strike and the modulation depth
    #    grows from strike to strike. Amp mod needs the carrier
    #    sensitivity enabled (data byte 119 = op1, 14 = op6).
    def mw(v):
        dexed.set_mod_wheel(int(v))
        dexed.refresh_controllers()  # value setters do not refresh

    def at(v):
        dexed.set_aftertouch(int(v))
        dexed.refresh_controllers()

    def enable_amp_mod():
        dexed.set_voice_data_element(119, 3)  # op1 amp mod sensitivity
        dexed.set_voice_data_element(14, 3)   # op6 amp mod sensitivity
        dexed.refresh_voice()
        dexed.render(CHUNK)  # consume the pending voice refresh

    events.append((sec(12.4), lambda: dexed.set_mw_controller(99, 2, 0)))  # amp
    events.append((sec(12.4), enable_amp_mod))
    # amp: the depth grows over four fresh strikes
    for i, strike in enumerate((0.0, 1.2, 2.4, 3.6)):
        mw(int(i * 127 / 3))
        on(12.8 + strike, 60, 0.9, vel=100)
    # pitch: the same strikes with a growing vibrato
    events.append((sec(18.2), lambda: dexed.set_mw_controller(99, 1, 0)))  # pitch
    for i, strike in enumerate((0.0, 1.2, 2.4, 3.6)):
        mw(int(i * 127 / 3))
        on(18.6 + strike, 60, 0.9, vel=100)
    # aftertouch: amp again, growing over four strikes
    events.append((sec(23.4), lambda: dexed.set_at_controller(99, 2, 0)))  # amp
    for i, strike in enumerate((0.0, 1.2, 2.4, 3.6)):
        at(int(i * 127 / 3))
        on(23.8 + strike, 60, 0.9, vel=100)
    events.append((sec(28.4), lambda: dexed.set_mod_wheel(0)))
    events.append((sec(28.4), lambda: dexed.refresh_controllers()))

    return f"controllers, voice '{voice}': bend, pedal, transpose, modwheel", \
        render_program(dexed, events, sec(29.4))


# ----------------------------------------------------------------------
# Output helpers
# ----------------------------------------------------------------------

def dbfs(audio: np.ndarray) -> float:
    if len(audio) == 0:
        return float("-inf")
    peak = float(np.max(np.abs(audio)))
    return 20.0 * math.log10(peak) if peak > 0 else float("-inf")


def write_wav(path_or_file, samples: np.ndarray) -> None:
    """Write mono float samples as 16 bit PCM WAV (no extra deps).

    Accepts a file path or an open binary file object (e.g.
    sys.stdout.buffer for piping; the header is patched in place, so
    the stream does not need to be seekable when all frames are
    written in one call).
    """
    data = np.clip(samples, -1.0, 1.0)
    pcm = (data * 32767.0).astype("<i2")
    with wave.open(path_or_file, "wb") as wf:
        wf.setnchannels(1)
        wf.setsampwidth(2)
        wf.setframerate(SAMPLE_RATE)
        wf.writeframes(pcm.tobytes())


def open_output_stream(log=print):
    """Open a blocking PyAudio output stream (16 bit mono).

    Returns (pyaudio, stream), or None if playback is unavailable
    (module missing or no usable output device); the reason is logged.
    """
    try:
        import pyaudio
    except (ImportError, OSError):
        log("pyaudio not available - skipping playback "
            "(pip install pyaudio; Debian/Ubuntu: sudo apt install "
            "libportaudio2 portaudio19-dev)")
        return None
    try:
        pya = pyaudio.PyAudio()
    except OSError as exc:
        log(f"audio playback failed: {exc}")
        return None
    try:
        stream = pya.open(format=pyaudio.paInt16, channels=1,
                          rate=SAMPLE_RATE, output=True)
    except OSError as exc:
        pya.terminate()
        log(f"audio playback failed: {exc}")
        return None
    return pya, stream


def stream_samples(stream, samples: np.ndarray, chunk: int = 2048) -> None:
    """Write mono float samples to an open PyAudio stream in 16 bit
    chunks; the blocking stream.write() paces the transfer."""
    pcm = (np.clip(samples, -1.0, 1.0) * 32767.0).astype("<i2")
    for i in range(0, len(pcm), chunk):
        stream.write(pcm[i:i + chunk].tobytes())


def play(samples: np.ndarray, log=print) -> None:
    """Play a mono float buffer through PyAudio (blocking, 16 bit)."""
    device = open_output_stream(log)
    if device is None:
        return
    pya, stream = device
    try:
        log(f"playing {len(samples) / SAMPLE_RATE:.1f} s ...")
        stream_samples(stream, samples)
    finally:
        stream.stop_stream()
        stream.close()
        pya.terminate()


# ----------------------------------------------------------------------
# Main
# ----------------------------------------------------------------------

def build_program(dexed: Dexed, engine: str | None, only: str | None) -> list:
    """Build the demo program as a list of section renderers.

    Every entry is a callable returning (title, audio); calling it
    performs the section's synth setup and renders the audio. The
    sections are deliberately NOT rendered here: the streaming mode
    renders each section right before it plays, and the state changes
    (engine switches, voice loads) must happen in program order -
    which they do, because the renderers run one after another.
    """
    program = []

    def want(name: str) -> bool:
        return only is None or only == name

    if want("init"):
        program.append(lambda: sec_init(dexed))
    if want("piano"):
        program.append(lambda: sec_piano(dexed))
    if want("engines"):
        for name, engine_id in ENGINES:
            if engine is None or engine == name:
                program.append(lambda n=name, e=engine_id: sec_engine(dexed, n, e))
    if want("filter"):
        program.append(lambda: sec_filter(dexed))
    if want("compressor"):
        program.append(lambda: sec_compressor(dexed))
    if want("output_stage"):
        program.append(lambda: sec_output_stage(dexed))
    if want("velocity"):
        program.append(lambda: sec_velocity(dexed))
    if want("portamento"):
        program.append(lambda: sec_portamento(dexed))
    if want("controllers"):
        program.append(lambda: sec_controllers(dexed))
    if want("waveforms"):
        program.append(lambda: sec_waveforms(dexed))
    if want("mono"):
        program.append(lambda: sec_mono(dexed))
    if want("unisono"):
        program.append(lambda: sec_unison(dexed))

    if not program:
        sys.exit(f"unknown section, choose one of: {', '.join(SECTION_ORDER)}")
    return program


def render_demo(engine: str | None = None, section: str | None = None,
                dexed: Dexed | None = None, bank: Path | str | None = None,
                log=print) -> np.ndarray:
    """Render the demo program and return the audio directly.

    Returns the complete program as a normalized float32 array (mono,
    -1.0..1.0), ready for further processing - no file is written and
    nothing is played. Pass a section/engine name to render a subset,
    a bank path to choose the patch bank (default: patches/RitCh1.syx),
    and log (default: print) to route or silence the progress output.
    """
    if dexed is None:
        dexed = Dexed(max_notes=16, sample_rate=SAMPLE_RATE)
    log(f"Synth_Dexed demo  ({dexed.sample_rate} Hz, {dexed.get_max_notes()} voices)")

    if bank is not None:
        get_bank(dexed, bank)  # read and MIDI-validate the bank up front

    program = build_program(dexed, engine, section)

    gap = np.zeros(sec(SECTION_GAP), dtype=np.float32)
    parts: list[np.ndarray] = []
    log()
    for run in program:
        title, audio = run()
        log(f"  {title:<40} {len(audio) / SAMPLE_RATE:6.2f} s  peak {dbfs(audio):+6.1f} dBFS")
        parts.append(audio)
        parts.append(gap)
    audio = np.concatenate(parts)

    peak = float(np.max(np.abs(audio)))
    if peak > 0:
        # normalize the program to PEAK_TARGET in both directions:
        # the engine places a single voice well below full scale (the
        # DX7 voice frame headroom), so without the boost the program
        # would render far too quiet
        audio = audio * (PEAK_TARGET / peak)
        if peak > PEAK_TARGET:
            log(f"\npeak {peak:.3f} exceeds {PEAK_TARGET}, scaling down")
        else:
            log(f"\nnormalized to {PEAK_TARGET} (raw peak {peak:.3f})")

    return audio


def stream_demo(engine: str | None = None, section: str | None = None,
                dexed: Dexed | None = None, bank: Path | str | None = None,
                log=print) -> None:
    """Stream the demo program to the audio output while it renders.

    Instead of rendering everything into a buffer first, every section
    is rendered right before it plays: the section audio is normalized
    to PEAK_TARGET on its own and handed to PyAudio in chunks whose
    blocking writes pace the program to real time. No WAV file is
    written.
    """
    if dexed is None:
        dexed = Dexed(max_notes=16, sample_rate=SAMPLE_RATE)
    log(f"Synth_Dexed demo  ({dexed.sample_rate} Hz, {dexed.get_max_notes()} voices)")

    if bank is not None:
        get_bank(dexed, bank)  # read and MIDI-validate the bank up front

    device = open_output_stream(log)
    if device is None:
        return
    pya, out = device

    program = build_program(dexed, engine, section)
    gap = np.zeros(sec(SECTION_GAP), dtype=np.float32)

    try:
        total = 0
        log()
        for run in program:
            title, audio = run()
            peak = float(np.max(np.abs(audio))) if len(audio) else 0.0
            gain = (PEAK_TARGET / peak) if peak > 0 else 1.0
            log(f"  {title:<40} {len(audio) / SAMPLE_RATE:6.2f} s  "
                f"peak {dbfs(audio):+6.1f} dBFS  x{gain:.2f}")
            stream_samples(out, audio * gain)
            stream_samples(out, gap)
            total += len(audio) + len(gap)
        log(f"\nstreamed {total / SAMPLE_RATE:.1f} s to the audio device")
    except KeyboardInterrupt:
        log("\nstreaming stopped")
    finally:
        out.stop_stream()
        out.close()
        pya.terminate()


def main() -> None:
    parser = argparse.ArgumentParser(
        description="Synth_Dexed demo: renders a short program to a WAV file")
    output_group = parser.add_mutually_exclusive_group()
    output_group.add_argument("-o", "--output", default="demo.wav",
                              help="output WAV file (16 bit mono, default: demo.wav)")
    output_group.add_argument("--stdout", action="store_true",
                              help="write the WAV to stdout instead of a file "
                                   "(for piping, e.g. into aplay or ffplay; "
                                   "progress messages go to stderr)")
    output_group.add_argument("--play", action="store_true",
                              help="stream the program to the default audio "
                                   "device while it renders (PyAudio, no WAV "
                                   "file is written)")
    parser.add_argument("--no-save", action="store_true",
                        help="do not write the WAV file (render only)")
    parser.add_argument("--engine", choices=[name for name, _ in ENGINES],
                        help="render only this engine in the engine comparison")
    parser.add_argument("--section", choices=SECTION_ORDER,
                        help="render only this section")
    parser.add_argument("--bank", type=Path, default=None,
                        help="patch bank .syx file for the section voices "
                             f"(default: {PATCH_BANK})")
    args = parser.parse_args()

    def log(msg=""):
        # progress messages: on stderr when the WAV goes to stdout
        if args.stdout:
            print(msg, file=sys.stderr)
        else:
            print(msg)

    if args.play:
        stream_demo(engine=args.engine, section=args.section,
                    bank=args.bank, log=log)
        return

    audio = render_demo(engine=args.engine, section=args.section,
                        bank=args.bank, log=log)

    if args.stdout:
        write_wav(sys.stdout.buffer, audio)
        log(f"\nwrote {len(audio) / SAMPLE_RATE:.1f} s of 16 bit mono WAV to stdout")
    elif not args.no_save:
        write_wav(args.output, audio)
        log(f"\nwrote {args.output} ({len(audio) / SAMPLE_RATE:.1f} s, 16 bit mono)")


if __name__ == "__main__":
    main()
