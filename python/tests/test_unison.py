"""Unison stack tests: several detuned voices per note.

Covers the voice count, the detune defaults and custom offsets, the
level gain of a stacked note, the beating of detuned voices, and the
shared keyup release.
"""

import numpy as np
import pytest

from Synth_Dexed_Demo import Dexed

SR = 44100
CHUNK = 128

# A sustained two carrier lead voice (flat sustain envelopes): the
# steady tone makes stacking level and detune beating measurable.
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


def load_voice(dexed, voice):
    dexed.load_voice(voice)
    dexed.render(CHUNK)  # consume the pending voice refresh


def render_seconds(dexed, seconds):
    n = int(seconds * SR)
    chunks = []
    done = 0
    while done < n:
        c = min(CHUNK, n - done)
        chunks.append(dexed.render(c))
        done += c
    return np.concatenate(chunks)


def peak(audio):
    return float(np.max(np.abs(np.asarray(audio, dtype=np.float64)))) * 32768


def env_curve(audio, win_ms=25.0):
    win = int(win_ms * SR / 1000)
    x = np.abs(np.asarray(audio, dtype=np.float64)) * 32768.0
    n = len(x) // win
    return x[: n * win].reshape(n, win).max(axis=1)


def strike(dexed, pitch=60, seconds=1.0, vel=100):
    dexed.keydown(pitch, vel)
    audio = render_seconds(dexed, seconds)
    dexed.keyup(pitch)
    return audio


@pytest.fixture
def synth():
    d = Dexed(16, SR)
    load_voice(d, SYN_LEAD)
    d.set_compressor(False)  # level ratio tests need the raw linear mix
    return d


def test_unison_voices_play(synth):
    """one keydown with unison 4 sounds as 4 voices."""
    synth.set_unison(4)
    synth.keydown(60, 100)
    render_seconds(synth, 0.1)
    assert synth.get_num_notes_playing() == 4
    # the SYN LEAD releases to its sustain level (never to zero), so
    # the voices are silenced explicitly for the count
    synth.notes_off()
    render_seconds(synth, 0.05)
    assert synth.get_num_notes_playing() == 0


def test_unison_off_is_one_voice(synth):
    synth.set_unison(1)
    synth.keydown(60, 100)
    render_seconds(synth, 0.1)
    assert synth.get_num_notes_playing() == 1
    synth.notes_off()
    render_seconds(synth, 0.05)
    assert synth.get_num_notes_playing() == 0


def test_unison_defaults_spread(synth):
    synth.set_unison(4)
    assert [synth.get_unison_detune(i) for i in range(4)] == [-12, -4, 4, 12]
    synth.set_unison(2)
    assert [synth.get_unison_detune(i) for i in range(2)] == [-8, 8]
    # centered: the sum of the offsets is zero
    for n in (2, 3, 4, 5, 6, 8, 16):
        synth.set_unison(n)
        assert sum(synth.get_unison_detune(i) for i in range(n)) == 0


def test_unison_custom_detunes(synth):
    synth.set_unison(3, [-10, 0, 10])
    assert synth.get_unison() == 3
    assert [synth.get_unison_detune(i) for i in range(3)] == [-10, 0, 10]

    # clamped to +/-99 (the int8 binding caps at 127)
    synth.set_unison_detune(0, 100)
    assert synth.get_unison_detune(0) == 99


def test_unison_clamps_to_max_notes(synth):
    synth.set_unison(99)
    assert synth.get_unison() == 16
    synth.keydown(60, 100)
    render_seconds(synth, 0.1)
    assert synth.get_num_notes_playing() == 16
    synth.notes_off()
    render_seconds(synth, 0.05)


def test_unison_is_louder(synth):
    """stacked voices add up: unison 2 (defaults) is clearly louder
    than a single voice over the same strike."""
    synth.set_unison(1)
    single = peak(strike(synth, 60, 0.5))
    render_seconds(synth, 0.3)
    synth.set_unison(2)
    two = peak(strike(synth, 60, 0.5))
    print(f"  peak single {single:.0f}, unison 2 {two:.0f}")
    assert two > single * 1.4
    assert two <= single * 2.2  # detuned voices beat, so not exactly 2x


def test_unison_beating(synth):
    """detuned voices beat against each other: the envelope of a
    sustained unison note oscillates, a detune 0 stack does not."""
    synth.set_unison(2, [0, 0])
    synth.keydown(60, 100)
    flat = env_curve(render_seconds(synth, 2.0))[20:]  # skip the attack
    synth.keyup(60)
    render_seconds(synth, 2.0)

    synth.set_unison(2, [-25, 25])
    synth.keydown(60, 100)
    beat = env_curve(render_seconds(synth, 2.0))[20:]
    synth.keyup(60)
    render_seconds(synth, 2.0)

    # normalize by the mean level, then compare the residual variation
    def variation(x):
        smooth = np.convolve(x, np.ones(8) / 8, mode="valid")
        resid = x[3:3 + len(smooth)] - smooth
        return float(np.std(resid) / (np.mean(smooth) + 1e-9))

    v_flat = variation(flat)
    v_beat = variation(beat)
    print(f"  env variation: detune 0 {v_flat:.4f}, detune +-25 {v_beat:.4f}")
    assert v_beat > v_flat * 3.0


def test_unison_zero_detune_doubles_level(synth):
    """a coherent unison stack (detune 0) doubles the level: the two
    voices run identical envelopes and phases, so the sum is exactly
    twice the single voice (minus the output rounding)."""
    synth.set_unison(1)
    single = peak(strike(synth, 60, 0.4))
    render_seconds(synth, 0.3)
    synth.set_unison(2, [0, 0])
    double = peak(strike(synth, 60, 0.4))
    print(f"  peak single {single:.0f}, coherent double {double:.0f}")
    assert abs(double / single - 2.0) < 0.5
