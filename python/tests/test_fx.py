"""Default FX state tests: compressor and output stage start active.

The library defaults are: output stage on (the DX7 voice DAC
quantization grain) and compressor on with the DEXED_COMP_* parameter
set from src/compressor.h. The pre-gain is anchored to the loudest
engine state (16 voice wall at full velocity): its peaks land just
under the int16 ceiling while the threshold sits just below that
state's smoothed level, so limiting only barely engages there.
"""

import numpy as np
import pytest

from Synth_Dexed_Demo import Dexed

SR = 44100
CHUNK = 128

# FM PIANO patch (see demo.py / test_waveforms.py)
FM_PIANO = bytes((
    95, 29, 20, 50, 99, 95, 0, 0, 41, 0, 19, 0, 0, 3, 0, 6, 79, 0, 1, 0, 14,
    95, 20, 20, 50, 99, 95, 0, 0, 0, 0, 0, 0, 0, 3, 0, 0, 99, 0, 1, 0, 0,
    95, 29, 20, 50, 99, 95, 0, 0, 0, 0, 0, 0, 0, 3, 0, 6, 89, 0, 1, 0, 7,
    95, 20, 20, 50, 99, 95, 0, 0, 0, 0, 0, 0, 0, 3, 0, 2, 99, 0, 1, 0, 7,
    95, 50, 35, 78, 99, 75, 0, 0, 0, 0, 0, 0, 0, 3, 0, 7, 58, 0, 14, 0, 7,
    96, 25, 25, 67, 99, 75, 0, 0, 0, 0, 0, 0, 0, 3, 0, 2, 99, 0, 1, 0, 10,
    94, 67, 95, 60, 50, 50, 50, 50,
    4, 6, 0,
    34, 33, 0, 0, 0, 4,
    3, 24,
    70, 77, 45, 80, 73, 65, 78, 79, 0, 0,
    0x3F,
))


def peak(audio):
    return float(np.max(np.abs(np.asarray(audio, dtype=np.float64)))) * 32768


def render_seconds(dexed, seconds):
    n = int(seconds * SR)
    chunks = []
    done = 0
    while done < n:
        c = min(CHUNK, n - done)
        chunks.append(dexed.render(c))
        done += c
    return np.concatenate(chunks)


@pytest.fixture
def synth():
    d = Dexed(16, SR)
    d.load_voice(FM_PIANO)
    d.render(CHUNK)  # consume the pending voice refresh
    return d


def test_fx_active_by_default():
    d = Dexed(8, SR)
    assert d.get_compressor() is True
    assert d.get_output_stage() is True


def test_default_compressor_parameters():
    """the DEXED_COMP_* defaults from src/compressor.h."""
    d = Dexed(8, SR)
    assert d.get_compressor_pre_gain() == pytest.approx(10.5, abs=0.01)
    assert d.get_compressor_threshold() == pytest.approx(-20.0, abs=0.01)
    assert d.get_compressor_ratio() == pytest.approx(8.0, abs=0.01)
    assert d.get_compressor_attack() == pytest.approx(0.005, abs=0.0005)
    assert d.get_compressor_release() == pytest.approx(0.2, abs=0.001)
    assert d.get_compressor_makeup_gain() == pytest.approx(0.0, abs=0.01)


def test_compressor_limiter_loudness(synth):
    """full velocity wall: the limiter keeps the wall loud and loud below
    the ceiling (no saturation). The pre-gain's lift shows on quiet
    playing instead - the phase transfer of the scored voice stealing
    keeps the wall onset below the raw phase-coherent peak, so the wall
    itself is not a lift reference."""
    synth.set_max_notes(16)
    for p in range(36, 84):  # C2..E7, 16 notes
        synth.keydown(p, 127)
    audio = render_seconds(synth, 1.0)
    loud = peak(audio)
    sat = int((np.abs(np.asarray(audio, dtype=np.float64)) * 32768 >= 32767.5).sum())
    for p in range(36, 84):
        synth.keyup(p)
    render_seconds(synth, 0.3)

    synth.set_compressor(False)
    for p in range(36, 84):
        synth.keydown(p, 127)
    raw = peak(render_seconds(synth, 1.0))
    for p in range(36, 84):
        synth.keyup(p)

    # the pre-gain lifts quiet playing far above its raw level
    synth.set_compressor(True)
    synth.keydown(60, 40)
    quiet_fx = peak(render_seconds(synth, 0.5))
    synth.keyup(60)
    render_seconds(synth, 0.3)
    synth.set_compressor(False)
    synth.keydown(60, 40)
    quiet_raw = peak(render_seconds(synth, 0.5))
    synth.keyup(60)

    print(f"  peak with defaults {loud:.0f}, raw engine {raw:.0f}, saturated {sat}")
    print(f"  vel 40 note with defaults {quiet_fx:.0f}, raw {quiet_raw:.0f}")
    assert 16000.0 < loud <= 32700.0   # limited loud, below the ceiling
    assert sat == 0                    # the ceiling is never hammered
    assert raw < 21000.0               # raw DX7 level sits far below
    assert quiet_fx > 1.5 * quiet_raw  # the pre-gain lifts quiet playing
