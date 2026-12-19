#!/usr/bin/env python3
"""Synth_Dexed demo program.

Renders a short audio program (~70 s) that demonstrates the Python
bindings:

  1. init voice    - the plain single-operator INIT VOICE patch
  2. piano         - the FM piano patch with melody and chords
  3. engines       - the same phrase on every engine (MSFA / MKI / OPL)
  4. filter        - cutoff sweep over an arpeggio (PluginFx,
                     integer Q24 fixed point math)
  5. compressor    - same chords with the compressor off and on
                     (integer Q24 fixed point math)
  6. normalizer    - the DX7 voice DAC quantization, A/B'd off/on/off/on
                     over the same phrase with two voices
  7. controllers   - pitch bend, sustain pedal and transpose

The result is written as a 16 bit mono WAV file and can optionally be
played back through the default sound device.

Usage:

    python -m synth_dexed.demo                     # render demo.wav
    python -m synth_dexed.demo -o out.wav          # choose output file
    python -m synth_dexed.demo --play             # also play in real time
    python -m synth_dexed.demo --engine MKI        # one engine only
    python -m synth_dexed.demo --section filter    # one section only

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
SECTION_GAP = 0.4      # seconds of silence between sections
PEAK_TARGET = 0.9      # output is scaled down if it exceeds this

ENGINES = (("MSFA", 0), ("MKI", 1), ("OPL", 2))
SECTION_ORDER = ("init", "piano", "engines", "filter", "compressor", "normalizer", "controllers")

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

# DX7 "SYN LEAD" voice, 156 bytes: a sustained two carrier lead
# (algorithm 4, carriers op1 + op4, slightly detuned), one modulator
# per carrier chain and a delayed triangle LFO vibrato. The sustain
# type envelopes make the normalizer's quantization grain easy to
# hear. OP3/OP6 sit at output level 0 (the operator enable mask of
# the 156th byte is not consumed by loadVoiceParameters()).
SYN_LEAD = bytes((
    99, 99, 99, 99, 99, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0,     # OP6 (off)
    99, 65, 60, 75, 99, 75, 75, 0, 0, 0, 0, 0, 0, 1, 0, 0, 80, 0, 2, 0, 7,   # OP5
    99, 60, 55, 75, 99, 88, 88, 0, 0, 0, 0, 0, 0, 0, 0, 2, 99, 0, 1, 0, 7,   # OP4 (carrier)
    99, 99, 99, 99, 99, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0,     # OP3 (off)
    92, 70, 60, 75, 99, 80, 80, 0, 0, 0, 0, 0, 0, 1, 0, 1, 85, 0, 1, 0, 7,   # OP2
    99, 60, 55, 75, 99, 90, 90, 0, 0, 0, 0, 0, 0, 0, 1, 2, 99, 0, 1, 0, 10,  # OP1 (carrier)
    99, 99, 99, 99, 50, 50, 50, 50,       # pitch EG rates + levels (flat)
    4, 0, 0,                              # algorithm, feedback, osc sync
    45, 0, 4, 0, 0, 0,                    # LFO speed, delay (0: no depth drift), depths, sync, wave
    3, 24,                                # pitch mod sensitivity, transpose
    83, 89, 78, 32, 76, 69, 65, 68, 32, 32,  # name ("SYN LEAD")
    0x3F,
))
assert len(SYN_LEAD) == 156, "SYN_LEAD must have exactly 156 bytes"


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
    prepare_voice(dexed, FM_PIANO)

    events = []
    on = notes(dexed, events)
    phrase = (60, 64, 67, 72, 67, 64)
    step = 0.35
    for i, p in enumerate(phrase):
        on(i * step, p, step * 1.8)  # overlapping notes
    return f"engine {name} (FM piano phrase)", render_program(dexed, events, sec(len(phrase) * step + 2.0))


def sec_filter(dexed: Dexed):
    dexed.set_engine_type(0)  # MSFA
    prepare_voice(dexed, FM_PIANO)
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
    return "filter sweep (resonance 0.65)", render_program(dexed, events, sec(8.2))


def sec_compressor(dexed: Dexed):
    prepare_voice(dexed, FM_PIANO)

    events = []
    on = notes(dexed, events)
    chord = (53, 57, 60, 65)
    for hit in range(10):
        t = hit * 0.62
        for p in chord:
            on(t, p, 0.28)

    events.append((sec(3.1), lambda: dexed.set_compressor(True)))
    return "compressor A/B (off -> on)", render_program(dexed, events, sec(7.0))


def sec_normalizer(dexed: Dexed):
    """DX7 voice output stage ("4 bit compression"), A/B'd by phrase.

    The stage quantizes every voice sample through the DX7's floating
    point DAC format (12 bit mantissa + scale exponent, per voice,
    before the mix - see src/normalizer.h). Level and envelope are
    preserved; what changes is the precision, the subtle quantization
    grain the original hardware adds. The same phrase is played off,
    on, off, on for two different voices so the difference can be
    compared directly. Quiet, sustained notes make the grain easiest
    to hear.
    """
    dexed.set_compressor(False)
    dexed.set_normalizer(False)

    phrase = (60, 64, 67, 72, 67)
    step = 0.42
    dur = 0.38
    item = len(phrase) * step + 0.9  # phrase + pause for the release tail

    events = []
    on = notes(dexed, events)
    t = 0.2
    for voice in (FM_PIANO, SYN_LEAD):
        events.append((sec(t), lambda v=voice: dexed.load_voice(v)))
        for state in (False, True, False, True):
            events.append((sec(t + 0.35), lambda s=state: dexed.set_normalizer(s)))
            for i, p in enumerate(phrase):
                on(t + 0.7 + i * step, p, dur, vel=50)
            t += item
        t += 1.2  # tail gap: never load a voice over a still sounding note
    return "normalizer A/B (off on off on, two voices)", render_program(dexed, events, sec(t + 1.0))


def sec_controllers(dexed: Dexed):
    dexed.set_compressor(False)
    dexed.set_normalizer(False)
    prepare_voice(dexed, FM_PIANO)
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

    return "pitch bend, sustain pedal, transpose", render_program(dexed, events, sec(13.5))


# ----------------------------------------------------------------------
# Output helpers
# ----------------------------------------------------------------------

def dbfs(audio: np.ndarray) -> float:
    if len(audio) == 0:
        return float("-inf")
    peak = float(np.max(np.abs(audio)))
    return 20.0 * math.log10(peak) if peak > 0 else float("-inf")


def write_wav(path: str, samples: np.ndarray) -> None:
    """Write mono float samples as 16 bit PCM WAV (no extra deps)."""
    data = np.clip(samples, -1.0, 1.0)
    pcm = (data * 32767.0).astype("<i2")
    with wave.open(path, "wb") as wf:
        wf.setnchannels(1)
        wf.setsampwidth(2)
        wf.setframerate(SAMPLE_RATE)
        wf.writeframes(pcm.tobytes())


def play(samples: np.ndarray) -> None:
    try:
        import sounddevice
    except (ImportError, OSError):
        print("sounddevice/PortAudio not available - skipping playback "
              "(Debian/Ubuntu: sudo apt install libportaudio2)")
        return
    print(f"playing {len(samples) / SAMPLE_RATE:.1f} s ...")
    sounddevice.play(samples, SAMPLE_RATE, blocking=True)


# ----------------------------------------------------------------------
# Main
# ----------------------------------------------------------------------

def build_program(dexed: Dexed, engine: str | None, only: str | None) -> list:
    sections = []

    def want(name: str) -> bool:
        return only is None or only == name

    if want("init"):
        sections.append(sec_init(dexed))
    if want("piano"):
        sections.append(sec_piano(dexed))
    if want("engines"):
        for name, engine_id in ENGINES:
            if engine is None or engine == name:
                sections.append(sec_engine(dexed, name, engine_id))
    if want("filter"):
        sections.append(sec_filter(dexed))
    if want("compressor"):
        sections.append(sec_compressor(dexed))
    if want("normalizer"):
        sections.append(sec_normalizer(dexed))
    if want("controllers"):
        sections.append(sec_controllers(dexed))

    if not sections:
        sys.exit(f"unknown section, choose one of: {', '.join(SECTION_ORDER)}")
    return sections


def main() -> None:
    parser = argparse.ArgumentParser(
        description="Synth_Dexed demo: renders a short program to a WAV file")
    parser.add_argument("-o", "--output", default="demo.wav",
                        help="output WAV file (16 bit mono, default: demo.wav)")
    parser.add_argument("--play", action="store_true",
                        help="play the result through the default sound device")
    parser.add_argument("--engine", choices=[name for name, _ in ENGINES],
                        help="render only this engine in the engine comparison")
    parser.add_argument("--section", choices=SECTION_ORDER,
                        help="render only this section")
    args = parser.parse_args()

    dexed = Dexed(max_notes=16, sample_rate=SAMPLE_RATE)
    print(f"Synth_Dexed demo  ({dexed.sample_rate} Hz, {dexed.get_max_notes()} voices)")

    program = build_program(dexed, args.engine, args.section)

    gap = np.zeros(sec(SECTION_GAP), dtype=np.float32)
    parts: list[np.ndarray] = []
    print()
    for title, audio in program:
        print(f"  {title:<40} {len(audio) / SAMPLE_RATE:6.2f} s  peak {dbfs(audio):+6.1f} dBFS")
        parts.append(audio)
        parts.append(gap)
    audio = np.concatenate(parts)

    peak = float(np.max(np.abs(audio)))
    if peak > PEAK_TARGET:
        print(f"\npeak {peak:.3f} exceeds {PEAK_TARGET}, scaling down")
        audio = audio * (PEAK_TARGET / peak)

    write_wav(args.output, audio)
    print(f"\nwrote {args.output} ({len(audio) / SAMPLE_RATE:.1f} s, 16 bit mono)")

    if args.play:
        play(audio)


if __name__ == "__main__":
    main()
