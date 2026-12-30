# DX7 / TX81Z Data Formats

This document explains the data formats that flow through Synth_Dexed:
how a DX7 voice is stored, how it travels over MIDI (SysEx), what the
abbreviations mean, and how the Synth_Dexed extension (SDEX) fits into
the picture. It complements the [API reference](API.md) — after reading
this you should be able to read a `.syx` file byte by byte.

---

## Table of contents

1. [The three shapes of a voice](#the-three-shapes-of-a-voice)
2. [SysEx message anatomy](#sysex-message-anatomy)
3. [Format overview table](#format-overview-table)
4. [VCED — 1-voice bulk dump (unpacked, 155 bytes)](#vced)
5. [VMEM / VBD — packed voices (128 bytes)](#vmem--vbd)
6. [Parameter change (7 bytes)](#parameter-change)
7. [Dump request (5 bytes)](#dump-request)
8. [SDEX — Synth_Dexed extension (format 0x7d)](#sdex)
   - [SDEX function parameters](#sdex-function-parameters)
9. [Rejected formats (DX7II and TX81Z-specific)](#rejected-formats)
10. [File formats (.syx)](#file-formats-syx)
11. [Checksum rules](#checksum-rules)
12. [Format conversions in Synth_Dexed](#format-conversions-in-synth_dexed)

---

## The three shapes of a voice

A single DX7 voice exists in three shapes, and almost every confusion
around DX7 files comes from mixing them up:

| Shape | Size | Where it lives | Packed? |
|-------|------|----------------|---------|
| **Unpacked (VCED layout)** | 155 bytes | SysEx 1-voice dump, the edit buffer, Synth_Dexed's internal `data[0..154]` | no — every parameter is a full byte |
| **Packed (VMEM layout)** | 128 bytes | hardware voice memory, 32-voice bank dumps, `.syx` bank files | yes — small parameters share bytes (bit fields) |
| **Internal (Synth_Dexed)** | 156 bytes | `Dexed::data[]`, `getVoiceData()` / `get_voice_data()` | no — VCED layout **plus** the operator enable byte at index 155 |

The internal shape is the unpacked layout with one extra byte:
`data[155]` holds the operator on/off mask (6 bit, one bit per
operator). The original DX7 has no operator on/off — that byte never
fits into a VCED dump and therefore travels in the SDEX extension
block (see below).

### The unpacked layout (155 bytes)

| Offset | Size | Content |
|--------|------|---------|
| 0–125 | 6 × 21 | operators **6, 5, 4, 3, 2, 1** (OP6 first!) — 21 bytes each: EG rates 1–4, EG levels 1–4, level scaling break point/left depth/right depth (0–99), left/right curve (0–3), rate scaling (0–7), amp mod sens (0–3), key velocity sens (0–7), output level (0–99), osc mode (0/1), freq coarse (0–31), freq fine (0–99), detune (0–14, 7 = center) |
| 126–133 | 8 | pitch EG rates 1–4, levels 1–4 |
| 134 | 1 | algorithm (0–31) |
| 135 | 1 | feedback (0–7) |
| 136 | 1 | oscillator key sync (0/1) |
| 137–140 | 4 | LFO speed, delay, pitch mod depth, amp mod depth (0–99) |
| 141 | 1 | LFO key sync (0/1) |
| 142 | 1 | LFO waveform (0–5) |
| 143 | 1 | LFO pitch mod sensitivity (0–7) |
| 144 | 1 | transpose (0–48, 24 = center) |
| 145–154 | 10 | voice name (ASCII, space padded) |

### The packed layout (128 bytes)

The VMEM format squeezes the same data into 128 bytes by combining
parameters into bit fields. The most relevant packed bytes (per
operator, 17 bytes each):

| Packed byte | Content |
|-------------|---------|
| 0–10 | EG rates/levels + level scaling (identical to unpacked) |
| 11 | bits 1–0 left curve, bits 3–2 right curve |
| 12 | bits 6–3 detune, bits 2–0 rate scaling |
| 13 | bits 4–2 key velocity sens, bits 1–0 amp mod sens |
| 14 | output level |
| 15 | bits 6–1 freq coarse, bit 0 osc mode |
| 16 | freq fine |

Common block: bytes 102–109 pitch EG, byte 110 algorithm (bits 4–0),
byte 111 osc sync (bit 3) + feedback (bits 2–0), bytes 112–115 LFO,
byte 116 LFO PMS (bits 6–4) + waveform (bits 3–1) + sync (bit 0),
byte 117 transpose, bytes 118–127 voice name.

Synth_Dexed converts both ways: `decodeVoice()` (packed → internal),
`encodeVoice()` / `pack_voice()` (internal → packed), and in Python
`unpack_voice()` (packed → 155-byte VCED).

---

## SysEx message anatomy

Every Yamaha DX7-family SysEx message follows the same skeleton:

```
F0  43  <sub-status|device>  <format>  <byte count MSB> <byte count LSB>  [data...]  <checksum>  F7
```

| Byte | Meaning |
|------|---------|
| `F0` | SysEx start |
| `43` | Yamaha manufacturer ID |
| byte 2 | high nibble = **sub-status** (0 = bulk dump, 1 = parameter change, 2 = dump request), low nibble = **device number** (0–15). Example: `0x10` = parameter change, device 0; `0x2D` = dump request, device 13 |
| byte 3 | **format ID** (what kind of data): `0x00` VCED, `0x09` VMEM bank, `0x7d` SDEX, ... |
| bytes 4–5 | data byte count as two 7-bit values: `count = (MSB << 7) | LSB` (does **not** include the checksum). Examples: 155 = `01 1B`, 4096 = `20 00` |
| data | the payload, every byte ≤ 0x7f (7-bit) |
| checksum | Yamaha checksum, see [Checksum rules](#checksum-rules) |
| `F7` | SysEx end (EOX) |

The sub-status byte determines *how* the message is meant; the format
ID determines *what* the payload is. Both matter: a 7-byte bulk message
is just as malformed as a parameter change with a bulk sub-status.

---

## Format overview table

| Format ID | Name | Sub-status | Data size | Total size | Content | Synth_Dexed |
|-----------|------|------------|-----------|------------|---------|-------------|
| `0x00` | **VCED** (Voice Edit buffer Data) | 0 (bulk) | 155 | **163** | one voice, **unpacked**, the edit buffer | loaded immediately (status 100); sent by `getVoiceSysex()` |
| `0x09` | **VBD/VMEM** (Voice Bulk Data) | 0 (bulk) | 4096 = 32 × 128 | **4104** | 32 voices, **packed** — the bank | validated (status 200, payload via `getBankDump()`); built by `getBankSysex()`; single voices extracted by `getBankVoice()` |
| `0x1n` group 0 | voice parameter change | 1 | 3 | 7 | one voice parameter number + value | applied (status 300+param) |
| `0x1n` group 2 | function parameter change | 1 | 3 | 7 | one controller/function parameter (64–77) + value | applied (status 64..77) |
| `0x1n` group 3 | SDEX function parameter change | 1 | 3 | 7 | one Synth_Dexed engine setting + value | applied (status 700+param) |
| `0x2n` | dump request | 2 | 1 | 5 | the requested format ID (`0x00` = VCED, `0x7d` = function state) | status 500 / 501, answered with `getVoiceSysex()` / `getFunctionStateSysex()` |
| `0x7d` type 1/2 | **SDEX** voice extension | 0 (bulk) | 3 / 8 | **11 / 16** | private per-voice extras (operator enable, v2: + TX81Z waveforms) | applied (status 600); built by `getVoiceExtraSysex()` (v2) |
| `0x7d` type 3 | SDEX custom wave upload | 0 (bulk) | 1282 | **1290** | one 256-point Q30 custom waveform table | applied (status 610) |
| `0x7d` type 4 | SDEX function state | 0 (bulk) | 72 | **80** | all SDEX function parameters as (param, value) pairs | applied (status 620); built by `getFunctionStateSysex()` |
| `0x05` / `0x06` / `0x19` / `0x7e` | ACED / AMEM / performance / PMEM | — | — | — | **DX7II-only** | rejected (status -13) |

---

## VCED

**VCED = Voice Edit buffer Data** — the 1-voice bulk dump in unpacked
form. It is the *edit buffer* exchange format: what a librarian
fetches when it asks a DX7 "send me the voice you are playing", and
what an editor changes byte by byte.

```
F0 43 0n 00 01 1B  <155 unpacked voice bytes>  <checksum>  F7
```

- byte count `01 1B` = 155 — this is how you recognize it
- Synth_Dexed: loaded immediately on reception (status 100), built by
  `getVoiceSysex()` / `get_voice_sysex()`
- **Limit:** 155 bytes — the operator enable byte does not fit (the
  DX7 does not have one). That is what SDEX is for.
- Do not confuse: "VCED" is often (mis)used as a catch-all term for
  DX7 SysEx. Strictly it is only the 1-voice unpacked dump; the 4104
  byte bank dump is **VBD/VMEM**.

---

## VMEM / VBD

**VMEM = voice memory** — the packed 128-byte voice storage format.
**VBD = Voice Bulk Data** — the SysEx message carrying 32 of them (the
bank dump; the TX81Z calls the same message a "bank dump" too):

```
F0 43 0n 09 20 00  <32 × 128 packed voices>  <checksum>  F7
```

- byte count `20 00` = 4096
- voice *k* lives at payload offset `k × 128`
- This is the format of every `.syx` bank file on the internet and the
  format on DX7 ROM cartridges.
- Synth_Dexed: validated on reception (status 200) — the engine has no
  bank memory, but `hasBankDump()`/`getBankDump()` expose the payload
  (e.g. for SD/EEPROM storage). `getBankSysex()` builds such a message
  from 1..32 unpacked voices; `getBankVoice(dump, index)` picks a
  single 128-byte voice out of it (validating the whole dump first).

---

## Parameter change

The real-time variant of editing: change **one** parameter without
sending a whole voice. 7 bytes, no byte count, no checksum:

```
F0 43 1n gg pp vv F7
```

| Byte | Meaning |
|------|---------|
| `1n` | sub-status 1, device n |
| `gg` | group in bits 6–2 (0 = voice, 2 = function), bits 1–0 = high bits of the parameter number |
| `pp` | parameter number (low 7 bits) |
| `vv` | new value |

- **Voice parameters** (`gg` group 0): parameter numbers 0–155 match
  the unpacked VCED offsets (0–125 operators, 134 algorithm, ... 155 =
  operator enable). Status: 300 + parameter.
- **Function parameters** (`gg` group 2): numbers 64–77 are the DX7
  function settings — 64 master tune (50 = center), 65/66 pitch bend
  range/step, 67/68/69 portamento mode/glissando/time, 70/71 mod wheel
  range/assign, 72/73 foot, 74/75 breath, 76/77 after touch (assign
  bits: 1 = pitch, 2 = amp, 4 = EG bias). Status: the parameter number.
- **SDEX function parameters** (`gg` group 3, private): the Synth_Dexed
  engine settings that are not part of a voice — engine type, output
  stage, compressor, TX81Z waveforms, mono, unison, velocity scale,
  gain. Status: 700 + parameter. See [SDEX function
  parameters](#sdex-function-parameters) for the table.

---

## Dump request

Asks a device to send its data. 5 bytes, no checksum:

```
F0 43 2n ff F7
```

`ff` is the requested format ID. The original DX7 answers a request
for format `0x00` with the VCED dump of its current voice (this is how
librarians fetch patches). Synth_Dexed accepts two requests:

| `ff` | Answer | Status |
|------|--------|--------|
| `0x00` | the 1-voice (VCED) dump: the sketch sends `getVoiceSysex()` (+ `getVoiceExtraSysex()` right after it) | 500 |
| `0x7d` | the SDEX function state dump: the sketch sends `getFunctionStateSysex()` | 501 |

The requesting device number is remembered and echoed in the answer.
Requests for other formats are rejected (status -14; there is no bank
memory to dump).

---

## SDEX

**SDEX = Synth_Dexed Extension** — a *private* format (ID `0x7d`, not
used by Yamaha) that carries everything a DX7 voice dump cannot. A
real DX7 ignores unknown format IDs silently, so SDEX blocks can ride
along any DX7-compatible data stream without harming hardware.

Every SDEX block shares the same envelope:

```
F0 43 0n 7D <len_hi> <len_lo> <type> <payload...> <cs> F7
```

| Byte | Content |
|------|---------|
| `0n` | sub-status 0 (bulk dump), device n |
| `len_hi len_lo` | byte count of type + payload as a 14-bit MSB/LSB pair |
| `type` | **message type** — the first counted payload byte |
| `cs` | checksum over type + payload (see the [checksum rules](#checksum-rules)) |

A receiver that does not know the message type (or the byte count
does not match the type's layout) rejects the whole block cleanly
(status -15) without touching its state — so new message types can be
added any time. A checksum error is status -16.

### Message types

| Type | Name | Layout after the type byte | Status |
|------|------|------------------------------|--------|
| 1 | voice extension v1 | `<op_enable> <reserved>` (3 bytes counted) | 600 |
| 2 | voice extension v2 | `<op_enable> <wf OP6> <wf OP5> <wf OP4> <wf OP3> <wf OP2> <wf OP1>` (8 bytes counted) | 600 |
| 3 | custom wave upload | `<operator> <256 points x 5 bytes>` (1282 bytes counted) | 610 |
| 4 | function state | `<count> <count x (param, value)>` (2 + 2*count bytes counted) | 620 |

### Type 1 / 2: voice extension

The operator enable byte (bit 0..5 = OP1..OP6 — the `data[155]` of
the sender) is the only per-voice datum outside the 155-byte VCED
layout. **v2** additionally carries the TX81Z waveform of every
operator: the waveforms are instance-global state in Synth_Dexed
(they survive voice loads), so they travel with the voice bundle to
make it self-contained. Waveform numbers follow the [TX81Z shapes]
(#tx81z-operator-waveforms) (0–7, 8 = custom table); waveform 8
without an uploaded table falls back to 0 on the receiver, exactly
like the API.

Rules:

- Send the block **right after** the VCED dump of the same voice; it
  may also arrive before it — both the operator enable and (v2) the
  waveforms survive VCED loads, because a VCED load only copies 155
  bytes.
- On reception it is applied immediately (status 600).
- Receivers that only know v1 reject a v2 block with -15 (nothing is
  applied) — send a type-1 block to those (operator enable only).
- `getVoiceExtraSysex()` builds the v2 block (16 bytes).

### Type 3: custom wave upload

Uploads one 256-point custom waveform table for one operator — the
data path for waveform 8 (the parameter changes can only *select* it).

- `<operator>`: 0–5 in the data operator order (OP6..OP1, like the
  VCED parameters and the operator enable bits).
- Each point is the int32 Q30 table sample split into **5 little-endian
  7-bit groups**: `value = b0 | b1<<7 | b2<<14 | b3<<21 | b4<<28`
  (b4 carries the low 4 bits). 256 x 5 = 1280 bytes.
- Total message: 4 + 2 + 1282 + 2 = 1290 bytes (fits the standard
  `DEXED_MIDI_SYSEX_MAX` receive buffer).
- Applied immediately like `setCustomWave()` (which also selects
  waveform 8 for that operator). Status 610.

### Type 4: function state

A bulk read/write of **all** SDEX function parameters at once: the
answer to a [dump request](#dump-request) with format `0x7d` (status
501, built by `getFunctionStateSysex()`, 84 bytes) and itself a
receivable message (status 620).

- `<count>` pairs of `<param> <value>` in ascending parameter order
  (parameters 0–127 only — the dump cannot carry the group 3 address
  space beyond 127).
- On reception every pair is applied like a group 3 parameter change;
  one unknown parameter rejects the whole block (status -17, nothing
  is applied).
- The dump is byte-stable: feeding a built dump back into the same
  engine produces the identical message again.

### SDEX function parameters

The "group 3" parameter changes (`F0 43 1n gg pp vv F7` with group 3
in `gg`, see [parameter change](#parameter-change)) and the function
state dump address the same table — the Synth_Dexed engine settings
that are not part of a voice:

| Param | Function | Value range |
|-------|----------|-------------|
| 0 | engine type | 0 = MSFA, 1 = MKI, 2 = OPL (switching stops all notes, like the API) |
| 1 | output stage (DX7 voice DAC) | 0/1 |
| 2 | compressor | 0/1 |
| 3 | compressor pre-gain | 0–84 → 0.0–21.0 dB in 0.25 dB (default 10.5 dB = 42; the "disabled" pre-gain marker is API-only) |
| 4 | compressor threshold | 0–60 → 0 to −60 dBFS (default −20 dBFS = 20) |
| 5 | compressor ratio | 10–160 → 1.0–16.0, value × 10 (default 8:1 = 80) |
| 6 | compressor attack | 0–99 → 1–100 ms in 1 ms (default 5 ms = 4) |
| 7 | compressor release | 0–127 → 10–1280 ms in 10 ms (default 200 ms = 19) |
| 8 | compressor makeup gain | 0–84 → 0.0–21.0 dB in 0.25 dB |
| 10–15 | TX81Z waveform, data operator 0–5 (OP6..OP1) | 0–7, 8 = custom table (without a table: falls back to 0) |
| 16 | mono/poly mode | 0/1 |
| 17 | unison voice count | 1–16 (clamped to max notes; 0 = 1) |
| 18–33 | unison detune, slot 0–15 | 0–126 → −63…+63 cents (value − 63; the ±99 full API range is clamped here) |
| 34 | velocity scale | 0 = off, 1 = DX7, 2 = DX7II |
| 35 | gain | 0–127 → 0.00–1.27 (value / 100; default 1.00 = 100) |
| 36 | pitch bend range up | 0–12 semitones (default 0, set with `setPitchbendRange`) |
| 37 | pitch bend range down | 0–12 semitones (default 0, set with `setPitchbendRange`) |
| 38 | mono priority | 0 = lowest note, 1 = highest note (default), 2 = last pressed |

Rules:

- Values are **clamped** to the documented range (never rejected);
  unknown parameter numbers are rejected with status -17.
- The scales are chosen so every factory default round trips exactly
  (10.5 dB, −20 dBFS, 8:1, 5 ms, 200 ms, gain 1.0).
- Parameter numbers 9, 39+ are reserved; parameter addresses up to 511
  exist via the `gg` high bits, but only 0–38 are defined today and
  only 0–127 can travel in a function state dump.
- Python: the constants are exported as `SDEX_FUNC_*` from the
  `_synth_dexed` module (also reachable via the `Dexed` wrapper).

---

## Rejected formats

Everything DX7II- or TX81Z-specific is deliberately **not** supported
and rejected with an explicit status so hosts can diagnose it:

| Format | Name | Reason |
|--------|------|--------|
| `0x05` | ACED (DX7II additional voice data) | DX7II-only voice extensions |
| `0x06` | AMEM (DX7II packed additional voices) | DX7II-only |
| `0x19` | performance parameter / bank select | DX7II-only |
| `0x7e` | PMEM (DX7II performances) | DX7II-only |
| `0x04` / `0x07` | AVED / PVD1 (TX81Z additional voice / performance data) | not DX7-compatible data (unknown format → status -11) |

Consequence: a TX81Z "ALL" dump loads its **DX7-compatible** parts
(the 4104-byte bank, VCED dumps) — the 4-OP-specific extras are
ignored. This is why the TX81Z waveforms in Synth_Dexed are a global
setting instead of patch data.

---

## File formats (.syx)

A `.syx` file is nothing but the raw MIDI byte stream — SysEx
messages back to back. There is no container format; tools simply
concatenate messages. Conventions used with Synth_Dexed:

| File | Content |
|------|---------|
| `voice.syx` | one VCED dump (163 bytes); optionally followed by its SDEX extension (11 bytes) |
| `bank.syx` | one 4104-byte VBD/VMEM bank dump (32 packed voices) |
| chained dumps | several messages, e.g. a TX81Z "ALL" dump: system setup, performances, voices, bank — Synth_Dexed picks the DX7-compatible messages and ignores the rest |

Splitting a file into messages: scan for `F0 ... F7` pairs (see
`split_sysex()` in `python/examples/sysexdump_chord.py`). Loading:
feed each message through `process_midi()` — the dispatcher validates
length, format and checksum and reports via `getLastSysexStatus()`.

Storing received data: the validated 4096-byte bank payload
(`getBankDump()`) can be written to disk or SD/EEPROM as-is — it is
byte-identical to the middle of a `.syx` bank file (without header,
byte count, checksum and EOX; `pack_bank_dump()` wraps it back into a
full message).

---

## Checksum rules

All bulk formats (VCED, VMEM, SDEX) share the Yamaha checksum; the
7-byte parameter change and the 5-byte dump request have **no**
checksum:

```text
checksum = (-(sum of all data bytes)) & 0x7F
```

- only the **data bytes** count — not `F0`, not `43`, not the
  sub-status, not the byte count, not the checksum itself
- verification: `(sum of data bytes + checksum) & 0x7F == 0`
- the byte count tells the receiver how many data bytes to sum

Example for a VCED dump: sum bytes 6..160 (the 155 voice bytes),
negate, mask to 7 bit — the result sits at byte 161, followed by
`F7` at byte 162.

---

## Format conversions in Synth_Dexed

| From | To | C++ | Python |
|------|----|-----|--------|
| internal 156 | packed 128 | `encodeVoice()`, `pack_voice()`, `getBankSysex()` | `get_bank_sysex()` |
| packed 128 | internal 156 | `decodeVoice()` | `unpack_voice()` (→ 155) + op enable via SDEX |
| internal 156 | VCED message (163) | `getVoiceSysex()` | `get_voice_sysex()` |
| VCED message | internal voice | `processMidi()` (status 100) | `process_midi()` |
| bank message | one packed voice | `getBankVoice()` | `get_bank_voice()` |
| 1..32 internal voices | bank message (4104) | `getBankSysex()` | `get_bank_sysex()` |
| 32 packed voices | bank message (4104) | — | `pack_bank_dump()` |
| received bank message | 4096-byte payload | `getBankDump()` | `get_bank_dump()` |
| internal 156 | SDEX block (11) | `getVoiceExtraSysex()` | `get_voice_extra_sysex()` |
| any raw stream | validated messages | `checkSystemExclusive()` / `processMidi()` | `process_midi()` |

*Abbreviation cheat sheet: VCED = Voice Edit buffer Data (1 voice,
unpacked) · VMEM = voice memory (packed voice) · VBD = Voice Bulk Data
(32-voice bank message) · SDEX = Synth_Dexed Extension (private,
versioned) · ACED/AMEM/PMEM = the DX7II formats Synth_Dexed rejects.*
