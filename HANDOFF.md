# Synth_Dexed — Konversations-Auszug / Handoff

**Datum:** 2026-12-18
**Zweck:** Kontext-Auszug der Agenten-Konversation, um die Arbeit an anderer Stelle fortzusetzen.
**Status:** Normalizer implementiert & getestet, aber die Nutzer-Feedback-Runde zu Artefakten ist OFFEN.

---

## 1. Projekt

Synth_Dexed — Arduino/Teensy-Bibliothek (Port der Dexed FM-Engine, Teensy 3.5/3.6/4.x + Audio Shield).
Dazu Python-Bindings (`python/synth_dexed/`, pybind11) für x86_64/Linux-Entwicklung, Tests und WAV-Rendering.
Repository: `/home/wirtz/src/Synth_Dexed` (Nutzer committet selbst; Agent committet NICHT).

## 2. Chronologie dieser Konversation (Kurzfassung)

1. `AGENTS.md` analysiert/ergänzt (später aktualisiert).
2. **Q24-Umstellung**: PluginFx + Compressor von float auf Integer-Q24 (`q24_math.h/.cpp`, LUTs via `tools/gen_q24_lut.py`) — **bereits committed**.
3. **PlatformIO-Projekt** am Repo-Root (`platformio.ini`, baut `examples/SimplePlay`, Envs teensy35/36/40/41) — **committed**.
4. **Python-Demo** `python/synth_dexed/demo.py` (`python -m synth_dexed.demo`, Optionen `-o`, `--play`, `--engine`, `--section`) — **committed**.
5. **Float-freier Audiopfad**: `Dexed::getSamples(int16_t*, uint16_t)` (kein `float*` mehr, `arm_fill_f32` entfernt), `PluginFx::process_i15()`, `Compressor::doCompression(int32_t*, len)` — **committed**.
6. **Normalizer** (DX7-„4-Bit-Compression" nach dronus-Anmerkung) — **UNCOMMITTED, aktueller Stand** (siehe §4).

## 3. Normalizer — Zweck (dronus-Zitat als Motivation)

> "The original DX7 has an additional discrete 4 bit DAC for volume adjustments [...] So it may turn out that Dexed's mangled 16bit output give a worse SNR than the original '12-bit' DX7 system (that is in fact a 16-times 12 bit mantissa 4 bit exponent floating point DAC)."

Ziel: 24-Bit-Auflösung der Engine bis zur Ausgangsstufe erhalten und jeden 64er-Block per
Zweierpotenz-Exponenten (Block-Floating-Point) so skalieren, dass der Peak in der oberen
Hälfte des int16-Bereichs landet. Reine Integer-Mathematik (nur Shifts in der aktuellen Version).

## 4. Aktueller, uncommittedter Stand

```
git status:
M  AGENTS.md                  (Normalizer + 2^19-PCM-Domäne dokumentiert)
M  keywords.txt               (setNormalizer/getNormalizer)
M  python/src/bindings.cpp    (set_normalizer/get_normalizer exponiert)
M  python/synth_dexed/demo.py (neue Sektion "normalizer": "normalizer A/B (off -> on)")
M  src/dexed.cpp              (Voice-Summe engine >> 9, Normalizer-Stufe, Ausgang (pcm+8)>>4)
M  src/dexed.h                (setNormalizer/getNormalizer, use_normalizer, normalizer-Member)
M  src/q24_math.h             (q24_from_pcm << 5 / q24_to_pcm >> 5, vorher << 9 / >> 9)
?? src/normalizer.h           (NEU — die Normalizer-Klasse)
?? IDEAS.md                   (vom Nutzer, nicht Teil dieser Arbeit)
?? python/synth_dexed/demo.wav (Demo-Output, untracked)
```

### 4.1 PCM-Domäne (zentral!)

- `Dexed::getSamples()` summiert die Voices als **`pcm[j] += audiobuf >> 9`**
  → volle 24-Bit-Engine-Range auf 2^19-Skala; der alte fixe Polyphonie-Kopfraum (>> 13)
  ist in die Ausgangsstufe gewandert.
- `q24_from_pcm` = `pcm << 5`, `q24_to_pcm` = `(x+16) >> 5` → FX/Compressor sehen
  q24 = ΣEngine>>4, identische q24-Werte wie vor der Rescale (Verhalten unverändert).
- Ausgang: Normalizer **OFF** → `int16 = sat16((pcm + 8) >> 4)` (Legacy fix >> 4).
  Normalizer **ON** → Block-Floating-Point-Exponent, danach `>> 4`.
- Normalizer-clamp: **±524287 / −524288** (= 2^19-Fenster, NICHT int16; das `>> 4` kommt danach).

### 4.2 `src/normalizer.h` — aktuelle Implementierung

```cpp
#define NORMALIZER_EXP_MIN      (-16)
#define NORMALIZER_EXP_MAX      19
#define NORMALIZER_RELEASE_HOLD 16   // +1 Exponentenschritt (6 dB) pro 16 Blöcken (~23 ms)
```

- Pro Block: Peak-Scan → `hb = floor(log2(peak))` → `target = clamp(18 - hb, EXP_MIN, EXP_MAX)`.
- Attack: `target < exponent` → exponent = target **sofort** (Feed-Forward aus dem Block-Peak,
  konstruktiv clip-frei, da `peak << exponent < 2^19`).
- Release: `target > exponent` → Hold-Zähler; nach 16 Blöcken exponent +1 (ein 6-dB-Schritt).
- Stille (peak == 0): Exponent gehalten, Ausgang bleibt still.
- Skalierung in-place: `exponent >= 0` → `s << exponent`; sonst signsymmetrisch gerundet `>> k`.
- Per-Sample-Kosten: nur Shifts (keine Multiplikation, kein LUT, kein Float).

### 4.3 Signatur/Reihenfolge in `Dexed::getSamples(int16_t* buffer, uint16_t n_samples)`

```cpp
// je 64er-Block:
pcm[j] += audiobuf.get()[j] >> 9;      // Voice-Summe (2^19-Domäne)
fx.process_i15(pcm, block);            // PluginFx (Integer-Q24 intern)
#ifndef TEENSYDUINO
if (use_compressor) compressor->doCompression(pcm, block);
#endif
if (use_normalizer) normalizer.process(pcm, block);  // letzte Stufe (kein IIR danach)
int16 = sat16((pcm + 8) >> 4);
```

- `use_normalizer` default **false**. `_N_` = 64; Teensy-AudioBlock = 128.
- Bindings: `set_normalizer(bool)` / `get_normalizer()` exponiert (PyDexed-Wrapper delegiert via `__getattr__`).

### 4.4 Demo-Sektion

`sec_normalizer()` in `python/synth_dexed/demo.py`: FmPiano-Phrase (8 Noten, vel 40),
bei t=2.3 s `dexed.set_normalizer(True)`, registriert in `SECTION_ORDER` **und** im
Dispatch in `build_program()` (beide nötig!). `sec_controllers()` setzt den Normalizer
am Anfang zurück auf False (Sektionsunabhängigkeit).

## 5. Verifikation (Stand vor der Artefakt-Rückmeldung — alle bestanden)

| Test | Ergebnis |
|---|---|
| A/B gegen HEAD (ref-Build, Kompressor AUS) | **max ±1 LSB**, 211/7680 Samples abweichend (Rescale-Rundung) |
| A/B mit Kompressor AN | bis 37 LSB im Release-Übergang — nichtlinearer Kompressor-Gainverlauf amplifiziert sub-LSB-Eingangsdifferenzen (Attack/Release-Verzweigung, ~0.16 % Gain-Wiggle). Kein Skalierungsfehler (wäre auch ohne Kompressor sichtbar); Unit-Äquivalenz bei identischem Input war bereits ±1 LSB belegt |
| C++ Unit-Tests + E2E (`normalizer_test.cpp`) | ALL PASSED |
| venv-Bindings (frisches .so installiert) | ALL PASSED: Mono-Peak OFF 8943 (−11.3 dBFS) → ON 30500 (−0.6 dBFS); 16 Voices Peak 32170, **0 Clips** |
| `pio run -e teensy41` | SUCCESS (FLASH code 45216) |
| Demo `--section normalizer` | leise vel-40-Phrase: OFF ~2500–8600 → ON ~28000–29500, 0 Clips, Tail 4.6–5.0 s konstant 14747 (!) |

## 6. ⚠️ OFFENES PROBLEM: „starke Artefakte und knacken" in „normalizer A/B (off -> on)"

Nutzer-Rückmeldung nach dem Anhören der Demo-Sektion. Analyse (noch NICHT gefixt):

### 6.1 Ursache 1 (HAUPT): Release-Schritte knacken
Der Exponent steigt um +1 Schritt (**2× Gain**) alle 16 Blöcke (~23 ms) und wird **sofort
an einer Blockgrenze** angewendet. Bei ausklingenden Noten landet jeder 2×-Sprung mitten in
der Wellenform → **Klick alle ~23 ms**. Demo: Notenschweif ~0.45 s ≈ 310 Blöcke → ~13
Release-Schritte pro Note → ~13 Klicks pro Note. Das ist das Haupt-Knacken.

### 6.2 Ursache 2: Attack-Schritte
Instant-Attack ist clip-sicher, aber der Gain-Faktor-2-Abfall zwischen Adjacent-Samples am
Blockrand erzeugt eine Diskontinuität bis zur lokalen Amplitude → Klick, wenn der Rand auf
einem großen Sample liegt (z. B. wenn ein Dauersignal-Peak eine 2er-Potenz-Grenze driftet,
oder bei Onsets).

### 6.3 Ursache 3: Tail-Pumping / Rauschanhebung
`EXP_MAX = 19` hebt ausklingende Schweife (und Engine-Rauschfloor) an: Demo-Tail hielt
~0.4 s lang konstant 14747 (−7 dBFS) nach Keyup, weil der Exponent den Decay kompensierte.
Mono braucht real nur **+1…+2 Schritte**; 16 Voices ±0. EXP_MAX 19 ist viel zu großzügig
→ hebelt Rauschen hoch. Empfehlung: EXP_MAX auf ~**+3…+4** senken.

## 7. Lösungsentwürfe (Analyse abgeschlossen, Umsetzung offen)

### Option A — Log-Domänen-Slew (Exponent Q8 + Fraktions-LUT)
- Exponent als Q8-Integer führen (`256` = 1 Schritt); pro Sample `e = exp_q8>>8`,
  `f = exp_q8 & 255`; Gain = `2^(f/256)` aus 256-Entry-LUT (Q24, 1.0–2.0, 1 KB Flash;
  Werte via `int(2**(24 + f/256) + 0.5)` generierbar).
- Slew-Rate: Attack schnell, Release langsam (z. B. 6 dB / 370 ms ≈ 0.25 Q8/Sample →
  +1 Q8 alle 4 Samples).
- Problem: schneller Attack-Slew verliert die Clip-Garantie des Instant-Attack
  (heftige Transienten clippen kurz → Clamp greift).

### Option B — Linearer Q24-Gain-Einpole (einfachste glatte Lösung)
- Achtung: linearer Gain `2^(24+e)` passt nur in int32, wenn **EXP_MAX ≤ +4** (2^28).
  → koppelt mit der EXP_MAX-Absenkung aus §6.3.
- Pro Sample (nur Shifts!): `delta = target - gain;`
  Attack: `gain -= (-delta) >> 4` (TC ~16 Samples), Release: `gain += delta >> 12`
  (TC ~4096 Samples ≈ 93 ms; Stall unter delta<4096 ist irrelevant, <0.02 %).
- Output: `o = (int32_t)(((int64_t)pcm * gain) >> 24)` (signsymmetrisch runden),
  clamp ±524287.
- Risiko: Attack-TC 16 Samples → bei heftigen Block-zu-Block-Peak-Sprüngen (4–8×, percussive
  Onsets) kurz Clipping (~1 ms, vom Transienten maskiert, Clamp als Rückschutz).

### Option C — Ein-Block-Lookahead mit asymmetrischen Seam-Ramps (korrekteste Lösung)
- 64×int32-Ringpuffer (256 B RAM) für den ROHEN vorherigen Block; Latenz +1 Block (1.45 ms, irrelevant).
- **Attack (g_new < g_old):** Ramp NACH UNTEN über das ENDE des alten Blocks
  (sicher: alter Block passt unter g_old, Ramp verringert nur), neuer Block komplett bei g_new.
- **Release (g_new > g_old):** Ramp NACH OBEN über den ANFANG des neuen Blocks
  (sicher: gain(t) ≤ g_new ≤ W/peak_new → out ≤ W), alter Block unverändert bei g_old.
- Ergebnis: **klickfrei UND clip-frei** mit klarer Beweisstruktur.
- Clip-Sicherheitsargumente (wichtig, nicht verkehrt herum!):
  - NIEMALS über das Ende des alten (lauten) Blocks hoch-rampen
    (out ≤ peak_old · g_new mit g_new bis W/peak_new → Overflow).
  - Nie über den Anfang des neuen Blocks ab-rampen unter dessen Zielgain hinaus
    (out ≤ peak_new · g_old kann W überschreiten, wenn Peak gesprungen ist).

### Empfehlung
Option B zuerst umsetzen (kleinste Änderung, beseitigt §6.1/6.2, koppelt mit EXP_MAX=+4
gegen §6.3), auf dem Teensy anhören; falls die Attack-Transienten hörbar clippen → Option C.
Beide Varianten: Stille-Schutz beibehalten (peak == 0 → Target NICHT neu rechnen, Gain/G exponent halten).

## 8. Nächste Schritte (konkret)

1. `src/normalizer.h`: Slew-Implementierung (Option B) + `NORMALIZER_EXP_MAX` 19 → 4
   (+ ggf. `reset()` anpassen: gain/target statt exponent/hold).
2. Unit-Tests anpassen: exponent/hold-API entfällt bzw. ändert sich; neue Tests:
   kein Klick = max. Gain-Änderung zwischen Adjacent-Samples begrenzt (z. B. ≤ 1 %),
   weiterhin clip-frei bei 16 Voices, Mono-Lift bleibt.
3. A/B-Harness erneut fahren (Setup siehe §9.2) — Erwartung: ohne Kompressor ±1 LSB bleibt
   nur bei OFF-Pfad; ON-Pfad ist jetzt absichtlich anders (glatter) → A/B nur für OFF-Pfad
   gegen HEAD, ON-Pfad per Unit-Tests.
4. venv-.so neu bauen + installieren (Backup!), venv-Test fahren.
5. Demo `--section normalizer` neu rendern und VON HAND anhören (Nutzer entscheidet).
6. `pio run -e teensy41`.
7. AGENTS.md-Absatz zum Normalizer ggf. um Slew-Verhalten ergänzen.
8. `.piotest/` aufräumen, Summary (Deutsch), NICHT committen.

## 9. Wichtige Fakten, Kommandos, Stolperfallen

### 9.1 Umgebung
- pio: `cd /home/wirtz/src/Synth_Dexed && ~/.platformio/penv/bin/pio run -e teensy41`
- venv: `~/.venv/bin/python` (Python 3.14); Paket ist **editable install** →
  `import synth_dexed` lädt `python/synth_dexed/` aus dem Source-Tree, die `.so` liegt in
  `~/.venv/lib/python3.14/site-packages/synth_dexed/`.
- sounddevice importierbar, aber PortAudio-Systemlib fehlt → imports im Demo optional gelöst;
  Playback per `--play` gibt einen Hinweis statt Absturz.
- pybind11-Header (v3.0.3): `/home/wirtz/tmp/wirtz.O/.local/lib/python3.13/site-packages/pybind11/include`
- numpy-Include: `~/.venv/bin/python -c "import numpy; print(numpy.get_include())"`
- Python-Header: `/usr/include/python3.14`

### 9.2 .so-Build (manuell, ~15 Quellen)
```sh
PYB=/home/wirtz/tmp/wirtz.O/.local/lib/python3.13/site-packages/pybind11/include
NINC=$(~/.venv/bin/python -c "import numpy; print(numpy.get_include())")
g++ -O2 -shared -std=c++17 -fPIC -I/usr/include/python3.14 -I$PYB -I$NINC \
  -I src -I python/include/stubs -UTEENSYDUINO \
  python/src/bindings.cpp \
  src/{dexed,dx7note,env,exp2,fm_core,fm_op_kernel,freqlut,lfo,pitchenv,PluginFx,porta,q24_math,sin,EngineMsfa,EngineMkI,EngineOpl}.cpp \
  -o <neues .so>
# VOR dem Überschreiben im venv: bestehende .so nach .so.bakN kopieren!
```
Stand: `...so.bak` (13:17) und `...so.bak2` (vor Normalizer) existieren im venv-Paketordner.

### 9.3 Host-Tests / A/B-Harness (Muster)
- Flags: `-O2 -w -I <tree> -I src -I python/include/stubs -UTEENSYDUINO`, ASAN:
  `-fsanitize=address` + `export ASAN_OPTIONS=detect_leaks=0` (LSan bricht sonst unter ptrace ab).
- A/B: ref-Tree mit **HEAD-Versionen** von `dexed.cpp/h, compressor.h, PluginFx.cpp/h` +
  **HEAD-`q24_math.h`** (!!) — die ref-Builds brauchen die HEAD-Shifts (<< 9/>> 9), weil
  HEAD-dexed.cpp `>> 13` summiert; mischt man aktuelle q24_math.h (<< 5) in den ref-Build,
  sind die q24-Werte 16× zu klein.
- Gemeinsame Quellen (14): dx7note, env, exp2, fm_core, fm_op_kernel, freqlut, lfo,
  pitchenv, porta, q24_math, sin, EngineMsfa, EngineMkI, EngineOpl.
  Plus dexed.cpp + PluginFx.cpp aus dem jeweiligen Tree.
- Include-Reihenfolge ref: `-I .piotest/ref` VOR `-I src`.
- Test-Voice (FmPiano, 156 B, endet auf 0x3F):
```c
static uint8_t fmpiano_sysex[156] = {
  95, 29, 20, 50, 99, 95, 00, 00, 41, 00, 19, 00, 00, 03, 00, 06, 79, 00, 01, 00, 14,
  95, 20, 20, 50, 99, 95, 00, 00, 00, 00, 00, 00, 00, 03, 00, 00, 99, 00, 01, 00, 00,
  95, 29, 20, 50, 99, 95, 00, 00, 00, 00, 00, 00, 00, 03, 00, 06, 89, 00, 01, 00, 07,
  95, 20, 20, 50, 99, 95, 00, 00, 00, 00, 00, 00, 00, 03, 00, 02, 99, 00, 01, 00, 07,
  95, 50, 35, 78, 99, 75, 00, 00, 00, 00, 00, 00, 00, 03, 00, 07, 58, 00, 14, 00, 07,
  96, 25, 25, 67, 99, 75, 00, 00, 00, 00, 00, 00, 00, 03, 00, 02, 99, 00, 01, 00, 10,
  94, 67, 95, 60, 50, 50, 50, 50,
  04, 06, 00,
  34, 33, 00, 00, 00, 04,
  03, 24,
  70, 77, 45, 80, 73, 65, 78, 79, 00, 00,
  0x3F
};
```

### 9.4 Stolperfallen (gesammelt)
- **Float-Messfehler:** `render()` liefert **float32 (−1.0…1.0)**; Peaks mit
  `abs(int(v))` messen → truncatet jeden Wert in (−1,1) auf 0 (falsche „Stille"-Diagnose!).
  Korrekt: `max(abs(float(v))) * 32768` oder `np.max(np.abs(audio))`.
- Engine-Quirk: nach `load_voice()` / `load_init_voice()` / `refresh_voice()` **einmal
  `render()` bevor der erste `keydown()`** (pending refresh resettet laufende Voices auf
  EG-Segment 2 → Attack tot). Muster: `prepare_voice()` im Demo.
- `getSamples` muss `block` auf `_N_` clampen (OOB-Fix), keydown nutzt `voices[note]`.
- `keydown` braucht velocity > 0 (0 = keyup).
- Demo-`build_program()`: neue Sektion BOTH in `SECTION_ORDER` UND im `want()`-Dispatch eintragen.
- PlatformIO: `lib_extra_dirs` gehört in `[env]` (nicht `[platformio]`); LDF ignoriert quoted
  includes → `<synth_dexed.h>` in Beispielen; `-DTEENSYDUINO` NICHT selbst setzen
  (Platform redefiniert → warning-Spam).
- Normalizer in-place: Downshift rundet leise Signale auf 0 → Unit-Tests müssen pcm pro
  Block neu befüllen. Clamp im Normalizer ist ±524287 (PCM-Fenster), NICHT int16.
- `/tmp` wird zwischen Terminal-Calls geleert → Build-Artefakte ins Projektverzeichnis.
- Bindings exponieren NICHT: set_compressor_pre_gain_dB/makeup (nur set_compressor bool).
- old „16-bit-grid"-Check (Float-Output auf 2^-19-Grid) schlägt jetzt by design fehl —
  nicht als Regression werten.

## 10. Referenz-Ergebnisse des aktuellen Stands (für Regression-Vergleiche)

- Mono (FmPiano, note 60, vel 100): OFF-Peak 8943 (−11.3 dBFS) → ON-Peak ~30500 (−0.6 dBFS).
- 16 Voices (C2–E7 chord, vel 127): ON-Peak 32170, 0 Clips.
- Demo-Sektion (vel 40): OFF 2500–8600 → ON 28000–29500; Tail nach Keyup konstant 14747
  (dieses konstante Tail-Level IST Teil des gemeldeten Artefakt-Problems, siehe §6.3).
