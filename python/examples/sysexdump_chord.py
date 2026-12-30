#!/usr/bin/env python3
"""Load a voice from a SysEx file and play a chord.

This example shows the complete round trip of DX7/TX81Z dumps:

1. read a .syx file (raw SysEx bytes, like every librarian writes them)
2. feed every message through the central MIDI dispatcher
   (process_midi) - 1-voice bulk dumps (VCED) load directly (status
   100), a 32-voice bank dump validates (status 200)
3. if the file only contained a bank, extract its first voice with
   get_bank_voice() (validated 128-byte packed format) and load it
   through the dispatcher as a constructed 1-voice bulk dump
4. play a chord on the loaded voice and render it to a WAV file

Run it from the repository root (or after `pip install -e python[dev]`):

    python examples/sysexdump_chord.py
    python examples/sysexdump_chord.py patches/RitCh1.syx
"""

import sys
from pathlib import Path

import numpy as np
from Synth_Dexed_Demo import Dexed
from Synth_Dexed_Demo.demo import pack_voice_dump
from Synth_Dexed_Demo.demo import voice_name as voice_name_of

SAMPLE_RATE = 44100
CHUNK = 128

# default: the TX81Z "ALL" dump in the repo (its last message is a
# 32-voice DX7 bank; the chord uses its first voice, "FM-Rhodes")
DEFAULT_SYX = Path(__file__).resolve().parents[2] / "patches" / "RitCh1.syx"


def split_sysex(data: bytes) -> list[bytes]:
    """Split a raw .syx byte stream into complete SysEx messages."""
    messages = []
    start = None
    for i, byte in enumerate(data):
        if byte == 0xF0:
            start = i
        elif byte == 0xF7 and start is not None:
            messages.append(data[start:i + 1])
            start = None
    return messages


def main() -> None:
    path = Path(sys.argv[1]) if len(sys.argv) > 1 else DEFAULT_SYX
    if not path.exists():
        sys.exit(f"SysEx file not found: {path}")

    synth = Dexed(max_notes=8, sample_rate=SAMPLE_RATE)
    synth.render(CHUNK)  # consume the pending voice refresh

    # 1) + 2) every message of the file goes through the dispatcher:
    #    a 1-voice bulk dump (VCED, 163 bytes) loads directly (status
    #    100). A 32-voice bank dump (4104 bytes) is remembered here and
    #    handled with get_bank_voice() below
    voice_name = None
    bank_message = None
    for message in split_sysex(path.read_bytes()):
        if (len(message) == 4104 and message[1] == 0x43
                and (message[3] & 0x7F) == 0x09):
            bank_message = message
            continue
        synth.process_midi(message)
        if synth.get_last_sysex_status() == 100:  # a voice bulk dump
            voice_name = bytes(synth.get_voice_data()[145:155]).decode("latin1").rstrip()
            print(f"loaded voice '{voice_name}' from {path.name} (status 100)")

    # 3) no direct VCED in the file? extract the first bank voice
    #    (get_bank_voice validates the 4104-byte dump itself) and load
    #    it through the dispatcher as a constructed 1-voice bulk dump
    if voice_name is None:
        if bank_message is None:
            sys.exit(f"no DX7 voice or bank dump found in {path}")
        packed = synth.get_bank_voice(bank_message, 0)  # 128 packed bytes
        synth.process_midi(pack_voice_dump(packed))
        if synth.get_last_sysex_status() != 100:
            sys.exit(f"bank voice rejected, status {synth.get_last_sysex_status()}")
        voice_name = voice_name_of(packed)
        print(f"loaded voice '{voice_name}' from the bank (status 100)")

    # 4) play a C major chord on the loaded voice and save it
    synth.render(CHUNK)  # consume the voice refresh before the first key
    chord = (48, 60, 64, 67)  # C2 + C3 major
    for note in chord:
        synth.keydown(note, 100)
    audio = synth.render_seconds(2.0)
    for note in chord:
        synth.keyup(note)
    tail = synth.render_seconds(1.0)

    out = Path("sysexdump_chord.wav")
    synth.save_wav(np.concatenate([audio, tail]), out)
    print(f"chord on '{voice_name}' rendered to {out} "
          f"({(len(audio) + len(tail)) / SAMPLE_RATE:.1f} s)")


if __name__ == "__main__":
    main()
