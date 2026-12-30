"""Python bindings for the Dexed FM synthesizer engine."""

from __future__ import annotations

import wave
from pathlib import Path
from typing import TYPE_CHECKING

import numpy as np

from ._synth_dexed import (
    DexedSynth,
    ENGINE_MSFA,
    ENGINE_MKI,
    ENGINE_OPL,
    VOICE_SIZE,
    CC_MOD_WHEEL,
    CC_BREATH,
    CC_FOOT,
    CC_PORTAMENTO_TIME,
    CC_SUSTAIN,
    CC_PORTAMENTO_MODE,
    CC_SOSTENUTO,
    CC_COMPRESSOR,
    CC_OUTPUT_STAGE,
    CC_FILTER_CUTOFF,
    CC_FILTER_RESONANCE,
    CC_ALL_SOUND_OFF,
    CC_RESET_ALL_CONTROLLERS,
    CC_ALL_NOTES_OFF,
)

# sounddevice (PortAudio) and soundfile (libsndfile) depend on system
# libraries that may be missing. Keep both imports optional: rendering
# to numpy arrays and the stdlib based WAV export below work without
# them; only real-time playback and the soundfile fast path need the
# libraries.
try:
    import sounddevice as sd
except (ImportError, OSError) as _sounddevice_import_error:
    sd = None

try:
    import soundfile as sf
except (ImportError, OSError) as _soundfile_import_error:
    sf = None

__all__ = [
    "Dexed",
    "ENGINE_MSFA",
    "ENGINE_MKI",
    "ENGINE_OPL",
    "VOICE_SIZE",
    "CC_MOD_WHEEL",
    "CC_BREATH",
    "CC_FOOT",
    "CC_PORTAMENTO_TIME",
    "CC_SUSTAIN",
    "CC_PORTAMENTO_MODE",
    "CC_SOSTENUTO",
    "CC_COMPRESSOR",
    "CC_OUTPUT_STAGE",
    "CC_FILTER_CUTOFF",
    "CC_FILTER_RESONANCE",
    "CC_ALL_SOUND_OFF",
    "CC_RESET_ALL_CONTROLLERS",
    "CC_ALL_NOTES_OFF",
]

if TYPE_CHECKING:
    from numpy.typing import NDArray


class Dexed:
    """High-level wrapper around the Dexed FM synthesizer with audio I/O.

    Parameters
    ----------
    max_notes : int
        Maximum polyphony (default 8).
    sample_rate : int
        Sample rate in Hz (default 44100).
    """

    def __init__(self, max_notes: int = 8, sample_rate: int = 44100) -> None:
        self._synth = DexedSynth(max_notes, sample_rate)
        self._sample_rate = sample_rate
        self._stream: sd.OutputStream | None = None

    @property
    def synth(self) -> DexedSynth:
        """Access the underlying raw DexedSynth for low-level calls."""
        return self._synth

    @property
    def sample_rate(self) -> int:
        return self._sample_rate

    # ------------------------------------------------------------------
    # Voice loading
    # ------------------------------------------------------------------

    def load_voice(self, voice: NDArray[np.uint8] | list[int] | bytes) -> None:
        """Load a 156-byte DX7 voice patch.

        Parameters
        ----------
        voice : array-like
            156 bytes of DX7 voice data.
        """
        if isinstance(voice, (list, bytes)):
            voice = np.frombuffer(voice, dtype=np.uint8) if isinstance(voice, bytes) else np.array(voice, dtype=np.uint8)
        if len(voice) != 156:
            raise ValueError(f"Voice data must be 156 bytes, got {len(voice)}")
        self._synth.load_voice(voice)

    def load_init_voice(self) -> None:
        """Load the default INIT VOICE patch."""
        self._synth.load_init_voice()

    def get_voice_data(self) -> NDArray[np.uint8]:
        """Return current voice data as a 156-byte numpy array."""
        return self._synth.get_voice_data()

    def get_voice_sysex(self) -> bytes:
        """Build a complete DX7 1-voice bulk dump message (VCED, 163 bytes)
        of the current voice.

        This is the answer to a dump request (``F0 43 2n 00 F7``, see
        :meth:`process_midi` / ``get_last_sysex_status() == 500``); the
        device number echoes the last received dump request. The returned
        bytes can be fed into :meth:`process_midi` of another instance to
        load the voice there.
        """
        return bytes(self._synth.get_voice_sysex())

    def get_voice_extra_sysex(self) -> bytes:
        """Build the SDEX voice extension block (16 bytes, format 0x7d,
        message type 2) of the current voice.

        It carries the operator enable byte (``data[155]``) and the TX81Z
        waveform of every operator (global state that survives voice
        loads, so it travels with the bundle). Send it right after
        :meth:`get_voice_sysex` when the receiver is a Synth_Dexed (a
        real DX7 ignores it); a received block is applied immediately
        (``get_last_sysex_status() == 600``).
        """
        return bytes(self._synth.get_voice_extra_sysex())

    def get_function_state_sysex(self) -> bytes:
        """Build the complete SDEX function state dump (message type 4,
        35 parameters as (param, value) pairs).

        The answer to a function state dump request
        (``F0 43 2n 7D F7``, ``get_last_sysex_status() == 501``) and
        itself a receivable message (status 620): mirrors the engine
        state of the "group 3" parameter changes (engine type, output
        stage, compressor, TX81Z waveforms, mono, unison, velocity
        scale, gain). See docs/FORMATS.md for the parameter table.
        """
        return bytes(self._synth.get_function_state_sysex())

    def get_bank_sysex(self, voices) -> bytes:
        """Build a complete DX7 32-voice bank bulk dump (VBD/VMEM, 4104
        bytes) from an ``(n, 156)`` uint8 array of unpacked voices
        (1..32); missing slots are zero filled like an uninitialized
        bank. The result validates through :meth:`process_midi` with
        status 200 and can be stored as a ``.syx`` file.
        """
        return bytes(self._synth.get_bank_sysex(voices))

    def has_bank_dump(self) -> bool:
        """True when the last completed SysEx was a bank bulk dump
        (status 200); cleared by :meth:`get_bank_dump` or the next
        SysEx."""
        return self._synth.has_bank_dump()

    def get_bank_dump(self) -> bytes:
        """Return the 4096 packed voice bytes of a received bank bulk
        dump (e.g. to write them to disk) and clear the flag."""
        return bytes(self._synth.get_bank_dump())

    def get_bank_voice(self, dump: bytes, index: int) -> bytes:
        """Extract one 128-byte packed voice (``index`` 0..31) from a
        DX7 bank bulk dump.

        *dump* is the complete 4104-byte message (then header and
        checksum are validated first) or the bare 4096-byte payload as
        returned by :meth:`get_bank_dump` (not verifiable). Pure data
        extraction — no synth state is used or changed.
        """
        return bytes(self._synth.get_bank_voice(dump, index))

    def set_cc_mapping(self, control: int, cc: int) -> None:
        """Remap one entry of the :meth:`process_midi` control change
        dispatch table.

        *control* is one of the ``CC_*`` module constants (e.g.
        ``CC_SUSTAIN``), *cc* the new MIDI CC number (0 = unmapped; a cc
        already used by another control is taken away from it). Defaults:
        modwheel 1, breath 2, foot 4, portamento time 5, sustain 64,
        portamento mode 65, sostenuto 66, filter cutoff 74, filter
        resonance 71, all sound off 120, reset all controllers 121, all
        notes off 123.
        """
        self._synth.set_cc_mapping(control, cc)

    def get_cc_mapping(self, control: int) -> int:
        """Return the MIDI CC number currently routed to *control*
        (one of the ``CC_*`` constants; 0 = unmapped)."""
        return self._synth.get_cc_mapping(control)

    # ------------------------------------------------------------------
    # Note playing
    # ------------------------------------------------------------------

    def keydown(self, pitch: int, velocity: int = 100) -> None:
        """Press a MIDI note (0-127)."""
        self._synth.keydown(pitch, velocity)

    def keyup(self, pitch: int) -> None:
        """Release a MIDI note (0-127)."""
        self._synth.keyup(pitch)

    def panic(self) -> None:
        """Stop all notes immediately."""
        self._synth.panic()

    def notes_off(self) -> None:
        """Turn off all notes."""
        self._synth.notes_off()

    # ------------------------------------------------------------------
    # Rendering
    # ------------------------------------------------------------------

    def render(self, n_samples: int) -> NDArray[np.float32]:
        """Render *n_samples* of audio as a float32 numpy array (mono, -1.0..1.0)."""
        return self._synth.render(n_samples)

    def render_seconds(self, duration: float) -> NDArray[np.float32]:
        """Render audio for *duration* seconds."""
        return self._synth.render_notes(duration)

    def play_note(self, pitch: int, duration: float, velocity: int = 100) -> NDArray[np.float32]:
        """Convenience: press a note, render for *duration*, then release.

        Returns the rendered audio as a float32 numpy array.
        """
        self._synth.keydown(pitch, velocity)
        audio = self._synth.render_notes(duration)
        self._synth.keyup(pitch)
        return audio

    # ------------------------------------------------------------------
    # WAV export
    # ------------------------------------------------------------------

    def save_wav(self, audio: NDArray[np.float32], path: str | Path) -> None:
        """Save a float32 audio array to a 16-bit WAV file.

        Parameters
        ----------
        audio : ndarray
            Mono float32 audio samples in range -1.0..1.0.
        path : str or Path
            Output file path.
        """
        path = Path(path)
        audio_int16 = np.clip(audio * 32767, -32768, 32767).astype(np.int16)
        if sf is not None:
            sf.write(str(path), audio_int16, self._sample_rate, subtype="PCM_16")
        else:
            # stdlib fallback: same 16 bit PCM output, no libsndfile needed
            with wave.open(str(path), "wb") as wf:
                wf.setnchannels(1)
                wf.setsampwidth(2)
                wf.setframerate(self._sample_rate)
                wf.writeframes(audio_int16.tobytes())

    def render_and_save(self, duration: float, path: str | Path) -> None:
        """Render *duration* seconds of currently loaded voice and save to WAV."""
        audio = self._synth.render_notes(duration)
        self.save_wav(audio, path)

    # ------------------------------------------------------------------
    # Real-time playback
    # ------------------------------------------------------------------

    def start_stream(self, block_size: int = 512) -> None:
        """Start a real-time audio output stream using sounddevice.

        After calling this, use :meth:`keydown` / :meth:`keyup` to play notes
        and audio will be rendered and played in real time.
        """
        if sd is None:
            raise RuntimeError(
                "real-time playback needs the sounddevice module and the "
                "PortAudio library (Debian/Ubuntu: sudo apt install "
                f"libportaudio2); original error: {_sounddevice_import_error}"
            )

        def callback(outdata: NDArray[np.float32], frames: int, time_info, status) -> None:
            if status:
                pass  # could log
            rendered = self._synth.render(frames)
            outdata[:, 0] = rendered

        self._stream = sd.OutputStream(
            samplerate=self._sample_rate,
            channels=1,
            callback=callback,
            blocksize=block_size,
        )
        self._stream.start()

    def stop_stream(self) -> None:
        """Stop the real-time audio stream."""
        if self._stream is not None:
            self._stream.stop()
            self._stream.close()
            self._stream = None
        self._synth.panic()

    # ------------------------------------------------------------------
    # Delegate remaining methods to the underlying synth
    # ------------------------------------------------------------------

    def __getattr__(self, name: str):
        return getattr(self._synth, name)
