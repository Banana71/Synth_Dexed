"""TX81Z operator waveform tests: the 8 shapes plus custom tables.

The tests, in order:

API tests (no audio):
- test_waveform_roundtrip_and_clamping  set/get roundtrip, values > 7
  and the custom shape 8 without a table fall back to 0
- test_custom_wave_upload_and_clear     upload selects shape 8, clear
  removes the table (8 becomes unselectable again)
- test_custom_wave_needs_256_samples    only exactly 256 samples accepted
- test_waveform_survives_voice_load     the waveform is a global
  per-instance setting and survives load_init_voice()

Audio tests:
- test_waveform_zero_matches_plain_sine      shape 0 renders bit-identical
  to the untouched (sine) engine path
- test_waveform_4_has_even_harmonics         shape 4 (even sine, doubled
  phase gated to the first half period): 2nd harmonic above the
  fundamental, fundamental above the 3rd harmonic
- test_waveform_2_half_sine_differs          shape 2 (half sine, second
  half zeroed): differs from sine, adds a strong 2nd harmonic
- test_custom_square_odd_harmonics           uploaded square table: odd
  harmonics only, 3rd at ~1/3 of the fundamental
- test_waveforms_1_to_7_differ_from_sine     every shape 1..7 renders
  differently from the sine reference (parametrized)

Robustness:
- test_all_waveforms_engine_smoke            all 8 shapes + custom, on
  all three engines (MSFA/MKI/OPL): finite samples, sane level
- test_feedback_algorithms_with_waveforms    waveforms inside feedback
  chains (algorithms 4 and 6): finite, sane, also for the custom table
"""

import numpy as np
import pytest
from Synth_Dexed_Demo import ENGINE_MKI, ENGINE_MSFA, ENGINE_OPL, Dexed

SR = 44100
CHUNK = 128
CARRIER_OP = 5  # OP1: the only audible operator of the INIT VOICE

# the OP1 carrier EG level 4 address (op stride 21, DEXED_OP_EG_L4 = 7)
CARRIER_L4 = CARRIER_OP * 21 + 7


def square_table(n=256):
    t = np.arange(n) / n
    w = np.sign(np.sin(2.0 * np.pi * t))
    w[w == 0] = 1.0
    return w


def load_voice(dexed):
    dexed.load_init_voice()
    dexed.render(CHUNK)  # consume the pending voice refresh
    dexed.set_voice_data_element(CARRIER_L4, 99)  # sustain the carrier
    dexed.refresh_voice()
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


def peak(audio):
    return float(np.max(np.abs(np.asarray(audio, dtype=np.float64)))) * 32768


def spectrum(audio, seconds=0.5):
    x = np.asarray(audio, dtype=np.float64)
    seg = x[len(x) - int(seconds * SR):]
    win = np.hanning(len(seg))
    spec = np.abs(np.fft.rfft(seg * win))
    freqs = np.fft.rfftfreq(len(seg), 1.0 / SR)
    return freqs, spec


def bin_at(freqs, spec, freq):
    idx = int(np.argmin(np.abs(freqs - freq)))
    return float(spec[max(0, idx - 2): idx + 3].max())


def strike(dexed, pitch=60, seconds=0.8, vel=100):
    dexed.keydown(pitch, vel)
    audio = render_seconds(dexed, seconds)
    dexed.keyup(pitch)
    return audio


@pytest.fixture
def synth():
    d = Dexed(8, SR)
    load_voice(d)
    return d


def sine_reference(pitch=60, seconds=0.8):
    d = Dexed(8, SR)
    load_voice(d)
    return strike(d, pitch, seconds), d


# ==== API ====


def test_waveform_roundtrip_and_clamping(synth):
    """set/get roundtrip; values outside 0..7 and the table shape 8
    (without an uploaded table) fall back to 0."""
    synth.set_waveform(CARRIER_OP, 3)
    assert synth.get_waveform(CARRIER_OP) == 3
    synth.set_waveform(CARRIER_OP, 99)
    assert synth.get_waveform(CARRIER_OP) == 0
    synth.set_waveform(CARRIER_OP, 8)  # no table uploaded yet
    assert synth.get_waveform(CARRIER_OP) == 0
    # other operators stay untouched
    assert synth.get_waveform(0) == 0


def test_custom_wave_upload_and_clear(synth):
    """uploading a table selects shape 8; clear_custom_wave() removes it
    so that shape 8 is unselectable again."""
    synth.set_custom_wave(CARRIER_OP, square_table())
    assert synth.get_waveform(CARRIER_OP) == 8
    synth.set_waveform(CARRIER_OP, 0)
    assert synth.get_waveform(CARRIER_OP) == 0
    # once uploaded, waveform 8 becomes selectable
    synth.set_waveform(CARRIER_OP, 8)
    assert synth.get_waveform(CARRIER_OP) == 8
    synth.clear_custom_wave(CARRIER_OP)
    assert synth.get_waveform(CARRIER_OP) == 0
    synth.set_waveform(CARRIER_OP, 8)  # table is gone again
    assert synth.get_waveform(CARRIER_OP) == 0


def test_custom_wave_needs_256_samples(synth):
    """the custom table must be exactly one period of 256 samples."""
    with pytest.raises(Exception):
        synth.set_custom_wave(CARRIER_OP, [0.0] * 128)
    with pytest.raises(Exception):
        synth.set_custom_wave(CARRIER_OP, [0.0] * 512)
    # exactly 256 works
    synth.set_custom_wave(CARRIER_OP, [0.0] * 256)
    assert synth.get_waveform(CARRIER_OP) == 8


def test_waveform_survives_voice_load(synth):
    """the waveform is a global per-instance setting, not part of the
    156 byte patch: a voice load must not reset it."""
    synth.set_waveform(CARRIER_OP, 6)
    synth.load_init_voice()
    synth.render(CHUNK)
    assert synth.get_waveform(CARRIER_OP) == 6


# ==== audio identity / spectra ====


def test_waveform_zero_matches_plain_sine():
    """shape 0 must be bit-identical to the engine's default sine path."""
    ref, _ = sine_reference()
    d = Dexed(8, SR)
    load_voice(d)
    d.set_waveform(CARRIER_OP, 0)
    other = strike(d)
    assert np.array_equal(np.asarray(ref), np.asarray(other))


def measure_f0(audio):
    freqs, spec = spectrum(audio)
    return float(freqs[int(np.argmax(spec))])


def test_waveform_4_has_even_harmonics(synth):
    ref, _ = sine_reference()
    f0 = measure_f0(ref)

    synth.set_waveform(CARRIER_OP, 4)
    audio = strike(synth)
    freqs, spec = spectrum(audio)

    p_f0 = bin_at(freqs, spec, f0)
    p_2f0 = bin_at(freqs, spec, 2.0 * f0)
    p_3f0 = bin_at(freqs, spec, 3.0 * f0)
    # shape = sin(2p) gated to the first half period. Fourier: the 2nd
    # harmonic is a sine term of 1/2, the residual fundamental a cosine
    # term of 4/(3*pi) ~ 0.42, the 3rd harmonic -4/(5*pi) ~ -0.25
    assert p_2f0 > 1.05 * p_f0
    assert p_f0 > p_3f0
    assert p_2f0 > p_3f0


def test_waveform_2_half_sine_differs(synth):
    ref, _ = sine_reference()
    f0 = measure_f0(ref)

    synth.set_waveform(CARRIER_OP, 2)
    audio = strike(synth)
    assert not np.array_equal(np.asarray(ref), np.asarray(audio))

    freqs, spec = spectrum(audio)
    # the gated second half adds strong even harmonics (a_2 =
    # -2/(3*pi) ~ 0.42 * fundamental). The DC term (1/pi) is removed
    # downstream by the PluginFx DC blocker, so it is not asserted
    p_f0 = bin_at(freqs, spec, f0)
    p_2f0 = bin_at(freqs, spec, 2.0 * f0)
    assert p_2f0 > 0.3 * p_f0


def test_custom_square_odd_harmonics(synth):
    """an uploaded square table carries odd harmonics only, with the 3rd
    harmonic at ~1/3 of the fundamental."""
    synth.set_custom_wave(CARRIER_OP, square_table())
    audio = strike(synth)
    freqs, spec = spectrum(audio)

    f0 = float(freqs[int(np.argmax(spec))])
    p_f0 = bin_at(freqs, spec, f0)
    p_2f0 = bin_at(freqs, spec, 2.0 * f0)
    p_3f0 = bin_at(freqs, spec, 3.0 * f0)
    # a square wave carries odd harmonics only, 3rd at ~1/3
    assert p_2f0 < 0.15 * p_f0
    assert 0.2 * p_f0 < p_3f0 < 0.5 * p_f0


@pytest.mark.parametrize("wf", range(1, 8))
def test_waveforms_1_to_7_differ_from_sine(wf):
    """every shape 1..7 must render differently from the sine reference
    (shallow check: equality of the raw samples)."""
    ref, _ = sine_reference(seconds=0.4)
    d = Dexed(8, SR)
    load_voice(d)
    d.set_waveform(CARRIER_OP, wf)
    other = strike(d, seconds=0.4)
    assert not np.array_equal(np.asarray(ref), np.asarray(other))


# ==== engine sweep / feedback paths ====


@pytest.mark.parametrize("engine", [ENGINE_MSFA, ENGINE_MKI, ENGINE_OPL])
@pytest.mark.parametrize("wf", list(range(8)) + [8])
def test_all_waveforms_engine_smoke(engine, wf):
    """all 8 shapes plus the custom square render finite audio with a
    sane level on every engine."""
    d = Dexed(8, SR)
    d.set_engine_type(engine)
    load_voice(d)
    if wf == 8:
        d.set_custom_wave(CARRIER_OP, square_table())
    else:
        d.set_waveform(CARRIER_OP, wf)
    audio = strike(d, seconds=0.3)
    arr = np.asarray(audio, dtype=np.float64)
    assert np.all(np.isfinite(arr))
    p = peak(audio)
    assert 0.001 < p < 32700.0


@pytest.mark.parametrize("algorithm", [3, 5])  # fb3 (algo 4) / fb2 (algo 6)
def test_feedback_algorithms_with_waveforms(synth, algorithm):
    """waveforms inside feedback chains stay finite and sane: the even
    shape 4 on all operators of a feedback algorithm (algorithm 4 has
    feedback on OP6, algorithm 6 on OP5), then the custom square
    through the same chains."""
    synth.set_algorithm(algorithm)
    synth.set_feedback(3)
    for op in range(6):
        synth.set_op_output_level(op, 70)
        synth.set_waveform(op, 4)  # even shape everywhere
    synth.refresh_voice()
    synth.render(CHUNK)
    audio = strike(synth, seconds=0.4)
    arr = np.asarray(audio, dtype=np.float64)
    assert np.all(np.isfinite(arr))
    assert 0.001 < peak(audio) < 32700.0

    # and the custom path through the same feedback chains
    for op in range(6):
        synth.set_custom_wave(op, square_table())
    audio = strike(synth, seconds=0.4)
    arr = np.asarray(audio, dtype=np.float64)
    assert np.all(np.isfinite(arr))
    assert 0.001 < peak(audio) < 32700.0
