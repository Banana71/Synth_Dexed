"""Tests for the demo program: direct audio access and output modes.

The demo renders the full ~120 s program by default, so these tests
use the short "init" section only (plus one bank-voice section).
"""

import io
import sys
import types
import wave

import numpy as np

from synth_dexed import Dexed
from synth_dexed.demo import (
    SECTION_GAP,
    get_bank,
    load_voice_sysex,
    play,
    render_demo,
    sec,
    stream_demo,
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


# ---------------------------------------------------------------------
# Playback (--play, PyAudio)
# ---------------------------------------------------------------------

def fake_pyaudio(opened):
    """Build a fake pyaudio module recording the stream parameters."""

    class FakeStream:
        def __init__(self):
            self.writes = []

        def write(self, data):
            self.writes.append(data)

        def stop_stream(self):
            opened["stopped"] = True

        def close(self):
            opened["closed"] = True

    class FakePyAudio:
        def __init__(self):
            opened["initialized"] = True

        def open(self, **kwargs):
            opened["kwargs"] = kwargs
            opened["stream"] = FakeStream()
            return opened["stream"]

        def terminate(self):
            opened["terminated"] = True

    return types.SimpleNamespace(PyAudio=FakePyAudio, paInt16=8)


def test_play_uses_pyaudio(monkeypatch):
    opened = {}
    monkeypatch.setitem(sys.modules, "pyaudio", fake_pyaudio(opened))

    audio = np.zeros(1000, dtype=np.float32)
    audio[::100] = 0.5
    play(audio, log=silent())

    assert opened["initialized"]
    kwargs = opened["kwargs"]
    assert kwargs["format"] == 8  # pyaudio.paInt16 of the fake module
    assert kwargs["channels"] == 1
    assert kwargs["rate"] == 44100
    assert kwargs["output"] is True

    # the written payload is 16 bit little endian mono, all samples
    stream = opened["stream"]
    assert all(len(w) % 2 == 0 for w in stream.writes)  # whole frames
    data = np.frombuffer(b"".join(stream.writes), dtype="<i2")
    assert len(data) == len(audio)
    assert opened["stopped"] and opened["closed"] and opened["terminated"]


def test_play_without_pyaudio_degrades(monkeypatch):
    # import of pyaudio fails -> hint is logged, no exception
    monkeypatch.setitem(sys.modules, "pyaudio", None)

    messages = []
    play(np.zeros(100, dtype=np.float32), log=messages.append)

    assert len(messages) == 1
    assert "pyaudio" in messages[0]


def test_stream_demo_streams_while_rendering(monkeypatch):
    """--play streams section by section: no full-program buffer, each
    section normalized on its own, section gap appended as silence."""
    opened = {}
    monkeypatch.setitem(sys.modules, "pyaudio", fake_pyaudio(opened))

    stream_demo(section="init", log=silent())

    assert opened["initialized"] and opened["terminated"]
    data = np.frombuffer(b"".join(opened["stream"].writes), dtype="<i2")

    # section audio + section gap, identical to the file rendering
    expected = len(render_demo(section="init", log=silent()))
    assert len(data) == expected
    assert len(data) > sec(SECTION_GAP)  # the section itself contributed

    # the streamed section was normalized to PEAK_TARGET on its own
    peak = float(np.max(np.abs(data.astype(np.float32)))) / 32767.0
    assert abs(peak - 0.9) < 0.001
