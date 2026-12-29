#!/usr/bin/env python3
"""Generate the cross platform Synth_Dexed demo program.

The demo ("Synth_Dexed_Demo") plays the same program on Teensy, ESP32,
Raspberry Pi Pico 1/2 and Python: 13 sections, each demonstrating one
engine feature, narrated over the debug console, 1 s of silence between
the sections. To guarantee that every platform plays (and prints) the
identical program, it is defined ONCE - in this file - and emitted as

    examples/common/demo_program.h        (const event/section tables
                                           for the C++ player)
    examples/common/demo_voice_bank.h     (the 32 voices of
                                           patches/RitCh1.syx)
    python/Synth_Dexed_Demo/demo_program.py (the same tables for the
                                           python renderer)

Edit the sections below, then re-generate:

    python3 tools/gen_demo_program.py

The generated files are committed, so the C++ demos never need python.

The event model is deliberately small - one 8 byte event per action:

    (t_ms, action, a, b)

Section-relative t_ms; the C++ player (examples/common/SynthDexedDemo.h)
and the python renderer (demo.py) fire the events against the engine
with identical semantics, including the adaptive "polyphony" section,
where one chord tone is added every DEMO_STACK_INTERVAL_MS until the
engine runs out of voices or the CPU load exceeds DEMO_CPU_LIMIT.
"""

import math
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]

# ----------------------------------------------------------------------
# Program constants (emitted into every target)
# ----------------------------------------------------------------------

SECTION_GAP_MS = 1000     # silence between the demo sections
STACK_INTERVAL_MS = 500   # "polyphony": one more chord tone per interval
STACK_TAIL_MS = 3000      # "polyphony": release tail after the last note
CPU_LIMIT = 100           # "polyphony": stop stacking above this percent
MAX_NOTES = 16            # every platform constructs the engine with this
BANK_FILE = REPO / "patches" / "RitCh1.syx"

INTRO = (
    "Synth_Dexed_Demo: a guided tour through the Synth_Dexed FM engine, "
    "the identical program on Teensy, ESP32, Raspberry Pi Pico 1/2 and Python.\n"
    "13 sections play one engine feature each over I2S; this console names "
    "every section - and the interesting steps inside it - before it is heard.\n"
    "Patches come from the RitCh1 bank; the piano section uses the classic "
    "DX7 'FM PIANO' patch. The whole program takes about 3.5 minutes."
)

# The DX7 "FM PIANO" patch, 156 bytes - the only section using it.
FM_PIANO = (
    95, 29, 20, 50, 99, 95, 0, 0, 41, 0, 19, 0, 0, 3, 0, 6, 79, 0, 1, 0, 14,   # OP6
    95, 20, 20, 50, 99, 95, 0, 0, 0, 0, 0, 0, 0, 3, 0, 0, 99, 0, 1, 0, 0,     # OP5
    95, 29, 20, 50, 99, 95, 0, 0, 0, 0, 0, 0, 0, 3, 0, 6, 89, 0, 1, 0, 7,     # OP4
    95, 20, 20, 50, 99, 95, 0, 0, 0, 0, 0, 0, 0, 3, 0, 2, 99, 0, 1, 0, 7,     # OP3
    95, 50, 35, 78, 99, 75, 0, 0, 0, 0, 0, 0, 0, 3, 0, 7, 58, 0, 14, 0, 7,    # OP2
    96, 25, 25, 67, 99, 75, 0, 0, 0, 0, 0, 0, 0, 3, 0, 2, 99, 0, 1, 0, 10,    # OP1
    94, 67, 95, 60, 50, 50, 50, 50,        # pitch EG rates + levels
    4, 6, 0,                               # algorithm, feedback, osc sync
    34, 33, 0, 0, 0, 4,                    # LFO speed, delay, depths, sync, wave
    3, 24,                                 # pitch mod sensitivity, transpose
    70, 77, 45, 80, 73, 65, 78, 79, 0, 0,  # name ("FM-PIANO")
    0x3F,                                  # operator enable mask
)
assert len(FM_PIANO) == 156

# custom user waveform for the waveforms section: one square period as a
# 256 point Q30 table (the python binding takes -1.0..1.0 floats instead)
SQUARE_Q30 = 1073741824
UNISON_WIDE = (-25, -18, -11, -4, 4, 11, 18, 25)  # cents

# RitCh1 bank indices used by the sections (bank order, see the
# generated demo_voice_bank.h for all 32 names)
V_FM_RHODES = 0    # engines section
V_LEADHARP = 6     # filter section
V_ST_PAD = 27      # output stage section
V_FATSYNTH = 10    # velocity section
V_MINI_MOOG = 20   # portamento section
V_JUPITER = 12     # controllers section
V_ANASTRINGS = 23  # polyphony section (sustains by itself)
V_SYNCLAVIER = 7   # waveforms section
V_MOOGER_LOW = 17  # mono section
V_JUNO = 15        # unison section


# ----------------------------------------------------------------------
# Section builders
# ----------------------------------------------------------------------

class Section:
    """One demo section: title + event list + duration.

    Events are (t_ms, action, a, b) with section-relative t_ms; the
    IR uses action names as strings and allows strings as the payload
    of "log" events - emit_c()/emit_python() convert.
    """

    def __init__(self, key, title):
        self.key = key
        self.title = title
        self.events = []
        self.duration = None   # seconds; None = adaptive (polyphony)

    def add(self, t, action, a=0, b=0):
        self.events.append((int(round(t * 1000)), action, a, b))

    def log(self, t, text):
        self.add(t, "log", a=text)

    def keydown(self, t, pitch, vel=100, dur=None):
        self.add(t, "keydown", pitch, vel)
        if dur is not None:
            self.add(t + dur, "keyup", pitch)

    def finish(self, duration):
        """Set the section duration (last event + release tail)."""
        assert self.duration is None
        self.duration = duration
        return self


def reset(section, t=0.0, compressor=False, output_stage=False):
    """Baseline state at a section start: everything the sections rely on."""
    section.add(t, "cutoff", 0, 1000)
    section.add(t, "resonance", 0, 0)
    section.add(t, "gain", 0, 1000)
    section.add(t, "portamento", 0, 0 | (0 << 8))
    section.add(t, "unison", 1)
    section.add(t, "mono", 0)
    section.add(t, "sustain", 0)
    section.add(t, "transpose", 24)
    section.add(t, "bend", 0, 0)
    section.add(t, "modwheel", 0)
    section.add(t, "aftertouch", 0)
    section.add(t, "pb_ctrl", 2, 0)       # pitch bend range 2 semitones
    section.add(t, "compressor", 1 if compressor else 0)
    section.add(t, "output_stage", 1 if output_stage else 0)


def ramp(section, t0, t1, action, v0, v1, step_ms=40, scale=1000):
    """Cosine-eased parameter ramp as small event steps."""
    n = max(2, int(round((t1 - t0) * 1000 / step_ms)))
    for i in range(n + 1):
        x = 0.5 - 0.5 * math.cos(math.pi * i / n)
        v = v0 + (v1 - v0) * x
        section.add(t0 + (t1 - t0) * i / n, action, 0, int(round(v * scale)))


def sec_init():
    """1: the plain single operator INIT VOICE as the reference sound."""
    s = Section("init", "1. init - the plain single-operator INIT VOICE")
    reset(s)
    s.add(0.05, "engine", 0)
    s.add(0.10, "init_voice")
    motif = (60, 64, 67, 72, 76, 72, 67, 64)
    step = 0.42
    for i, p in enumerate(motif):
        s.keydown(0.4 + i * step, p, 100, step * 0.9)
    return s.finish(0.4 + len(motif) * step + 1.6)


def sec_piano():
    """2: the DX7 'FM PIANO' patch - arpeggios and chords."""
    s = Section("piano", "2. piano - the DX7 \"FM PIANO\" patch: arpeggios and chords")
    reset(s)
    s.add(0.05, "engine", 0)
    s.add(0.10, "piano_voice")
    up = (48, 55, 60, 64, 67, 72, 76, 79)
    down = tuple(reversed(up))
    for i, p in enumerate(up):     # arpeggio up, notes overlap
        s.keydown(0.4 + i * 0.17, p, 100, 1.8)
    for i, p in enumerate(down):   # arpeggio down
        s.keydown(1.9 + i * 0.17, p, 100, 1.8)
    for p in (48, 55, 60, 64):     # chord 1
        s.keydown(3.6, p, 100, 1.7)
    for p in (45, 53, 57, 60):     # chord 2 (overlaps chord 1)
        s.keydown(4.4, p, 100, 1.7)
    for p in (48, 52, 55, 59, 62, 67):  # closing six note chord
        s.keydown(6.4, p, 100, 3.0)
    return s.finish(10.2)


def sec_engines():
    """3: the same phrase on MSFA, MKI and OPL ('FM-Rhodes')."""
    s = Section("engines", "3. engines - one phrase on MSFA, MKI and OPL")
    reset(s)
    s.add(0.05, "engine", 0)
    phrase = (60, 64, 67, 72, 67, 64)
    step = 0.35
    block = len(phrase) * step + 1.35      # phrase + pause between passes
    for i, (name, engine_id) in enumerate((("MSFA", 0), ("MKI", 1), ("OPL", 2))):
        base = 0.4 + i * block
        s.add(base, "engine", engine_id)
        s.add(base + 0.05, "voice", V_FM_RHODES)
        s.log(base + 0.15, f"engine: {name} ('FM-Rhodes')")
        for k, p in enumerate(phrase):
            s.keydown(base + 0.5 + k * step, p, 100, step * 1.8)
    return s.finish(0.4 + 3 * block + 0.8)


def sec_filter():
    """4: Q24 lowpass cutoff sweep (open -> dark -> open) over an arpeggio."""
    s = Section("filter", "4. filter - cutoff sweep (integer Q24 fixed point PluginFx)")
    reset(s)
    s.add(0.05, "engine", 0)
    s.add(0.10, "voice", V_LEADHARP)
    s.log(0.15, "voice 'Leadharp', resonance 0.65")
    s.add(0.15, "resonance", 0, 650)
    arp = (48, 55, 60, 63, 67, 63, 60, 55)
    step = 0.21
    for i in range(36):
        s.keydown(0.4 + i * step, arp[i % len(arp)], 100, step * 0.9)
    ramp(s, 0.4, 3.9, "cutoff", 1.0, 0.05)
    ramp(s, 3.9, 7.4, "cutoff", 0.05, 1.0)
    s.add(7.7, "cutoff", 0, 1000)
    s.add(7.7, "resonance", 0, 0)
    return s.finish(8.6)


def sec_compressor():
    """5: repeated chords, the Q24 compressor switches on in the middle."""
    s = Section("compressor", "5. compressor - the Q24 compressor, same chords off and on")
    reset(s)
    s.add(0.05, "engine", 0)
    s.add(0.10, "voice", 29)  # STRINGS M2
    s.log(0.15, "voice 'STRINGS M2', compressor off")
    chord = (53, 57, 60, 65)
    for hit in range(10):
        t = 0.5 + hit * 0.62
        for p in chord:
            s.keydown(t, p, 100, 0.3)
    s.log(3.6, "compressor on (10.5 dB pre-gain, -20 dBFS, 8:1, 5 ms / 200 ms)")
    s.add(3.6, "compressor", 1)
    return s.finish(0.5 + 10 * 0.62 + 1.9)


def sec_output_stage():
    """6: the DX7 voice DAC quantization, the same quiet phrase with and
    without it."""
    s = Section("output_stage",
                "6. output_stage - the DX7 voice DAC quantization (the same "
                "phrase twice: with and without)")
    reset(s)
    s.add(0.05, "engine", 0)
    s.add(0.10, "voice", V_ST_PAD)  # St Pad  4c
    phrase = (60, 64, 67, 72, 67)
    step = 0.42
    block = len(phrase) * step + 1.3
    for i, state in enumerate((False, True)):
        base = 0.4 + i * block
        s.add(base + 0.1, "output_stage", 1 if state else 0)
        s.log(base + 0.1, f"output stage {'ON' if state else 'OFF'} (vel 50 notes)")
        for k, p in enumerate(phrase):
            s.keydown(base + 0.5 + k * step, p, 50, step * 0.9)
    return s.finish(0.4 + 2 * block + 0.8)


def sec_velocity():
    """7: dense chord walls at velocity 127, output stage off / on,
    all available voices raw, then the same wall with the compressor."""
    s = Section("velocity", "7. velocity - dense chord walls at velocity 127, output stage off/on")
    reset(s)
    s.add(0.05, "engine", 0)
    s.add(0.10, "voice", V_FATSYNTH)  # FATSYNTH A
    s.log(0.15, "voice 'FATSYNTH A', gain 0.75, everything at velocity 127")
    s.add(0.15, "gain", 0, 750)
    low = (36, 43, 48, 55, 60, 64, 67, 72)
    high = (60, 64, 67, 72, 76, 79, 84, 88)
    chord16 = (36, 40, 44, 48, 52, 56, 60, 64,
               68, 72, 76, 80, 84, 88, 92, 96)

    def wall(base):
        for p in low:                       # one dense low wall
            s.keydown(base, p, 127, 1.6)
        for i, p in enumerate(high):        # rolling high wall
            s.keydown(base + 1.8 + i * 0.12, p, 127, 1.0)

    def wall16(base):
        for i, p in enumerate(chord16):     # the maximum case
            s.keydown(base + i * 0.02, p, 127, 2.2)

    s.add(0.6, "output_stage", 0)
    wall(0.6)
    s.log(5.5, "output stage ON")
    s.add(5.5, "output_stage", 1)
    wall(5.8)
    s.log(11.0, "all available voices at once (compressor still off)")
    wall16(11.0)
    s.log(14.2, "compressor ON - the same wall (raw vs. limiter)")
    s.add(14.2, "compressor", 1)
    wall16(14.6)
    s.add(17.8, "gain", 0, 1000)
    return s.finish(18.1)


def sec_portamento():
    """8: glide off / continuous / glissando (quantized) - then off again."""
    s = Section("portamento", "8. portamento - glide off / continuous / glissando (quantized)")
    reset(s)
    s.add(0.05, "engine", 0)
    s.add(0.10, "voice", V_MINI_MOOG)  # Mini-Moog
    phrase = (48, 55, 60, 67)
    step = 1.3
    block = len(phrase) * step + 1.7    # phrase + pause between passes
    passes = (
        (0, 0, 0, "portamento off"),
        (1, 0, 90, "portamento glide (time 90)"),
        (1, 1, 90, "portamento glissando (quantized to semitones)"),
    )
    for i, (mode, gliss, ptime, text) in enumerate(passes):
        base = 0.5 + i * block
        s.add(base - 0.4, "portamento", mode, gliss | (ptime << 8))
        s.log(base - 0.4, text)
        for k, p in enumerate(phrase):
            s.keydown(base + k * step, p, 90, step * 0.85)
    end = 0.5 + 3 * block
    # the glide must not leak into the controllers section
    s.add(end - 0.6, "portamento", 0, 0)
    return s.finish(end + 1.0)


def sec_controllers():
    """9: pitch bend, sustain pedal, transpose, modwheel, aftertouch."""
    s = Section("controllers",
                "9. controllers - pitch bend, sustain, transpose, modwheel, aftertouch")
    reset(s)
    s.add(0.05, "engine", 0)
    s.add(0.10, "voice", V_JUPITER)  # JUPITER 8
    s.log(0.15, "voice 'JUPITER 8'")

    # 1) held note with a pitch bend: down two semitones and back up
    s.keydown(0.4, 60, 100, 4.2)
    ramp(s, 0.6, 2.0, "bend", 0, -8192, step_ms=30, scale=1)
    ramp(s, 2.0, 3.4, "bend", -8192, 8191, step_ms=30, scale=1)
    ramp(s, 3.4, 4.2, "bend", 8191, 0, step_ms=30, scale=1)

    # 2) sustain pedal: the key goes up while the pedal holds the note
    s.log(5.0, "sustain pedal down")
    s.add(5.0, "sustain", 1)
    s.keydown(5.2, 64, 100, 0.8)
    s.keydown(7.4, 67, 100, 0.8)
    s.log(8.4, "sustain pedal up")
    s.add(8.4, "sustain", 0)

    # 3) transpose: +12 semitones, motif, back
    s.log(10.0, "transpose +12")
    s.add(10.0, "transpose", 36)
    for i, p in enumerate((60, 64, 67, 72)):
        s.keydown(10.2 + i * 0.4, p, 100, 0.36)
    s.log(12.2, "transpose back to normal")
    s.add(12.2, "transpose", 24)

    # 4) modwheel and aftertouch: the depth grows from strike to strike.
    #    Amp mod needs the carrier sensitivity enabled: algorithm 8 has
    #    its carriers on the data operators 2/3/5 (addresses 56/77/119).
    #    The wheel/aftertouch amp mod tremolos at the LFO rate, the
    #    strikes give the decayed patch fresh energy. For the pitch
    #    phase the patch's LFO pitch mod sensitivity (PMS 2) is raised
    #    to 7 - otherwise full wheel is only about +-9 cents.
    s.add(12.4, "mw_ctrl", 99, 2)          # modwheel -> amp
    s.add(12.4, "data_element", 56, 3)     # carrier AMS (data op2)
    s.add(12.4, "data_element", 77, 3)     # carrier AMS (data op3)
    s.add(12.4, "data_element", 119, 3)    # carrier AMS (data op5)
    s.log(12.4, "modwheel -> amp mod (depth grows per strike)")
    for i in range(4):
        s.add(12.8 + i * 1.2, "modwheel", int(i * 127 / 3))
        s.keydown(12.8 + i * 1.2, 60, 100, 0.9)
    s.add(18.4, "mw_ctrl", 99, 1)          # modwheel -> pitch
    s.add(18.4, "data_element", 143, 7)    # LFO pitch mod sensitivity -> max
    s.log(18.4, "modwheel -> pitch (vibrato)")
    for i in range(4):
        s.add(18.8 + i * 1.2, "modwheel", int(i * 127 / 3))
        s.keydown(18.8 + i * 1.2, 60, 100, 0.9)
    s.add(24.0, "modwheel", 0)
    s.add(24.0, "at_ctrl", 99, 2)          # aftertouch -> amp
    s.log(24.0, "aftertouch -> amp mod")
    for i in range(4):
        s.add(24.4 + i * 1.2, "aftertouch", int(i * 127 / 3))
        s.keydown(24.4 + i * 1.2, 60, 100, 0.9)
    s.add(29.2, "mw_ctrl", 50, 0)          # controller assignments back
    s.add(29.2, "at_ctrl", 50, 0)
    return s.finish(30.0)


def sec_polyphony():
    """10: stacking chord tones every 0.5 s until max notes / CPU limit.

    Adaptive: the STACK events are paced by the player (the python
    renderer measures the render CPU, the firmware reads the audio
    render time), one LOG line per added voice.
    """
    s = Section("polyphony",
                "10. polyphony - stacking voices until max notes or CPU > 100%")
    reset(s, compressor=True, output_stage=True)
    s.add(0.05, "engine", 0)
    s.add(0.10, "voice", V_ANASTRINGS)  # ANASTRINGS, sustains by itself
    s.log(0.2, "voice 'ANASTRINGS' (realistic chain: output stage + compressor on)")
    s.log(0.2, f"one chord tone every {STACK_INTERVAL_MS / 1000:.1f} s, "
               f"stops at {MAX_NOTES} voices or CPU > {CPU_LIMIT}%")
    chord = (40, 47, 52, 55, 59, 62, 66, 69, 72, 76, 79, 83, 86, 89, 92, 95)
    for i, p in enumerate(chord):
        s.add(0.5 + i * STACK_INTERVAL_MS / 1000, "stack_note", p, 100)
    return s  # duration None = adaptive


def sec_waveforms():
    """11: the eight TX81Z shapes plus an uploaded square table."""
    s = Section("waveforms",
                "11. waveforms - the eight TX81Z shapes plus an uploaded square table")
    reset(s)
    s.add(0.05, "engine", 0)
    s.add(0.10, "voice", V_SYNCLAVIER)  # Synclavier
    names = ("sine (reference)", "sin^2", "half sine", "sin^2 half",
             "even sine", "even sin^2", "even half sine", "even sin^2 half")
    dur = 1.3
    block = dur + 1.0
    t = 0.4
    # reference sine on all operators
    for op in range(6):
        s.add(t - 0.4, "waveform", op, 0)
    s.log(t - 0.4, "waveform 0: sine (reference)")
    s.keydown(t, 60, 80, dur)
    s.keydown(t + 0.5, 64, 80, dur - 0.5)
    t += block
    # shapes 1..7
    for wf, name in enumerate(names[1:], start=1):
        for op in range(6):
            s.add(t - 0.4, "waveform", op, wf)
        s.log(t - 0.4, f"waveform {wf}: {name}")
        s.keydown(t, 60, 80, dur)
        s.keydown(t + 0.5, 64, 80, dur - 0.5)
        t += block
    # user table: a square on all operators
    s.add(t - 0.4, "custom_square")
    s.log(t - 0.4, "custom table: square (256 points, uploaded per operator)")
    s.keydown(t, 60, 80, dur)
    s.keydown(t + 0.5, 64, 80, dur - 0.5)
    t += block
    # back to plain sines for the sections that follow
    for op in range(6):
        s.add(t - 0.4, "waveform", op, 0)
    s.log(t - 0.4, "back to sine")
    return s.finish(t + 1.0)


def sec_mono():
    """12: legato vs. poly attacks, keyup fallback, mono glide."""
    s = Section("mono", "12. mono - legato vs. poly attacks, keyup fallback, mono glide")
    reset(s)
    s.add(0.05, "engine", 0)
    s.add(0.10, "voice", V_MOOGER_LOW)  # Mooger Low
    t = 0.4
    # 1) polyphonic baseline: overlapping notes, each with its own attack
    s.log(t - 0.4, "polyphonic (baseline)")
    s.keydown(t, 60, 100, 1.0)
    s.keydown(t + 0.7, 64, 100, 1.0)
    s.keydown(t + 1.6, 67, 100, 1.0)
    t += 3.2
    # 2) monophonic legato: a new note inherits the running envelope
    s.add(t - 0.4, "mono", 1)
    s.log(t - 0.4, "mono: legato (no re-attack)")
    s.keydown(t, 60, 100, 1.0)
    s.keydown(t + 0.7, 64, 100, 1.0)
    s.keydown(t + 1.6, 67, 100, 1.0)
    t += 3.2
    # 3) detached mono notes: previous key released before the next strike
    s.log(t - 0.4, "mono: detached (full attacks)")
    s.keydown(t, 60, 100, 0.8)
    s.keydown(t + 1.1, 64, 100, 0.8)
    s.keydown(t + 2.2, 67, 100, 0.8)
    t += 3.4
    # 4) keyup fallback: release the top note, the voice falls back
    s.log(t - 0.4, "mono: keyup falls back to the held note")
    s.keydown(t, 60, 100, 2.2)
    s.keydown(t + 0.7, 64, 100, 1.2)
    t += 2.8
    # 5) mono lead with portamento
    s.add(t - 0.4, "portamento", 1, 0 | (70 << 8))
    s.log(t - 0.4, "mono: portamento glide")
    s.keydown(t, 48, 100, 1.2)
    s.keydown(t + 0.8, 55, 100, 1.2)
    s.keydown(t + 1.6, 60, 100, 1.2)
    t += 3.2
    s.add(t, "mono", 0)
    s.add(t, "portamento", 0, 0)
    return s.finish(t + 1.0)


def sec_unison():
    """13: the same notes with 1 / 2 / 4 / 8 detuned voices per note."""
    s = Section("unison", "13. unison - 1 / 2 / 4 / 8 detuned voices per note")
    reset(s)
    s.add(0.05, "engine", 0)
    s.add(0.10, "voice", V_JUNO)  # JUNO 106 6
    passes = (
        (1, None, "unison off (1 voice, reference)"),
        (2, None, "unison: 2 voices (default detune)"),
        (4, None, "unison: 4 voices (default detune)"),
        (8, None, "unison: 8 voices (default detune)"),
        (8, UNISON_WIDE, "unison: 8 voices, wide detune (spread -25..+25 cents)"),
    )
    t = 0.4
    for voices, detunes, text in passes:
        if detunes is None:
            s.add(t - 0.4, "unison", voices)
        else:
            s.add(t - 0.4, "unison_wide")
        s.log(t - 0.4, text)
        s.keydown(t, 60, 110, 1.0)
        s.keydown(t + 1.2, 67, 110, 1.0)
        t += 3.2
    s.add(t - 0.4, "unison", 1)
    return s.finish(t + 1.0)


def build_sections():
    sections = [
        sec_init(), sec_piano(), sec_engines(), sec_filter(), sec_compressor(),
        sec_output_stage(), sec_velocity(), sec_portamento(), sec_controllers(),
        sec_polyphony(), sec_waveforms(), sec_mono(), sec_unison(),
    ]
    for s in sections:
        # the event tables MUST be chronological: the C++ player walks
        # them in array order and stops at the first future event, so an
        # out of order event (e.g. a keyup appended behind a later
        # keydown of an overlapping note) would block everything behind
        # it until its time has come. python sorts at render time - sort
        # here so every target plays the identical order (stable sort:
        # equal times keep their generation order)
        s.events.sort(key=lambda e: e[0])
    return sections


# ----------------------------------------------------------------------
# Checks
# ----------------------------------------------------------------------

# Events that start a pending engine refresh: the next keydown must come
# late enough for one audio block to consume the refresh on every
# platform (the audio pumps render every ~2.9 ms).
REFRESH_ACTIONS = ("voice", "init_voice", "piano_voice", "data_element")


def check_sections(sections):
    problems = []
    for s in sections:
        if s.duration is None and not any(e[1] == "stack_note" for e in s.events):
            problems.append(f"{s.key}: adaptive section without stack events")
        if s.duration is not None:
            last = max((e[0] for e in s.events), default=0)
            if last > s.duration * 1000:
                problems.append(f"{s.key}: last event at {last} ms > "
                                f"duration {s.duration * 1000:.0f} ms")
        last_refresh = None
        last_t = -1
        for t, action, a, b in s.events:
            if t < last_t:
                problems.append(f"{s.key}: events not chronological "
                                f"({last_t} ms before {t} ms)")
            last_t = t
            if action in REFRESH_ACTIONS:
                last_refresh = t
            elif action == "keydown" and last_refresh is not None:
                if t - last_refresh < 150:
                    problems.append(f"{s.key}: keydown {t - last_refresh:.0f} ms "
                                    f"after a voice load (refresh gap)")
                last_refresh = None
            if action == "stack_note" and s.duration is not None:
                problems.append(f"{s.key}: stack_note in a non-adaptive section")
            if not (0 <= t < 65536 * 1000):
                problems.append(f"{s.key}: event time {t} ms out of range")
    return problems


# ----------------------------------------------------------------------
# C emission (examples/common/demo_program.h + demo_voice_bank.h)
# ----------------------------------------------------------------------

ACTIONS = (
    ("keydown", "DEMO_KEYDOWN"), ("keyup", "DEMO_KEYUP"), ("panic", "DEMO_PANIC"),
    ("voice", "DEMO_VOICE"), ("init_voice", "DEMO_INIT_VOICE"),
    ("piano_voice", "DEMO_PIANO_VOICE"), ("engine", "DEMO_ENGINE"),
    ("cutoff", "DEMO_CUTOFF"), ("resonance", "DEMO_RESONANCE"),
    ("compressor", "DEMO_COMPRESSOR"), ("output_stage", "DEMO_OUTPUT_STAGE"),
    ("gain", "DEMO_GAIN"), ("portamento", "DEMO_PORTAMENTO"),
    ("bend", "DEMO_BEND"), ("sustain", "DEMO_SUSTAIN"),
    ("transpose", "DEMO_TRANSPOSE"), ("mono", "DEMO_MONO"),
    ("modwheel", "DEMO_MODWHEEL"), ("aftertouch", "DEMO_AFTERTOUCH"),
    ("mw_ctrl", "DEMO_MW_CTRL"), ("at_ctrl", "DEMO_AT_CTRL"),
    ("pb_ctrl", "DEMO_PB_CTRL"), ("data_element", "DEMO_DATA_ELEMENT"),
    ("unison", "DEMO_UNISON"), ("unison_wide", "DEMO_UNISON_WIDE"),
    ("waveform", "DEMO_WAVEFORM"), ("custom_square", "DEMO_CUSTOM_SQUARE"),
    ("log", "DEMO_LOG"),
    ("stack_note", "DEMO_STACK_NOTE"),
)
ACTION_ID = {name: enum for name, enum in ACTIONS}


def read_bank():
    """Return the 32 packed voices (128 bytes each) of patches/RitCh1.syx."""
    data = BANK_FILE.read_bytes()
    for i in range(len(data) - 4104 + 1):
        if (data[i] == 0xF0 and data[i + 1] == 0x43
                and (data[i + 3] & 0x7F) == 0x09
                and ((data[i + 4] << 7) | data[i + 5]) == 4096):
            payload = data[i + 6:i + 6 + 4096]
            return [payload[v * 128:(v + 1) * 128] for v in range(32)]
    sys.exit(f"no 32 voice DX7 bank bulk dump found in {BANK_FILE}")


def c_string(text):
    out = (text.replace("\\", "\\\\")
               .replace('"', '\\"')
               .replace("\n", "\\n"))
    return '"' + out + '"'


def c_int_array(name, values, per_row=16, fmt="0x{:02x}"):
    lines = [f"const {name} = {{"]
    for i in range(0, len(values), per_row):
        row = ", ".join(fmt.format(v) for v in values[i:i + per_row])
        lines.append(f"    {row},")
    lines.append("};")
    return "\n".join(lines)


def emit_c(sections):
    common = REPO / "examples" / "common"
    common.mkdir(parents=True, exist_ok=True)

    # --- the patch bank ------------------------------------------------
    bank = read_bank()
    lines = [
        "/* auto-generated by tools/gen_demo_program.py from",
        f"   patches/{BANK_FILE.name} - do not edit */",
        "#pragma once",
        "",
        "#include <stdint.h>",
        "",
        "#define DEMO_BANK_VOICE_COUNT 32",
        "",
        "/* the 32 packed (VMEM, 128 byte) voices of the RitCh1 bank,",
        "   bank order; loaded with Dexed::decodeVoice() +",
        "   Dexed::loadVoiceParameters() */",
        "const uint8_t demo_bank_voices[DEMO_BANK_VOICE_COUNT][128] = {",
    ]
    for v, packed in enumerate(bank):
        name = packed[118:128].decode("latin1").rstrip()
        lines.append(f"    /* voice {v}: \"{name}\" */")
        lines.append("    {")
        for i in range(0, 128, 16):
            row = ", ".join(f"0x{b:02x}" for b in packed[i:i + 16])
            lines.append(f"        {row},")
        lines.append("    },")
    lines.append("};")
    (common / "demo_voice_bank.h").write_text("\n".join(lines) + "\n")

    # --- the program ---------------------------------------------------
    strings = []
    string_index = {}

    def intern(text):
        if text not in string_index:
            string_index[text] = len(strings)
            strings.append(text)
        return string_index[text]

    events = []          # flattened (t_ms, enum, a, b)
    section_rows = []    # (title, first, count, duration_ms, flags)
    for s in sections:
        first = len(events)
        for t, action, a, b in s.events:
            enum = ACTION_ID[action]
            if action == "log":
                a = intern(a)
                b = 0
            elif action == "custom_square":
                a = b = 0
            events.append((t, enum, a, b))
        flags = 1 if s.duration is None else 0
        duration_ms = 0 if s.duration is None else int(round(s.duration * 1000))
        section_rows.append((s.title, first, len(events) - first,
                             duration_ms, flags))

    out = [
        "/* auto-generated by tools/gen_demo_program.py - do not edit.",
        "   The demo program of Synth_Dexed_Demo (identical on Teensy,",
        "   ESP32, Raspberry Pi Pico 1/2 and Python); consumed by the",
        "   event player in examples/common/SynthDexedDemo.h. */",
        "#pragma once",
        "",
        "#include <stdint.h>",
        "",
        "/* demo configuration */",
        f"#define DEMO_SECTION_GAP_MS   {SECTION_GAP_MS}",
        f"#define DEMO_STACK_INTERVAL_MS {STACK_INTERVAL_MS}",
        f"#define DEMO_STACK_TAIL_MS    {STACK_TAIL_MS}",
        f"#define DEMO_CPU_LIMIT        {CPU_LIMIT}",
        "/* the voice count the demo is built for. A slower board may",
        "   override it BEFORE including this header (or SynthDexedDemo.h)",
        "   and construct the engine with fewer voices, so the densest",
        "   walls stay real time; unison and the polyphony stack are",
        "   capped by the engine's getMaxNotes() as well */",
        "#ifndef DEMO_MAX_NOTES",
        f"#define DEMO_MAX_NOTES        {MAX_NOTES}",
        "#endif",
        "#define DEMO_SECTION_ADAPTIVE 1",
        "",
        "/* event actions */",
        "enum {",
    ]
    for i, (_, enum) in enumerate(ACTIONS):
        out.append(f"    {enum} = {i},")
    out += [
        "    DEMO_ACTION_COUNT",
        "};",
        "",
        "/* console strings: section titles (demo_sections[].title) and the",
        "   mid-section hint lines referenced by DEMO_LOG events */",
        f"#define DEMO_STRING_COUNT {len(strings)}",
        "const char* const demo_strings[DEMO_STRING_COUNT] = {",
    ]
    for text in strings:
        out.append(f"    {c_string(text)},")
    out += [
        "};",
        "",
        "/* the DX7 \"FM PIANO\" patch (156 bytes, unpacked DX7 format) - the",
        "   only section using it */",
        "const uint8_t demo_fm_piano[156] = {",
    ]
    for i in range(0, 156, 16):
        row = ", ".join(str(v) for v in FM_PIANO[i:i + 16])
        out.append(f"    {row},")
    out += [
        "};",
        "",
        "/* custom user waveform: one square period, 256 points Q30 */",
        f"const int32_t demo_square_q30[256] = {{",
    ]
    half = [SQUARE_Q30] * 128 + [-SQUARE_Q30] * 128
    for i in range(0, 256, 8):
        row = ", ".join(f"{v}L" if v < 0 else f"{v}L" for v in half[i:i + 8])
        out.append(f"    {row},")
    out += [
        "};",
        "",
        "/* wide unison spread (cents) for DEMO_UNISON_WIDE */",
        "const int8_t demo_unison_wide[8] = {",
        "    " + ", ".join(str(d) for d in UNISON_WIDE),
        "};",
        "",
        "/* the intro line printed by the player at begin() */",
        f"#define DEMO_INTRO {c_string(INTRO)}",
        "",
        "/* one event = (t_ms, action, a, b); 8 bytes on every target */",
        "typedef struct {",
        "    uint32_t t_ms;   /* section relative */",
        "    uint8_t action;",
        "    uint8_t a;       /* action specific, DEMO_LOG: string index */",
        "    int16_t b;       /* action specific (value, velocity, bend ...) */",
        "} DemoEvent;",
        "",
        "typedef struct {",
        "    const char* title;      /* console line when the section starts */",
        "    uint16_t first_event;   /* index into demo_events[] */",
        "    uint16_t event_count;",
        "    uint32_t duration_ms;   /* adaptive sections: 0, they end via the",
        "                               stack pacing + DEMO_STACK_TAIL_MS */",
        "    uint8_t flags;          /* DEMO_SECTION_ADAPTIVE */",
        "} DemoSection;",
        "",
        f"#define DEMO_SECTION_COUNT {len(sections)}",
        f"#define DEMO_EVENT_COUNT {len(events)}",
        "",
        "const DemoEvent demo_events[DEMO_EVENT_COUNT] = {",
    ]
    ev_pos = 0
    for s_i, s in enumerate(sections):
        count = section_rows[s_i][2]
        out.append(f"    /* section {s_i + 1}: {s.key} ({count} events) */")
        for t, enum, a, b in events[ev_pos:ev_pos + count]:
            out.append(f"    {{{t},{enum},{a},{b}}},")
        ev_pos += count
    out += [
        "};",
        "",
        "const DemoSection demo_sections[DEMO_SECTION_COUNT] = {",
    ]
    for i, (title, first, count, duration_ms, flags) in enumerate(section_rows):
        out.append(f"    {{{c_string(title)}, {first}, {count}, {duration_ms}, {flags}}},")
    out += [
        "};",
        "",
    ]
    (common / "demo_program.h").write_text("\n".join(out))
    return len(events), len(strings)


def emit_python(sections):
    lines = [
        '"""auto-generated by tools/gen_demo_program.py - do not edit.',
        "",
        "The demo program of Synth_Dexed_Demo (identical on Teensy, ESP32,",
        "Raspberry Pi Pico 1/2 and Python); rendered by demo.py. The C++",
        "side reads examples/common/demo_program.h from the same generator.",
        '"""',
        "",
        "# demo configuration",
        f"SECTION_GAP_MS = {SECTION_GAP_MS}",
        f"STACK_INTERVAL_MS = {STACK_INTERVAL_MS}",
        f"STACK_TAIL_MS = {STACK_TAIL_MS}",
        f"CPU_LIMIT = {CPU_LIMIT}",
        f"MAX_NOTES = {MAX_NOTES}",
        "",
        "INTRO = " + repr(INTRO),
        "",
        "# event actions (mirrors the C enum in demo_program.h)",
    ]
    for i, (name, enum) in enumerate(ACTIONS):
        lines.append(f"{enum} = {i}")
    lines += [
        "",
        "FM_PIANO = bytes((",
    ]
    for i in range(0, 156, 16):
        lines.append("    " + ", ".join(str(v) for v in FM_PIANO[i:i + 16]) + ",")
    lines += [
        "))",
        "",
        "SQUARE = [1.0] * 128 + [-1.0] * 128   # custom waveform, -1.0..1.0",
        "UNISON_WIDE = " + repr(UNISON_WIDE),
        "",
        "# one event = (t_ms, action, a, b); a is the hint string for DEMO_LOG",
        f"SECTIONS = [",
    ]
    for s in sections:
        lines.append("    {")
        lines.append(f"        'key': {s.key!r},")
        lines.append(f"        'title': {s.title!r},")
        duration = "None" if s.duration is None else str(int(round(s.duration * 1000)))
        lines.append(f"        'duration_ms': {duration},")
        lines.append("        'events': [")
        for t, action, a, b in s.events:
            enum = ACTION_ID[action]
            if action == "log":
                lines.append(f"            ({t}, {enum}, {a!r}, 0),")
            elif action == "custom_square":
                lines.append(f"            ({t}, {enum}, 0, 0),")
            else:
                lines.append(f"            ({t}, {enum}, {a!r}, {b!r}),")
        lines.append("        ],")
        lines.append("    },")
    lines += [
        "]",
        "",
    ]
    pkg = REPO / "python" / "Synth_Dexed_Demo"
    pkg.mkdir(parents=True, exist_ok=True)
    (pkg / "demo_program.py").write_text("\n".join(lines))


def main():
    sections = build_sections()
    problems = check_sections(sections)
    if problems:
        for p in problems:
            print("PROBLEM:", p, file=sys.stderr)
        return 1
    event_count, string_count = emit_c(sections)
    emit_python(sections)
    total = sum(s.duration for s in sections if s.duration) \
        + STACK_TAIL_MS / 1000
    print(f"demo program: {len(sections)} sections, {event_count} events, "
          f"{string_count} strings, ~{total / 60:.1f} min")
    for i, s in enumerate(sections, 1):
        dur = "adaptive" if s.duration is None else f"{s.duration:5.1f} s"
        print(f"  {i:2}. {s.key:<14} {dur}  {len(s.events)} events")
    print("wrote examples/common/demo_program.h, examples/common/demo_voice_bank.h, "
          "python/Synth_Dexed_Demo/demo_program.py")
    return 0


if __name__ == "__main__":
    sys.exit(main())
