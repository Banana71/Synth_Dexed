"""Synth_Dexed_Demo — the cross platform Synth_Dexed demo, python build.

This plays the identical program that Synth_Dexed_Demo plays as
firmware on Teensy, ESP32 and Raspberry Pi Pico 1/2: 13 sections, each
demonstrating one engine feature, narrated on the console, 1 s of
silence between the sections. Like on the firmware, the name of a
section is printed FIRST and then the section is heard; the hint lines
("compressor on", "notes=8/16 cpu=34%", ...) appear at the moment they
are heard. The program is a generated event table (demo_program.py,
made by tools/gen_demo_program.py together with
examples/common/demo_program.h for the C++ player), so every platform
plays and prints the same thing:

    1. init         the plain single-operator INIT VOICE
    2. piano        the DX7 "FM PIANO" patch: arpeggios and chords
    3. engines      the same phrase on MSFA, MKI and OPL
    4. filter       cutoff sweep (integer Q24 fixed point PluginFx)
    5. compressor   the Q24 compressor, same chords off and on
    6. output_stage the DX7 voice DAC quantization, A/B'd off/on
    7. velocity     dense chord walls at velocity 127, output stage off/on
    8. portamento   glide off / continuous / glissando (quantized)
    9. controllers  pitch bend, sustain, transpose, modwheel, aftertouch
   10. polyphony    stacking voices until max notes or CPU > 100%
   11. waveforms    the eight TX81Z shapes plus an uploaded square table
   12. mono         legato vs. poly attacks, keyup fallback, mono glide
   13. unison       1 / 2 / 4 / 8 detuned voices per note

The firmware reads the CPU load from its audio render time; here the
renderer measures its own render() calls instead - the same engine
code, so the polyphony section stacks against a comparable number.

Run it:

    python -m Synth_Dexed_Demo.demo                     # plays via PyAudio
    python -m Synth_Dexed_Demo.demo --section piano     # one section
    python -m Synth_Dexed_Demo.demo --wav out.wav       # render to a WAV
                                                        # instead of playing

The bank voices come from patches/RitCh1.syx (read through the central
MIDI dispatcher, see get_bank() below). The FM piano section uses the
classic DX7 "FM PIANO" patch, embedded in the generated program.

Offline rendering quirk (same on the firmware's first block): after
load_voice() / load_init_voice() / refresh_voice() the engine holds a
pending voice refresh that resets running voices to EG segment 2 - a
keydown in the same instant would lose its attack. The demo program
therefore leaves >= 150 ms between a voice load and the first note
(the generator enforces this; the audio pump of the firmware consumes
the refresh within its first ~2.9 ms block).
"""

from __future__ import annotations

import argparse
import contextlib
import math
import os
import sys
import time
import wave
from pathlib import Path

import numpy as np

from . import Dexed
from .demo_program import (
    CPU_LIMIT,
    DEMO_AFTERTOUCH,
    DEMO_AT_CTRL,
    DEMO_BEND,
    DEMO_COMPRESSOR,
    DEMO_CUTOFF,
    DEMO_CUSTOM_SQUARE,
    DEMO_DATA_ELEMENT,
    DEMO_ENGINE,
    DEMO_GAIN,
    DEMO_INIT_VOICE,
    DEMO_KEYDOWN,
    DEMO_KEYUP,
    DEMO_LOG,
    DEMO_MONO,
    DEMO_MODWHEEL,
    DEMO_MW_CTRL,
    DEMO_OUTPUT_STAGE,
    DEMO_PB_CTRL,
    DEMO_PIANO_VOICE,
    DEMO_PANIC,
    DEMO_PORTAMENTO,
    DEMO_RESONANCE,
    DEMO_STACK_NOTE,
    DEMO_SUSTAIN,
    DEMO_TRANSPOSE,
    DEMO_UNISON,
    DEMO_UNISON_WIDE,
    DEMO_VOICE,
    DEMO_WAVEFORM,
    FM_PIANO,
    INTRO,
    MAX_NOTES,
    SECTIONS,
    SECTION_GAP_MS,
    SQUARE,
    STACK_INTERVAL_MS,
    STACK_TAIL_MS,
    UNISON_WIDE,
)

SAMPLE_RATE = 44100
CHUNK = 128            # samples per render() call (~2.9 ms)
PEAK_TARGET = 0.9      # every section is scaled to this peak

# Below: the patch bank (patches/RitCh1.syx), read through the MIDI
# SysEx path - the raw bank bulk message goes into process_midi() for
# validation (status 200), each voice is loaded by feeding a constructed
# 1-voice bulk dump (VCED) through process_midi() (status 100).

PATCH_BANK = Path(__file__).resolve().parents[2] / "patches" / "RitCh1.syx"


def sec(t: float) -> int:
    """Seconds -> samples."""
    return int(round(t * SAMPLE_RATE))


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


def unpack_voice(packed: bytes) -> bytes:
    """Unpack a 128 byte VMEM bank voice into the 155 byte unpacked
    VCED format (the mirror of the engine's decodeVoice(), which packs
    6x17+26 bytes into 6x21+19). Parameter numbers/offsets match the
    VCED layout, so the result can be sent as a real 1-voice bulk dump
    (see pack_voice_dump below)."""
    packed = bytes(packed)
    if len(packed) != 128:
        raise ValueError(f"packed voice must be 128 bytes, got {len(packed)}")
    voice = bytearray(155)
    for op in range(6):
        p = op * 17
        v = op * 21
        voice[v:v + 11] = packed[p:p + 11]           # EG rates/levels, scaling
        voice[v + 11] = packed[p + 11] & 0x03         # left curve
        voice[v + 12] = (packed[p + 11] & 0x0c) >> 2  # right curve
        voice[v + 13] = packed[p + 12] & 0x07         # rate scaling
        voice[v + 20] = (packed[p + 12] & 0x78) >> 3  # detune
        voice[v + 14] = packed[p + 13] & 0x03         # amp mod sensitivity
        voice[v + 15] = (packed[p + 13] & 0x1c) >> 2  # key velocity sensitivity
        voice[v + 16] = packed[p + 14]                # output level
        voice[v + 17] = packed[p + 15] & 0x01         # osc mode
        voice[v + 18] = (packed[p + 15] & 0x3e) >> 1  # freq coarse
        voice[v + 19] = packed[p + 16]                # freq fine
    voice[126:134] = packed[102:110]                  # pitch EG rates/levels
    voice[134] = packed[110] & 0x1f                   # algorithm
    voice[135] = packed[111] & 0x07                   # feedback
    voice[136] = (packed[111] & 0x08) >> 3            # oscillator key sync
    voice[137:141] = packed[112:116]                  # LFO speed/delay/depths
    voice[141] = packed[116] & 0x01                   # LFO sync
    voice[142] = (packed[116] & 0x0e) >> 1            # LFO waveform
    voice[143] = (packed[116] & 0x70) >> 4            # LFO pitch mod sens
    voice[144] = packed[117]                          # transpose
    voice[145:155] = packed[118:128]                  # voice name
    return bytes(voice)


def pack_voice_dump(packed: bytes) -> bytes:
    """Build a 163 byte DX7 1-voice bulk dump (VCED) message carrying a
    128 byte packed bank voice: the voice is unpacked into the 155 byte
    VCED data block first, exactly like the hardware transmits its edit
    buffer (F0 43 0n 00 01 1B <155 bytes> <cs> F7)."""
    voice = unpack_voice(packed)
    checksum = -(sum(voice)) & 0x7F
    return (bytes((0xF0, 0x43, 0x00, 0x00, 0x01, 0x1B)) + voice
            + bytes((checksum, 0xF7)))


def pack_bank_dump(packed_voices) -> bytes:
    """Wrap up to 32 packed 128 byte voices into a 4104 byte DX7 bank
    bulk dump (VBD/VMEM: F0 43 0n 09 20 00 <4096> <cs> F7); missing
    slots are zero filled like an uninitialized hardware bank. The
    result validates through process_midi() (status 200) and loads on
    a real DX7."""
    packed_voices = list(packed_voices)
    if not 1 <= len(packed_voices) <= 32:
        raise ValueError("a bank needs 1..32 voices")
    data = bytearray(4096)
    for v, packed in enumerate(packed_voices):
        packed = bytes(packed)
        if len(packed) != 128:
            raise ValueError(
                f"packed voice must be 128 bytes, got {len(packed)}")
        data[v * 128:(v + 1) * 128] = packed
    checksum = -(sum(data)) & 0x7F
    return (bytes((0xF0, 0x43, 0x00, 0x09, 0x20, 0x00)) + bytes(data)
            + bytes((checksum, 0xF7)))


def load_voice_sysex(dexed: Dexed, packed: bytes) -> str:
    """Load one voice by feeding a 1-voice bulk dump (VCED) through the
    central MIDI dispatcher (processMidi), like the hardware receiving
    SysEx. Returns the patch name. Does not render: a pending voice
    refresh is consumed by the next render call."""
    dexed.process_midi(pack_voice_dump(packed))
    status = dexed.get_last_sysex_status()
    if status != 100:
        sys.exit(f"voice bulk dump rejected by the synth "
                 f"(last sysex status {status})")
    return voice_name(packed)


# ----------------------------------------------------------------------
# The event player: the python twin of the C++ player in
# examples/common/SynthDexedDemo.h - same actions, same semantics
# ----------------------------------------------------------------------

class CpuMeter:
    """Render CPU of the last chunks (the polyphony section stacks
    against the maximum of the current window, like the firmware reads
    its per-block render time)."""

    def __init__(self) -> None:
        self.samples: list[tuple[float, float]] = []  # (section time, cpu %)

    def add(self, t: float, cpu: float) -> None:
        self.samples.append((t, cpu))

    def max_last(self, window: float, t_now: float) -> float:
        values = [c for (t, c) in self.samples if t > t_now - window]
        return max(values) if values else 0.0

    def reset(self) -> None:
        self.samples.clear()


def apply_event(dexed: Dexed, action: int, a, b, log) -> None:
    """Dispatch one demo event against the engine (see the C++ player
    for the firmware twin of this switch)."""
    if action == DEMO_KEYDOWN:
        dexed.keydown(a, b)
    elif action == DEMO_KEYUP:
        dexed.keyup(a)
    elif action == DEMO_PANIC:
        dexed.panic()
    elif action == DEMO_VOICE:
        load_voice_sysex(dexed, get_bank(dexed)[a])
    elif action == DEMO_INIT_VOICE:
        dexed.load_init_voice()
    elif action == DEMO_PIANO_VOICE:
        dexed.load_voice(FM_PIANO)
    elif action == DEMO_ENGINE:
        dexed.set_engine_type(a)
    elif action == DEMO_CUTOFF:
        dexed.set_filter_cutoff(b / 1000.0)
    elif action == DEMO_RESONANCE:
        dexed.set_filter_resonance(b / 1000.0)
    elif action == DEMO_COMPRESSOR:
        dexed.set_compressor(bool(a))
    elif action == DEMO_OUTPUT_STAGE:
        dexed.set_output_stage(bool(a))
    elif action == DEMO_GAIN:
        dexed.set_gain(b / 1000.0)
    elif action == DEMO_PORTAMENTO:
        dexed.set_portamento(a, b & 0xff, (b >> 8) & 0xff)
    elif action == DEMO_BEND:
        dexed.set_pitchbend(b)
    elif action == DEMO_SUSTAIN:
        dexed.set_sustain(bool(a))
    elif action == DEMO_TRANSPOSE:
        dexed.set_transpose(a)
    elif action == DEMO_MONO:
        dexed.set_mono_mode(bool(a))
    elif action == DEMO_MODWHEEL:
        dexed.set_mod_wheel(a)
        dexed.refresh_controllers()  # value setters do not refresh
    elif action == DEMO_AFTERTOUCH:
        dexed.set_aftertouch(a)
        dexed.refresh_controllers()
    elif action == DEMO_MW_CTRL:
        dexed.set_mw_controller(a, b, 0)
    elif action == DEMO_AT_CTRL:
        dexed.set_at_controller(a, b, 0)
    elif action == DEMO_PB_CTRL:
        dexed.set_pb_controller(a, b)
    elif action == DEMO_DATA_ELEMENT:
        dexed.set_voice_data_element(a, b)
        dexed.refresh_voice()
    elif action == DEMO_UNISON:
        dexed.set_unison(a)
    elif action == DEMO_UNISON_WIDE:
        dexed.set_unison(8, list(UNISON_WIDE))
    elif action == DEMO_WAVEFORM:
        dexed.set_waveform(a, b)
    elif action == DEMO_CUSTOM_SQUARE:
        for op in range(6):
            dexed.set_custom_wave(op, SQUARE)
    elif action == DEMO_LOG:
        log(f"  {a}")


def render_chunk(dexed: Dexed, n: int, pos: int, meter: CpuMeter) -> np.ndarray:
    """Render n samples and record the render CPU (section time, %)."""
    t0 = time.perf_counter()
    audio = dexed.render(n)
    dt = time.perf_counter() - t0
    meter.add((pos + n) / SAMPLE_RATE, dt / (n / SAMPLE_RATE) * 100.0)
    return audio


def render_section(dexed: Dexed, section: dict, log=print,
                   timeline: list | None = None) -> np.ndarray:
    """Render one section of the generated program: fire the events at
    their section relative times, chunk by chunk - the offline twin of
    the C++ player's update(). The adaptive polyphony section adds one
    chord tone every STACK_INTERVAL_MS of program time, stacking
    against the measured render CPU, until the voices or the CPU run
    out; then all stacked notes are released, the tail rings out and
    the engine is panicked (same as the firmware).

    Console output: every line (DEMO_LOG hints, the polyphony stack
    lines) goes to log() - or, when a timeline list is passed, is
    recorded into it as (t_ms, text) instead, so play_demo() can print
    it at the moment it is heard."""
    events = sorted(section["events"], key=lambda e: e[0])
    adaptive = section["duration_ms"] is None
    duration = None if adaptive else section["duration_ms"] / 1000.0

    def emit(t_ms: int, text: str) -> None:
        if timeline is None:
            log(text)
        else:
            timeline.append((t_ms, text))

    parts: list[np.ndarray] = []
    meter = CpuMeter()
    idx = 0
    pos = 0
    last_stack_t: float | None = None
    stack_fired: list[int] = []

    def stack_finished(reason: str) -> None:
        cpu = meter.max_last(STACK_INTERVAL_MS / 1000.0, pos / SAMPLE_RATE)
        emit(int(pos / SAMPLE_RATE * 1000),
             f"  stack stopped: {reason} ({len(stack_fired)} voices, "
             f"cpu {cpu:.0f}%)")
        for pitch in stack_fired:
            dexed.keyup(pitch)

    while True:
        t = pos / SAMPLE_RATE

        # fire the due events (DEMO_STACK_NOTE events are paced below)
        while idx < len(events):
            ev_t, action, a, b = events[idx]
            if action == DEMO_STACK_NOTE or ev_t / 1000.0 > t:
                break
            if action == DEMO_LOG:
                emit(ev_t, f"  {a}")
            else:
                apply_event(dexed, action, a, b, log)
            idx += 1

        # the adaptive polyphony stack
        stopped = False
        if (idx < len(events) and events[idx][1] == DEMO_STACK_NOTE
                and (last_stack_t is None
                     and t >= STACK_INTERVAL_MS / 1000.0
                     or last_stack_t is not None
                     and t - last_stack_t >= STACK_INTERVAL_MS / 1000.0)):
            cpu = meter.max_last(STACK_INTERVAL_MS / 1000.0, t)
            if stack_fired and cpu > CPU_LIMIT:
                stack_finished("CPU limit reached")
                idx = len(events)  # remaining tones are skipped
                stopped = True
            elif len(stack_fired) >= MAX_NOTES:
                stack_finished("max notes reached")
                idx = len(events)
                stopped = True
            else:
                _, _, pitch, vel = events[idx]
                dexed.keydown(pitch, vel)
                stack_fired.append(pitch)
                idx += 1
                emit(int(t * 1000),
                     f"  notes={len(stack_fired)}/{MAX_NOTES}  cpu={cpu:.0f}%")
                last_stack_t = t
                meter.reset()  # the next window covers this new note

        # section end?
        if idx >= len(events):
            if adaptive:
                # every chord tone has fired: keep the full chord
                # sounding for one interval before the stop (the same
                # pacing as between the tones)
                if (not stopped and last_stack_t is not None
                        and t - last_stack_t < STACK_INTERVAL_MS / 1000.0):
                    pass  # the chord keeps sounding
                else:
                    if not stopped:
                        stack_finished("all voices stacked")
                    tail_end = pos + sec(STACK_TAIL_MS / 1000.0)
                    while pos < tail_end:  # release tail rings out
                        n = min(CHUNK, tail_end - pos)
                        parts.append(render_chunk(dexed, n, pos, meter))
                        pos += n
                    dexed.panic()
                    break
            if duration is not None and t >= duration:
                break

        n = min(CHUNK, sec(duration) - pos if duration is not None else CHUNK)
        parts.append(render_chunk(dexed, n, pos, meter))
        pos += n

    return np.concatenate(parts)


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


# ----------------------------------------------------------------------
# Main
# ----------------------------------------------------------------------

def build_program(dexed: Dexed, only: str | None = None,
                  log=print) -> list:
    """Build the demo program as a list of (section, renderer) pairs.

    section is the entry of the generated program (title, events, ...)
    and renderer is a callable returning the rendered audio; calling it
    performs the section's synth setup. The sections are deliberately
    NOT rendered here: render_demo()/play_demo() run them one after
    another, so the state changes (engine switches, voice loads) happen
    in program order.
    """
    program = []
    for section in SECTIONS:
        if only is None or only == section["key"]:
            program.append((section,
                            lambda s=section: render_section(dexed, s, log)))
    if not program:
        keys = ", ".join(s["key"] for s in SECTIONS)
        sys.exit(f"unknown section, choose one of: {keys}")
    return program


def normalize_section(audio: np.ndarray, log) -> np.ndarray:
    """Scale one section so its peak sits at PEAK_TARGET.

    The engine places a single voice well below full scale (the DX7
    voice frame headroom), so without the boost the program would be
    far too quiet. One gain per section keeps the dynamics INSIDE a
    section (the A/B comparisons) intact and only equalizes between the
    sections."""
    peak = float(np.max(np.abs(audio))) if len(audio) else 0.0
    if peak > 0:
        gain = PEAK_TARGET / peak
        if gain != 1.0:
            log(f"    (raw peak {dbfs(audio):+6.1f} dBFS, x{gain:.2f})")
        return audio * gain
    return audio


def render_demo(section: str | None = None, dexed: Dexed | None = None,
                bank: Path | str | None = None, log=print) -> np.ndarray:
    """Render the demo program and return the audio directly.

    Returns the complete program as a float32 array (mono, -1.0..1.0),
    every section normalized to PEAK_TARGET, ready for further
    processing - no file is written and nothing is played. Pass a
    section name to render a subset, a bank path to choose the patch
    bank (default: patches/RitCh1.syx), and log (default: print) to
    route or silence the progress output.
    """
    if dexed is None:
        dexed = Dexed(max_notes=MAX_NOTES, sample_rate=SAMPLE_RATE)
    log(f"Synth_Dexed demo  ({dexed.sample_rate} Hz, "
        f"{dexed.get_max_notes()} voices)")

    if bank is not None:
        get_bank(dexed, bank)  # read and MIDI-validate the bank up front

    program = build_program(dexed, section, log=log)

    gap = np.zeros(sec(SECTION_GAP_MS / 1000.0), dtype=np.float32)
    parts: list[np.ndarray] = []
    log()
    for sec_def, render in program:
        log(sec_def["title"])
        audio = normalize_section(render(), log)
        log(f"  -> {len(audio) / SAMPLE_RATE:6.2f} s")
        parts.append(audio)
        parts.append(gap)
    return np.concatenate(parts)


def play_demo(section: str | None = None, dexed: Dexed | None = None,
              bank: Path | str | None = None, log=print) -> None:
    """Play the demo program like the firmware narrates it: the name of
    the section is printed first, then the section is heard; the hint
    lines ("compressor on", "notes=8/16 cpu=34%", ...) appear at the
    moment they are heard. 1 s of silence separates the sections."""
    if dexed is None:
        dexed = Dexed(max_notes=MAX_NOTES, sample_rate=SAMPLE_RATE)
    log(f"Synth_Dexed demo  ({dexed.sample_rate} Hz)")
    log(INTRO)
    log(f"polyphony: up to {dexed.get_max_notes()} voices (the polyphony "
        f"section stacks up to this limit)")

    if bank is not None:
        get_bank(dexed, bank)

    program = build_program(dexed, section, log=log)

    for i, (sec_def, _render) in enumerate(program):
        # 1) the name of the section ... 2) then it is heard
        log("")
        log(sec_def["title"])

        timeline: list[tuple[int, str]] = []
        audio = normalize_section(
            render_section(dexed, sec_def, timeline=timeline), log)
        play_audio(audio, timeline, log=log)

        if i < len(program) - 1:
            time.sleep(SECTION_GAP_MS / 1000.0)  # the section gap

    log("")
    log("demo program finished - run it again to play it once more")


@contextlib.contextmanager
def _silence_stderr():
    """Keep the console clean: PortAudio probes the ALSA devices when
    PyAudio is initialized and reports its findings (dsnoop/dmix/jack
    errors) directly to the stderr file descriptor at C level."""
    saved = os.dup(2)
    with open(os.devnull, "w") as devnull:
        os.dup2(devnull.fileno(), 2)
        try:
            yield
        finally:
            os.dup2(saved, 2)
            os.close(saved)


def play_audio(audio: np.ndarray, hints: list | None = None,
               log=print) -> None:
    """Play rendered audio via PyAudio (blocking, Ctrl+C stops).

    hints is a list of (t_ms, text) lines printed at the moment they
    are heard - the section's console narration, timed to the
    playback."""
    try:
        import pyaudio
    except ImportError:
        sys.exit("PyAudio is not installed - without it the demo cannot play "
                 "audio. Install it (it needs the PortAudio system library, "
                 "e.g. 'sudo apt install portaudio19-dev' followed by "
                 "'pip install pyaudio'), or render to a file instead: "
                 "--wav FILE")

    pcm = (np.clip(audio, -1.0, 1.0) * 32767.0).astype("<i2")

    with _silence_stderr():
        pa = pyaudio.PyAudio()
        try:
            stream = pa.open(format=pyaudio.paInt16, channels=1,
                             rate=SAMPLE_RATE, output=True,
                             frames_per_buffer=2048)
        except OSError as e:
            pa.terminate()
            sys.exit(f"could not open the audio device: {e}\n"
                     "(render to a file instead: --wav FILE)")

    try:
        step = 2048 * 10  # ~0.46 s per blocking write
        hint_idx = 0
        hints = hints or []
        written = 0
        for i in range(0, len(pcm), step):
            # the narration appears exactly when it is heard
            t_ms = written / SAMPLE_RATE * 1000.0
            while hint_idx < len(hints) and hints[hint_idx][0] <= t_ms:
                log(hints[hint_idx][1])
                hint_idx += 1
            stream.write(pcm[i:i + step].tobytes())
            written += min(step, len(pcm) - i)
        while hint_idx < len(hints):  # lines at the very end of a section
            log(hints[hint_idx][1])
            hint_idx += 1
    except KeyboardInterrupt:
        log("")
        log("stopped")
        raise
    finally:
        stream.stop_stream()
        stream.close()
        pa.terminate()


def main() -> None:
    parser = argparse.ArgumentParser(
        description="Synth_Dexed demo: plays the cross platform demo "
                    "program (or renders it to a WAV file with --wav)")
    parser.add_argument("--wav", metavar="FILE", default=None,
                        help="do not play: render the program offline and "
                             "write it as this 16 bit mono WAV file")
    parser.add_argument("--section",
                        choices=[s["key"] for s in SECTIONS],
                        help="only this section")
    parser.add_argument("--bank", type=Path, default=None,
                        help="patch bank .syx file for the section voices "
                             f"(default: {PATCH_BANK})")
    args = parser.parse_args()

    if args.wav:
        audio = render_demo(section=args.section, bank=args.bank)
        write_wav(args.wav, audio)
        print(f"\nwrote {args.wav} ({len(audio) / SAMPLE_RATE:.1f} s, "
              f"16 bit mono)")
    else:
        try:
            play_demo(section=args.section, bank=args.bank)
        except KeyboardInterrupt:
            pass  # play_audio has already said goodbye


if __name__ == "__main__":
    main()
