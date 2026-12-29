/*
   SynthDexedDemo.h — the platform independent demo program player.

   Synth_Dexed_Demo plays the same program on Teensy, ESP32, Raspberry
   Pi Pico 1/2 and Python: 13 sections, each demonstrating one engine
   feature, narrated over the debug console, 1 s of silence between the
   sections. The program itself lives in the generated event table
   (demo_program.h, made by tools/gen_demo_program.py) - this header
   only walks it:

     - fire the events of the running section at their section
       relative times (non blocking; update() is called from loop()),
     - log each section title before it plays, plus the hint lines
       inside a section (DEMO_LOG events),
     - pace the adaptive "polyphony" section: one chord tone every
       DEMO_STACK_INTERVAL_MS, until the engine runs out of voices or
       the CPU load exceeds DEMO_CPU_LIMIT; the load comes from the
       DemoHost, which measures the audio render time per block,

   The platform sketch provides the hardware side:

     - a DemoHost implementation (console, clock, CPU load),
     - the audio pump that renders getSamples() to I2S continuously
       (Teensy: the audio library update(); ESP32: a task on core 0;
       Pico: loop1() on core 1),
     - the engine instance, constructed with DEMO_MAX_NOTES voices,
       with setEngineType() called once before the pump starts.

   GPL v3 (like the Dexed engine this example drives).
*/

#pragma once

#include <stdint.h>
#include <stdio.h>

#include <dexed.h>

#include "demo_program.h"
#include "demo_voice_bank.h"

// ----------------------------------------------------------------------
// The hardware side of the demo: console output, a monotonic clock and
// the audio render load (100 = one full block rendered per block time).
// ----------------------------------------------------------------------
class DemoHost {
  public:
    virtual ~DemoHost() { }
    virtual void log(const char* line) = 0;
    virtual uint32_t now_ms(void) = 0;
    virtual uint8_t cpu_percent(void) = 0;
    virtual void cpu_reset(void) = 0;
};

class SynthDexedDemo {
  public:

    // Print the intro (plus the platform's voice budget, so the
    // polyphony section's limits are clear from the start); the first
    // section starts after one section gap.
    void begin(Dexed* dexed, DemoHost* host)
    {
      dexed_ = dexed;
      host_ = host;
      host_->log(DEMO_INTRO);
      char line[96];
      snprintf(line, sizeof(line),
               "polyphony: up to %u voices (the polyphony section stacks "
               "up to this limit)",
               (unsigned)dexed_->getMaxNotes());
      host_->log(line);
      section_ = 0;
      state_ = GAP;
      state_start_ = host_->now_ms();
    }

    // called from loop(): advances the program
    void update(void)
    {
      if (state_ == DONE)
        return;

      uint32_t now = host_->now_ms();

      switch (state_)
      {
        case GAP:
          if (now - state_start_ >= DEMO_SECTION_GAP_MS)
            startSection(now);
          break;

        case TAIL:
          // the polyphony stack has been released: silence, then panic
          // (the voice release tails ring out first) and next section
          if (now - state_start_ >= DEMO_STACK_TAIL_MS)
          {
            dexed_->panic();
            endSection(now);
          }
          break;

        case RUN:
        {
          uint32_t t = now - t0_;
          fireEvents(t);

          const DemoSection& s = demo_sections[section_];
          bool events_done = (ev_idx_ >= s.first_event + s.event_count);

          if (s.flags & DEMO_SECTION_ADAPTIVE)
          {
            // the stack ends via finishStack() -> TAIL (release tail,
            // then panic + next section). Never end the section here:
            // finishStack() switched to TAIL in this very iteration and
            // endSection() would skip the release tail.
            if (!stack_stopped_)
              stackTick(now);
          }
          else if (events_done && t >= s.duration_ms)
          {
            endSection(now);
          }
          break;
        }

        default:
          break;
      }
    }

    bool done(void) const
    {
      return (state_ == DONE);
    }

  private:

    enum State
    {
      GAP,   // the 1 s pause between sections
      RUN,   // the section is playing
      TAIL,  // polyphony release tail after the last stacked note
      DONE
    };

    void startSection(uint32_t now)
    {
      const DemoSection& s = demo_sections[section_];
      host_->log("");
      host_->log(s.title);
      t0_ = now;
      ev_idx_ = s.first_event;
      stack_count_ = 0;
      stack_stopped_ = false;
      last_stack_ms_ = 0;
      host_->cpu_reset();     // the first CPU window covers section setup
      state_ = RUN;
    }

    void endSection(uint32_t now)
    {
      if (++section_ >= DEMO_SECTION_COUNT)
      {
        host_->log("");
        host_->log("demo program finished - press reset to play it again");
        state_ = DONE;
        return;
      }
      state_ = GAP;
      state_start_ = now;
    }

    // fire all events that are due at section time t; DEMO_STACK_NOTE
    // events stop the walk - they are paced by stackTick() instead
    void fireEvents(uint32_t t)
    {
      const DemoSection& s = demo_sections[section_];
      uint16_t end = s.first_event + s.event_count;

      while (ev_idx_ < end)
      {
        const DemoEvent& ev = demo_events[ev_idx_];
        if (ev.action == DEMO_STACK_NOTE)
          return;
        if (ev.t_ms > t)
          return;
        dispatch(ev);
        ev_idx_++;
      }
    }

    // the adaptive polyphony section: one chord tone per interval,
    // each with its own CPU measurement window
    void stackTick(uint32_t now)
    {
      const DemoSection& s = demo_sections[section_];
      uint16_t end = s.first_event + s.event_count;

      if (ev_idx_ >= end)
      {
        // every chord tone has fired: keep the full chord sounding for
        // one interval before the stop (the same pacing as between the
        // tones), then release it and ring out
        if (stack_count_ == 0
            || now - last_stack_ms_ >= DEMO_STACK_INTERVAL_MS)
          finishStack("all voices stacked");
        return;
      }
      if (stack_count_ > 0 && now - last_stack_ms_ < DEMO_STACK_INTERVAL_MS)
        return;
      if (stack_count_ == 0 && now - t0_ < DEMO_STACK_INTERVAL_MS)
        return;   // the first tone at its nominal time (0.5 s into the section)

      uint8_t cpu = host_->cpu_percent();
      if (stack_count_ > 0 && cpu > DEMO_CPU_LIMIT)
      {
        finishStack("CPU limit reached");
        return;
      }
      if (stack_count_ >= dexed_->getMaxNotes())
      {
        finishStack("max notes reached");
        return;
      }

      const DemoEvent& ev = demo_events[ev_idx_];   // a DEMO_STACK_NOTE
      dexed_->keydown(ev.a, ev.b);
      if (stack_count_ < DEMO_MAX_NOTES)
        stack_pitches_[stack_count_] = ev.a;
      stack_count_++;
      ev_idx_++;

      char line[64];
      snprintf(line, sizeof(line), "  notes=%u/%u  cpu=%u%%",
               (unsigned)stack_count_, (unsigned)dexed_->getMaxNotes(),
               (unsigned)cpu);
      host_->log(line);

      last_stack_ms_ = now;
      host_->cpu_reset();   // the next window covers this new note
    }

    void finishStack(const char* reason)
    {
      char line[96];
      snprintf(line, sizeof(line), "  stack stopped: %s (%u voices, cpu %u%%)",
               reason, (unsigned)stack_count_,
               (unsigned)host_->cpu_percent());
      host_->log(line);

      for (uint8_t i = 0; i < stack_count_ && i < DEMO_MAX_NOTES; i++)
        dexed_->keyup(stack_pitches_[i]);

      stack_stopped_ = true;
      state_ = TAIL;
      state_start_ = host_->now_ms();
    }

    void dispatch(const DemoEvent& ev)
    {
      switch (ev.action)
      {
        case DEMO_KEYDOWN:
          dexed_->keydown(ev.a, ev.b);
          break;
        case DEMO_KEYUP:
          dexed_->keyup(ev.a);
          break;
        case DEMO_PANIC:
          dexed_->panic();
          break;
        case DEMO_VOICE:
          loadBankVoice(ev.a);
          break;
        case DEMO_INIT_VOICE:
          dexed_->loadInitVoice();
          break;
        case DEMO_PIANO_VOICE:
          dexed_->loadVoiceParameters(
              const_cast<uint8_t*>(demo_fm_piano));
          break;
        case DEMO_ENGINE:
          dexed_->setEngineType(ev.a);
          break;
        case DEMO_CUTOFF:
          dexed_->setFilterCutoff(ev.b / 1000.0f);
          break;
        case DEMO_RESONANCE:
          dexed_->setFilterResonance(ev.b / 1000.0f);
          break;
        case DEMO_COMPRESSOR:
          dexed_->setCompressor(ev.a != 0);
          break;
        case DEMO_OUTPUT_STAGE:
          dexed_->setOutputStage(ev.a != 0);
          break;
        case DEMO_GAIN:
          dexed_->setGain(ev.b / 1000.0f);
          break;
        case DEMO_PORTAMENTO:
          dexed_->setPortamento(ev.a, ev.b & 0xff, (ev.b >> 8) & 0xff);
          break;
        case DEMO_BEND:
          dexed_->setPitchbend((int16_t)ev.b);
          break;
        case DEMO_SUSTAIN:
          dexed_->setSustain(ev.a != 0);
          break;
        case DEMO_TRANSPOSE:
          dexed_->setTranspose(ev.a);
          break;
        case DEMO_MONO:
          dexed_->setMonoMode(ev.a != 0);
          break;
        case DEMO_MODWHEEL:
          dexed_->setModWheel(ev.a);
          dexed_->ControllersRefresh();
          break;
        case DEMO_AFTERTOUCH:
          dexed_->setAftertouch(ev.a);
          dexed_->ControllersRefresh();
          break;
        case DEMO_MW_CTRL:
          dexed_->setMWController(ev.a, ev.b, 0);
          break;
        case DEMO_AT_CTRL:
          dexed_->setATController(ev.a, ev.b, 0);
          break;
        case DEMO_PB_CTRL:
          dexed_->setPBController(ev.a, ev.b);
          break;
        case DEMO_DATA_ELEMENT:
          dexed_->setVoiceDataElement(ev.a, ev.b);
          dexed_->doRefreshVoice();
          break;
        case DEMO_UNISON:
          dexed_->setUnison(ev.a);
          break;
        case DEMO_UNISON_WIDE:
          dexed_->setUnison(8, demo_unison_wide);
          break;
        case DEMO_WAVEFORM:
          dexed_->setWaveform(ev.a, ev.b);
          break;
        case DEMO_CUSTOM_SQUARE:
          for (uint8_t op = 0; op < 6; op++)
            dexed_->setCustomWave(op, demo_square_q30);
          break;
        case DEMO_LOG:
          host_->log(demo_strings[ev.a]);
          break;
        default:
          break;
      }
    }

    // a packed (VMEM, 128 byte) bank voice: expand it into the 155
    // byte unpacked DX7 format and load it. decodeVoice() panics first,
    // so the section starts with all notes off
    void loadBankVoice(uint8_t index)
    {
      if (index >= DEMO_BANK_VOICE_COUNT)
        return;
      uint8_t unpacked[156];
      if (dexed_->decodeVoice(unpacked,
                              const_cast<uint8_t*>(demo_bank_voices[index])))
        dexed_->loadVoiceParameters(unpacked);
    }

    Dexed* dexed_ = nullptr;
    DemoHost* host_ = nullptr;

    State state_ = DONE;
    uint32_t state_start_ = 0;   // GAP/TAIL start time
    uint32_t t0_ = 0;            // section start time
    uint16_t section_ = 0;
    uint16_t ev_idx_ = 0;

    uint16_t stack_count_ = 0;
    bool stack_stopped_ = false;
    uint32_t last_stack_ms_ = 0;
    uint8_t stack_pitches_[DEMO_MAX_NOTES];
};
