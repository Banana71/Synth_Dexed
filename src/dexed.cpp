/*
   MicroDexed

   MicroDexed is a port of the Dexed sound engine
   (https://github.com/asb2m10/dexed) for the Teensy-3.5/3.6/4.x with audio shield.
   Dexed ist heavily based on https://github.com/google/music-synthesizer-for-android

   (c)2018-2021 H. Wirtz <wirtz@parasitstudio.de>

   This program is free software; you can redistribute it and/or modify
   it under the terms of the GNU General Public License as published by
   the Free Software Foundation; either version 3 of the License, or
   (at your option) any later version.

   This program is distributed in the hope that it will be useful,
   but WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
   GNU General Public License for more details.

   You should have received a copy of the GNU General Public License
   along with this program; if not, write to the Free Software Foundation,
   Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301  USA

*/
#include <limits.h>
#include <cstdlib>
#include <stdint.h>
#include <unistd.h>
#if defined(TEENSYDUINO) || !defined(ARDUINO)
#include <arm_math.h>
#endif
#include "dexed.h"
#include "synth.h"
#include "fm_core.h"
#include "exp2.h"
#include "sin.h"
#include "freqlut.h"
#include "controllers.h"
#include "PluginFx.h"
#include "porta.h"
#include "compressor.h"


Dexed::Dexed(uint8_t maxnotes, uint32_t rate)
 : voices{nullptr},
   samplerate{float32_t(rate)},
   max_notes{maxnotes},
   engineMsfa{nullptr}, engineMkI{nullptr}, engineOpl{nullptr},
   compressor{nullptr}
   {
  Exp2::init();
  Tanh::init();
  Sin::init();

  Freqlut::init(samplerate);
  Lfo::init(samplerate);
  PitchEnv::init(samplerate);
  Env::init_sr(samplerate);
  Porta::init_sr(samplerate);
  fx.init(samplerate);

  currentNote = 0;
  resetControllers();
  controllers.masterTune = 0;
  masterTuneCents = 0;
  controllers.opSwitch = 0x3f; // enable all operators
  for (uint8_t op = 0; op < 6; op++) {
    op_waveform_[op] = 0;
    op_custom_used_[op] = false;
    memset(op_custom_wave_[op], 0, sizeof(op_custom_wave_[op]));
    controllers.op_waveform[op] = 0;
    controllers.op_custom[op] = nullptr;
  }
  lastKeyDown = -1;
  next_keydown_seq = 1;
  lfo.reset(data + 137);
  sustain = false;
  sostenuto = false;
  hold = false;
  voices = NULL;

  max_notes=maxnotes;
  if (max_notes > 0)
  {
    voices = new ProcessorVoice[max_notes]; // sizeof(ProcessorVoice) = 20
    for (uint8_t i = 0; i < max_notes; i++)
    {
      voices[i].dx7_note = new Dx7Note; // sizeof(Dx7Note) = 692
      // 0xff can never equal a transposed pitch: keyup() scans voices
      // by midi_note alone, an uninitialized byte here would release
      // the (uninitialized) envelope of a voice that never played
      voices[i].midi_note = 0xff;
      voices[i].velocity = 0;
      voices[i].porta = 0;
      voices[i].keydown = false;
      voices[i].sustained = false;
      voices[i].sostenuted = false;
      voices[i].held = false;
      voices[i].live = false;
      voices[i].key_pressed_timer = 0;
      voices[i].keydown_seq = 0;
    }
  }
  else
    voices = NULL;

  used_notes=max_notes;
  setMonoMode(false);
  // all 16 detune slots: setUnison() only fills the slots of the
  // current voice count, the rest must not carry garbage (the SDEX
  // function state dump reads every slot)
  memset(unison_detune, 0, sizeof(unison_detune));
  setUnison(1);
  loadInitVoice();
  // the operator enable byte is not part of the 155 byte VCED data
  // (loadVoiceParameters only copies those), so set it here: all
  // operators on, matching controllers.opSwitch above
  data[155] = 0x3f;

  xrun = 0;
  render_time_max = 0;

  setVelocityScale(MIDI_VELOCITY_SCALING_OFF);
  setNoteRefreshMode(false);

  midi_channel = 0;
  sysex_dump_device = 0;
  // default CC map: the numbers the engine has always used, plus the
  // filter on the standard "sound controller" numbers (74 cutoff, 71
  // resonance)
  cc_map[CC_MOD_WHEEL] = 1;
  cc_map[CC_BREATH] = 2;
  cc_map[CC_FOOT] = 4;
  cc_map[CC_PORTAMENTO_TIME] = 5;
  cc_map[CC_SUSTAIN] = 64;
  cc_map[CC_PORTAMENTO_MODE] = 65;
  cc_map[CC_SOSTENUTO] = 66;
  cc_map[CC_COMPRESSOR] = 12;     // effect controller 1
  cc_map[CC_OUTPUT_STAGE] = 13; // effect controller 2
  cc_map[CC_FILTER_CUTOFF] = 74;
  cc_map[CC_FILTER_RESONANCE] = 71;
  cc_map[CC_ALL_SOUND_OFF] = 120;
  cc_map[CC_RESET_ALL_CONTROLLERS] = 121;
  cc_map[CC_ALL_NOTES_OFF] = 123;
  midi_running_status = 0;
  midi_data_len = 0;
  midi_data_expected = 0;
  midi_sysex_len = 0;
  midi_sysex_active = false;
  midi_sysex_overflow = false;
  midi_bank_dump = false;
  midi_sysex_status = 0;

  engineMsfa = new EngineMsfa;
  engineMkI = new EngineMkI;
  engineOpl = new EngineOpl;
  setEngineType(MKI);

  // the output stage (DX7 voice DAC quantization) and the Q24
  // compressor are on by default: the stage adds the original's
  // quantization grain, the compressor (defaults see compressor.h,
  // DEXED_COMP_*) lifts the ~-30 dBFS engine level and keeps loud
  // passages away from the int16 ceiling
  use_output_stage = true;
  compressor = new Compressor(samplerate);
  use_compressor = true;
}

Dexed::~Dexed()
{
  currentNote = -1;

  for (uint8_t note = 0; note < max_notes; note++)
    delete voices[note].dx7_note;
  delete[] voices;
  delete engineMsfa;
  delete engineMkI;
  delete engineOpl;
  delete compressor;
}

void Dexed::setEngineType(uint8_t engine)
{
  panic();

  switch(engine)
  {
    case MSFA:
      controllers.core = (FmCore*)engineMsfa;
      engineType=MSFA;
      break;
    case MKI:
      controllers.core = (FmCore*)engineMkI;
      engineType=MKI;
      break;
    case OPL:
      controllers.core = (FmCore*)engineOpl;
      engineType=OPL;
      break;
    default:
      controllers.core = (FmCore*)engineMsfa;
      engineType=MSFA;
      break;
  }

  controllers.refresh();
}

uint8_t Dexed::getEngineType(void)
{
  return (engineType);
}

void Dexed::setOutputStage(bool on)
{
  if (on && !use_output_stage)
    output_stage.reset();
  use_output_stage = on;
}

bool Dexed::getOutputStage(void)
{
  return (use_output_stage);
}

FmCore* Dexed::getEngineAddress(void)
{
  return(controllers.core);
}

void Dexed::setMaxNotes(uint8_t new_max_notes)
{
  panic();
  used_notes = constrain(new_max_notes, 0, max_notes);
}

void Dexed::activate(void)
{
  panic();
  controllers.refresh();
}

void Dexed::deactivate(void)
{
  panic();
}

void Dexed::getSamples(int16_t* buffer, uint16_t n_samples)
{
  if (refreshVoice)
  {
    for (uint8_t i = 0; i < used_notes; i++)
    {
      if ( voices[i].live )
        voices[i].dx7_note->update(data, voices[i].midi_note, voices[i].velocity, voices[i].porta, &controllers);
    }
    lfo.reset(data + 137);
    refreshVoice = false;
  }

  for (uint16_t i = 0; i < n_samples; i += _N_)
  {
    AlignedBuf<int32_t, _N_> audiobuf;
    int32_t pcm[_N_]; // block samples, scaled by 2^15 (int16 range)

    for (uint8_t j = 0; j < _N_; ++j)
    {
      audiobuf.get()[j] = 0;
      pcm[j] = 0;
    }

    // The last block of a call can be shorter than _N_: never write
    // past the caller's buffer. n_samples may be any size (the Python
    // bindings pass arbitrary render lengths, the Teensy audio library
    // always uses AUDIO_BLOCK_SAMPLES).
    uint16_t block = n_samples - i;
    if (block > (uint16_t)_N_)
      block = (uint16_t)_N_;

    int32_t lfovalue = lfo.getsample();
    int32_t lfodelay = lfo.getdelay();

    for (uint8_t note = 0; note < used_notes; note++)
    {
      if (voices[note].live)
      {
        voices[note].dx7_note->compute(audiobuf.get(), lfovalue, lfodelay, &controllers);

        for (uint8_t j = 0; j < _N_; ++j)
        {
          if (j < block)
          {
            // DX7 voice frame scaling: a full envelope voice sits at
            // ~1/16 of the 2^19 pcm window, exactly like the original
            // places its voice envelope at ~1/8..1/16 of the 15 bit
            // voice frame. The window is the mixing domain (on the
            // DX7: the analog low pass the 16 time multiplexed voices
            // sum in) and carries the polyphony headroom - a full 16
            // voice wall fits without clipping. Relative precision
            // per voice is preserved: with the output stage engaged
            // every voice is quantized through the DX7 voice DAC
            // (12 bit mantissa + scale exponent, level preserving)
            // before the sum (see output_stage.h)
            int32_t v = audiobuf.get()[j] >> 11;
            if (use_output_stage)
              v = output_stage.process(v);
            pcm[j] += v;
          }
          audiobuf.get()[j] = 0;
        }
      }
    }

    // FX and compressor run on the integer buffer (Q24 internally,
    // see PluginFx::process / Compressor::doCompression)
    fx.process(pcm, block);
    if (use_compressor == true)
      compressor->doCompression(pcm, block);

    // the 2^19 pcm window is the DX7 voice frame mixing domain: it
    // carries the polyphony headroom (a full 16 voice wall fits) and
    // is rounded down to int16 - the "DAC" - with the fixed >> 4. The
    // optional DX7 voice DAC quantization (see output_stage.h)
    // happened per voice before the sum and does not change the level.
    for (uint8_t j = 0; j < block; ++j)
    {
      int32_t s = (pcm[j] + 8) >> 4;
      if (s > 32767)
        s = 32767;
      else if (s < -32768)
        s = -32768;
      buffer[i + j] = (int16_t)s;
    }
  }
}

void Dexed::keydown(uint8_t pitch, uint8_t velo) {
  if ( velo == 0 ) {
    keyup(pitch);
    return;
  }

  velo=uint8_t((float(velo)/127.0)*velocity_diff+0.5)+velocity_offset;

  pitch += data[144] - TRANSPOSE_FIX;

  int32_t previousKeyDown = lastKeyDown;
  lastKeyDown = pitch;

  int32_t porta = -1;
  if ( controllers.portamento_enable_cc && previousKeyDown >= 0 )
    porta = controllers.portamento_cc;

  // unison stack: several detuned voices per note (mono mode takes
  // precedence - a unison stack is a polyphonic effect)
  if ( unison_voices > 1 && !monoMode ) {
    unisonKeydown(pitch, velo, (previousKeyDown >= 0) ? previousKeyDown : pitch, porta);
    return;
  }

  uint8_t note = currentNote;

  if (!monoMode && noteRefreshMode)
  {
    for (uint8_t i = 0; i < used_notes; i++)
    {
      if (voices[i].midi_note == pitch && voices[i].keydown == false && voices[i].live &&
         (voices[i].sustained == true || voices[i].held == true))
      {
        // retrigger or refresh note?
        voices[i].dx7_note->keyup();
        voices[i].midi_note = pitch;
        voices[i].velocity = velo;
        voices[i].keydown = true;
        voices[i].sustained = sustain;
        voices[i].held = hold;
        voices[i].live = true;
        voices[i].dx7_note->init(data, pitch, velo, pitch, porta, &controllers);
        voices[i].key_pressed_timer = millis();
        voices[i].keydown_seq = next_keydown_seq++;
        return;
      }
    }
  }

  if (monoMode)
  {
    // mono keeps its own allocation: only a voice that is neither held
    // nor sostenuted is reused, the oldest one wins the timer tiebreak
    for (uint8_t i = 0; i <= used_notes; i++)
    {
      if (i == used_notes)
        break;

      if (!voices[note].keydown && !voices[note].sostenuted)
      {
        if (hold)
        {
          bool held_key_down = false;
          for (uint8_t k = 0; k < getMaxNotes(); k++)
          {
            if (voices[k].keydown && voices[k].held)
            {
              held_key_down = true;
              break;
            }
          }
          if (!held_key_down)
          {
            for (uint8_t k = 0; k < getMaxNotes(); k++)
            {
              if (voices[k].held)
              {
                voices[k].dx7_note->keyup();
                voices[k].held = false;
              }
            }
          }
        }
        currentNote = (note + 1) % used_notes;
        bool any_keydown = false;
        for (uint8_t k = 0; k < used_notes; k++)
        {
          if (voices[k].keydown)
          {
            any_keydown = true;
            break;
          }
        }
        if (!any_keydown)
          lfo.keydown();
        voices[note].midi_note = pitch;
        voices[note].velocity = velo;
        voices[note].sustained = sustain;
        voices[note].sostenuted = false;
        voices[note].held = hold;
        voices[note].keydown = true;
        int32_t srcnote = (previousKeyDown >= 0) ? previousKeyDown : pitch;
        voices[note].dx7_note->init(data, pitch, velo, srcnote, porta, &controllers);
        if (data[136])
          voices[note].dx7_note->oscSync();
        voices[note].key_pressed_timer = millis();
        voices[note].keydown_seq = next_keydown_seq++;
        break;
      }
      note = (note + 1) % used_notes;
    }
  }
  else
  {
    // polyphonic voice stealing, scored like the original Dexed:
    // +4 the voice is not playing (no carrier envelope active),
    // +2 its key is up, +1 it holds the same pitch; ties go to the
    // oldest keydown. One fused pass also decides whether the LFO has
    // to retrigger (only when no voice is held).
    bool trigger_lfo = true;
    int best = -1;
    int best_score = -1;
    for (uint8_t i = 0; i < used_notes; i++)
    {
      if (voices[i].keydown)
        trigger_lfo = false;

      int score = 0;
      if (!voices[i].dx7_note->isPlaying())
        score += 4;
      if (!voices[i].keydown)
        score += 2;
      if (voices[i].midi_note == pitch)
        score += 1;
      if (score > best_score ||
          (score == best_score && voices[i].keydown_seq < voices[best].keydown_seq))
      {
        best = i;
        best_score = score;
      }
    }
    note = best;
    if (note >= used_notes) // used_notes == 0 (setMaxNotes(0)): nothing to allocate
      return;

    // stealing a sounding or held voice: drop its key/pedal state
    // first (the envelope keeps running until the new note re-inits it)
    voices[note].keydown = false;
    voices[note].sustained = false;
    voices[note].sostenuted = false;
    voices[note].held = false;

    if (hold)
    {
      bool held_key_down = false;
      for (uint8_t i = 0; i < getMaxNotes(); i++)
      {
        if (voices[i].keydown && voices[i].held)
        {
          held_key_down = true;
          break;
        }
      }
      if (!held_key_down)
      {
        for (uint8_t i = 0; i < getMaxNotes(); i++)
        {
          if (voices[i].held)
          {
            voices[i].dx7_note->keyup();
            voices[i].held = false;
          }
        }
      }
    }
    currentNote = (note + 1) % used_notes;
    if (trigger_lfo)
      lfo.keydown();

    voices[note].midi_note = pitch;
    voices[note].velocity = velo;
    voices[note].sustained = sustain;
    voices[note].sostenuted = false;
    voices[note].held = hold;
    voices[note].keydown = true;
    voices[note].keydown_seq = next_keydown_seq++;
    int32_t srcnote = (previousKeyDown >= 0) ? previousKeyDown : pitch;
    // was this slot sounding before the steal? avoid resetting the
    // oscillators of a still ringing voice (click)
    const bool voice_steal = voices[note].dx7_note->isPlaying();
    voices[note].dx7_note->init(data, pitch, velo, srcnote, porta, &controllers);
    if (data[136])
    {
      if (!voice_steal)
        voices[note].dx7_note->oscSync();
    }
    else
    {
      // without oscillator sync, another voice at the same pitch hands
      // over its phase: two identical oscillators would otherwise
      // cancel each other out unpredictably
      for (uint8_t i = 0; i < used_notes; i++)
      {
        if (i != note && voices[i].dx7_note->isPlaying() && voices[i].midi_note == pitch)
        {
          voices[note].dx7_note->transferPhase(*voices[i].dx7_note);
          break;
        }
      }
    }
    voices[note].key_pressed_timer = millis();
  }

  if (monoMode) {
    for (uint8_t i = 0; i < used_notes; i++) {
      if ( voices[i].live ) {
        // all keys are up, only transfer signal
        if ( ! voices[i].keydown ) {
          voices[i].live = false;
          voices[note].dx7_note->transferSignal(*voices[i].dx7_note);
          break;
        }
        if ( voices[i].midi_note < pitch ) {
          voices[i].live = false;
          voices[note].dx7_note->transferState(*voices[i].dx7_note);
          break;
        }
        return;
      }
    }
  }

  voices[note].live = true;
}

void Dexed::keyup(uint8_t pitch) {
  uint8_t note;
  bool found = false;

  pitch = constrain(pitch, 0, 127);

  pitch += data[144] - TRANSPOSE_FIX;

  // a unison stack shares one midi note over several voices: release
  // all of them, remember the first for the mono/pedal logic below
  note = 0;
  for (uint8_t i = 0; i < used_notes; i++) {
    if ( voices[i].midi_note == pitch && voices[i].keydown ) {
      if (!found)
        note = i;
      found = true;
      voices[i].keydown = false;
      voices[i].key_pressed_timer = 0;
    }
  }

  // note not found ?
  if (!found) {
    return;
  }

  if ( monoMode ) {
    int8_t highNote = -1;
    uint8_t target = 0;
    for (int8_t i = 0; i < used_notes; i++) {
      if ( voices[i].keydown && voices[i].midi_note > highNote ) {
        target = i;
        highNote = voices[i].midi_note;
      }
    }

    if ( highNote != -1 && voices[note].live ) {
      voices[note].live = false;
      voices[note].key_pressed_timer = 0;
      voices[target].live = true;
      voices[target].dx7_note->transferState(*voices[note].dx7_note);
    }
  }

  // a unison stack releases all its voices together; without unison
  // the loop above matched exactly one voice, so this is a no-op there
  if ( voices[note].sostenuted )
    return;

  if ( sustain ) {
    for (uint8_t i = 0; i < used_notes; i++) {
      if ( voices[i].midi_note == pitch && !voices[i].keydown )
        voices[i].sustained = true;
    }
  } else if ( hold ) {
    for (uint8_t i = 0; i < used_notes; i++) {
      if ( voices[i].midi_note == pitch && !voices[i].keydown )
        voices[i].held = true;
    }
  } else {
    for (uint8_t i = 0; i < used_notes; i++) {
      if ( voices[i].midi_note == pitch && !voices[i].keydown )
        voices[i].dx7_note->keyup();
    }
  }
}

void Dexed::doRefreshVoice(void)
{
  refreshVoice = true;
}

void Dexed::setOPAll(uint8_t ops)
{
  controllers.opSwitch = ops;
}

bool Dexed::getMonoMode(void) {
  return monoMode;
}

void Dexed::setMonoMode(bool mode) {
  if (monoMode == mode)
    return;

  notesOff();
  monoMode = mode;
}

void Dexed::setUnison(uint8_t voices, const int8_t *detunes) {
  if (voices > max_notes)
    voices = max_notes;
  unison_voices = voices;

  if (detunes != nullptr) {
    for (uint8_t i = 0; i < voices && i < 16; i++)
      unison_detune[i] = constrain(detunes[i], -99, 99);
  } else {
    // sensible symmetric defaults: the spread grows with the voice
    // count (8 cents for two voices up to 24 cents total for a full
    // stack), centered around the played pitch
    int max_c = voices < 3 ? 8 : (4 + 2 * voices);
    if (max_c > 24)
      max_c = 24;
    for (uint8_t i = 0; i < voices && i < 16; i++) {
      float pos = (voices > 1) ? (2.0f * i / (voices - 1) - 1.0f) : 0.0f;
      unison_detune[i] = (int8_t)lroundf(pos * max_c);
    }
  }
}

uint8_t Dexed::getUnison(void) {
  return unison_voices;
}

int8_t Dexed::getUnisonDetune(uint8_t voice) {
  return (voice < 16) ? unison_detune[voice] : 0;
}

void Dexed::setUnisonDetune(uint8_t voice, int8_t cents) {
  if (voice < 16)
    unison_detune[voice] = constrain(cents, -99, 99);
}

// unison: place the same note on several voices, each detuned by its
// own offset (see setUnison). Free slots are preferred; the oldest
// sounding voices are stolen when not enough are free.
void Dexed::unisonKeydown(uint8_t pitch, uint8_t velo, int32_t srcnote, int32_t porta) {
  uint8_t n = unison_voices;
  if (n > used_notes)
    n = used_notes;
  if (n < 1)
    n = 1;

  uint8_t slots[16];
  uint8_t count = 0;

  for (uint8_t i = 0; i < used_notes && count < n; i++) {
    if (!voices[i].keydown && !voices[i].sostenuted && !voices[i].live)
      slots[count++] = i;
  }
  while (count < n) {
    uint8_t oldest = 0;
    uint32_t min_timer = 0xffffffff;
    bool found = false;
    for (uint8_t i = 0; i < used_notes; i++) {
      bool taken = false;
      for (uint8_t j = 0; j < count; j++) {
        if (slots[j] == i) {
          taken = true;
          break;
        }
      }
      if (!taken && voices[i].key_pressed_timer < min_timer) {
        min_timer = voices[i].key_pressed_timer;
        oldest = i;
        found = true;
      }
    }
    if (!found)
      break;
    voices[oldest].keydown = false;
    voices[oldest].sustained = false;
    voices[oldest].sostenuted = false;
    voices[oldest].held = false;
    voices[oldest].live = false;
    voices[oldest].key_pressed_timer = 0;
    slots[count++] = oldest;
  }
  if (count == 0)
    return;

  for (uint8_t j = 0; j < count; j++) {
    uint8_t s = slots[j];
    voices[s].midi_note = pitch;
    voices[s].velocity = velo;
    voices[s].sustained = sustain;
    voices[s].sostenuted = false;
    voices[s].held = hold;
    voices[s].keydown = true;
    voices[s].live = true;
    voices[s].dx7_note->init(data, pitch, velo, srcnote, porta, &controllers, unison_detune[j]);
    if (data[136])
      voices[s].dx7_note->oscSync();
    voices[s].key_pressed_timer = millis();
  }
  currentNote = (slots[count - 1] + 1) % used_notes;
  lfo.keydown();
}

void Dexed::setNoteRefreshMode(bool mode) {
  noteRefreshMode = mode;
}

void Dexed::setSustain(bool s)
{
  if (sustain == s)
    return;

  sustain = s;

  if (!getSustain())
  {
    for (uint8_t note = 0; note < getMaxNotes(); note++)
    {
      if (voices[note].sustained && !voices[note].keydown)
      {
        voices[note].dx7_note->keyup();
        voices[note].sustained = false;
      }
    }
  }
}

bool Dexed::getSustain(void)
{
  return sustain;
}

void Dexed::setSostenuto(bool s)
{
  if (sostenuto == s)
    return;

  sostenuto = s;

  if (sostenuto)
  {
    for (uint8_t note = 0; note < getMaxNotes(); note++)
    {
      if (voices[note].keydown)
      {
        voices[note].sostenuted = true;
      }
    }
  }
  else
  {
    for (uint8_t note = 0; note < getMaxNotes(); note++)
    {
      if (voices[note].sostenuted)
      {
        voices[note].dx7_note->keyup();
        voices[note].sostenuted = false;
      }
    }
  }
}

bool Dexed::getSostenuto(void)
{
  return sostenuto;
}

void Dexed::setHold(bool h)
{
  if (hold == h)
    return;

  hold = h;

  if (!getHold())
  {
    for (uint8_t note = 0; note < getMaxNotes(); note++)
    {
      if (voices[note].held)
      {
        voices[note].dx7_note->keyup();
        voices[note].held = false;
      }
    }
  }
}

bool Dexed::getHold(void)
{
  return hold;
}

void Dexed::panic(void)
{
  for (uint8_t i = 0; i < max_notes; i++)
  {
    if (voices[i].live == true) {
      voices[i].keydown = false;
      voices[i].live = false;
      voices[i].sustained = false;
      voices[i].sostenuted = false;
      voices[i].held = false;
      voices[i].key_pressed_timer = 0;
      if ( voices[i].dx7_note != NULL ) {
        voices[i].dx7_note->oscSync();
      }
    }
  }
  setSustain(0);
}

void Dexed::resetControllers(void)
{
  controllers.values_[kControllerPitch] = 0x2000;
  controllers.values_[kControllerPitchRange] = 0;
  controllers.values_[kControllerPitchRangeUp] = 0;
  controllers.values_[kControllerPitchRangeDn] = 0;
  controllers.values_[kControllerPitchStep] = 0;
  controllers.values_[kControllerPortamentoGlissando] = 0;

  controllers.modwheel_cc = 0;
  controllers.foot_cc = 0;
  controllers.breath_cc = 0;
  controllers.aftertouch_cc = 0;
  controllers.portamento_enable_cc = false;
  controllers.portamento_cc = 0;
  controllers.refresh();
}

void Dexed::resetFxState(void)
{
  fx.resetState();
}

void Dexed::notesOff(void) {
  for (uint8_t i = 0; i < max_notes; i++) {
    if (voices[i].live == true) {
      voices[i].keydown = false;
      voices[i].live = false;
    }
  }
}

uint8_t Dexed::getMaxNotes(void)
{
  return used_notes;
}

uint8_t Dexed::getNumNotesPlaying(void)
{
  uint8_t op_carrier = controllers.core->get_carrier_operators(data[134]); // look for carriers
  uint8_t i;
  uint8_t count_playing_voices = 0;

  for (i = 0; i < used_notes; i++)
  {
    if (voices[i].live == true)
    {
      uint8_t op_amp = 0;
      uint8_t op_carrier_num = 0;

      memset(&voiceStatus, 0, sizeof(VoiceStatus));
      voices[i].dx7_note->peekVoiceStatus(voiceStatus);

      for (uint8_t op = 0; op < 6; op++)
      {
        if ((op_carrier & (1 << op)))
        {
          // this voice is a carrier!
          op_carrier_num++;
          if (voiceStatus.amp[op] <= VOICE_SILENCE_LEVEL && voiceStatus.ampStep[op] == 4)
          {
            // this voice produces no audio output
            op_amp++;
          }
        }
      }

      if (op_amp == op_carrier_num)
      {
        // all carrier-operators are silent -> disable the voice
        voices[i].live = false;
        voices[i].sustained = false;
        voices[i].sostenuted = false;
        voices[i].held = false;
        voices[i].keydown = false;
#if defined(MICRODEXED_VERSION) && defined(DEBUG)
        Serial.print(F("Shutdown voice: "));
        Serial.println(i, DEC);
#endif
      }
      else
        count_playing_voices++;
    }
  }
  return (count_playing_voices);
}

bool Dexed::decodeVoice(uint8_t* new_data, uint8_t* encoded_data)
{
  uint8_t* p_data = new_data;
  uint8_t op;
  uint8_t tmp;
  char dexed_voice_name[11];

  panic();

  for (op = 0; op < 6; op++)
  {
    //  DEXED_OP_EG_R1,           // 0
    //  DEXED_OP_EG_R2,           // 1
    //  DEXED_OP_EG_R3,           // 2
    //  DEXED_OP_EG_R4,           // 3
    //  DEXED_OP_EG_L1,           // 4
    //  DEXED_OP_EG_L2,           // 5
    //  DEXED_OP_EG_L3,           // 6
    //  DEXED_OP_EG_L4,           // 7
    //  DEXED_OP_LEV_SCL_BRK_PT,  // 8
    //  DEXED_OP_SCL_LEFT_DEPTH,  // 9
    //  DEXED_OP_SCL_RGHT_DEPTH,  // 10
    memcpy(&new_data[op * 21], &encoded_data[op * 17], 11);
    tmp = encoded_data[(op * 17) + 11];
    *(p_data + DEXED_OP_SCL_LEFT_CURVE + (op * 21)) = (tmp & 0x03);
    *(p_data + DEXED_OP_SCL_RGHT_CURVE + (op * 21)) = (tmp & 0x0c) >> 2;
    tmp = encoded_data[(op * 17) + 12];
    *(p_data + DEXED_OP_OSC_DETUNE + (op * 21)) = (tmp & 0x78) >> 3;
    *(p_data + DEXED_OP_OSC_RATE_SCALE + (op * 21)) = (tmp & 0x07);
    tmp = encoded_data[(op * 17) + 13];
    *(p_data + DEXED_OP_KEY_VEL_SENS + (op * 21)) = (tmp & 0x1c) >> 2;
    *(p_data + DEXED_OP_AMP_MOD_SENS + (op * 21)) = (tmp & 0x03);
    *(p_data + DEXED_OP_OUTPUT_LEV + (op * 21)) = encoded_data[(op * 17) + 14];
    tmp = encoded_data[(op * 17) + 15];
    *(p_data + DEXED_OP_FREQ_COARSE + (op * 21)) = (tmp & 0x3e) >> 1;
    *(p_data + DEXED_OP_OSC_MODE + (op * 21)) = (tmp & 0x01);
    *(p_data + DEXED_OP_FREQ_FINE + (op * 21)) = encoded_data[(op * 17) + 16];
  }
  //  DEXED_PITCH_EG_R1,        // 0
  //  DEXED_PITCH_EG_R2,        // 1
  //  DEXED_PITCH_EG_R3,        // 2
  //  DEXED_PITCH_EG_R4,        // 3
  //  DEXED_PITCH_EG_L1,        // 4
  //  DEXED_PITCH_EG_L2,        // 5
  //  DEXED_PITCH_EG_L3,        // 6
  //  DEXED_PITCH_EG_L4,        // 7
  memcpy(&new_data[DEXED_VOICE_OFFSET], &encoded_data[102], 8);
  tmp = encoded_data[110];
  *(p_data + DEXED_VOICE_OFFSET + DEXED_ALGORITHM) = (tmp & 0x1f);
  tmp = encoded_data[111];
  *(p_data + DEXED_VOICE_OFFSET + DEXED_OSC_KEY_SYNC) = (tmp & 0x08) >> 3;
  *(p_data + DEXED_VOICE_OFFSET + DEXED_FEEDBACK) = (tmp & 0x07);
  //  DEXED_LFO_SPEED,          // 11
  //  DEXED_LFO_DELAY,          // 12
  //  DEXED_LFO_PITCH_MOD_DEP,  // 13
  //  DEXED_LFO_AMP_MOD_DEP,    // 14
  memcpy(&new_data[DEXED_VOICE_OFFSET + DEXED_LFO_SPEED], &encoded_data[112], 4);
  tmp = encoded_data[116];
  *(p_data + DEXED_VOICE_OFFSET + DEXED_LFO_PITCH_MOD_SENS) = (tmp & 0x70) >> 4;
  *(p_data + DEXED_VOICE_OFFSET + DEXED_LFO_WAVE) = (tmp & 0x0e) >> 1;
  *(p_data + DEXED_VOICE_OFFSET + DEXED_LFO_SYNC) = (tmp & 0x01);
  *(p_data + DEXED_VOICE_OFFSET + DEXED_TRANSPOSE) = encoded_data[117];
  memcpy(&new_data[DEXED_VOICE_OFFSET + DEXED_NAME], &encoded_data[118], 10);
  panic();
  doRefreshVoice();

  strncpy(dexed_voice_name, (char *)&encoded_data[118], sizeof(dexed_voice_name) - 1);
#if defined(MICRODEXED_VERSION) && defined(DEBUG)
  Serial.print(F("Voice ["));
  Serial.print(dexed_voice_name);
  Serial.println(F("] decoded."));
#endif

  return (true);
}

// Pack an unpacked 156 byte voice (VCED layout + operator enable) into
// the 128 byte VMEM bank format - the inverse of decodeVoice().
static void pack_voice(const uint8_t* unpacked, uint8_t* packed)
{
  const uint8_t* p_data = unpacked;
  uint8_t op;

  for (op = 0; op < 6; op++)
  {
    memcpy(&packed[op * 17], &unpacked[op * 21], 11);
    packed[(op * 17) + 11] = ((*(p_data + DEXED_OP_SCL_RGHT_CURVE + (op * 21)) & 0x0c) << 2) | (*(p_data + DEXED_OP_SCL_LEFT_CURVE + (op * 21)) & 0x03);
    packed[(op * 17) + 12] = ((*(p_data + DEXED_OP_OSC_DETUNE + (op * 21)) & 0x0f) << 3) | (*(p_data + DEXED_OP_OSC_RATE_SCALE + (op * 21)) & 0x07);
    packed[(op * 17) + 13] = ((*(p_data + DEXED_OP_KEY_VEL_SENS + (op * 21)) & 0x07) << 2) | (*(p_data + DEXED_OP_AMP_MOD_SENS + (op * 21)) & 0x03);
    packed[(op * 17) + 14] = *(p_data + DEXED_OP_OUTPUT_LEV + (op * 21));
    packed[(op * 17) + 15] = ((*(p_data + DEXED_OP_FREQ_COARSE + (op * 21)) & 0x1f) << 1) | (*(p_data + DEXED_OP_OSC_MODE + (op * 21)) & 0x01);
    packed[(op * 17) + 16] = *(p_data + DEXED_OP_FREQ_FINE + (op * 21));
  }
  memcpy(&packed[102], &unpacked[DEXED_VOICE_OFFSET], 8);
  packed[110] = (*(p_data + DEXED_VOICE_OFFSET + DEXED_ALGORITHM) & 0x1f);
  packed[111] = (((*(p_data + DEXED_VOICE_OFFSET + DEXED_OSC_KEY_SYNC) & 0x01) << 3) | ((*(p_data + DEXED_VOICE_OFFSET + DEXED_FEEDBACK)) & 0x07));
  memcpy(&packed[112], &unpacked[DEXED_VOICE_OFFSET + DEXED_LFO_SPEED], 4);
  packed[116] = (((*(p_data + DEXED_VOICE_OFFSET + DEXED_LFO_PITCH_MOD_SENS) & 0x07) << 4) | (((*(p_data + DEXED_VOICE_OFFSET + DEXED_LFO_WAVE)) & 0x07) << 1) | ((*(p_data + DEXED_VOICE_OFFSET + DEXED_LFO_SYNC)) & 0x01));
  packed[117] = *(p_data + DEXED_VOICE_OFFSET + DEXED_TRANSPOSE);
  memset(&packed[118], 0, 10);
  memcpy(&packed[118], &unpacked[DEXED_VOICE_OFFSET + DEXED_NAME], 10);
}

bool Dexed::encodeVoice(uint8_t* encoded_data)
{
  pack_voice(data, encoded_data);
  return (true);
}

bool Dexed::getVoiceData(uint8_t* data_copy)
{
  memcpy(data_copy, data, sizeof(data));
  return (true);
}

void Dexed::setVoiceDataElement(uint8_t address, uint8_t value)
{
  address = constrain(address, 0, NUM_VOICE_PARAMETERS - 1);
  data[address] = value;
  doRefreshVoice();
}

uint8_t Dexed::getVoiceDataElement(uint8_t address)
{
  address = constrain(address, 0, NUM_VOICE_PARAMETERS - 1);
  return (data[address]);
}

void Dexed::loadVoiceParameters(uint8_t* new_data)
{
#if defined(MICRODEXED_VERSION) && defined(DEBUG)
  char dexed_voice_name[11];
#endif

  panic();
  memcpy(&data, new_data, 155);
  doRefreshVoice();
#if defined(MICRODEXED_VERSION) && defined(DEBUG)
  strncpy(dexed_voice_name, (char *)&new_data[145], sizeof(dexed_voice_name) - 1);

  Serial.print(F("Voice ["));
  Serial.print(dexed_voice_name);
  Serial.println(F("] loaded."));
#endif
}

void Dexed::loadInitVoice(void)
{
  loadVoiceParameters(init_voice);
}

void Dexed::setPBController(uint8_t pb_range, uint8_t pb_step)
{
#if defined(MICRODEXED_VERSION) && defined(DEBUG)
  Serial.println(F("Dexed::setPBController"));
#endif

  pb_range = constrain(pb_range, 0, 12);
  pb_step = constrain(pb_step, 0, 12);

  // the DX7 function parameter is symmetric: both directions get the
  // same range
  controllers.values_[kControllerPitchRange] = pb_range;
  controllers.values_[kControllerPitchRangeUp] = pb_range;
  controllers.values_[kControllerPitchRangeDn] = pb_range;
  controllers.values_[kControllerPitchStep] = pb_step;

  controllers.refresh();
}

void Dexed::setMWController(uint8_t mw_range, uint8_t mw_assign, uint8_t mw_mode)
{
#if defined(MICRODEXED_VERSION) && defined(DEBUG)
  Serial.println(F("Dexed::setMWController"));
#endif

  mw_range = constrain(mw_range, 0, 99);
  mw_assign = constrain(mw_assign, 0, 7);
  mw_mode = constrain(mw_mode, 0, MIDI_CONTROLLER_MODE_MAX);

  controllers.wheel.setRange(mw_range);
  controllers.wheel.setTarget(mw_assign);
  controllers.wheel.setMode(mw_mode);

  controllers.refresh();
}

void Dexed::setFCController(uint8_t fc_range, uint8_t fc_assign, uint8_t fc_mode)
{
#if defined(MICRODEXED_VERSION) && defined(DEBUG)
  Serial.println(F("Dexed::setFCController"));
#endif

  fc_range = constrain(fc_range, 0, 99);
  fc_assign = constrain(fc_assign, 0, 7);
  fc_mode = constrain(fc_mode, 0, MIDI_CONTROLLER_MODE_MAX);

  controllers.foot.setRange(fc_range);
  controllers.foot.setTarget(fc_assign);
  controllers.foot.setMode(fc_mode);

  controllers.refresh();
}

void Dexed::setBCController(uint8_t bc_range, uint8_t bc_assign, uint8_t bc_mode)
{
#if defined(MICRODEXED_VERSION) && defined(DEBUG)
  Serial.println(F("Dexed::setBCController"));
#endif

  bc_range = constrain(bc_range, 0, 99);
  bc_assign = constrain(bc_assign, 0, 7);
  bc_mode = constrain(bc_mode, 0, MIDI_CONTROLLER_MODE_MAX);

  controllers.breath.setRange(bc_range);
  controllers.breath.setTarget(bc_assign);
  controllers.breath.setMode(bc_mode);

  controllers.refresh();
}

void Dexed::setATController(uint8_t at_range, uint8_t at_assign, uint8_t at_mode)
{
#if defined(MICRODEXED_VERSION) && defined(DEBUG)
  Serial.println(F("Dexed::setATController"));
#endif

  at_range = constrain(at_range, 0, 99);
  at_assign = constrain(at_assign, 0, 7);
  at_mode = constrain(at_mode, 0, MIDI_CONTROLLER_MODE_MAX);

  controllers.at.setRange(at_range);
  controllers.at.setTarget(at_assign);
  controllers.at.setMode(at_mode);

  controllers.refresh();
}

void Dexed::setPortamento(uint8_t portamento_mode, uint8_t portamento_glissando, uint8_t portamento_time)
{
  portamento_mode = constrain(portamento_mode, 0, 1);
  portamento_glissando = constrain(portamento_glissando, 0, 1);
  portamento_time = constrain(portamento_time, 0, 99);

  controllers.portamento_cc = portamento_time;
  controllers.portamento_enable_cc = portamento_mode > 0;

  if (portamento_time > 0)
    controllers.portamento_enable_cc = true;
  else
    controllers.portamento_enable_cc = false;

  controllers.values_[kControllerPortamentoGlissando] = portamento_glissando;

  controllers.refresh();
}

void Dexed::setPortamentoMode(uint8_t portamento_mode)
{
  portamento_mode = constrain(portamento_mode, 0, 1);
  controllers.portamento_enable_cc = portamento_mode > 0;

  controllers.refresh();
}

uint8_t Dexed::getPortamentoMode(void)
{
  return(controllers.portamento_enable_cc);
}

void Dexed::setPortamentoGlissando(uint8_t portamento_glissando)
{
  portamento_glissando = constrain(portamento_glissando, 0, 1);
  controllers.values_[kControllerPortamentoGlissando] = portamento_glissando;

  controllers.refresh();
}

uint8_t Dexed::getPortamentoGlissando(void)
{
  return(controllers.values_[kControllerPortamentoGlissando]);
}

void Dexed::setPortamentoTime(uint8_t portamento_time)
{
  portamento_time = constrain(portamento_time, 0, 99);
  controllers.portamento_cc = portamento_time;

  if (portamento_time > 0)
    controllers.portamento_enable_cc = true;
  else
    controllers.portamento_enable_cc = false;

  controllers.refresh();
}

uint8_t Dexed::getPortamentoTime(void)
{
  return(controllers.portamento_cc);
}

int16_t Dexed::checkSystemExclusive(const uint8_t* sysex, const uint16_t len)
/*
        -1:     SysEx end status byte not detected.
        -2:     SysEx vendor not Yamaha.
        -3:     Not a SysEx parameter change.
        -4:     Unknown SysEx voice or function.
        -5:     Not a SysEx voice bulk upload.
        -6:     Wrong length for SysEx voice bulk upload (not 155).
        -7:     Checksum error for one voice.
        -8:     Not a SysEx bank bulk upload.
        -9:     Wrong length for SysEx bank bulk upload (not 4096).
        -10:    Checksum error for bank.
        -11:    Unknown SysEx message.
        -12:    (processMidi) message longer than DEXED_MIDI_SYSEX_MAX.
        -13:    DX7II-only format (ACED/AMEM/PMEM), not supported.
        -14:    Dump request for an unsupported format (only VCED is dumped).
        -15:    Unknown SDEX message (type, length or operator).
        -16:    Checksum error for SDEX block.
        -17:    Unknown SDEX function parameter (group 3).
	64-77:  Function parameter changed.
	100:    Voice loaded.
	200:    Bank loaded (payload available via getBankDump()).
	300-455: Voice parameter changed.
	500:    Dump request (VCED) received, answer with getVoiceSysex().
	501:    Function state dump request received, answer with
	        getFunctionStateSysex().
	600:    SDEX voice extension received (operator enable and
	        waveforms applied).
	610:    SDEX custom wave table uploaded.
	620:    SDEX function state applied.
	700-735: SDEX function parameter changed (group 3).
*/
{
  int32_t bulk_checksum_calc = 0;
  // the checksum byte sits before the trailing 0xf7, for a voice bulk
  // dump (163 bytes) and a bank bulk dump (4104 bytes) alike
  const int8_t bulk_checksum = sysex[len - 2];

  // Check for SYSEX end byte
  if (sysex[len - 1] != 0xf7)
    return(-1);

  // check for Yamaha sysex
  if (sysex[1] != 0x43)
    return(-2);

  // sub-status 0 = bulk dump, 1 = parameter change, 2 = dump request;
  // the low nibble of the byte is the device number
  const uint8_t sub_status = (sysex[2] & 0x70) >> 4;
  const uint8_t format = sysex[3] & 0x7f;

  // DX7II-only formats (ACED/AMEM/PMEM and the DX7II performance
  // parameter/bank select format) are not supported
  if ( format == 0x05 || format == 0x06 || format == 0x19 || format == 0x7e )
    return(-13);

  // SDEX family (format 0x7d, bulk dump direction): every block is
  // F0 43 0n 7D <byte count 14 bit> <type> <payload...> <cs> F7,
  // dispatched by the byte count and the message type byte. A
  // receiver that does not know the type rejects the block (-15)
  // without touching its state.
  if (sub_status == 0 && format == DEXED_SDEX_FORMAT)
  {
    if (len < 9) // at least type + 1 payload byte + checksum + F7
      return(-15);

    const uint16_t byte_count = ((sysex[4] & 0x7f) << 7) | (sysex[5] & 0x7f);
    if (byte_count < 2 || (uint16_t)len != byte_count + 8)
      return(-15);

    // checksum over the type and payload bytes
    int32_t sdex_checksum_calc = 0;
    for (uint16_t i = 0; i < byte_count; i++)
      sdex_checksum_calc -= sysex[6 + i];
    sdex_checksum_calc &= 0x7f;
    if (sdex_checksum_calc != bulk_checksum)
      return(-16);

    switch (sysex[6] & 0x7f) // message type
    {
      case DEXED_SDEX_MSG_VOICE_EXT_V1:
        // F0 43 0n 7D 00 03 01 <op_enable> <rsvd> <cs> F7 (the original
        // block): the operator enable is the only per-voice datum
        // outside the 155 byte VCED layout; it survives a later VCED
        // load, because loadVoiceParameters() only copies those 155
        // bytes
        if (byte_count != 3)
          return(-15);
        data[155] = sysex[7] & 0x3f;
        doRefreshVoice();
        return(600);

      case DEXED_SDEX_MSG_VOICE_EXT_V2:
        // + the TX81Z waveform of every operator (global state that
        // survives voice loads, so it travels with the bundle; data op
        // order OP6..OP1 like the operator enable bits). Waveform 8
        // without an uploaded table falls back to 0, like the API.
        if (byte_count != 8)
          return(-15);
        data[155] = sysex[7] & 0x3f;
        for (uint8_t op = 0; op < 6; op++)
          setWaveform(op, sysex[8 + op] & 0x3f);
        doRefreshVoice();
        return(600);

      case DEXED_SDEX_MSG_CUSTOM_WAVE:
        // <operator 0-5 (OP6..OP1)> + 256 points x 5 bytes: the int32
        // Q30 table sample split into little endian 7-bit groups,
        // value = b0 | b1<<7 | b2<<14 | b3<<21 | b4<<28 (b4 low 4 bit).
        // Applied immediately (and selects waveform 8), like
        // setCustomWave()
        if (byte_count != 2 + 256 * 5)
          return(-15);
        if ((sysex[7] & 0x7f) >= 6)
          return(-15);
        {
          // transient decode buffer: processMidi() is single threaded
          // per instance, and setCustomWave() copies the table
          static int32_t wave_table[256];
          for (uint16_t p = 0; p < 256; p++)
          {
            const uint8_t* b = sysex + 8 + p * 5;
            wave_table[p] = (int32_t)(b[0] & 0x7f)
                          | ((int32_t)(b[1] & 0x7f) << 7)
                          | ((int32_t)(b[2] & 0x7f) << 14)
                          | ((int32_t)(b[3] & 0x7f) << 21)
                          | ((int32_t)(b[4] & 0x0f) << 28);
          }
          setCustomWave(sysex[7] & 0x7f, wave_table);
        }
        return(610);

      case DEXED_SDEX_MSG_FUNCTION_STATE:
        // <count> + count x (param, value): applies every parameter
        // like a group 3 change; one unknown parameter rejects the
        // whole block (-17, nothing is applied)
        if (byte_count < 4 || ((byte_count - 2) & 1) != 0)
          return(-15);
        {
          const uint8_t count = sysex[7] & 0x7f;
          if (byte_count != 2 + (uint16_t)count * 2)
            return(-15);
          for (uint8_t p = 0; p < count; p++)
          {
            // the dump carries parameters 0-127 (the group 3 address
            // space beyond 127 is parameter change only)
            const uint16_t param = sysex[8 + p * 2] & 0x7f;
            const uint8_t value = sysex[9 + p * 2] & 0x7f;
            if (!setSdexFunctionParam(param, value))
              return(-17);
          }
          ControllersRefresh();
        }
        return(620);

      default:
        return(-15);
    }
  }

  // Decode SYSEX by means of length
  switch (len)
  {
    case 5: // dump request: F0 43 2n ff F7
      if (sub_status != 2)
        return(-11);

      if (format == DEXED_SDEX_FORMAT)
      {
        // function state dump request: answer with
        // getFunctionStateSysex()
        sysex_dump_device = sysex[2] & 0x0f;
        return(501);
      }

      if (format != 0) // only the 1-voice (VCED) request is answered
        return(-14);

      // remember the requester for getVoiceSysex()
      sysex_dump_device = sysex[2] & 0x0f;
      return(500);

    case 7: // parameter change: F0 43 1n gg pp vv F7
      if (sub_status != 1)
        return(-3);

      if ( ((sysex[3] & 0x7c) >> 2) != 0 && ((sysex[3] & 0x7c) >> 2) != 2 && ((sysex[3] & 0x7c) >> 2) != 3 )
        return(-3);

      if ((sysex[3] & 0x7c) >> 2 == 0) // Voice parameter
      {
        setVoiceDataElement((sysex[4] & 0x7f) + ((sysex[3] & 0x03) * 128), sysex[5]);
	doRefreshVoice();
	return((sysex[4] & 0x7f) + ((sysex[3] & 0x03) * 128)+300);
      }
      else if ((sysex[3] & 0x7c) >> 2 == 3) // SDEX function parameter
      {
        // group 3: Synth_Dexed private functions (see
        // DexedSdexFunctionParams / docs/FORMATS.md); unknown parameters
        // are rejected without touching anything
        const uint16_t param = ((sysex[3] & 0x03) << 7) | (sysex[4] & 0x7f);
        if (!setSdexFunctionParam(param, sysex[5] & 0x7f))
          return(-17);
        ControllersRefresh();
        return(700 + param);
      }
      else if ((sysex[3] & 0x7c) >> 2 == 2) // Function parameter
      {
        if (sysex[4] < 64 || sysex[4] > 77)
          return(-4);

        switch (sysex[4])
        {
          case 64: // master tune, 50 = center (-50..+49 cents)
            setMasterTune(sysex[5] - 50);
            break;

          case 65: // pitch bend range
            setPitchbendRange(sysex[5]);
            break;

          case 66: // pitch bend step
            setPitchbendStep(sysex[5]);
            break;

          case 67: // portamento mode
            setPortamentoMode(sysex[5]);
            break;

          case 68: // portamento glissando
            setPortamentoGlissando(sysex[5]);
            break;

          case 69: // portamento time
            setPortamentoTime(sysex[5]);
            break;

          case 70: // modulation wheel range
            setModWheelRange(sysex[5]);
            break;

          case 71: // modulation wheel assign (bit 0 pitch, 1 amp, 2 EG bias)
            setModWheelTarget(sysex[5]);
            break;

          case 72: // foot controller range
            setFootControllerRange(sysex[5]);
            break;

          case 73: // foot controller assign
            setFootControllerTarget(sysex[5]);
            break;

          case 74: // breath controller range
            setBreathControllerRange(sysex[5]);
            break;

          case 75: // breath controller assign
            setBreathControllerTarget(sysex[5]);
            break;

          case 76: // after touch range
            setAftertouchRange(sysex[5]);
            break;

          case 77: // after touch assign
            setAftertouchTarget(sysex[5]);
            break;
        }

        ControllersRefresh();
        return(sysex[4]);
      }
      else
        return(-4);
      break;
    case 163: // 1 Voice bulk upload (VCED, 155 unpacked bytes)
      if (sub_status != 0 || format != 0)
        return(-5);

      if (((sysex[4] << 7) | sysex[5]) != 0x9b)
        return(-6);

      // checksum calculation
      for (uint8_t i = 0; i < 155 ; i++)
        bulk_checksum_calc -= sysex[i + 6];
      bulk_checksum_calc &= 0x7f;

      if (bulk_checksum_calc != bulk_checksum)
        return(-7);

      return(100);
      break;
    case 4104: // 1 Bank bulk upload
      if (sub_status != 0 || format != 9)
        return(-8);

      if (((sysex[4] << 7) | sysex[5]) != 0x1000)
        return(-9);

      // checksum calculation
      for (uint16_t i = 0; i < 4096 ; i++)
        bulk_checksum_calc -= sysex[i + 6];
      bulk_checksum_calc &= 0x7f;

      if (bulk_checksum_calc != bulk_checksum)
        return(-10);

      midi_bank_dump = true; // payload available via getBankDump()
      return(200);
      break;
    default:
      return(-11);
  }
}

// ---------------------------------------------------------------------
// SDEX function parameters: the "group 3" parameter changes and the
// function state dump address this table (see docs/FORMATS.md)
// ---------------------------------------------------------------------

bool Dexed::setSdexFunctionParam(uint16_t param, uint8_t value)
{
  switch (param)
  {
    case SDEX_FUNC_ENGINE_TYPE:
      setEngineType(constrain(value, 0, 2));
      return (true);
    case SDEX_FUNC_OUTPUT_STAGE:
      setOutputStage(value != 0);
      return (true);
    case SDEX_FUNC_COMPRESSOR:
      setCompressor(value != 0);
      return (true);
    case SDEX_FUNC_COMP_PRE_GAIN:
      setCompressorPreGain_dB(constrain(value, 0, 84) * 0.25f);
      return (true);
    case SDEX_FUNC_COMP_THRESHOLD:
      setCompressorThresh_dBFS(-(float)constrain(value, 0, 60));
      return (true);
    case SDEX_FUNC_COMP_RATIO:
      setCompressionRatio(constrain(value, 10, 160) / 10.0f);
      return (true);
    case SDEX_FUNC_COMP_ATTACK:
      setCompressorAttack_sec((constrain(value, 0, 99) + 1) / 1000.0f);
      return (true);
    case SDEX_FUNC_COMP_RELEASE:
      setCompressorRelease_sec((value + 1) * 0.01f);
      return (true);
    case SDEX_FUNC_COMP_MAKEUP:
      setCompressorMakeupGain_dB(constrain(value, 0, 84) * 0.25f);
      return (true);
    case SDEX_FUNC_MONO:
      setMonoMode(value != 0);
      return (true);
    case SDEX_FUNC_UNISON_VOICES:
      setUnison(constrain(value, 1, 16));
      return (true);
    case SDEX_FUNC_VELOCITY_SCALE:
      setVelocityScale((uint8_t)constrain(value, 0, 2));
      return (true);
    case SDEX_FUNC_GAIN:
      setGain(value / 100.0f);
      return (true);
    case SDEX_FUNC_PB_RANGE_UP:
      controllers.values_[kControllerPitchRangeUp] = constrain(value, 0, 12);
      return (true);
    case SDEX_FUNC_PB_RANGE_DN:
      controllers.values_[kControllerPitchRangeDn] = constrain(value, 0, 12);
      return (true);
    default:
      if (param >= SDEX_FUNC_WAVEFORM_OP && param < SDEX_FUNC_WAVEFORM_OP + 6)
      {
        setWaveform(param - SDEX_FUNC_WAVEFORM_OP, constrain(value, 0, WAVEFORM_CUSTOM));
        return (true);
      }
      if (param >= SDEX_FUNC_UNISON_DETUNE && param < SDEX_FUNC_UNISON_DETUNE + 16)
      {
        setUnisonDetune(param - SDEX_FUNC_UNISON_DETUNE,
                        constrain(value, 0, 126) - 63);
        return (true);
      }
      return (false);
  }
}

bool Dexed::getSdexFunctionParam(uint16_t param, uint8_t* value)
{
  if (value == nullptr)
    return (false);

  switch (param)
  {
    case SDEX_FUNC_ENGINE_TYPE:
      *value = getEngineType();
      return (true);
    case SDEX_FUNC_OUTPUT_STAGE:
      *value = getOutputStage() ? 1 : 0;
      return (true);
    case SDEX_FUNC_COMPRESSOR:
      *value = getCompressor() ? 1 : 0;
      return (true);
    case SDEX_FUNC_COMP_PRE_GAIN:
      // a disabled pre-gain (the -128 dB log2 marker) is not
      // representable on the wire: it reads back as 0 dB
      *value = (uint8_t)lroundf(constrain(getCompressorPreGain_dB(), 0.0f, 21.0f) / 0.25f);
      return (true);
    case SDEX_FUNC_COMP_THRESHOLD:
      *value = (uint8_t)lroundf(-constrain(getCompressorThresh_dBFS(), -60.0f, 0.0f));
      return (true);
    case SDEX_FUNC_COMP_RATIO:
      *value = (uint8_t)lroundf(constrain(getCompressionRatio(), 1.0f, 16.0f) * 10.0f);
      return (true);
    case SDEX_FUNC_COMP_ATTACK:
      *value = (uint8_t)lroundf(constrain(getCompressorAttack_sec(), 0.001f, 0.1f) * 1000.0f) - 1;
      return (true);
    case SDEX_FUNC_COMP_RELEASE:
      *value = (uint8_t)lroundf(constrain(getCompressorRelease_sec(), 0.01f, 1.28f) * 100.0f) - 1;
      return (true);
    case SDEX_FUNC_COMP_MAKEUP:
      *value = (uint8_t)lroundf(constrain(getCompressorMakeupGain_dB(), 0.0f, 21.0f) / 0.25f);
      return (true);
    case SDEX_FUNC_MONO:
      *value = getMonoMode() ? 1 : 0;
      return (true);
    case SDEX_FUNC_UNISON_VOICES:
      *value = getUnison();
      return (true);
    case SDEX_FUNC_VELOCITY_SCALE:
    {
      // the setter stores the mode as its offset/max pair
      uint8_t offset, max;
      getVelocityScale(&offset, &max);
      if (offset == 16 && max == 109)
        *value = MIDI_VELOCITY_SCALING_DX7;
      else if (offset == 6 && max == 119)
        *value = MIDI_VELOCITY_SCALING_DX7II;
      else
        *value = MIDI_VELOCITY_SCALING_OFF;
      return (true);
    }
    case SDEX_FUNC_GAIN:
      *value = (uint8_t)lroundf(constrain(getGain(), 0.0f, 1.27f) * 100.0f);
      return (true);
    case SDEX_FUNC_PB_RANGE_UP:
      *value = (uint8_t)constrain(controllers.values_[kControllerPitchRangeUp], 0, 12);
      return (true);
    case SDEX_FUNC_PB_RANGE_DN:
      *value = (uint8_t)constrain(controllers.values_[kControllerPitchRangeDn], 0, 12);
      return (true);
    default:
      if (param >= SDEX_FUNC_WAVEFORM_OP && param < SDEX_FUNC_WAVEFORM_OP + 6)
      {
        *value = getWaveform(param - SDEX_FUNC_WAVEFORM_OP);
        return (true);
      }
      if (param >= SDEX_FUNC_UNISON_DETUNE && param < SDEX_FUNC_UNISON_DETUNE + 16)
      {
        // the wire carries -63..+63 (the full +/-99 API range is
        // clamped here, and stale slots beyond the unison count read 0)
        *value = (uint8_t)(constrain((int)getUnisonDetune(param - SDEX_FUNC_UNISON_DETUNE), -63, 63) + 63);
        return (true);
      }
      return (false);
  }
}

int16_t Dexed::getVoiceSysex(uint8_t* buffer, uint16_t size)
{
  if ( buffer == NULL || size < DEXED_MIDI_SYSEX_VOICE_DUMP )
    return(-1);

  uint16_t i = 0;
  uint8_t checksum = 0;

  buffer[i++] = 0xf0;
  buffer[i++] = 0x43;                           // Yamaha
  buffer[i++] = 0x00 | (sysex_dump_device & 0x0f); // bulk dump, device number
  buffer[i++] = 0x00;                           // format: VCED
  buffer[i++] = 0x01;                           // byte count 155 as
  buffer[i++] = 0x1b;                           // 7-bit MSB/LSB pair

  // the internal voice data is the unpacked VCED layout (155 bytes
  // + the operator enable byte, which is not part of VCED)
  for (uint8_t v = 0; v < 155; v++)
  {
    buffer[i] = data[v];
    checksum -= buffer[i];
    i++;
  }

  buffer[i++] = checksum & 0x7f;
  buffer[i++] = 0xf7;

  return (i);
}

int16_t Dexed::getVoiceExtraSysex(uint8_t* buffer, uint16_t size)
{
  if ( buffer == NULL || size < DEXED_MIDI_SYSEX_VOICE_EXTRA )
    return(-1);

  uint16_t i = 0;
  uint8_t payload[8];
  uint8_t checksum = 0;

  // SDEX voice extension v2: the operator enable plus the TX81Z
  // waveform of every operator (global state that survives voice
  // loads, so it travels with the bundle). Receivers that only know
  // the v1 block reject this message (-15) without touching anything.
  payload[0] = DEXED_SDEX_MSG_VOICE_EXT_V2;
  payload[1] = data[155] & 0x3f; // operator enable, 6 bit on the wire
  for (uint8_t op = 0; op < 6; op++)                 // data op order:
    payload[2 + op] = op_waveform_[op] & 0x3f;        // OP6 .. OP1

  buffer[i++] = 0xf0;
  buffer[i++] = 0x43;
  buffer[i++] = 0x00 | (sysex_dump_device & 0x0f);
  buffer[i++] = DEXED_SDEX_FORMAT;
  buffer[i++] = 0x00;            // byte count 8 as 7-bit MSB/LSB pair
  buffer[i++] = 0x08;
  for (uint8_t v = 0; v < 8; v++)
  {
    buffer[i] = payload[v];
    checksum -= payload[v];
    i++;
  }
  buffer[i++] = checksum & 0x7f;
  buffer[i++] = 0xf7;

  return (i);
}

int16_t Dexed::getFunctionStateSysex(uint8_t* buffer, uint16_t size)
{
  if ( buffer == NULL || size < DEXED_MIDI_SYSEX_FUNCTION_STATE )
    return(-1);

  // the full table in ascending parameter order
  static const uint16_t params[] = {
      SDEX_FUNC_ENGINE_TYPE,  SDEX_FUNC_OUTPUT_STAGE, SDEX_FUNC_COMPRESSOR,
      SDEX_FUNC_COMP_PRE_GAIN, SDEX_FUNC_COMP_THRESHOLD,
      SDEX_FUNC_COMP_RATIO,  SDEX_FUNC_COMP_ATTACK, SDEX_FUNC_COMP_RELEASE,
      SDEX_FUNC_COMP_MAKEUP,
      SDEX_FUNC_WAVEFORM_OP + 0, SDEX_FUNC_WAVEFORM_OP + 1,
      SDEX_FUNC_WAVEFORM_OP + 2, SDEX_FUNC_WAVEFORM_OP + 3,
      SDEX_FUNC_WAVEFORM_OP + 4, SDEX_FUNC_WAVEFORM_OP + 5,
      SDEX_FUNC_MONO,        SDEX_FUNC_UNISON_VOICES,
      SDEX_FUNC_UNISON_DETUNE + 0,  SDEX_FUNC_UNISON_DETUNE + 1,
      SDEX_FUNC_UNISON_DETUNE + 2,  SDEX_FUNC_UNISON_DETUNE + 3,
      SDEX_FUNC_UNISON_DETUNE + 4,  SDEX_FUNC_UNISON_DETUNE + 5,
      SDEX_FUNC_UNISON_DETUNE + 6,  SDEX_FUNC_UNISON_DETUNE + 7,
      SDEX_FUNC_UNISON_DETUNE + 8,  SDEX_FUNC_UNISON_DETUNE + 9,
      SDEX_FUNC_UNISON_DETUNE + 10, SDEX_FUNC_UNISON_DETUNE + 11,
      SDEX_FUNC_UNISON_DETUNE + 12, SDEX_FUNC_UNISON_DETUNE + 13,
      SDEX_FUNC_UNISON_DETUNE + 14, SDEX_FUNC_UNISON_DETUNE + 15,
      SDEX_FUNC_VELOCITY_SCALE, SDEX_FUNC_GAIN,
      SDEX_FUNC_PB_RANGE_UP, SDEX_FUNC_PB_RANGE_DN};
  const uint8_t count = sizeof(params) / sizeof(params[0]);

  uint16_t i = 0;
  uint8_t checksum = 0;

  buffer[i++] = 0xf0;
  buffer[i++] = 0x43;
  buffer[i++] = 0x00 | (sysex_dump_device & 0x0f);
  buffer[i++] = DEXED_SDEX_FORMAT;
  buffer[i++] = 0x00;            // byte count 76 as 7-bit MSB/LSB pair
  buffer[i++] = 76;
  buffer[i] = DEXED_SDEX_MSG_FUNCTION_STATE;
  checksum -= buffer[i++];
  buffer[i] = count;
  checksum -= buffer[i++];
  for (uint8_t p = 0; p < count; p++)
  {
    uint8_t value = 0;
    getSdexFunctionParam(params[p], &value);
    buffer[i] = (uint8_t)(params[p] & 0x7f);
    checksum -= buffer[i++];
    buffer[i] = value;
    checksum -= buffer[i++];
  }
  buffer[i++] = checksum & 0x7f;
  buffer[i++] = 0xf7;

  return (i);
}

int16_t Dexed::getBankSysex(const uint8_t* voices, uint16_t count,
                            uint8_t* buffer, uint16_t size)
{
  if ( buffer == NULL || voices == NULL || count == 0 || count > 32
       || size < DEXED_MIDI_SYSEX_BANK_DUMP )
    return(-1);

  uint16_t i = 0;
  uint8_t checksum = 0;

  buffer[i++] = 0xf0;
  buffer[i++] = 0x43;
  buffer[i++] = 0x00 | (sysex_dump_device & 0x0f);
  buffer[i++] = 0x09;            // format: VMEM bank
  buffer[i++] = 0x20;            // byte count 4096 as 7-bit MSB/LSB pair
  buffer[i++] = 0x00;

  for (uint8_t v = 0; v < 32; v++)
  {
    uint8_t packed[128];

    if ( v < count )
      pack_voice(voices + v * NUM_VOICE_PARAMETERS, packed);
    else
      memset(packed, 0, sizeof(packed)); // uninitialized bank slots

    for (uint8_t b = 0; b < 128; b++)
    {
      buffer[i] = packed[b];
      checksum -= buffer[i];
      i++;
    }
  }

  buffer[i++] = checksum & 0x7f;
  buffer[i++] = 0xf7;

  return (i);
}

bool Dexed::hasBankDump(void)
{
  return (midi_bank_dump);
}

int16_t Dexed::getBankDump(uint8_t* buffer, uint16_t size)
{
  if ( buffer == NULL || size < DEXED_MIDI_SYSEX_BANK_PAYLOAD || !midi_bank_dump )
    return(-1);

  memcpy(buffer, midi_sysex + 6, DEXED_MIDI_SYSEX_BANK_PAYLOAD);
  midi_bank_dump = false;

  return (DEXED_MIDI_SYSEX_BANK_PAYLOAD);
}

int16_t Dexed::getBankVoice(const uint8_t* dump, uint16_t size,
                            uint8_t index, uint8_t* packed_voice)
{
  if ( dump == NULL || packed_voice == NULL || index > 31 )
    return(-1);

  uint16_t offset;

  if ( size == DEXED_MIDI_SYSEX_BANK_DUMP )
  {
    // complete message: validate the header and the checksum before
    // trusting any of its bytes
    if ( dump[0] != 0xf0 || dump[1] != 0x43
         || ((dump[2] & 0x70) >> 4) != 0
         || (dump[3] & 0x7f) != 0x09
         || ((dump[4] << 7) | dump[5]) != DEXED_MIDI_SYSEX_BANK_PAYLOAD
         || dump[DEXED_MIDI_SYSEX_BANK_DUMP - 1] != 0xf7 )
      return(-2);

    uint8_t checksum = 0;
    for (uint16_t i = 0; i < DEXED_MIDI_SYSEX_BANK_PAYLOAD; i++)
      checksum -= dump[i + 6];
    if ( (checksum & 0x7f) != dump[DEXED_MIDI_SYSEX_BANK_DUMP - 2] )
      return(-2);

    offset = 6;
  }
  else if ( size == DEXED_MIDI_SYSEX_BANK_PAYLOAD )
  {
    offset = 0; // bare payload (e.g. from getBankDump()): no checksum
  }
  else
    return(-1);

  memcpy(packed_voice, dump + offset + index * 128, 128);

  return (128);
}

/*
 * processMidi() feeds a raw MIDI byte stream into the synth: Note On/Off
 * (including Note On with velocity 0), Control Change, Channel
 * Aftertouch, Pitch Bend and Yamaha DX7 SysEx (parameter change, 1
 * voice bulk dump, 32 voice bank bulk dump, dump request) are parsed
 * and dispatched.
 *
 * The parser keeps its state between calls, so the buffer may end in
 * the middle of a message, contain running status, or hold a SysEx
 * that a later call completes with 0xf7. System real-time bytes
 * (0xf8-0xff) are ignored anywhere in the stream, as the MIDI
 * specification allows them to be interleaved with any message.
 *
 * Returns the number of complete messages dispatched to the synth.
 *
 * The status of the last completed SysEx is available through
 * getLastSysexStatus(): the checkSystemExclusive() codes, plus -12 for
 * a message longer than DEXED_MIDI_SYSEX_MAX (discarded). A received
 * voice bulk dump is loaded immediately; a bank bulk dump is only
 * checksum-validated (there is no bank memory to store it). A dump
 * request (500) is answered by the caller: getVoiceSysex() builds the
 * complete 1-voice bulk dump message of the current voice, ready to
 * be sent back over MIDI.
 */
uint16_t Dexed::processMidi(const uint8_t* buffer, uint16_t len)
{
  uint16_t messages = 0;

  for (uint16_t i = 0; i < len; i++)
  {
    if ( processMidiByte(buffer[i]) )
      messages++;
  }

  return (messages);
}

void Dexed::setMidiChannel(uint8_t channel)
{
  // 0 = omni (react on every channel), 1..16 = fixed MIDI channel
  midi_channel = constrain(channel, 0, 16);
}

uint8_t Dexed::getMidiChannel(void)
{
  return (midi_channel);
}

void Dexed::setCCMapping(uint8_t control, uint8_t cc)
{
  if (control >= MIDI_CC_MAP_SIZE)
    return;

  // a CC can only be mapped once: drop it from whichever control held it
  // before (the default map itself is conflict-free)
  if (cc != 0)
  {
    for (uint8_t i = 0; i < MIDI_CC_MAP_SIZE; i++)
    {
      if (i != control && cc_map[i] == cc)
        cc_map[i] = 0;
    }
  }
  cc_map[control] = cc;
}

uint8_t Dexed::getCCMapping(uint8_t control)
{
  if (control >= MIDI_CC_MAP_SIZE)
    return (0);

  return (cc_map[control]);
}

int16_t Dexed::getLastSysexStatus(void)
{
  return (midi_sysex_status);
}

bool Dexed::processMidiByte(uint8_t byte)
{
  // system real-time: may appear everywhere, never touches parser state
  if ( byte >= 0xf8 )
    return (false);

  if ( midi_sysex_active )
  {
    if ( byte == 0xf7 ) // EOX: the SysEx is complete
    {
      // the terminator is part of the message, checkSystemExclusive()
      // expects it as the last byte (when the buffer overran, the F7
      // only ends the discarded message)
      if ( midi_sysex_len < DEXED_MIDI_SYSEX_MAX )
        midi_sysex[midi_sysex_len++] = byte;
      processMidiSysexEnd();
      midi_running_status = 0;
      midi_data_len = 0;
      return (true);
    }

    if ( byte < 0x80 ) // SysEx data bytes are 7 bit
    {
      if ( midi_sysex_len < DEXED_MIDI_SYSEX_MAX )
        midi_sysex[midi_sysex_len++] = byte;
      else
        midi_sysex_overflow = true;
      return (false);
    }

    // any other status byte inside a SysEx aborts the (malformed)
    // message, the new status byte is handled below
    midi_sysex_active = false;
  }

  if ( byte >= 0x80 )
  {
    if ( byte == 0xf0 ) // SysEx start: collect until EOX
    {
      midi_sysex_active = true;
      midi_sysex_overflow = false;
      midi_bank_dump = false;
      midi_sysex_len = 1;
      midi_sysex[0] = 0xf0;
      midi_running_status = 0;
      midi_data_len = 0;
      return (false);
    }

    if ( byte >= 0xf1 ) // system common: unused, cancels running status
    {
      midi_running_status = 0;
      midi_data_len = 0;
      return (false);
    }

    // channel voice message: becomes the new running status
    midi_running_status = byte;
    midi_data_len = 0;
    // only program change and channel aftertouch carry one data byte
    uint8_t type = byte & 0xf0;
    midi_data_expected = (type == 0xc0 || type == 0xd0) ? 1 : 2;
    return (false);
  }

  if ( midi_running_status == 0 ) // stray data byte without status
    return (false);

  midi_data[midi_data_len++] = byte;
  if ( midi_data_len < midi_data_expected )
    return (false);

  // message complete: dispatch it and keep the running status
  uint8_t data1 = midi_data[0];
  uint8_t data2 = (midi_data_expected > 1) ? midi_data[1] : 0;
  midi_data_len = 0;
  processMidiMessage(midi_running_status, data1, data2);
  return (true);
}

void Dexed::processMidiMessage(uint8_t status, uint8_t data1, uint8_t data2)
{
  // 0 = omni, otherwise 1..16 is compared against the raw channel
  if ( midi_channel != 0 && (status & 0x0f) != midi_channel - 1 )
    return;

  switch (status & 0xf0)
  {
    case 0x80: // note off
      keyup(data1);
      break;

    case 0x90: // note on (velocity 0 means note off)
      if ( data2 == 0 )
        keyup(data1);
      else
        keydown(data1, data2);
      break;

    case 0xb0: // control change
      processMidiControlChange(data1, data2);
      break;

    case 0xd0: // channel aftertouch
      setAftertouch(data1);
      ControllersRefresh();
      break;

    case 0xe0: // pitch bend (data1 = LSB, data2 = MSB)
      setPitchbend(data1, data2);
      break;

    default: // 0xa0 poly aftertouch / 0xc0 program change: unused
      break;
  }
}

void Dexed::processMidiControlChange(uint8_t cc, uint8_t value)
{
  // resolve the incoming CC through the remappable dispatch table
  for (uint8_t control = 0; control < MIDI_CC_MAP_SIZE; control++)
  {
    if (cc_map[control] != cc)
      continue;

    switch (control)
    {
      case CC_MOD_WHEEL: // modulation wheel
        setModWheel(value);
        ControllersRefresh();
        break;

      case CC_BREATH: // breath controller
        setBreathController(value);
        ControllersRefresh();
        break;

      case CC_FOOT: // foot controller
        setFootController(value);
        ControllersRefresh();
        break;

      case CC_PORTAMENTO_TIME: // portamento time (0 = portamento off)
        setPortamentoTime(value);
        break;

      case CC_SUSTAIN: // sustain pedal
        setSustain(value >= 64);
        break;

      case CC_PORTAMENTO_MODE: // portamento on/off
        setPortamentoMode(value >= 64);
        break;

      case CC_SOSTENUTO: // sostenuto pedal
        setSostenuto(value >= 64);
        break;

      case CC_COMPRESSOR: // Q24 compressor on/off
        setCompressor(value >= 64);
        break;

      case CC_OUTPUT_STAGE: // DX7 voice DAC quantization on/off
        setOutputStage(value >= 64);
        break;

      case CC_FILTER_CUTOFF: // Q24 lowpass cutoff (0 = closed .. 127 = open)
        setFilterCutoff(value / 127.0);
        break;

      case CC_FILTER_RESONANCE: // Q24 lowpass resonance (0..1)
        setFilterResonance(value / 127.0);
        break;

      case CC_ALL_SOUND_OFF: // all sound off
        panic();
        break;

      case CC_RESET_ALL_CONTROLLERS: // reset all controllers
        resetControllers();
        break;

      case CC_ALL_NOTES_OFF: // all notes off
        notesOff();
        break;
    }
    return;
  }
  // default: unmapped/unsupported controller
}

void Dexed::processMidiSysexEnd(void)
{
  midi_sysex_active = false;

  if ( midi_sysex_overflow )
  {
    midi_sysex_status = -12; // longer than DEXED_MIDI_SYSEX_MAX, discarded
    return;
  }

  midi_sysex_status = checkSystemExclusive(midi_sysex, midi_sysex_len);

  if ( midi_sysex_status == 100 ) // 1 voice bulk dump: load the voice
  {
    // the 155 unpacked VCED voice bytes follow the 6 header bytes; a
    // bank dump (200) is only validated, there is no bank memory here
    loadVoiceParameters(midi_sysex + 6);
  }
}

uint32_t Dexed::getXRun(void)
{
  return (xrun);
}

uint16_t Dexed::getRenderTimeMax(void)
{
  return (render_time_max);
}

void Dexed::resetRenderTimeMax(void)
{
  render_time_max = 0;
}

void Dexed::ControllersRefresh(void)
{
  controllers.refresh();
}

void Dexed::setMasterTune(int8_t mastertune)
{
  mastertune = constrain(mastertune, -99, 99);

  masterTuneCents = mastertune;
  controllers.masterTune = (int(mastertune / 100.0 * 0x4000) << 11) * (1.0 / 12.0);
}

int8_t Dexed::getMasterTune(void)
{
  // controllers.masterTune holds the scaled pitch factor used by the
  // engine, the plain setting (in cents, 0 = center) is kept separately
  return (masterTuneCents);
}

void Dexed::setModWheel(uint8_t value)
{
  value = constrain(value, 0, 127);

  controllers.modwheel_cc = value;
}

uint8_t Dexed::getModWheel(void)
{
  return (controllers.modwheel_cc);
}

void Dexed::setBreathController(uint8_t value)
{
  value = constrain(value, 0, 127);

  controllers.breath_cc = value;
}

uint8_t Dexed::getBreathController(void)
{
  return (controllers.breath_cc);
}

void Dexed::setFootController(uint8_t value)
{
  value = constrain(value, 0, 127);

  controllers.foot_cc = value;
}

uint8_t Dexed::getFootController(void)
{
  return (controllers.foot_cc);
}

void Dexed::setAftertouch(uint8_t value)
{
  value = constrain(value, 0, 127);

  controllers.aftertouch_cc = value;
}

uint8_t Dexed::getAftertouch(void)
{
  return (controllers.aftertouch_cc);
}

void Dexed::setPitchbend(uint8_t value1, uint8_t value2)
{
  setPitchbend(uint16_t(((value2 & 0x7f) << 7) | (value1 & 0x7f)));
}

void Dexed::setPitchbend(int16_t value)
{
  value = constrain(value, -8192, 8191);

  controllers.values_[kControllerPitch] = value + 0x2000; // -8192 to +8191 --> 0 to 16383
  setPitchbend(uint16_t(value + 0x2000)); // -8192 to +8191 --> 0 to 16383
}

void Dexed::setPitchbend(uint16_t value)
{
  controllers.values_[kControllerPitch] = (value & 0x3fff);
}

int16_t Dexed::getPitchbend(void)
{
  return (controllers.values_[kControllerPitch] - 0x2000);
}

void Dexed::setPitchbendRange(uint8_t range)
{
  range = constrain(range, 0, 12);

  // symmetric: both directions get the same range
  controllers.values_[kControllerPitchRange] = range;
  controllers.values_[kControllerPitchRangeUp] = range;
  controllers.values_[kControllerPitchRangeDn] = range;
}

void Dexed::setPitchbendRange(uint8_t range_up, uint8_t range_dn)
{
  range_up = constrain(range_up, 0, 12);
  range_dn = constrain(range_dn, 0, 12);

  controllers.values_[kControllerPitchRangeUp] = range_up;
  controllers.values_[kControllerPitchRangeDn] = range_dn;
  // the symmetric mirror is the lower of the two: the equal-range case
  // (the only case the DX7 function parameter can express) reads back
  // identically
  controllers.values_[kControllerPitchRange] = (range_up == range_dn) ? range_up : 0;
}

uint8_t Dexed::getPitchbendRange(void)
{
  return (controllers.values_[kControllerPitchRange]);
}

uint8_t Dexed::getPitchbendRangeUp(void)
{
  return (controllers.values_[kControllerPitchRangeUp]);
}

uint8_t Dexed::getPitchbendRangeDn(void)
{
  return (controllers.values_[kControllerPitchRangeDn]);
}

void Dexed::setPitchbendStep(uint8_t step)
{
  step = constrain(step, 0, 12);

  controllers.values_[kControllerPitchStep] = step;
}

uint8_t Dexed::getPitchbendStep(void)
{
  return (controllers.values_[kControllerPitchStep]);
}

void Dexed::setModWheelRange(uint8_t range)
{
  range = constrain(range, 0, 12);

  controllers.wheel.setRange(range);
}

uint8_t Dexed::getModWheelRange(void)
{
  return (controllers.wheel.getRange());
}

void Dexed::setModWheelTarget(uint8_t target)
{
  target = constrain(target, 0, 7);

  controllers.wheel.setTarget(target);
}

uint8_t Dexed::getModWheelTarget(void)
{
  return (controllers.wheel.getTarget());
}

void Dexed::setFootControllerRange(uint8_t range)
{
  range = constrain(range, 0, 12);

  controllers.foot.setRange(range);
}

uint8_t Dexed::getFootControllerRange(void)
{
  return (controllers.foot.getRange());
}

void Dexed::setFootControllerTarget(uint8_t target)
{
  target = constrain(target, 0, 7);

  controllers.foot.setTarget(target);
}

uint8_t Dexed::getFootControllerTarget(void)
{
  return (controllers.foot.getTarget());
}

void Dexed::setBreathControllerRange(uint8_t range)
{
  range = constrain(range, 0, 12);

  controllers.breath.setRange(range);
}

uint8_t Dexed::getBreathControllerRange(void)
{
  return (controllers.breath.getRange());
}

void Dexed::setBreathControllerTarget(uint8_t target)
{
  target = constrain(target, 0, 7);

  controllers.breath.setTarget(target);
}

uint8_t Dexed::getBreathControllerTarget(void)
{
  return (controllers.breath.getTarget());
}

void Dexed::setAftertouchRange(uint8_t range)
{
  range = constrain(range, 0, 12);

  controllers.at.setRange(range);
}

uint8_t Dexed::getAftertouchRange(void)
{
  return (controllers.at.getRange());
}

void Dexed::setAftertouchTarget(uint8_t target)
{
  target = constrain(target, 0, 7);

  controllers.at.setTarget(target);
}

uint8_t Dexed::getAftertouchTarget(void)
{
  return (controllers.at.getTarget());
}

void Dexed::setFilterCutoff(float cutoff)
{
  fx.Cutoff = cutoff;
}

float Dexed::getFilterCutoff(void)
{
  return (fx.Cutoff);
}

void Dexed::setFilterResonance(float resonance)
{
  fx.Reso = resonance;
}

float Dexed::getFilterResonance(void)
{
  return (fx.Reso);
}

void Dexed::setGain(float gain)
{
  fx.Gain = gain;
}

float Dexed::getGain(void)
{
  return (fx.Gain);
}

void Dexed::setOPRateAll(uint8_t rate)
{
  rate = constrain(rate, 0, 99);

  for (uint8_t op = 0; op < 6; op++)
  {
    for (uint8_t step = 0; step < 4; step++)
    {
      data[(op * 21) + DEXED_OP_EG_R1 + step] = rate;
    }
  }
  doRefreshVoice();
}

void Dexed::setOPLevelAll(uint8_t level)
{
  level = constrain(level, 0, 99);

  for (uint8_t op = 0; op < 6; op++)
  {
    for (uint8_t step = 0; step < 4; step++)
    {
      data[(op * 21) + DEXED_OP_EG_L1 + step] = level;
    }
  }
  doRefreshVoice();
}

void Dexed::setOPRateAllModulator(uint8_t step, uint8_t rate)
{
  uint8_t op_carrier = controllers.core->get_carrier_operators(data[134]); // look for carriers

  rate = constrain(rate, 0, 99);
  step = constrain(step, 0, 3);

  for (uint8_t op = 0; op < 6; op++)
  {
    if ((op_carrier & (1 << op)) == 0)
      data[(op * 21) + DEXED_OP_EG_R1 + step] = rate;
  }
  doRefreshVoice();
}

void Dexed::setOPLevelAllModulator(uint8_t step, uint8_t level)
{
  uint8_t op_carrier = controllers.core->get_carrier_operators(data[134]); // look for carriers

  step = constrain(step, 0, 3);
  level = constrain(level, 0, 99);

  for (uint8_t op = 0; op < 6; op++)
  {
    if ((op_carrier & (1 << op)) == 0)
      data[(op * 21) + DEXED_OP_EG_L1 + step] = level;
  }
  doRefreshVoice();
}

void Dexed::setOPRateAllCarrier(uint8_t step, uint8_t rate)
{
  uint8_t op_carrier = controllers.core->get_carrier_operators(data[134]); // look for carriers

  rate = constrain(rate, 0, 99);
  step = constrain(step, 0, 3);

  for (uint8_t op = 0; op < 6; op++)
  {
    if ((op_carrier & (1 << op)) == 1)
      data[(op * 21) + DEXED_OP_EG_R1 + step] = rate;
  }
  doRefreshVoice();
}

void Dexed::setOPLevelAllCarrier(uint8_t step, uint8_t level)
{
  uint8_t op_carrier = controllers.core->get_carrier_operators(data[134]); // look for carriers

  level = constrain(level, 0, 99);
  step = constrain(step, 0, 3);

  for (uint8_t op = 0; op < 6; op++)
  {
    if ((op_carrier & (1 << op)) == 1)
      data[(op * 21) + DEXED_OP_EG_L1 + step] = level;
  }
  doRefreshVoice();
}

void Dexed::setOPRate(uint8_t op, uint8_t step, uint8_t rate)
{
  op = constrain(op, 0, 5);
  step = constrain(step, 0, 3);
  rate = constrain(rate, 0, 99);

  data[(op * 21) + DEXED_OP_EG_R1 + step] = rate;
  doRefreshVoice();
}

uint8_t Dexed::getOPRate(uint8_t op, uint8_t step)
{
  op = constrain(op, 0, 5);
  step = constrain(step, 0, 3);

  return (data[(op * 21) + DEXED_OP_EG_R1 + step]);
}

void Dexed::setOPLevel(uint8_t op, uint8_t step, uint8_t level)
{
  op = constrain(op, 0, 5);
  step = constrain(step, 0, 3);
  level = constrain(level, 0, 99);

  data[(op * 21) + DEXED_OP_EG_L1 + step] = level;
  doRefreshVoice();
}

uint8_t Dexed::getOPLevel(uint8_t op, uint8_t step)
{
  op = constrain(op, 0, 5);
  step = constrain(step, 0, 3);

  return (data[(op * 21) + DEXED_OP_EG_L1 + step]);
}

void Dexed::setOPKeyboardLevelScalingBreakPoint(uint8_t op, uint8_t level)
{
  op = constrain(op, 0, 5);
  level = constrain(level, 0, 99);

  data[(op * 21) + DEXED_OP_LEV_SCL_BRK_PT] = level;
  doRefreshVoice();
}

uint8_t Dexed::getOPKeyboardLevelScalingBreakPoint(uint8_t op)
{
  op = constrain(op, 0, 5);

  return (data[(op * 21) + DEXED_OP_LEV_SCL_BRK_PT]);
}

void Dexed::setOPKeyboardLevelScalingDepthLeft(uint8_t op, uint8_t depth)
{
  op = constrain(op, 0, 5);
  depth = constrain(depth, 0, 99);

  data[(op * 21) + DEXED_OP_SCL_LEFT_DEPTH] = depth;
  doRefreshVoice();
}

uint8_t Dexed::getOPKeyboardLevelScalingDepthLeft(uint8_t op)
{
  op = constrain(op, 0, 5);

  return (data[(op * 21) + DEXED_OP_SCL_LEFT_DEPTH]);
}

void Dexed::setOPKeyboardLevelScalingDepthRight(uint8_t op, uint8_t depth)
{
  op = constrain(op, 0, 5);
  depth = constrain(depth, 0, 99);

  data[(op * 21) + DEXED_OP_SCL_RGHT_DEPTH] = depth;
  doRefreshVoice();
}

uint8_t Dexed::getOPKeyboardLevelScalingDepthRight(uint8_t op)
{
  op = constrain(op, 0, 5);

  return (data[(op * 21) + DEXED_OP_SCL_RGHT_DEPTH]);
}

void Dexed::setOPKeyboardLevelScalingCurveLeft(uint8_t op, uint8_t curve)
{
  op = constrain(op, 0, 5);
  curve = constrain(curve, 0, 3);

  data[(op * 21) + DEXED_OP_SCL_LEFT_CURVE] = curve;
  doRefreshVoice();
}

uint8_t Dexed::getOPKeyboardLevelScalingCurveLeft(uint8_t op)
{
  op = constrain(op, 0, 5);

  return (data[(op * 21) + DEXED_OP_SCL_LEFT_CURVE]);
}

void Dexed::setOPKeyboardLevelScalingCurveRight(uint8_t op, uint8_t curve)
{
  op = constrain(op, 0, 5);
  curve = constrain(curve, 0, 3);

  data[(op * 21) + DEXED_OP_SCL_RGHT_CURVE] = curve;
  doRefreshVoice();
}

uint8_t Dexed::getOPKeyboardLevelScalingCurveRight(uint8_t op)
{
  op = constrain(op, 0, 5);

  return (data[(op * 21) + DEXED_OP_SCL_RGHT_CURVE]);
}

void Dexed::setOPKeyboardRateScale(uint8_t op, uint8_t scale)
{
  op = constrain(op, 0, 5);
  scale = constrain(scale, 0, 7);

  data[(op * 21) + DEXED_OP_OSC_RATE_SCALE] = scale;
  doRefreshVoice();
}

uint8_t Dexed::getOPKeyboardRateScale(uint8_t op)
{
  op = constrain(op, 0, 5);

  return (data[(op * 21) + DEXED_OP_OSC_RATE_SCALE]);
}

void Dexed::setOPAmpModulationSensity(uint8_t op, uint8_t sensitivity)
{
  op = constrain(op, 0, 5);
  sensitivity = constrain(sensitivity, 0, 3);

  data[(op * 21) + DEXED_OP_AMP_MOD_SENS] = sensitivity;
  doRefreshVoice();
}

uint8_t Dexed::getOPAmpModulationSensity(uint8_t op)
{
  op = constrain(op, 0, 5);

  return (data[(op * 21) + DEXED_OP_AMP_MOD_SENS]);
}

void Dexed::setOPKeyboardVelocitySensity(uint8_t op, uint8_t sensitivity)
{
  op = constrain(op, 0, 5);
  sensitivity = constrain(sensitivity, 0, 7);

  data[(op * 21) + DEXED_OP_KEY_VEL_SENS] = sensitivity;
  doRefreshVoice();
}

uint8_t Dexed::getOPKeyboardVelocitySensity(uint8_t op)
{
  op = constrain(op, 0, 5);

  return (data[(op * 21) + DEXED_OP_KEY_VEL_SENS]);
}

void Dexed::setOPOutputLevel(uint8_t op, uint8_t level)
{
  op = constrain(op, 0, 5);
  level = constrain(level, 0, 99);

  data[(op * 21) + DEXED_OP_OUTPUT_LEV] = level;
  doRefreshVoice();
}

uint8_t Dexed::getOPOutputLevel(uint8_t op)
{
  op = constrain(op, 0, 5);

  return (data[(op * 21) + DEXED_OP_OUTPUT_LEV]);
}

void Dexed::setOPMode(uint8_t op, uint8_t mode)
{
  op = constrain(op, 0, 5);
  mode = constrain(mode, 0, 1);

  data[(op * 21) + DEXED_OP_OSC_MODE] = mode;
  doRefreshVoice();
}

uint8_t Dexed::getOPMode(uint8_t op)
{
  op = constrain(op, 0, 5);

  return (data[(op * 21) + DEXED_OP_OSC_MODE]);
}

void Dexed::setOPFrequencyCoarse(uint8_t op, uint8_t frq_coarse)
{
  op = constrain(op, 0, 5);
  frq_coarse = constrain(frq_coarse, 0, 31);

  data[(op * 21) + DEXED_OP_FREQ_COARSE] = frq_coarse;
  doRefreshVoice();
}

uint8_t Dexed::getOPFrequencyCoarse(uint8_t op)
{
  op = constrain(op, 0, 5);

  return (data[(op * 21) + DEXED_OP_FREQ_COARSE ]);
}

void Dexed::setOPFrequencyFine(uint8_t op, uint8_t frq_fine)
{
  op = constrain(op, 0, 5);
  frq_fine = constrain(frq_fine, 0, 99);

  data[(op * 21) + DEXED_OP_FREQ_FINE] = frq_fine;
  doRefreshVoice();
}

uint8_t Dexed::getOPFrequencyFine(uint8_t op)
{
  op = constrain(op, 0, 5);

  return (data[(op * 21) + DEXED_OP_FREQ_FINE]);
}

void Dexed::setOPDetune(uint8_t op, uint8_t detune)
{
  op = constrain(op, 0, 5);
  detune = constrain(detune, 0, 14);

  data[(op * 21) + DEXED_OP_OSC_DETUNE] = detune;
  doRefreshVoice();
}

uint8_t Dexed::getOPDetune(uint8_t op)
{
  op = constrain(op, 0, 5);

  return (data[(op * 21) + DEXED_OP_OSC_DETUNE]);
}

void Dexed::setPitchRate(uint8_t step, uint8_t rate)
{
  step = constrain(step, 0, 3);
  rate = constrain(rate, 0, 99);

  data[DEXED_VOICE_OFFSET + DEXED_PITCH_EG_R1 + step] = rate;
  doRefreshVoice();
}

uint8_t Dexed::getPitchRate(uint8_t step)
{
  step = constrain(step, 0, 3);

  return (data[DEXED_VOICE_OFFSET + DEXED_PITCH_EG_R1 + step]);
}

void Dexed::setPitchLevel(uint8_t step, uint8_t level)
{
  step = constrain(step, 0, 3);
  level = constrain(level, 0, 99);

  data[DEXED_VOICE_OFFSET + DEXED_PITCH_EG_L1 + step] = level;
  doRefreshVoice();
}

uint8_t Dexed::getPitchLevel(uint8_t step)
{
  step = constrain(step, 0, 3);

  return (data[DEXED_VOICE_OFFSET + DEXED_PITCH_EG_L1 + step]);
}

void Dexed::setAlgorithm(uint8_t algorithm)
{
  algorithm  = constrain(algorithm, 0, 31);

  data[DEXED_VOICE_OFFSET + DEXED_ALGORITHM] = algorithm;
  doRefreshVoice();
}

uint8_t Dexed::getAlgorithm(void)
{
  return (data[DEXED_VOICE_OFFSET + DEXED_ALGORITHM]);
}

void Dexed::setFeedback(uint8_t feedback)
{
  feedback  = constrain(feedback, 0, 31);

  data[DEXED_VOICE_OFFSET + DEXED_FEEDBACK] = feedback;
  doRefreshVoice();
}

uint8_t Dexed::getFeedback(void)
{
  return (data[DEXED_VOICE_OFFSET + DEXED_FEEDBACK]);
}

void Dexed::setOscillatorSync(bool sync)
{
  data[DEXED_VOICE_OFFSET + DEXED_OSC_KEY_SYNC] = sync;
  doRefreshVoice();
}

bool Dexed::getOscillatorSync(void)
{
  return (data[DEXED_VOICE_OFFSET + DEXED_OSC_KEY_SYNC]);
}

// ==== TX81Z operator waveforms ====
// Not part of the 156 byte DX7 patch: a global per-instance setting
// that stays active across voice loads. Waveform 8 selects the
// custom table uploaded with setCustomWave().

void Dexed::setWaveform(uint8_t op, uint8_t waveform) {
  if (op >= 6)
    return;

  uint8_t wf = waveform;
  if (wf == WAVEFORM_CUSTOM && !op_custom_used_[op])
    wf = 0;            // no custom table uploaded (yet)
  else if (wf > WAVEFORM_CUSTOM)
    wf = 0;

  op_waveform_[op] = wf;
  controllers.op_waveform[op] = wf;
  controllers.op_custom[op] = (wf == WAVEFORM_CUSTOM) ? op_custom_wave_[op] : nullptr;
}

uint8_t Dexed::getWaveform(uint8_t op) {
  return (op < 6) ? op_waveform_[op] : 0;
}

void Dexed::setCustomWave(uint8_t op, const int32_t *samples) {
  if (op >= 6 || samples == nullptr)
    return;

  memcpy(op_custom_wave_[op], samples, sizeof(op_custom_wave_[op]));
  op_custom_used_[op] = true;
  op_waveform_[op] = WAVEFORM_CUSTOM;
  controllers.op_waveform[op] = WAVEFORM_CUSTOM;
  controllers.op_custom[op] = op_custom_wave_[op];
}

void Dexed::clearCustomWave(uint8_t op) {
  if (op >= 6)
    return;

  memset(op_custom_wave_[op], 0, sizeof(op_custom_wave_[op]));
  op_custom_used_[op] = false;
  if (op_waveform_[op] == WAVEFORM_CUSTOM)
    setWaveform(op, 0);
}

void Dexed::setLFOSpeed(uint8_t speed)
{
  speed  = constrain(speed, 0, 99);

  data[DEXED_VOICE_OFFSET + DEXED_LFO_SPEED] = speed;
  lfo.reset(data + 137);
}

uint8_t Dexed::getLFOSpeed(void)
{
  return (data[DEXED_VOICE_OFFSET + DEXED_LFO_SPEED]);
}

void Dexed::setLFODelay(uint8_t delay)
{
  delay  = constrain(delay, 0, 99);

  data[DEXED_VOICE_OFFSET + DEXED_LFO_DELAY] = delay;
  lfo.reset(data + 137);
}

uint8_t Dexed::getLFODelay(void)
{
  return (data[DEXED_VOICE_OFFSET + DEXED_LFO_DELAY]);
}

void Dexed::setLFOPitchModulationDepth(uint8_t depth)
{
  depth = constrain(depth, 0, 99);

  data[DEXED_VOICE_OFFSET + DEXED_LFO_PITCH_MOD_DEP] = depth;
  lfo.reset(data + 137);
}

uint8_t Dexed::getLFOPitchModulationDepth(void)
{
  return (data[DEXED_VOICE_OFFSET + DEXED_LFO_PITCH_MOD_DEP]);
}

void Dexed::setLFOAmpModulationDepth(uint8_t depth)
{
  depth = constrain(depth, 0, 99);

  data[DEXED_VOICE_OFFSET + DEXED_LFO_AMP_MOD_DEP] = depth;
  lfo.reset(data + 137);
}

uint8_t Dexed::getLFOAmpModulationDepth(void)
{
  return (data[DEXED_VOICE_OFFSET + DEXED_LFO_AMP_MOD_DEP]);
}

void Dexed::setLFOSync(bool sync)
{
  data[DEXED_VOICE_OFFSET + DEXED_LFO_SYNC] = sync;
}

bool Dexed::getLFOSync(void)
{
  return (data[DEXED_VOICE_OFFSET + DEXED_LFO_SYNC]);
  lfo.reset(data + 137);
}

void Dexed::setLFOWaveform(uint8_t waveform)
{
  waveform = constrain(waveform, 0, 5);

  data[DEXED_VOICE_OFFSET + DEXED_LFO_WAVE] = waveform;
  lfo.reset(data + 137);
}

uint8_t Dexed::getLFOWaveform(void)
{
  return (data[DEXED_VOICE_OFFSET + DEXED_LFO_WAVE]);
}

void Dexed::setLFOPitchModulationSensitivity(uint8_t sensitivity)
{
  sensitivity  = constrain(sensitivity, 0, 5);

  data[DEXED_VOICE_OFFSET + DEXED_LFO_PITCH_MOD_SENS] = sensitivity;
  lfo.reset(data + 137);
}

uint8_t Dexed::getLFOPitchModulationSensitivity(void)
{
  return (data[DEXED_VOICE_OFFSET + DEXED_LFO_PITCH_MOD_SENS]);
}

void Dexed::setTranspose(uint8_t transpose)
{
  transpose = constrain(transpose, 0, 48);

  data[DEXED_VOICE_OFFSET + DEXED_TRANSPOSE] = transpose;
}

uint8_t Dexed::getTranspose(void)
{
  return (data[DEXED_VOICE_OFFSET + DEXED_TRANSPOSE]);
}

void Dexed::setName(char name[11])
{
  strncpy((char*)&data[DEXED_VOICE_OFFSET + DEXED_NAME], name, 10);
}

void Dexed::getName(char buffer[11])
{
  strncpy(buffer, (char*)&data[DEXED_VOICE_OFFSET + DEXED_NAME], 10);
  buffer[10] = 0;
}

void Dexed::setVelocityScale(uint8_t offset, uint8_t max)
{
  velocity_offset = offset & 0x7f;
  velocity_max = max & 0x7f;
  velocity_diff = velocity_max - velocity_offset;
}

void Dexed::getVelocityScale(uint8_t* offset, uint8_t* max)
{
  *offset = velocity_offset;
  *max = velocity_max;
}

void Dexed::setVelocityScale(uint8_t setup = MIDI_VELOCITY_SCALING_OFF)
{
  switch(setup)
  {
    case MIDI_VELOCITY_SCALING_OFF:
      velocity_offset=0;
      velocity_max=127;
      break;
    case MIDI_VELOCITY_SCALING_DX7:
      velocity_offset=16;
      velocity_max=109;
      break;
    case MIDI_VELOCITY_SCALING_DX7II:
      velocity_offset=6;
      velocity_max=119;
      break;
    default:
      velocity_offset=0;
      velocity_max=127;
      break;
  }
  setVelocityScale(velocity_offset, velocity_max);
}

void Dexed::setCompressor(bool enable_compressor)
{
  use_compressor = enable_compressor;
}

bool Dexed::getCompressor(void)
{
  return (use_compressor);
}

void Dexed::setCompressorPreGain_dB(float pre_gain)
{
  compressor->setPreGain_dB(pre_gain);
}

void Dexed::setCompressorMakeupGain_dB(float makeup_gain)
{
  compressor->setMakeupGain_dB(makeup_gain);
}

void Dexed::setCompressorAttack_sec(float attack_sec)
{
  compressor->setAttack_sec(attack_sec, samplerate);
}

void Dexed::setCompressorRelease_sec(float release_sec)
{
  compressor->setRelease_sec(release_sec, samplerate);
}

void Dexed::setCompressorThresh_dBFS(float thresh_dBFS)
{
  compressor->setThresh_dBFS(thresh_dBFS);
}

void Dexed::setCompressionRatio(float comp_ratio)
{
  compressor->setCompressionRatio(comp_ratio);
}

float Dexed::getCompressorPreGain_dB(void)
{
  return (compressor->getPreGain_dB());
}

float Dexed::getCompressorMakeupGain_dB(void)
{
  return (compressor->getMakeupGain_dB());
}

float Dexed::getCompressorAttack_sec(void)
{
  return (compressor->getAttack_sec());
}

float Dexed::getCompressorRelease_sec(void)
{
  return (compressor->getRelease_sec());
}

float Dexed::getCompressorThresh_dBFS(void)
{
  return (compressor->getThresh_dBFS());
}

float Dexed::getCompressionRatio(void)
{
  return (compressor->getCompressionRatio());
}
