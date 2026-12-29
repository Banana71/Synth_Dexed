"""Tests for the demo program: direct audio access and output modes.

The demo renders the full ~3.5 min program by default, so these tests
use the short "init" section only (plus one bank-voice section).
"""

import io
import wave

import numpy as np
from Synth_Dexed_Demo import Dexed
from Synth_Dexed_Demo.demo import (
    get_bank,
    load_voice_sysex,
    render_demo,
    voice_name,
    write_wav,
)


def silent():
    """Log callable that drops the demo progress output."""
    return lambda *args, **kwargs: None


def test_render_demo_returns_audio():
    audio = render_demo(section="init", log=silent())

    assert isinstance(audio, np.ndarray)
    assert audio.dtype == np.float32
    assert audio.ndim == 1
    # mono samples in -1.0..1.0, normalized to the demo peak target
    assert audio.max() <= 0.9001
    assert audio.min() >= -0.9001
    assert abs(float(np.max(np.abs(audio))) - 0.9) < 1e-6  # scaled to PEAK_TARGET
    # the init section plus the section gap is a few seconds long
    assert 3.0 < len(audio) / 44100 < 15.0


def test_render_demo_is_deterministic():
    a = render_demo(section="init", log=silent())
    b = render_demo(section="init", log=silent())
    np.testing.assert_array_equal(a, b)


def test_write_wav_accepts_file_object():
    audio = render_demo(section="init", log=silent())

    buffer = io.BytesIO()
    write_wav(buffer, audio)

    with wave.open(io.BytesIO(buffer.getvalue()), "rb") as wf:
        assert wf.getnchannels() == 1
        assert wf.getsampwidth() == 2
        assert wf.getframerate() == 44100
        assert wf.getnframes() == len(audio)


# ---------------------------------------------------------------------
# Patch bank (patches/RitCh1.syx), read through the MIDI SysEx path
# ---------------------------------------------------------------------

def fresh_dexed():
    d = Dexed(16, 44100)
    d.render(128)  # consume the pending voice refresh
    return d


def test_patch_bank_read_and_validate():
    voices = get_bank(fresh_dexed())
    assert len(voices) == 32
    assert all(len(v) == 128 for v in voices)
    # FM-Rhodes is the first voice of the RitCh1 bank
    assert voice_name(voices[0]) == "FM-Rhodes"


def test_bank_voice_load_via_midi():
    d = fresh_dexed()
    voices = get_bank(d)

    name = load_voice_sysex(d, voices[5])  # Korg CX3
    assert d.get_last_sysex_status() == 100  # voice bulk dump accepted

    # the loaded patch name is now part of the engine's voice data
    # (156 byte DX7 format, name at 145..154)
    loaded = bytes(d.get_voice_data()[145:155]).decode("latin1").rstrip()
    assert loaded == name
    d.render(128)  # consume the pending voice refresh


def test_demo_section_with_bank_voice():
    audio = render_demo(section="compressor", log=silent())

    assert audio.dtype == np.float32
    assert len(audio) > 44100  # several seconds of audio
    assert float(np.max(np.abs(audio))) > 0.01  # audible content
