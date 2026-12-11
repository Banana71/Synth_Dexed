#!/usr/bin/env python3
"""Example: use the Dexed FM synth to play notes, export WAV, and stream audio.

Usage:
    python example.py --wav output.wav   # Render a melody and save to WAV
    python example.py --play             # Play notes through speakers in real time
    python example.py --wav out.wav --play  # Both
"""

from __future__ import annotations

import argparse
import time

import numpy as np

from synth_dexed import Dexed, ENGINE_MSFA

# A simple DX7 "FM Piano" voice (156 bytes, same format as the Arduino example)
FM_PIANO = [
    95, 29, 20, 50, 99, 95, 00, 00, 41, 00, 19, 00, 00, 03, 00, 06, 79, 00, 01, 00, 14,  # OP6
    95, 20, 20, 50, 99, 95, 00, 00, 00, 00, 00, 00, 00, 03, 00, 00, 99, 00, 01, 00, 00,  # OP5
    95, 29, 20, 50, 99, 95, 00, 00, 00, 00, 00, 00, 00, 03, 00, 06, 89, 00, 01, 00, 07,  # OP4
    95, 20, 20, 50, 99, 95, 00, 00, 00, 00, 00, 00, 00, 03, 00, 02, 99, 00, 01, 00, 07,  # OP3
    95, 50, 35, 78, 99, 75, 00, 00, 00, 00, 00, 00, 00, 03, 00, 07, 58, 00, 14, 00, 07,  # OP2
    96, 25, 25, 67, 99, 75, 00, 00, 00, 00, 00, 00, 00, 03, 00, 02, 99, 00, 01, 00, 10,  # OP1
    94, 67, 95, 60, 50, 50, 50, 50,                                                       # pitch EG
    04, 06, 00,                                                                           # algorithm, feedback, osc sync
    34, 33, 00, 00, 00, 04,                                                               # LFO
    03, 24,                                                                               # pitch_mod_sens, transpose
    70, 77, 45, 80, 73, 65, 78, 79, 00, 00,                                               # name "FMPIANO   "
]

# A short melody: (MIDI pitch, start_sec, duration_sec)
MELODY = [
    (60, 0.0, 0.4),   # C4
    (64, 0.5, 0.4),   # E4
    (67, 1.0, 0.4),   # G4
    (72, 1.5, 0.8),   # C5
    (67, 2.5, 0.4),   # G4
    (64, 3.0, 0.4),   # E4
    (60, 3.5, 0.8),   # C4
]


def render_melody(dexed: Dexed, melody: list[tuple[int, float, float]]) -> np.ndarray:
    """Render a melody as a single audio array."""
    total_dur = max(start + dur for _, start, dur in melody)
    sr = dexed.sample_rate
    # Build audio by rendering in small chunks and compositing notes
    audio = np.zeros(int(total_dur * sr) + sr, dtype=np.float32)

    for pitch, start, dur in melody:
        dexed.keydown(pitch, 100)
        note_audio = dexed.render(int(dur * sr))
        dexed.keyup(pitch)
        # Add a short release tail
        tail = dexed.render(int(0.3 * sr))
        note_audio = np.concatenate([note_audio, tail])

        start_sample = int(start * sr)
        end_sample = min(start_sample + len(note_audio), len(audio))
        note_len = end_sample - start_sample
        if note_len > 0:
            audio[start_sample:end_sample] += note_audio[:note_len]

    # Normalize to prevent clipping
    peak = np.max(np.abs(audio))
    if peak > 0:
        audio = audio * (0.9 / peak)
    return audio


def main() -> None:
    parser = argparse.ArgumentParser(description="Synth_Dexed Python example")
    parser.add_argument("--wav", type=str, help="Save rendered audio to WAV file")
    parser.add_argument("--play", action="store_true", help="Play through speakers")
    args = parser.parse_args()

    if not args.wav and not args.play:
        parser.print_help()
        return

    dexed = Dexed(max_notes=8, sample_rate=44100)
    dexed.load_voice(FM_PIANO)
    dexed.set_engine_type(ENGINE_MSFA)

    if args.wav:
        print(f"Rendering melody to {args.wav} ...")
        audio = render_melody(dexed, MELODY)
        dexed.save_wav(audio, args.wav)
        print(f"Done. {len(audio)} samples at {dexed.sample_rate} Hz")

    if args.play:
        print("Playing notes through speakers (5 seconds)...")
        dexed.start_stream()
        # Play a simple arpeggio
        for pitch in [60, 64, 67, 72, 67, 64, 60]:
            dexed.keydown(pitch, 100)
            time.sleep(0.3)
            dexed.keyup(pitch)
        time.sleep(0.5)
        dexed.stop_stream()
        print("Done.")


if __name__ == "__main__":
    main()
