"""Controller and portamento tests for the synth_dexed bindings.

Covers the control path end to end through the public Python API:

- transpose and master tune (pitch offset of new notes)
- pitch bend: range, continuous and stepped (glissando-style) bending
- sustain and sostenuto pedals (note holding, num_notes_playing)
- portamento: glide between notes, glide speed via portamento time,
  and glissando (semitone quantized glide)
- mod wheel / aftertouch / breath / foot controller targets (amp, pitch)
  and modes (linear vs reverse)

Pitch measurements use the INIT VOICE (a single sine operator with a
flat sustain), so the fundamental can be read directly from the FFT
peak. All pitch assertions are relative to a measured baseline, which
keeps them independent of the voice's own transpose offset.
"""

import numpy as np
import pytest
from Synth_Dexed_Demo import Dexed

# A sustained two carrier lead voice (algorithm 4, flat sustain
# envelopes), used for the level modulation tests: its steady tone
# makes tremolo depth measurable. The carriers have amp mod
# sensitivity 0 here - the tests enable it via set_voice_data_element
# where needed.
SYN_LEAD = bytes((
    99, 99, 99, 99, 99, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0,
    99, 65, 60, 60, 99, 75, 75, 75, 0, 0, 0, 0, 0, 1, 0, 0, 80, 0, 2, 0, 7,
    99, 60, 55, 55, 99, 88, 88, 88, 0, 0, 0, 0, 0, 0, 0, 2, 99, 0, 1, 0, 7,
    99, 99, 99, 99, 99, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0,
    92, 70, 60, 60, 99, 80, 80, 80, 0, 0, 0, 0, 0, 1, 0, 1, 85, 0, 1, 0, 7,
    99, 60, 55, 55, 99, 90, 90, 90, 0, 0, 0, 0, 0, 0, 1, 2, 99, 0, 1, 0, 10,
    99, 99, 99, 99, 50, 50, 50, 50,
    4, 0, 0,
    45, 0, 4, 0, 0, 0,
    3, 24,
    83, 89, 78, 32, 76, 69, 65, 68, 32, 32,
    0x3F,
))

SR = 44100
CHUNK = 128


# ------------------------------------------------------------------ helpers

def load_voice(dexed, voice=None):
    """Load a patch (INIT VOICE when voice is None) and consume the
    pending voice refresh (see the engine quirk: a keydown right after
    loading would lose its attack phase)."""
    if voice is None:
        dexed.load_init_voice()
    else:
        dexed.load_voice(voice)
    dexed.render(CHUNK)


def render_seconds(dexed, seconds):
    n = int(seconds * SR)
    chunks = []
    done = 0
    while done < n:
        c = min(CHUNK, n - done)
        chunks.append(dexed.render(c))
        done += c
    return np.concatenate(chunks)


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
    """Distance of f2 from f1 in cents."""
    return 1200.0 * np.log2(f2 / f1)


def nearest_seitone_cents(freq):
    """Distance of freq from the nearest equal tempered semitone of A4=440."""
    semis = 1200.0 * np.log2(freq / 440.0) / 100.0
    return abs(semis - round(semis)) * 100.0


def peak_envelope(audio, win_ms=20.0):
    """max-abs per window on the int16 scale."""
    win = int(win_ms * SR / 1000)
    x = np.abs(np.asarray(audio, dtype=np.float64)) * 32768.0
    n = len(x) // win
    if n == 0:
        return np.array([x.max() if len(x) else 0.0])
    return x[: n * win].reshape(n, win).max(axis=1)


def set_wheel_value(dexed, value):
    """Set a controller value and refresh the modulation (the value
    setters like set_mod_wheel do not refresh internally - a running
    note keeps the old modulation until ControllersRefresh is called,
    which is what a MIDI controller change triggers on the hardware)."""
    dexed.set_mod_wheel(value)
    dexed.refresh_controllers()


def tremolo_depth(audio, lfo_hz, win_ms=20.0):
    """Periodic level modulation depth: the std of the peak envelope
    after removing the slow contour (moving average over one LFO
    period), relative to the mean level. Decay and detune beating live
    in the slow contour and cancel out; a tremolo at lfo_hz does not."""
    env = peak_envelope(audio, win_ms)
    # windows per LFO period: period (ms) / window width (ms)
    k = max(1, int(round(1000.0 / lfo_hz / win_ms)))
    if len(env) <= k:
        return 0.0
    kernel = np.ones(k) / k
    smooth = np.convolve(env, kernel, mode="valid")
    resid = env[k // 2 : k // 2 + len(smooth)] - smooth
    return float(np.std(resid) / (np.mean(env) + 1e-9))


def sideband_ratio(audio, band_hz=9.0):
    """Strongest FM sideband of the carrier, relative to the carrier's
    FFT bin: vibrato (pitch modulation at the LFO rate) shows up as
    sidebands at f0 +/- k*f_lfo, so this ratio is a robust depth
    measure for wheel-driven pitch modulation. The carrier bin is
    blanked, the search band spans +/- band_hz around it."""
    x = np.asarray(audio, dtype=np.float64) * np.hanning(len(audio))
    spec = np.abs(np.fft.rfft(x))
    k0 = int(np.argmax(spec))
    res = SR / len(x)
    lo = max(1, k0 - int(band_hz / res))
    hi = k0 + int(band_hz / res)
    band = spec[lo:hi].copy()
    band[max(0, k0 - lo - 2):k0 - lo + 3] = 0  # blank the carrier
    return float(band.max() / (spec[k0] + 1e-9))


# ------------------------------------------------------------------ fixtures

@pytest.fixture
def synth():
    """Fresh Dexed with the INIT VOICE (single sine, flat sustain)."""
    d = Dexed(16, SR)
    load_voice(d)
    d.set_transpose(24)  # neutral (no shift)
    d.set_compressor(False)  # these tests assert linear engine behaviour
    return d


# ------------------------------------------------------------------ transpose / master tune

def test_transpose_shifts_new_notes(synth):
    synth.keydown(60, 100)
    base = f0(render_seconds(synth, 0.4))
    synth.keyup(60)
    synth.render(CHUNK)

    synth.set_transpose(36)  # +12 semitones
    synth.keydown(60, 100)
    up = f0(render_seconds(synth, 0.4))
    synth.keyup(60)
    synth.render(CHUNK)

    synth.set_transpose(12)  # -12 semitones
    synth.keydown(60, 100)
    down = f0(render_seconds(synth, 0.4))

    assert abs(cents_between(base, up) - 1200.0) < 25.0
    assert abs(cents_between(base, down) + 1200.0) < 25.0


def test_transpose_does_not_shift_running_note(synth):
    """transpose is applied at keydown time: a running note keeps its pitch."""
    synth.keydown(60, 100)
    base = f0(render_seconds(synth, 0.3))
    synth.set_transpose(36)
    running = f0(render_seconds(synth, 0.3))
    assert abs(cents_between(base, running)) < 25.0


def test_master_tune(synth):
    synth.keydown(60, 100)
    base = f0(render_seconds(synth, 0.4))

    # the implementation maps +50 to one semitone, +25 to 50 cents
    synth.set_master_tune(50)
    up = f0(render_seconds(synth, 0.4))
    assert abs(cents_between(base, up) - 100.0) < 25.0

    synth.set_master_tune(-50)
    down = f0(render_seconds(synth, 0.4))
    assert abs(cents_between(base, down) + 100.0) < 25.0

    synth.set_master_tune(0)
    back = f0(render_seconds(synth, 0.4))
    assert abs(cents_between(base, back)) < 25.0


def test_master_tune_clamps(synth):
    # the C++ API constrains the tune to +/-99; the int8 binding
    # argument itself caps at 127
    synth.set_master_tune(99)
    synth.keydown(60, 100)
    at_limit = f0(render_seconds(synth, 0.3))
    synth.set_master_tune(127)  # clamped to 99 in the engine
    synth.keyup(60)
    synth.render(CHUNK)
    synth.keydown(60, 100)
    clamped = f0(render_seconds(synth, 0.3))
    assert abs(cents_between(at_limit, clamped)) < 25.0


# ------------------------------------------------------------------ pitch bend

def test_pitch_bend_range_and_direction(synth):
    """set_pitchbend is signed around the center: -8192..+8191, 0 = center."""
    synth.set_pitchbend_range(2)
    synth.keydown(60, 100)
    base = f0(render_seconds(synth, 0.3))

    synth.set_pitchbend(8191)  # full up
    up = f0(render_seconds(synth, 0.3))
    assert abs(cents_between(base, up) - 200.0) < 25.0

    synth.set_pitchbend(-8192)  # full down
    down = f0(render_seconds(synth, 0.3))
    assert abs(cents_between(base, down) + 200.0) < 25.0

    synth.set_pitchbend(0)  # center
    mid = f0(render_seconds(synth, 0.3))
    assert abs(cents_between(base, mid)) < 25.0


def test_pitch_bend_range_12_is_one_octave(synth):
    synth.set_pitchbend_range(12)
    synth.keydown(60, 100)
    base = f0(render_seconds(synth, 0.3))

    synth.set_pitchbend(8191)
    up = f0(render_seconds(synth, 0.3))
    assert abs(cents_between(base, up) - 1200.0) < 40.0


def test_pitch_bend_step_quantizes(synth):
    """with a bend step the pitch jumps in semitones instead of gliding."""
    synth.set_pitchbend_range(12)
    synth.set_pitchbend_step(12)
    synth.keydown(60, 100)
    base = f0(render_seconds(synth, 0.3))

    # half range bends to ~+6 semitones when continuous, but with a
    # 12 semitone step setting it truncates to 0 semitones
    synth.set_pitchbend(4095)
    stepped = f0(render_seconds(synth, 0.3))
    assert abs(cents_between(base, stepped)) < 25.0

    # full range: one octave up
    synth.set_pitchbend(8191)
    full = f0(render_seconds(synth, 0.3))
    assert abs(cents_between(base, full) - 1200.0) < 40.0

    # continuous again: the same half-range bend now lands at ~+6 st
    synth.set_pitchbend_step(0)
    synth.set_pitchbend(4095)
    cont = f0(render_seconds(synth, 0.3))
    assert abs(cents_between(base, cont) - 600.0) < 40.0


def test_pitch_bend_roundtrip(synth):
    synth.set_pitchbend_range(7)
    assert synth.get_pitchbend_range() == 7
    synth.set_pitchbend_step(3)
    assert synth.get_pitchbend_step() == 3
    # set/get is signed around the center (0 = center)
    synth.set_pitchbend(6000)
    assert synth.get_pitchbend() == 6000
    synth.set_pitchbend(-6000)
    assert synth.get_pitchbend() == -6000
    synth.set_pitchbend(0)
    assert synth.get_pitchbend() == 0


def test_pitch_bend_clamps_to_14_bit(synth):
    """the C++ int16 setter constrains the bend to +/-8191 around center."""
    synth.set_pitchbend(20000)  # beyond full up
    assert synth.get_pitchbend() == 8191
    synth.set_pitchbend(-20000)  # beyond full down
    assert synth.get_pitchbend() == -8192


def test_pitch_bend_range_asymmetric(synth):
    """the bend range can differ per direction: range_up 0 pins the
    bend-up branch, range_dn 12 bends a full octave down (like the
    original Dexed's separate up/dn ranges)."""
    synth.set_pitchbend_range2(0, 12)
    assert synth.get_pitchbend_range_up() == 0
    assert synth.get_pitchbend_range_dn() == 12
    assert synth.get_pitchbend_range() == 0  # symmetric mirror: differs

    synth.keydown(60, 100)
    base = f0(render_seconds(synth, 0.3))

    synth.set_pitchbend(8191)  # full up: range_up 0 pins the pitch
    up = f0(render_seconds(synth, 0.3))
    assert abs(cents_between(base, up)) < 25.0

    synth.set_pitchbend(-8192)  # full down: one octave
    down = f0(render_seconds(synth, 0.3))
    assert abs(cents_between(base, down) + 1200.0) < 40.0

    # the single-argument setter restores the symmetric behaviour
    synth.set_pitchbend_range(2)
    assert synth.get_pitchbend_range_up() == 2
    assert synth.get_pitchbend_range_dn() == 2
    synth.set_pitchbend(8191)
    up2 = f0(render_seconds(synth, 0.3))
    assert abs(cents_between(base, up2) - 200.0) < 25.0


def test_pitch_bend_range_clamps(synth):
    synth.set_pitchbend_range2(50, 200)
    assert synth.get_pitchbend_range_up() == 12
    assert synth.get_pitchbend_range_dn() == 12

# ------------------------------------------------------------------ sustain / sostenuto

def rms(audio):
    x = np.asarray(audio, dtype=np.float64)
    return float(np.sqrt(np.mean(x * x))) * 32768


def test_sustain_pedal_holds_notes(synth):
    synth.keydown(60, 100)
    held_rms = rms(render_seconds(synth, 0.25))

    synth.set_sustain(True)
    synth.keyup(60)
    after_keyup = rms(render_seconds(synth, 0.15))
    # with the pedal down the note is still fully sounding
    assert synth.get_num_notes_playing() == 1
    assert after_keyup > held_rms * 0.6

    # releasing the pedal releases the sustained note
    synth.set_sustain(False)
    tail = render_seconds(synth, 1.0)
    assert synth.get_num_notes_playing() == 0
    assert rms(tail[-SR // 4:]) < after_keyup * 0.2


def test_sustain_off_before_keyup_releases_normally(synth):
    synth.set_sustain(True)
    synth.keydown(60, 100)
    render_seconds(synth, 0.2)
    synth.set_sustain(False)  # pedal up before the key: normal release
    synth.keyup(60)
    render_seconds(synth, 0.8)  # tail: the note releases without the pedal
    assert synth.get_num_notes_playing() == 0


def test_sostenuto_holds_only_pressed_notes(synth):
    # note A must be HELD when sostenuto is engaged to be caught by it
    synth.keydown(60, 100)
    render_seconds(synth, 0.15)
    synth.set_sostenuto(True)

    synth.keyup(60)  # A is caught by sostenuto, keeps sounding
    assert synth.get_num_notes_playing() == 1

    # a later note is not caught: it releases on keyup
    synth.keydown(64, 100)
    render_seconds(synth, 0.1)
    synth.keyup(64)
    render_seconds(synth, 0.05)
    assert synth.get_num_notes_playing() == 1

    # releasing sostenuto releases the caught note
    synth.set_sostenuto(False)
    render_seconds(synth, 0.1)
    assert synth.get_num_notes_playing() == 0


def test_sostenuto_roundtrip(synth):
    assert synth.get_sostenuto() is False
    synth.set_sostenuto(True)
    assert synth.get_sostenuto() is True
    synth.set_sostenuto(False)
    assert synth.get_sostenuto() is False


# ------------------------------------------------------------------ voice stealing

def test_voice_stealing_prefers_a_finished_voice(synth):
    """scored stealing (+4 not playing / +2 key up / +1 same pitch): a
    fully decayed voice is reused before a ringing one is cut off."""
    synth.set_max_notes(2)

    # voice A: pressed and released, decays while B sounds
    synth.keydown(48, 100)
    render_seconds(synth, 0.15)
    synth.keyup(48)
    render_seconds(synth, 0.8)  # A decays to silence
    # the finished voice no longer counts (getNumNotesPlaying also
    # reaps its live flag)
    assert synth.get_num_notes_playing() == 0
    synth.keydown(60, 100)
    render_seconds(synth, 0.05)
    assert synth.get_num_notes_playing() == 1

    # a third note takes the free second slot (score 6 vs. the held
    # B's score 0): the number of sounding voices grows to 2 and the
    # pitch of B keeps dominating the mix
    synth.keydown(64, 100)
    render_seconds(synth, 0.05)
    assert synth.get_num_notes_playing() == 2
    mixed = rms(render_seconds(synth, 0.1))

    # control: with both slots sounding (B held), the third note
    # steals the ringing A slot - still 2 voices, no crash, no growth
    synth.keydown(67, 100)
    render_seconds(synth, 0.05)
    assert synth.get_num_notes_playing() == 2
    assert rms(render_seconds(synth, 0.1)) > mixed * 0.5


def test_voice_stealing_never_exceeds_max_notes(synth):
    synth.set_max_notes(4)
    for i, p in enumerate(range(48, 80)):
        synth.keydown(p, 100)
        render_seconds(synth, 0.01)
        assert synth.get_num_notes_playing() <= 4
    render_seconds(synth, 0.1)
    assert synth.get_num_notes_playing() == 4


def test_no_keys_down_retriggers_lfo(synth):
    """the LFO delay restarts only when the last key was released (the
    original Dexed behaviour, fixing the old always-retrigger TODO)."""
    # INIT VOICE has no LFO depth, so this only checks the bookkeeping
    # indirectly: rapid re-pressing while a key is held must not
    # disturb the voice count
    synth.keydown(60, 100)
    render_seconds(synth, 0.05)
    synth.keydown(64, 100)
    render_seconds(synth, 0.05)
    synth.keydown(67, 100)
    render_seconds(synth, 0.05)
    assert synth.get_num_notes_playing() == 3
    synth.keyup(60)
    synth.keyup(64)
    synth.keyup(67)
    render_seconds(synth, 0.8)
    assert synth.get_num_notes_playing() == 0


# ------------------------------------------------------------------ mono mode

def sounding_note(dexed, seconds=0.15):
    """the f0 of what actually sounds (the mono priority decides which
    of the held notes is live)."""
    return f0(render_seconds(dexed, seconds))


def test_mono_high_priority_is_the_default(synth):
    synth.set_mono_mode(True)
    assert synth.get_mono_priority() == 1  # MONO_PRIORITY_HIGH
    synth.keydown(60, 100)
    render_seconds(synth, 0.1)
    assert abs(cents_between(sounding_note(synth), 261.63)) < 25.0

    # a lower note is pressed while C4 is held: C4 keeps sounding
    synth.keydown(48, 100)
    render_seconds(synth, 0.1)
    assert abs(cents_between(sounding_note(synth), 261.63)) < 25.0

    # a higher note takes over immediately
    synth.keydown(72, 100)
    render_seconds(synth, 0.1)
    assert abs(cents_between(sounding_note(synth), 523.25)) < 25.0

    # releasing it hands the voice back to the highest remaining held
    # note (C4, the lower one stayed held but silent)
    synth.keyup(72)
    render_seconds(synth, 0.1)
    assert abs(cents_between(sounding_note(synth), 261.63)) < 25.0


def test_mono_low_priority(synth):
    synth.set_mono_mode(True)
    synth.set_mono_priority(0)  # MONO_PRIORITY_LOW
    synth.keydown(60, 100)
    render_seconds(synth, 0.1)
    synth.keydown(72, 100)  # higher note: stays silent
    render_seconds(synth, 0.1)
    assert abs(cents_between(sounding_note(synth), 261.63)) < 25.0

    # releasing C4 hands the voice over to the held higher note
    synth.keyup(60)
    render_seconds(synth, 0.1)
    assert abs(cents_between(sounding_note(synth), 523.25)) < 25.0


def test_mono_last_priority(synth):
    synth.set_mono_mode(True)
    synth.set_mono_priority(2)  # MONO_PRIORITY_LAST
    synth.keydown(60, 100)
    render_seconds(synth, 0.1)
    assert abs(cents_between(sounding_note(synth), 261.63)) < 25.0

    # every new key takes over, regardless of its pitch
    synth.keydown(48, 100)
    render_seconds(synth, 0.1)
    assert abs(cents_between(sounding_note(synth), 130.81)) < 25.0

    synth.keydown(72, 100)
    render_seconds(synth, 0.1)
    assert abs(cents_between(sounding_note(synth), 523.25)) < 25.0

    # and the handover follows the key order, not the pitch
    synth.keyup(72)
    render_seconds(synth, 0.1)
    assert abs(cents_between(sounding_note(synth), 130.81)) < 25.0


def test_mono_priority_clamps_and_roundtrip(synth):
    synth.set_mono_priority(200)
    assert synth.get_mono_priority() == 2
    synth.set_mono_priority(0)
    assert synth.get_mono_priority() == 0


def test_mono_sustain_holds_the_live_note(synth):
    """sustain + mono: the released priority note keeps sounding under
    the pedal and hands the voice over only when the pedal goes up."""
    synth.set_mono_mode(True)
    synth.set_sustain(True)
    synth.keydown(60, 100)
    render_seconds(synth, 0.1)
    synth.keydown(72, 100)
    render_seconds(synth, 0.1)
    synth.keyup(72)
    render_seconds(synth, 0.05)
    # under the pedal the released note is still the sounding one
    assert synth.get_num_notes_playing() == 1
    synth.set_sustain(False)
    render_seconds(synth, 0.1)
    # pedal up: the released note is gone, C4 (still held) takes over
    assert synth.get_num_notes_playing() == 1
    assert abs(cents_between(sounding_note(synth), 261.63)) < 25.0


# ------------------------------------------------------------------ portamento / glissando

@pytest.fixture
def mono():
    """Single voice Dexed with the INIT voice and neutral transpose:
    every keydown re-uses the voice, so a second keydown glides from
    the previous note (the classic portamento setup)."""
    d = Dexed(1, SR)
    load_voice(d)
    d.set_transpose(24)
    return d


def test_portamento_off_is_immediate(mono):
    mono.keydown(48, 100)
    render_seconds(mono, 0.3)
    mono.keydown(60, 100)
    f_now = f0(render_seconds(mono, 0.1))
    assert abs(cents_between(f_now, 261.63)) < 25.0  # note 60 immediately


def test_portamento_glide(mono):
    # Porta::rates[99] ~ 30 semitones/s (the 2100 base): the 12
    # semitone glide takes ~0.4 s, early/late below sample it properly
    mono.set_portamento(1, 0, 99)
    assert mono.get_portamento_mode() == 1
    assert mono.get_portamento_time() == 99

    mono.keydown(48, 100)  # first key never glides (no previous note)
    render_seconds(mono, 0.3)
    assert abs(cents_between(f0(render_seconds(mono, 0.1)), 130.81)) < 25.0

    mono.keydown(60, 100)  # glides 48 -> 60 (12 semitones)
    early = f0(render_seconds(mono, 0.1))
    late = f0(render_seconds(mono, 0.8))
    # early: clearly between the two notes, late: arrived at note 60
    assert 130.0 < early < 255.0
    assert abs(cents_between(late, 261.63)) < 25.0


def test_portamento_time_scales_glide_speed(mono):
    # same transition, two glide speeds: after 0.25 s the slow glide
    # must still be far from the target, the fast one must have arrived
    mono.set_portamento(1, 0, 90)
    mono.keydown(48, 100)
    render_seconds(mono, 0.3)
    mono.keydown(60, 100)
    slow = f0(render_seconds(mono, 0.25))

    mono.set_portamento(1, 0, 20)
    mono.keydown(48, 100)
    render_seconds(mono, 0.3)
    mono.keydown(60, 100)
    fast = f0(render_seconds(mono, 0.25))

    assert slow < 180.0            # still gliding near the low note
    assert abs(cents_between(fast, 261.63)) < 30.0  # already arrived


def test_glissando_quantizes_the_glide(mono):
    # slow glide so the semitone plateaus can be sampled
    mono.set_portamento(1, 1, 90)
    assert mono.get_portamento_glissando() == 1

    mono.keydown(48, 100)
    render_seconds(mono, 0.3)
    mono.keydown(60, 100)
    render_seconds(mono, 0.05)

    # sample the glide: with glissando (nearly) every sample sits on a
    # semitone. A single sample can straddle a step boundary (the f0
    # window then spans two semitone plateaus), so allow one outlier.
    samples = []
    for _ in range(12):
        samples.append(f0(render_seconds(mono, 0.09)))
        mono.render(CHUNK)
    off_grid = [nearest_seitone_cents(f) for f in samples]
    on_grid = sum(1 for c in off_grid if c < 35.0)
    print(f"  glissando off-grid cents: {[f'{c:.0f}' for c in off_grid]}")
    assert on_grid >= len(off_grid) - 1, f"glide not quantized: {off_grid}"

    # and the glide actually reaches the target
    end = f0(render_seconds(mono, 0.8))
    assert abs(cents_between(end, 261.63)) < 25.0


def test_continuous_glide_leaves_the_semitone_grid(mono):
    """control group for the glissando test: with the same slow glide
    but glissando off, the pitch sweeps continuously through the
    semitones. Sampled repeatedly, the distance to the semitone grid
    forms a saw tooth (drops to ~0 when the glide crosses a semitone
    and rises again afterwards) - while the glissando test shows the
    values sticking to the grid."""
    # Porta::rates[110] ~ 17.7 semitones/s (the 2100 base): the 12
    # semitone glide takes ~0.68 s
    mono.set_portamento(1, 0, 110)
    mono.keydown(48, 100)
    render_seconds(mono, 0.3)
    mono.keydown(60, 100)
    render_seconds(mono, 0.05)

    # ~17.7 semitones/s: sample the 0.68 s glide every ~0.09 s with 90
    # ms measurement windows
    off_grid = []
    for _ in range(16):
        off_grid.append(nearest_seitone_cents(f0(render_seconds(mono, 0.09))))
        mono.render(CHUNK)
    print(f"  continuous glide off-grid cents: {[f'{c:.0f}' for c in off_grid]}")
    # the sweep crosses the grid (near 0) and travels far away from it
    # (up to half a semitone) - a quantized (glissando) glide would
    # keep every sample close to the grid
    assert min(off_grid) < 15.0, f"glide never crosses a semitone: {off_grid}"
    assert max(off_grid) > 40.0, f"glide stays on the grid: {off_grid}"

    # and the glide actually reaches the target
    end = f0(render_seconds(mono, 0.5))
    assert abs(cents_between(end, 261.63)) < 25.0


# ------------------------------------------------------------------ mod wheel / controllers

# the stock FM PIANO and the SYN LEAD have amp mod sensitivity 0 on
# every operator, so the amp mod path (level -= level * exp(...))
# never runs. Enable it for the carrier OP1 (data address
# 119 = 5*21+14) and OP6 (14) via the voice data - without this no
# controller can produce tremolo.
def enable_amp_mod_sensitivity(dexed):
    dexed.set_voice_data_element(119, 3)  # OP1: full amp mod sensitivity
    dexed.set_voice_data_element(14, 3)   # OP6: full amp mod sensitivity
    dexed.refresh_voice()
    dexed.render(CHUNK)  # consume the refresh before any keydown


# the SYN LEAD has flat sustain envelopes, so level modulation is
# measurable; its LFO runs at ~7.5 Hz (speed 45). Its two carriers are
# slightly detuned (op1 detune 10, op4 detune 7) which produces a
# ~1.25 Hz amplitude beating that would mask a 7.5 Hz tremolo - the
# detune of op1 (data address 125 = 105+20) is leveled out for the
# modulation tests.
LEAD_LFO_HZ = 7.5


@pytest.fixture
def lead(synth):
    """sustain voice with amp mod sensitivity enabled, no carrier
    beating and no LFO pitch modulation, so tremolo depth is measurable."""
    load_voice(synth, SYN_LEAD)
    enable_amp_mod_sensitivity(synth)
    synth.set_voice_data_element(125, 7)  # op1 detune -> 7: no beating
    synth.refresh_voice()
    synth.render(CHUNK)
    # the LFO pitch depth grows with the engine's LFO delay envelope
    # and gradually deepens a vibrato (audible as a drifting level
    # pulsation through the detuned partials) - off for these tests
    synth.set_lfo_pitch_mod_depth(0)
    synth.set_lfo_amp_mod_depth(0)  # modulation must come from the wheel
    return synth


def test_mod_wheel_amp_target_tremolo(lead):
    """amp target: the wheel tremolos the level, wheel 0 stays quiet."""
    lead.set_mw_controller(99, 2, 0)  # assign 2 = amp, linear

    lead.keydown(60, 100)
    render_seconds(lead, 0.3)

    set_wheel_value(lead, 0)
    depth_off = tremolo_depth(render_seconds(lead, 0.8), LEAD_LFO_HZ)
    set_wheel_value(lead, 127)
    depth_on = tremolo_depth(render_seconds(lead, 0.8), LEAD_LFO_HZ)

    print(f"  tremolo depth: wheel 0 {depth_off:.4f}, wheel 127 {depth_on:.4f}")
    assert depth_on > depth_off * 2.0, "wheel 127 must tremolo via the amp target"
    assert depth_off < 0.08, "wheel 0 must stay quiet"


def test_mod_wheel_reverse_mode(lead):
    """mode 1 inverts the wheel: 0 = full effect, 127 = no effect."""
    lead.set_mw_controller(99, 2, 1)  # reverse

    lead.keydown(60, 100)
    render_seconds(lead, 0.3)

    set_wheel_value(lead, 0)
    depth_at_zero = tremolo_depth(render_seconds(lead, 0.8), LEAD_LFO_HZ)
    set_wheel_value(lead, 127)
    depth_at_full = tremolo_depth(render_seconds(lead, 0.8), LEAD_LFO_HZ)

    print(f"  reverse: wheel 0 {depth_at_zero:.4f}, wheel 127 {depth_at_full:.4f}")
    assert depth_at_zero > depth_at_full * 2.0, "reverse mode inverts the wheel"


def test_mod_wheel_pitch_target_vibrato(synth):
    """pitch target turns the LFO into vibrato with wheel depth.

    Vibrato shows up as FM sidebands at f0 +/- k*f_lfo; measuring the
    sideband energy over several vibrato periods is far more robust
    than tracking the instantaneous f0 (the init voice's LFO is ~6 Hz,
    so a 0.5 s window resolves the sidebands)."""
    synth.set_mw_controller(99, 1, 0)  # assign 1 = pitch, linear
    synth.keydown(60, 100)
    render_seconds(synth, 0.3)

    set_wheel_value(synth, 0)
    audio_off = render_seconds(synth, 0.5)
    set_wheel_value(synth, 127)
    audio_on = render_seconds(synth, 0.5)

    r_off = sideband_ratio(audio_off)
    r_on = sideband_ratio(audio_on)
    print(f"  sideband ratio: wheel 0 {r_off:.4f}, wheel 127 {r_on:.4f}")
    assert r_off < 0.05, "wheel 0 must not bend the pitch"
    assert r_on > 0.15, "wheel 127 must produce vibrato sidebands"


def test_mod_wheel_range_scales_depth(synth):
    """the mod wheel range (0-12, like the pitch bend range) scales the
    depth of the pitch modulation: a smaller range gives shallower
    vibrato sidebands. Same setup as the vibrato test above, but the
    wheel is parked at 127 and only the range is switched."""
    synth.set_mw_controller(12, 1, 0)  # pitch target, linear
    synth.keydown(60, 100)
    render_seconds(synth, 0.3)
    set_wheel_value(synth, 127)

    synth.set_mod_wheel_range(1)
    synth.refresh_controllers()
    shallow = sideband_ratio(render_seconds(synth, 0.8))
    synth.set_mod_wheel_range(12)
    synth.refresh_controllers()
    deep = sideband_ratio(render_seconds(synth, 0.8))

    print(f"  range 1 sideband {shallow:.3f}, range 12 sideband {deep:.3f}")
    assert deep > shallow * 1.5


def test_mod_wheel_roundtrip(synth):
    # the mod wheel range shares the pitch bend range scale (0-12)
    synth.set_mod_wheel_range(7)
    assert synth.get_mod_wheel_range() == 7
    synth.set_mod_wheel_target(3)
    assert synth.get_mod_wheel_target() == 3
    set_wheel_value(synth, 77)
    assert synth.get_mod_wheel() == 77


@pytest.mark.parametrize("setter, value_name", [
    ("set_at_controller", "set_aftertouch"),
    ("set_bc_controller", "set_breath_controller"),
    ("set_fc_controller", "set_foot_controller"),
])
def test_aftertouch_breath_foot_amp_target(lead, setter, value_name):
    """aftertouch, breath and foot controllers share the mod path:
    assigned to amp they tremolo, at zero they do not."""
    getattr(lead, setter)(99, 2, 0)  # amp target, linear
    lead.refresh_controllers()

    lead.keydown(60, 100)
    render_seconds(lead, 0.3)

    getattr(lead, value_name)(0)
    lead.refresh_controllers()
    depth_off = tremolo_depth(render_seconds(lead, 0.8), LEAD_LFO_HZ)
    getattr(lead, value_name)(127)
    lead.refresh_controllers()
    depth_on = tremolo_depth(render_seconds(lead, 0.8), LEAD_LFO_HZ)

    print(f"  {value_name}: depth 0 {depth_off:.4f}, 127 {depth_on:.4f}")
    assert depth_on > depth_off * 2.0
