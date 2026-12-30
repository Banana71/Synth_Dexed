#!/usr/bin/env python3
"""Load a voice via SysEx and store it as a Synth_Dexed bundle.

A plain DX7 VCED dump carries only 155 bytes - the operator enable
byte (data[155]) is not part of it. Synth_Dexed ships it in a versioned
extension block (SDEX, format 0x7d) that is appended right after the
VCED message; a real DX7 ignores that block silently.

This example:

1. loads one voice from a .syx file (direct VCED dump, or extracted
   from a 32-voice bank dump via get_bank_voice)
2. builds the DX7-compatible VCED dump of the loaded voice
   (get_voice_sysex) plus its SDEX extension (get_voice_extra_sysex)
3. writes both messages to a .syx file - the canonical, hardware
   compatible storage format
4. verifies the round trip: a fresh synth loads the bundle and ends up
   with the identical 156-byte voice

Run it from the repository root (or after `pip install -e python[dev]`):

    python examples/sdex_store.py
    python examples/sdex_store.py patches/RitCh1.syx
"""

import sys
from pathlib import Path

from Synth_Dexed_Demo import Dexed
from Synth_Dexed_Demo.demo import pack_voice_dump
from Synth_Dexed_Demo.demo import voice_name as voice_name_of

SAMPLE_RATE = 44100
CHUNK = 128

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


def load_first_voice(synth: Dexed, path: Path) -> str:
    """Feed a .syx file through the dispatcher, return the voice name.

    Handles both container forms: a direct 1-voice bulk dump (VCED,
    status 100) and a 32-voice bank dump, whose first voice is
    extracted with get_bank_voice() (validated 128-byte packed format)
    and then loaded through the dispatcher as a constructed VCED."""
    voice_name = None
    bank_message = None
    for message in split_sysex(path.read_bytes()):
        if (len(message) == 4104 and message[1] == 0x43
                and (message[3] & 0x7F) == 0x09):
            bank_message = message
            continue
        synth.process_midi(message)
        if synth.get_last_sysex_status() == 100:  # VCED loaded
            voice_name = bytes(synth.get_voice_data()[145:155]).decode("latin1").rstrip()
    if voice_name is None:
        if bank_message is None:
            sys.exit(f"no DX7 voice or bank dump found in {path}")
        packed = synth.get_bank_voice(bank_message, 0)  # 128 packed bytes
        synth.process_midi(pack_voice_dump(packed))
        if synth.get_last_sysex_status() != 100:
            sys.exit(f"bank voice rejected, status {synth.get_last_sysex_status()}")
        voice_name = voice_name_of(packed)
    return voice_name


def main() -> None:
    path = Path(sys.argv[1]) if len(sys.argv) > 1 else DEFAULT_SYX
    if not path.exists():
        sys.exit(f"SysEx file not found: {path}")

    # 1) load a voice through the central MIDI dispatcher
    synth = Dexed(max_notes=8, sample_rate=SAMPLE_RATE)
    synth.render(CHUNK)
    voice_name = load_first_voice(synth, path)
    print(f"loaded voice '{voice_name}' from {path.name}")

    # tweak the operator enable byte so the SDEX block carries a
    # non-default value (e.g. only OP1 + OP3 on: 0b0101 = 0x05)
    synth.set_voice_data_element(155, 0x05)

    # 2) build the storage bundle: DX7-compatible VCED + SDEX extension
    vced = synth.get_voice_sysex()          # 163 bytes, loads on a DX7
    extra = synth.get_voice_extra_sysex()   # 11 bytes, DX7 ignores it

    # 3) write both messages to a .syx file (a chained multi-message
    #    file, exactly like the TX81Z writes its "ALL" dumps)
    out = Path("sdex_bundle.syx")
    out.write_bytes(vced + extra)
    print(f"stored '{voice_name}' as {out} "
          f"(VCED {len(vced)} bytes + SDEX {len(extra)} bytes, "
          f"op enable 0x{synth.get_voice_data()[155]:02x})")

    # 4) verify the round trip on a fresh synth
    other = Dexed(max_notes=8, sample_rate=SAMPLE_RATE)
    other.render(CHUNK)
    other.process_midi(out.read_bytes())
    status = other.get_last_sysex_status()
    if status != 600:  # the last message (SDEX block) must be applied
        sys.exit(f"round trip failed, last status {status}")
    if bytes(other.get_voice_data()) != bytes(synth.get_voice_data()):
        sys.exit("round trip failed, voice differs")
    print(f"round trip ok: identical 156-byte voice, "
          f"VCED status 100, SDEX status {status}")


if __name__ == "__main__":
    main()
