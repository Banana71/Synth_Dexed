#!/usr/bin/env python3
"""Play the Synth_Dexed engine live from a MIDI keyboard (Linux).

The script opens a virtual ALSA MIDI port named "Synth_Dexed" (or
connects to an existing port with --port), renders into a sounddevice
output stream and maps incoming messages onto the synth API:

    note on / note off (velocity 0 = off)   keydown() / keyup()
    CC 1   mod wheel                        set_mod_wheel()
    CC 5   portamento time                  set_portamento_time()
    CC 64  sustain pedal                    set_sustain()
    CC 65  portamento on/off                set_portamento_mode()
    CC 120 / 123  panic / all notes off     panic() / notes_off()
    pitch bend                              set_pitchbend()
    channel aftertouch                      set_aftertouch()
    program change (needs --bank)           voice n of the bank (SysEx)
    Yamaha SysEx voice dump                 process_midi() loads it

Voice dumps and bank voices go through the central MIDI dispatcher
(process_midi), exactly like on hardware; the audio callback consumes
pending voice refreshes, so loads behave like on hardware (load voices
while no key is held).

Setup:

    pip install mido python-rtmidi          # ALSA MIDI backend
    python -m Synth_Dexed_Demo.play_midi_from_keyboard [--bank patches/RitCh1.syx]

Connect a keyboard to the virtual port, e.g. with
`aconnect <keyboard-client> <Synth_Dexed-client>` (or qjackctl).
"""

import argparse
import sys
from pathlib import Path

from synth_dexed import ENGINE_MKI, ENGINE_MSFA, ENGINE_OPL, Dexed
from Synth_Dexed_Demo.demo import get_bank, load_voice_sysex

ENGINES = {"MSFA": ENGINE_MSFA, "MKI": ENGINE_MKI, "OPL": ENGINE_OPL}


def control_change(dexed: Dexed, control: int, value: int) -> None:
    """Map a control change (the value setters alone do not refresh)."""
    if control == 1:  # mod wheel
        dexed.set_mod_wheel(value)
        dexed.refresh_controllers()
    elif control == 5:  # portamento time
        dexed.set_portamento_time(value)
    elif control == 64:  # sustain pedal
        dexed.set_sustain(value >= 64)
    elif control == 65:  # portamento on/off
        dexed.set_portamento_mode(value >= 64)
    elif control == 120:  # all sound off
        dexed.panic()
    elif control == 123:  # all notes off
        dexed.notes_off()


def handle_message(dexed: Dexed, msg, bank=None) -> None:
    """Dispatch one mido message to the synth."""
    if msg.type == "note_on":
        if msg.velocity > 0:
            dexed.keydown(msg.note, msg.velocity)
        else:
            dexed.keyup(msg.note)  # note on with velocity 0
    elif msg.type == "note_off":
        dexed.keyup(msg.note)
    elif msg.type == "control_change":
        control_change(dexed, msg.control, msg.value)
    elif msg.type == "pitchwheel":
        dexed.set_pitchbend(msg.pitch)  # mido: -8192..+8191
    elif msg.type == "aftertouch":
        dexed.set_aftertouch(msg.value)
        dexed.refresh_controllers()
    elif msg.type == "program_change" and bank:
        name = load_voice_sysex(dexed, bank[msg.program % len(bank)])
        print(f"  program {msg.program}: '{name}'")
    elif msg.type == "sysex":
        # the dispatcher expects the complete message (F0 .. F7);
        # mido hands out the data bytes in between only
        dexed.process_midi(bytes([0xF0]) + bytes(msg.data) + bytes([0xF7]))
        if dexed.get_last_sysex_status() == 100:  # 1-voice dump loaded
            name = bytes(dexed.get_voice_data()[145:155]).decode("latin1").rstrip()
            print(f"  sysex voice dump loaded: '{name}'")


def main() -> None:
    parser = argparse.ArgumentParser(
        description="Play Synth_Dexed live from a MIDI keyboard")
    parser.add_argument("--bank", type=Path, default=None,
                        help="32 voice .syx bank; program change then "
                             "selects a voice (default: patches/RitCh1.syx)")
    parser.add_argument("--no-bank", action="store_true",
                        help="start with the INIT VOICE, ignore program changes")
    parser.add_argument("--engine", choices=list(ENGINES), default="MKI")
    parser.add_argument("--port", default=None,
                        help="attach to this existing MIDI input port "
                             "(default: create a virtual 'Synth_Dexed' port)")
    parser.add_argument("--voices", type=int, default=8,
                        help="max polyphony (1..16, default: 8)")
    args = parser.parse_args()

    try:
        import mido
    except ImportError:
        sys.exit("mido is missing - install the MIDI backend:\n"
                 "    pip install mido python-rtmidi")

    dexed = Dexed(max_notes=max(1, min(args.voices, 16)), sample_rate=44100)
    dexed.set_engine_type(ENGINES[args.engine])
    print(f"Synth_Dexed MIDI player  (engine {args.engine}, "
          f"{dexed.get_max_notes()} voices, {dexed.sample_rate} Hz)")

    bank = None
    if args.bank and not args.no_bank:
        bank = get_bank(dexed, args.bank)  # validated via process_midi (200)
        name = load_voice_sysex(dexed, bank[0])
        print(f"bank '{args.bank}' loaded, program 0: '{name}'")

    try:
        if args.port:
            inport = mido.open_input(args.port)
            label = args.port
        else:
            inport = mido.open_input(virtual=True, name="Synth_Dexed")
            label = "'Synth_Dexed' (virtual)"
    except (OSError, ValueError, ModuleNotFoundError, ImportError) as exc:
        sys.exit(f"cannot open MIDI input: {exc}\n"
                 "    pip install mido python-rtmidi")

    print(f"listening on {label} - Ctrl+C to quit")
    dexed.start_stream(256)  # audio callback consumes pending refreshes
    try:
        for msg in inport:
            handle_message(dexed, msg, bank)
    except KeyboardInterrupt:
        print("\nbye")
    finally:
        inport.close()
        dexed.stop_stream()


if __name__ == "__main__":
    main()
