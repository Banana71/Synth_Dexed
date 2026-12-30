#include <pybind11/pybind11.h>
#include <pybind11/numpy.h>
#include <pybind11/stl.h>
#include <vector>
#include <cmath>
#include <stdexcept>

// Prevent TEENSYDUINO from being defined
#define TEENSYDUINO_UNDEF_HACK 1

// Include the stub arm_math.h before any Dexed headers (provides constrain, millis, etc.)
#include "dexed.h"

namespace py = pybind11;

// Subclass to expose protected getSamples() publicly
class DexedPublic : public Dexed {
public:
    using Dexed::Dexed;
    using Dexed::getSamples;
};

class PyDexed {
public:
    PyDexed(uint8_t max_notes, uint32_t sample_rate = 44100)
        : dexed_(max_notes, sample_rate), sample_rate_(sample_rate) {
        dexed_.setEngineType(MSFA);
    }

    ~PyDexed() = default;

    py::array_t<float> render(uint16_t n_samples) {
        py::array_t<float> result(n_samples);
        py::buffer_info buf = result.request();
        float* ptr = static_cast<float*>(buf.ptr);

        // the engine renders int16 (the 16 bit output stage); convert
        // to the float numpy presentation
        std::vector<int16_t> pcm(n_samples);
        dexed_.getSamples(pcm.data(), n_samples);
        for (uint16_t i = 0; i < n_samples; i++)
            ptr[i] = pcm[i] * (1.0f / 32768.0f);
        return result;
    }

    py::array_t<float> render_notes(float duration_sec) {
        uint32_t total = duration_sec > 0.0f ? static_cast<uint32_t>(duration_sec * sample_rate_) : 0;
        py::array_t<float> result(static_cast<py::ssize_t>(total));
        py::buffer_info buf = result.request();
        float* ptr = static_cast<float*>(buf.ptr);

        // render() is limited to uint16_t samples per call, so render
        // long durations in chunks (also a multiple of the engine
        // block size _N_, see Dexed::getSamples)
        const uint32_t chunk = 32768;
        std::vector<int16_t> pcm(chunk);
        for (uint32_t off = 0; off < total; off += chunk) {
            uint32_t n = total - off;
            if (n > chunk)
                n = chunk;
            dexed_.getSamples(pcm.data(), static_cast<uint16_t>(n));
            for (uint32_t j = 0; j < n; j++)
                ptr[off + j] = pcm[j] * (1.0f / 32768.0f);
        }
        return result;
    }

    void keydown(uint8_t pitch, uint8_t velocity = 100) {
        dexed_.keydown(pitch, velocity);
    }

    void keyup(uint8_t pitch) {
        dexed_.keyup(pitch);
    }

    void load_voice(const py::buffer& voice_data) {
        py::buffer_info info = voice_data.request();
        if (info.size != 156) {
            throw std::runtime_error("Voice data must be 156 bytes");
        }
        uint8_t* data = static_cast<uint8_t*>(info.ptr);
        dexed_.loadVoiceParameters(data);
    }

    void load_init_voice() {
        dexed_.loadInitVoice();
    }

    py::array_t<uint8_t> get_voice_data() {
        py::array_t<uint8_t> result(156);
        py::buffer_info buf = result.request();
        uint8_t* ptr = static_cast<uint8_t*>(buf.ptr);
        dexed_.getVoiceData(ptr);
        return result;
    }

    void set_sustain(bool sustain) { dexed_.setSustain(sustain); }
    bool get_sustain() { return dexed_.getSustain(); }

    void set_sostenuto(bool sostenuto) { dexed_.setSostenuto(sostenuto); }
    bool get_sostenuto() { return dexed_.getSostenuto(); }

    void panic() { dexed_.panic(); }
    void notes_off() { dexed_.notesOff(); }

    void set_pitchbend(int16_t value) { dexed_.setPitchbend(value); }
    int16_t get_pitchbend() { return dexed_.getPitchbend(); }

    void set_portamento(uint8_t mode, uint8_t glissando, uint8_t time)
    {
      dexed_.setPortamento(mode, glissando, time);
    }
    uint8_t get_portamento_mode() { return dexed_.getPortamentoMode(); }
    uint8_t get_portamento_glissando() { return dexed_.getPortamentoGlissando(); }
    uint8_t get_portamento_time() { return dexed_.getPortamentoTime(); }

    void set_master_tune(int8_t tune) { dexed_.setMasterTune(tune); }
    int8_t get_master_tune() { return dexed_.getMasterTune(); }

    void set_pitchbend_step(uint8_t step) { dexed_.setPitchbendStep(step); }
    uint8_t get_pitchbend_step() { return dexed_.getPitchbendStep(); }

    void set_pb_controller(uint8_t range, uint8_t step) { dexed_.setPBController(range, step); }
    void set_mw_controller(uint8_t range, uint8_t assign, uint8_t mode) { dexed_.setMWController(range, assign, mode); }
    void set_fc_controller(uint8_t range, uint8_t assign, uint8_t mode) { dexed_.setFCController(range, assign, mode); }
    void set_bc_controller(uint8_t range, uint8_t assign, uint8_t mode) { dexed_.setBCController(range, assign, mode); }
    void set_at_controller(uint8_t range, uint8_t assign, uint8_t mode) { dexed_.setATController(range, assign, mode); }
    void refresh_controllers() { dexed_.ControllersRefresh(); }

    void set_mono_mode(bool mode) { dexed_.setMonoMode(mode); }
    bool get_mono_mode() { return dexed_.getMonoMode(); }

    void set_unison(uint8_t voices, py::object detunes)
    {
      if (detunes.is_none())
      {
        dexed_.setUnison(voices);
        return;
      }
      int8_t buf[16] = {0};
      auto list = detunes.cast<py::sequence>();
      size_t n = std::min(list.size(), (size_t)16);
      for (size_t i = 0; i < n; i++)
        buf[i] = (int8_t)list[i].cast<int>();
      dexed_.setUnison(voices, buf);
    }
    uint8_t get_unison() { return dexed_.getUnison(); }
    int get_unison_detune(uint8_t voice) { return dexed_.getUnisonDetune(voice); }
    void set_unison_detune(uint8_t voice, int8_t cents) { dexed_.setUnisonDetune(voice, cents); }

    void set_waveform(uint8_t op, uint8_t waveform) { dexed_.setWaveform(op, waveform); }
    uint8_t get_waveform(uint8_t op) { return dexed_.getWaveform(op); }
    void set_custom_wave(uint8_t op, py::object samples)
    {
      auto list = samples.cast<py::sequence>();
      if (list.size() != 256)
        throw std::domain_error("custom waveform needs exactly 256 samples (-1.0..1.0)");
      int32_t buf[256];
      for (size_t i = 0; i < 256; i++) {
        double v = list[i].cast<double>();
        if (v < -1.0) v = -1.0;
        if (v > 1.0) v = 1.0;
        buf[i] = (int32_t)llround(v * 1073741824.0); // Q30
      }
      dexed_.setCustomWave(op, buf);
    }
    void clear_custom_wave(uint8_t op) { dexed_.clearCustomWave(op); }
    void set_mod_wheel_range(uint8_t range) { dexed_.setModWheelRange(range); }
    uint8_t get_mod_wheel_range() { return dexed_.getModWheelRange(); }
    void set_mod_wheel_target(uint8_t target) { dexed_.setModWheelTarget(target); }
    uint8_t get_mod_wheel_target() { return dexed_.getModWheelTarget(); }

    void set_mod_wheel(uint8_t value) { dexed_.setModWheel(value); }
    uint8_t get_mod_wheel() { return dexed_.getModWheel(); }

    void set_aftertouch(uint8_t value) { dexed_.setAftertouch(value); }
    uint8_t get_aftertouch() { return dexed_.getAftertouch(); }

    void set_breath_controller(uint8_t value) { dexed_.setBreathController(value); }
    uint8_t get_breath_controller() { return dexed_.getBreathController(); }

    void set_foot_controller(uint8_t value) { dexed_.setFootController(value); }
    uint8_t get_foot_controller() { return dexed_.getFootController(); }

    void set_transpose(uint8_t transpose) { dexed_.setTranspose(transpose); }
    uint8_t get_transpose() { return dexed_.getTranspose(); }

    void set_algorithm(uint8_t algorithm) { dexed_.setAlgorithm(algorithm); }
    uint8_t get_algorithm() { return dexed_.getAlgorithm(); }

    void set_feedback(uint8_t feedback) { dexed_.setFeedback(feedback); }
    uint8_t get_feedback() { return dexed_.getFeedback(); }

    void set_lfo_speed(uint8_t speed) { dexed_.setLFOSpeed(speed); }
    uint8_t get_lfo_speed() { return dexed_.getLFOSpeed(); }

    void set_lfo_delay(uint8_t delay) { dexed_.setLFODelay(delay); }
    uint8_t get_lfo_delay() { return dexed_.getLFODelay(); }

    void set_lfo_pitch_mod_depth(uint8_t depth) { dexed_.setLFOPitchModulationDepth(depth); }
    uint8_t get_lfo_pitch_mod_depth() { return dexed_.getLFOPitchModulationDepth(); }

    void set_lfo_amp_mod_depth(uint8_t depth) { dexed_.setLFOAmpModulationDepth(depth); }
    uint8_t get_lfo_amp_mod_depth() { return dexed_.getLFOAmpModulationDepth(); }

    void set_lfo_sync(bool sync) { dexed_.setLFOSync(sync); }
    bool get_lfo_sync() { return dexed_.getLFOSync(); }

    void set_lfo_waveform(uint8_t waveform) { dexed_.setLFOWaveform(waveform); }
    uint8_t get_lfo_waveform() { return dexed_.getLFOWaveform(); }

    void set_filter_cutoff(float cutoff) { dexed_.setFilterCutoff(cutoff); }
    float get_filter_cutoff() { return dexed_.getFilterCutoff(); }

    void set_filter_resonance(float resonance) { dexed_.setFilterResonance(resonance); }
    float get_filter_resonance() { return dexed_.getFilterResonance(); }

    void set_gain(float gain) { dexed_.setGain(gain); }
    float get_gain() { return dexed_.getGain(); }

    void set_max_notes(uint8_t n) { dexed_.setMaxNotes(n); }
    uint8_t get_max_notes() { return dexed_.getMaxNotes(); }

    uint8_t get_num_notes_playing() { return dexed_.getNumNotesPlaying(); }

    void set_engine_type(uint8_t engine) { dexed_.setEngineType(engine); }
    uint8_t get_engine_type() { return dexed_.getEngineType(); }

    void set_compressor(bool enable) { dexed_.setCompressor(enable); }
    bool get_compressor() { return dexed_.getCompressor(); }

    void set_compressor_pre_gain(float pre_gain) { dexed_.setCompressorPreGain_dB(pre_gain); }
    float get_compressor_pre_gain() { return dexed_.getCompressorPreGain_dB(); }
    void set_compressor_makeup_gain(float makeup_gain) { dexed_.setCompressorMakeupGain_dB(makeup_gain); }
    float get_compressor_makeup_gain() { return dexed_.getCompressorMakeupGain_dB(); }
    void set_compressor_attack(float attack_sec) { dexed_.setCompressorAttack_sec(attack_sec); }
    float get_compressor_attack() { return dexed_.getCompressorAttack_sec(); }
    void set_compressor_release(float release_sec) { dexed_.setCompressorRelease_sec(release_sec); }
    float get_compressor_release() { return dexed_.getCompressorRelease_sec(); }
    void set_compressor_threshold(float thresh_dbfs) { dexed_.setCompressorThresh_dBFS(thresh_dbfs); }
    float get_compressor_threshold() { return dexed_.getCompressorThresh_dBFS(); }
    void set_compressor_ratio(float ratio) { dexed_.setCompressionRatio(ratio); }
    float get_compressor_ratio() { return dexed_.getCompressionRatio(); }

    void set_output_stage(bool enable) { dexed_.setOutputStage(enable); }
    bool get_output_stage() { return dexed_.getOutputStage(); }
    /// deprecated aliases of the set/get_output_stage pair (the old
    /// "normalizer" name predates the discovery that this stage never
    /// touches the level)
    void set_normalizer(bool enable) { dexed_.setOutputStage(enable); }
    bool get_normalizer() { return dexed_.getOutputStage(); }

    void set_pitchbend_range(uint8_t range) { dexed_.setPitchbendRange(range); }
    void set_pitchbend_range2(uint8_t range_up, uint8_t range_dn) {
      dexed_.setPitchbendRange(range_up, range_dn);
    }
    uint8_t get_pitchbend_range() { return dexed_.getPitchbendRange(); }
    uint8_t get_pitchbend_range_up() { return dexed_.getPitchbendRangeUp(); }
    uint8_t get_pitchbend_range_dn() { return dexed_.getPitchbendRangeDn(); }

    void set_mono_priority(uint8_t priority) { dexed_.setMonoPriority(priority); }
    uint8_t get_mono_priority() { return dexed_.getMonoPriority(); }

    void set_op_mode(uint8_t op, uint8_t mode) { dexed_.setOPMode(op, mode); }
    uint8_t get_op_mode(uint8_t op) { return dexed_.getOPMode(op); }

    void set_op_output_level(uint8_t op, uint8_t level) { dexed_.setOPOutputLevel(op, level); }
    uint8_t get_op_output_level(uint8_t op) { return dexed_.getOPOutputLevel(op); }

    void set_op_frequency_coarse(uint8_t op, uint8_t frq) { dexed_.setOPFrequencyCoarse(op, frq); }
    uint8_t get_op_frequency_coarse(uint8_t op) { return dexed_.getOPFrequencyCoarse(op); }

    void set_op_frequency_fine(uint8_t op, uint8_t frq) { dexed_.setOPFrequencyFine(op, frq); }
    uint8_t get_op_frequency_fine(uint8_t op) { return dexed_.getOPFrequencyFine(op); }

    void set_op_detune(uint8_t op, uint8_t detune) { dexed_.setOPDetune(op, detune); }
    uint8_t get_op_detune(uint8_t op) { return dexed_.getOPDetune(op); }

    void set_voice_data_element(uint8_t address, uint8_t value) {
        dexed_.setVoiceDataElement(address, value);
    }
    uint8_t get_voice_data_element(uint8_t address) {
        return dexed_.getVoiceDataElement(address);
    }

    void refresh_voice() { dexed_.doRefreshVoice(); }

    uint32_t get_sample_rate() const { return sample_rate_; }

    uint16_t process_midi(py::buffer data) {
        py::buffer_info info = data.request();
        if (info.itemsize != sizeof(uint8_t))
            throw std::runtime_error("MIDI data must be a uint8 bytes-like buffer");
        size_t n = info.size > 0xffff ? 0xffff : static_cast<size_t>(info.size);
        return dexed_.processMidi(static_cast<const uint8_t*>(info.ptr),
                                  static_cast<uint16_t>(n));
    }
    void set_midi_channel(uint8_t channel) { dexed_.setMidiChannel(channel); }
    uint8_t get_midi_channel() { return dexed_.getMidiChannel(); }
    int16_t get_last_sysex_status() { return dexed_.getLastSysexStatus(); }

    void set_cc_mapping(uint8_t control, uint8_t cc) {
        dexed_.setCCMapping(control, cc);
    }
    uint8_t get_cc_mapping(uint8_t control) {
        return dexed_.getCCMapping(control);
    }

    py::bytes get_voice_sysex() {
        uint8_t buffer[DEXED_MIDI_SYSEX_VOICE_DUMP];
        int16_t len = dexed_.getVoiceSysex(buffer, sizeof(buffer));
        if (len < 0)
            throw std::runtime_error("building the voice sysex dump failed");
        return py::bytes(reinterpret_cast<const char*>(buffer), len);
    }

    py::bytes get_voice_extra_sysex() {
        uint8_t buffer[DEXED_MIDI_SYSEX_VOICE_EXTRA];
        int16_t len = dexed_.getVoiceExtraSysex(buffer, sizeof(buffer));
        if (len < 0)
            throw std::runtime_error("building the voice extension block failed");
        return py::bytes(reinterpret_cast<const char*>(buffer), len);
    }

    py::bytes get_function_state_sysex() {
        uint8_t buffer[DEXED_MIDI_SYSEX_FUNCTION_STATE];
        int16_t len = dexed_.getFunctionStateSysex(buffer, sizeof(buffer));
        if (len < 0)
            throw std::runtime_error("building the function state dump failed");
        return py::bytes(reinterpret_cast<const char*>(buffer), len);
    }

    py::bytes get_bank_sysex(
            py::array_t<uint8_t, py::array::c_style | py::array::forcecast> voices) {
        py::buffer_info info = voices.request();
        if (info.ndim != 2 || info.shape[1] != NUM_VOICE_PARAMETERS)
            throw std::runtime_error(
                "voices must be an (n, 156) uint8 array of unpacked voices");
        if (info.shape[0] < 1 || info.shape[0] > 32)
            throw std::runtime_error("a bank needs 1..32 voices");
        uint8_t buffer[DEXED_MIDI_SYSEX_BANK_DUMP];
        int16_t len = dexed_.getBankSysex(
            static_cast<const uint8_t*>(info.ptr),
            static_cast<uint16_t>(info.shape[0]), buffer, sizeof(buffer));
        if (len < 0)
            throw std::runtime_error("building the bank sysex dump failed");
        return py::bytes(reinterpret_cast<const char*>(buffer), len);
    }

    bool has_bank_dump() { return dexed_.hasBankDump(); }

    py::bytes get_bank_dump() {
        uint8_t buffer[DEXED_MIDI_SYSEX_BANK_PAYLOAD];
        int16_t len = dexed_.getBankDump(buffer, sizeof(buffer));
        if (len < 0)
            throw std::runtime_error("no bank dump pending");
        return py::bytes(reinterpret_cast<const char*>(buffer), len);
    }

    py::bytes get_bank_voice(py::buffer dump, uint8_t index) {
        py::buffer_info info = dump.request();
        if (info.itemsize != sizeof(uint8_t))
            throw std::runtime_error("dump must be a uint8 bytes-like buffer");
        uint8_t buffer[128];
        int16_t len = Dexed::getBankVoice(
            static_cast<const uint8_t*>(info.ptr),
            static_cast<uint16_t>(info.size), index, buffer);
        if (len == -2)
            throw std::runtime_error(
                "not a valid DX7 bank bulk dump (header or checksum error)");
        if (len < 0)
            throw std::runtime_error(
                "dump must be a 4104-byte bank message or a 4096-byte "
                "payload, index must be 0..31");
        return py::bytes(reinterpret_cast<const char*>(buffer), len);
    }

private:
    DexedPublic dexed_;
    uint32_t sample_rate_;
};

PYBIND11_MODULE(_synth_dexed, m) {
    m.doc() = "Python bindings for the Dexed FM synthesizer engine";

    py::class_<PyDexed>(m, "DexedSynth")
        .def(py::init<uint8_t, uint32_t>(),
             py::arg("max_notes") = 8,
             py::arg("sample_rate") = 44100)
        .def("render", &PyDexed::render,
             py::arg("n_samples"),
             "Render n_samples of audio as float32 numpy array")
        .def("render_notes", &PyDexed::render_notes,
             py::arg("duration_sec"),
             "Render audio for the given duration in seconds")
        .def("keydown", &PyDexed::keydown,
             py::arg("pitch"), py::arg("velocity") = 100,
             "Press a MIDI note (0-127)")
        .def("keyup", &PyDexed::keyup,
             py::arg("pitch"),
             "Release a MIDI note (0-127)")
        .def("load_voice", &PyDexed::load_voice,
             py::arg("voice_data"),
             "Load a 156-byte DX7 voice patch")
        .def("load_init_voice", &PyDexed::load_init_voice,
             "Load the default INIT VOICE patch")
        .def("get_voice_data", &PyDexed::get_voice_data,
             "Get current voice data as 156-byte numpy array")
        .def("set_sustain", &PyDexed::set_sustain, py::arg("sustain"))
        .def("get_sustain", &PyDexed::get_sustain)
        .def("set_sostenuto", &PyDexed::set_sostenuto, py::arg("sostenuto"))
        .def("get_sostenuto", &PyDexed::get_sostenuto)
        .def("panic", &PyDexed::panic, "Stop all notes immediately")
        .def("notes_off", &PyDexed::notes_off, "Turn off all notes")
        .def("set_pitchbend", &PyDexed::set_pitchbend, py::arg("value"),
             "Pitch bend, signed around the center: -8192..+8191, 0 = center; "
             "values beyond +/-8191 are clamped")
        .def("get_pitchbend", &PyDexed::get_pitchbend)
        .def("set_portamento", &PyDexed::set_portamento, py::arg("mode"),
             py::arg("glissando"), py::arg("time"),
             "Portamento: mode 0/1 (off/on), glissando 0/1 (semitone "
             "steps while gliding), time 0-99 (glide speed)")
        .def("get_portamento_mode", &PyDexed::get_portamento_mode)
        .def("get_portamento_glissando", &PyDexed::get_portamento_glissando)
        .def("get_portamento_time", &PyDexed::get_portamento_time)
        .def("set_master_tune", &PyDexed::set_master_tune, py::arg("tune"),
             "Master tune -99..99; 50 shifts one semitone, 25 fifty cents")
        .def("get_master_tune", &PyDexed::get_master_tune)
        .def("set_pitchbend_step", &PyDexed::set_pitchbend_step, py::arg("step"),
             "Pitch bend quantization in semitone steps (0 = continuous)")
        .def("get_pitchbend_step", &PyDexed::get_pitchbend_step)
        .def("set_pb_controller", &PyDexed::set_pb_controller, py::arg("range"),
             py::arg("step"))
        .def("set_mw_controller", &PyDexed::set_mw_controller, py::arg("range"),
             py::arg("assign"), py::arg("mode"),
             "Mod wheel: range 0-99, assign bitfield (1 pitch, 2 amp, "
             "4 eg), mode 0 linear / 1 reverse / 2 direct")
        .def("set_fc_controller", &PyDexed::set_fc_controller, py::arg("range"),
             py::arg("assign"), py::arg("mode"))
        .def("set_bc_controller", &PyDexed::set_bc_controller, py::arg("range"),
             py::arg("assign"), py::arg("mode"))
        .def("set_at_controller", &PyDexed::set_at_controller, py::arg("range"),
             py::arg("assign"), py::arg("mode"))
        .def("refresh_controllers", &PyDexed::refresh_controllers,
             "Recompute the controller modulation (the value setters like "
             "set_mod_wheel do not refresh internally)")
        .def("set_mono_mode", &PyDexed::set_mono_mode, py::arg("mode"),
             "Mono mode: one voice, legato state transfer between notes, "
             "highest note priority (setMonoMode kills all sounding notes)")
        .def("get_mono_mode", &PyDexed::get_mono_mode)
        .def("set_unison", &PyDexed::set_unison, py::arg("voices"),
             py::arg("detunes") = py::none(),
             "Unison stack: 1 = off, 2..max_notes voices on every note, "
             "each detuned by its own offset. detunes optionally takes a "
             "list of per-voice cent offsets (defaults: a symmetric "
             "spread that grows with the voice count). Mono mode takes "
             "precedence over unison")
        .def("get_unison", &PyDexed::get_unison,
             "Number of unison voices (1 = unison off)")
        .def("get_unison_detune", &PyDexed::get_unison_detune, py::arg("voice"),
             "Detune of one unison voice in cents")
        .def("set_unison_detune", &PyDexed::set_unison_detune, py::arg("voice"),
             py::arg("cents"), "Detune of one unison voice in cents")
        .def("set_mod_wheel_range", &PyDexed::set_mod_wheel_range, py::arg("range"))
        .def("get_mod_wheel_range", &PyDexed::get_mod_wheel_range)
        .def("set_mod_wheel_target", &PyDexed::set_mod_wheel_target, py::arg("target"))
        .def("get_mod_wheel_target", &PyDexed::get_mod_wheel_target)
        .def("set_mod_wheel", &PyDexed::set_mod_wheel, py::arg("value"))
        .def("get_mod_wheel", &PyDexed::get_mod_wheel)
        .def("set_aftertouch", &PyDexed::set_aftertouch, py::arg("value"))
        .def("get_aftertouch", &PyDexed::get_aftertouch)
        .def("set_breath_controller", &PyDexed::set_breath_controller, py::arg("value"))
        .def("get_breath_controller", &PyDexed::get_breath_controller)
        .def("set_foot_controller", &PyDexed::set_foot_controller, py::arg("value"))
        .def("get_foot_controller", &PyDexed::get_foot_controller)
        .def("set_transpose", &PyDexed::set_transpose, py::arg("transpose"))
        .def("get_transpose", &PyDexed::get_transpose)
        .def("set_algorithm", &PyDexed::set_algorithm, py::arg("algorithm"))
        .def("get_algorithm", &PyDexed::get_algorithm)
        .def("set_feedback", &PyDexed::set_feedback, py::arg("feedback"))
        .def("get_feedback", &PyDexed::get_feedback)
        .def("set_lfo_speed", &PyDexed::set_lfo_speed, py::arg("speed"))
        .def("get_lfo_speed", &PyDexed::get_lfo_speed)
        .def("set_lfo_delay", &PyDexed::set_lfo_delay, py::arg("delay"))
        .def("get_lfo_delay", &PyDexed::get_lfo_delay)
        .def("set_lfo_pitch_mod_depth", &PyDexed::set_lfo_pitch_mod_depth, py::arg("depth"))
        .def("get_lfo_pitch_mod_depth", &PyDexed::get_lfo_pitch_mod_depth)
        .def("set_lfo_amp_mod_depth", &PyDexed::set_lfo_amp_mod_depth, py::arg("depth"))
        .def("get_lfo_amp_mod_depth", &PyDexed::get_lfo_amp_mod_depth)
        .def("set_lfo_sync", &PyDexed::set_lfo_sync, py::arg("sync"))
        .def("get_lfo_sync", &PyDexed::get_lfo_sync)
        .def("set_lfo_waveform", &PyDexed::set_lfo_waveform, py::arg("waveform"))
        .def("get_lfo_waveform", &PyDexed::get_lfo_waveform)
        .def("set_filter_cutoff", &PyDexed::set_filter_cutoff, py::arg("cutoff"))
        .def("get_filter_cutoff", &PyDexed::get_filter_cutoff)
        .def("set_filter_resonance", &PyDexed::set_filter_resonance, py::arg("resonance"))
        .def("get_filter_resonance", &PyDexed::get_filter_resonance)
        .def("set_gain", &PyDexed::set_gain, py::arg("gain"))
        .def("get_gain", &PyDexed::get_gain)
        .def("set_max_notes", &PyDexed::set_max_notes, py::arg("n"))
        .def("get_max_notes", &PyDexed::get_max_notes)
        .def("get_num_notes_playing", &PyDexed::get_num_notes_playing)
        .def("set_engine_type", &PyDexed::set_engine_type, py::arg("engine"))
        .def("get_engine_type", &PyDexed::get_engine_type)
        .def("set_compressor", &PyDexed::set_compressor, py::arg("enable"),
             "Enable the Q24 compressor (default on with the DEXED_COMP_* "
             "defaults from compressor.h; the DX7 has no "
             "compressor - this is a Synth_Dexed extension)")
        .def("get_compressor", &PyDexed::get_compressor)
        .def("set_compressor_pre_gain", &PyDexed::set_compressor_pre_gain, py::arg("pre_gain"),
             "Compressor pre-gain in dB (before the level detection)")
        .def("get_compressor_pre_gain", &PyDexed::get_compressor_pre_gain)
        .def("set_compressor_makeup_gain", &PyDexed::set_compressor_makeup_gain, py::arg("makeup_gain"),
             "Compressor makeup gain in dB (after the gain stage)")
        .def("get_compressor_makeup_gain", &PyDexed::get_compressor_makeup_gain)
        .def("set_compressor_attack", &PyDexed::set_compressor_attack, py::arg("attack_sec"),
             "Compressor attack time in seconds")
        .def("get_compressor_attack", &PyDexed::get_compressor_attack)
        .def("set_compressor_release", &PyDexed::set_compressor_release, py::arg("release_sec"),
             "Compressor release time in seconds")
        .def("get_compressor_release", &PyDexed::get_compressor_release)
        .def("set_compressor_threshold", &PyDexed::set_compressor_threshold, py::arg("thresh_dbfs"),
             "Compressor threshold in dBFS")
        .def("get_compressor_threshold", &PyDexed::get_compressor_threshold)
        .def("set_compressor_ratio", &PyDexed::set_compressor_ratio, py::arg("ratio"),
             "Compressor ratio (1 = no compression)")
        .def("get_compressor_ratio", &PyDexed::get_compressor_ratio)
        .def("set_output_stage", &PyDexed::set_output_stage, py::arg("enable"),
             "Enable the DX7 voice output stage: every voice is "
             "quantized through the original's floating point DAC "
             "format (12 bit mantissa + scale exponent, per voice "
             "before the mix) - level preserving, adds the authentic "
             "quantization character")
        .def("get_output_stage", &PyDexed::get_output_stage)
        .def("set_normalizer", &PyDexed::set_normalizer, py::arg("enable"),
             "deprecated alias of set_output_stage")
        .def("get_normalizer", &PyDexed::get_normalizer,
             "deprecated alias of get_output_stage")
        .def("set_pitchbend_range", &PyDexed::set_pitchbend_range, py::arg("range"),
             "symmetric pitch bend range in semitones (0-12, both directions)")
        .def("set_pitchbend_range2", &PyDexed::set_pitchbend_range2,
             py::arg("range_up"), py::arg("range_dn"),
             "asymmetric pitch bend range: separate semitone range for "
             "bend up and bend down (0-12 each)")
        .def("get_pitchbend_range", &PyDexed::get_pitchbend_range,
             "symmetric pitch bend range (0 = the two directions differ)")
        .def("get_pitchbend_range_up", &PyDexed::get_pitchbend_range_up)
        .def("get_pitchbend_range_dn", &PyDexed::get_pitchbend_range_dn)
        .def("set_mono_priority", &PyDexed::set_mono_priority, py::arg("priority"),
             "mono mode note priority: 0 = lowest note, 1 = highest note, "
             "2 = last pressed note")
        .def("get_mono_priority", &PyDexed::get_mono_priority)
        .def("set_op_mode", &PyDexed::set_op_mode, py::arg("op"), py::arg("mode"))
        .def("get_op_mode", &PyDexed::get_op_mode, py::arg("op"))
        .def("set_op_output_level", &PyDexed::set_op_output_level, py::arg("op"), py::arg("level"))
        .def("get_op_output_level", &PyDexed::get_op_output_level, py::arg("op"))
        .def("set_op_frequency_coarse", &PyDexed::set_op_frequency_coarse, py::arg("op"), py::arg("frq"))
        .def("get_op_frequency_coarse", &PyDexed::get_op_frequency_coarse, py::arg("op"))
        .def("set_op_frequency_fine", &PyDexed::set_op_frequency_fine, py::arg("op"), py::arg("frq"))
        .def("get_op_frequency_fine", &PyDexed::get_op_frequency_fine, py::arg("op"))
        .def("set_op_detune", &PyDexed::set_op_detune, py::arg("op"), py::arg("detune"))
        .def("get_op_detune", &PyDexed::get_op_detune, py::arg("op"))
        .def("set_waveform", &PyDexed::set_waveform, py::arg("op"), py::arg("waveform"),
             "TX81Z operator waveform 0-7 (8 = custom, needs set_custom_wave first); "
             "shapes: 0 sine, 1 sin^2, 2 half sine, 3 sin^2 half, 4-7 even variants. "
             "Global setting, survives voice loads")
        .def("get_waveform", &PyDexed::get_waveform, py::arg("op"))
        .def("set_custom_wave", &PyDexed::set_custom_wave, py::arg("op"), py::arg("samples"),
             "Upload a user waveform for one operator: exactly 256 samples of one "
             "period in -1.0..1.0 (list or numpy array); selects waveform 8")
        .def("clear_custom_wave", &PyDexed::clear_custom_wave, py::arg("op"),
             "Remove the custom waveform of one operator (back to sine)")
        .def("set_voice_data_element", &PyDexed::set_voice_data_element, py::arg("address"), py::arg("value"))
        .def("get_voice_data_element", &PyDexed::get_voice_data_element, py::arg("address"))
        .def("refresh_voice", &PyDexed::refresh_voice)
        .def("get_sample_rate", &PyDexed::get_sample_rate)
        .def("process_midi", &PyDexed::process_midi, py::arg("data"),
             "Feed raw MIDI bytes (bytes, bytearray or numpy uint8 array): "
             "parses Note On/Off, CC, pitch bend, aftertouch and Yamaha "
             "DX7 SysEx and dispatches them to the synth. Returns the "
             "number of complete messages dispatched. The parser keeps "
             "state between calls, so buffers may split messages, contain "
             "running status or stream SysEx in chunks")
        .def("set_midi_channel", &PyDexed::set_midi_channel, py::arg("channel"),
             "MIDI channel filter for process_midi: 0 = omni (default), 1..16")
        .def("get_midi_channel", &PyDexed::get_midi_channel,
             "0 = omni, 1..16")
        .def("get_last_sysex_status", &PyDexed::get_last_sysex_status,
             "Status of the last SysEx completed by process_midi: same "
             "codes as checkSystemExclusive (100 voice loaded, 200 bank "
             "validated, 300..455 voice parameter change, 64..77 function "
             "parameter change, 500 dump request, negative = error) "
             "plus -12 = message longer than the internal buffer")
        .def("get_voice_sysex", &PyDexed::get_voice_sysex,
             "Build a complete DX7 1-voice bulk dump message (VCED, 163 "
             "bytes: F0 43 0n 00 01 1B <155 bytes> <cs> F7) of the "
             "current voice. The device number n echoes the last "
             "received dump request (0 if none). Feed the result back "
             "into process_midi() of another instance to load it, or "
             "send it over MIDI as the answer to a dump request "
             "(F0 43 2n 00 F7, see get_last_sysex_status() == 500)")
        .def("get_voice_extra_sysex", &PyDexed::get_voice_extra_sysex,
             "Build the SDEX voice extension block (16 bytes, format "
             "0x7d, message type 2) of the current voice: operator "
             "enable byte (data[155]) and the TX81Z waveform of every "
             "operator. Send it right after get_voice_sysex() when the "
             "receiver is a Synth_Dexed; a real DX7 ignores it. A "
             "received block is applied immediately (status 600, see "
             "get_last_sysex_status()) and survives later VCED loads")
        .def("get_function_state_sysex", &PyDexed::get_function_state_sysex,
             "Build the complete SDEX function state dump (message "
             "type 4, 35 parameters as (param, value) pairs): the "
             "answer to a function state dump request (F0 43 2n 7D F7, "
             "status 501) and itself a receivable message (status 620). "
             "Mirrors the engine state of the group 3 parameter changes")
        .def("get_bank_sysex", &PyDexed::get_bank_sysex, py::arg("voices"),
             "Build a complete DX7 32-voice bank bulk dump (VBD/VMEM, "
             "4104 bytes) from an (n, 156) uint8 array of unpacked "
             "voices (1..32); missing slots are zero filled like an "
             "uninitialized bank")
        .def("has_bank_dump", &PyDexed::has_bank_dump,
             "True when the last completed SysEx was a bank bulk dump "
             "(status 200); cleared by get_bank_dump() or the next SysEx")
        .def("get_bank_dump", &PyDexed::get_bank_dump,
             "Return the 4096 packed voice bytes of a received bank bulk "
             "dump (e.g. to write them to disk) and clear the flag")
        .def("get_bank_voice", &PyDexed::get_bank_voice, py::arg("dump"),
             py::arg("index"),
             "Extract one 128-byte packed voice (index 0..31) from a "
             "DX7 bank bulk dump. dump is the complete 4104-byte message "
             "(header and checksum validated first) or the bare 4096-byte "
             "payload (as returned by get_bank_dump(), not verifiable). "
             "Pure data extraction, no synth state used")
        .def("set_cc_mapping", &PyDexed::set_cc_mapping, py::arg("control"),
             py::arg("cc"),
             "Remap one entry of the process_midi() control change "
             "dispatch table: control is one of the CC_* module "
             "constants, cc the new MIDI CC number (0 = unmapped; a cc "
             "already used by another control is taken away from it)")
        .def("get_cc_mapping", &PyDexed::get_cc_mapping, py::arg("control"),
             "Current MIDI CC number of one control (0 = unmapped)")
        ;

    // Engine type constants
    m.attr("ENGINE_MSFA") = py::int_(0);
    m.attr("ENGINE_MKI") = py::int_(1);
    m.attr("ENGINE_OPL") = py::int_(2);

    // Control numbers of the CC dispatch table (set_cc_mapping / get_cc_mapping)
    m.attr("CC_MOD_WHEEL") = py::int_(static_cast<int>(CC_MOD_WHEEL));
    m.attr("CC_BREATH") = py::int_(static_cast<int>(CC_BREATH));
    m.attr("CC_FOOT") = py::int_(static_cast<int>(CC_FOOT));
    m.attr("CC_PORTAMENTO_TIME") = py::int_(static_cast<int>(CC_PORTAMENTO_TIME));
    m.attr("CC_SUSTAIN") = py::int_(static_cast<int>(CC_SUSTAIN));
    m.attr("CC_PORTAMENTO_MODE") = py::int_(static_cast<int>(CC_PORTAMENTO_MODE));
    m.attr("CC_SOSTENUTO") = py::int_(static_cast<int>(CC_SOSTENUTO));
    m.attr("CC_COMPRESSOR") = py::int_(static_cast<int>(CC_COMPRESSOR));
    m.attr("CC_OUTPUT_STAGE") = py::int_(static_cast<int>(CC_OUTPUT_STAGE));
    m.attr("CC_FILTER_CUTOFF") = py::int_(static_cast<int>(CC_FILTER_CUTOFF));
    m.attr("CC_FILTER_RESONANCE") = py::int_(static_cast<int>(CC_FILTER_RESONANCE));
    m.attr("CC_ALL_SOUND_OFF") = py::int_(static_cast<int>(CC_ALL_SOUND_OFF));
    m.attr("CC_RESET_ALL_CONTROLLERS") = py::int_(static_cast<int>(CC_RESET_ALL_CONTROLLERS));
    m.attr("CC_ALL_NOTES_OFF") = py::int_(static_cast<int>(CC_ALL_NOTES_OFF));

    // Voice parameter constants
    m.attr("VOICE_SIZE") = py::int_(156);

    // SDEX function parameter numbers (the "group 3" parameter
    // changes and the function state dump address this table)
    m.attr("SDEX_FUNC_ENGINE_TYPE") = py::int_(static_cast<int>(SDEX_FUNC_ENGINE_TYPE));
    m.attr("SDEX_FUNC_OUTPUT_STAGE") = py::int_(static_cast<int>(SDEX_FUNC_OUTPUT_STAGE));
    m.attr("SDEX_FUNC_COMPRESSOR") = py::int_(static_cast<int>(SDEX_FUNC_COMPRESSOR));
    m.attr("SDEX_FUNC_COMP_PRE_GAIN") = py::int_(static_cast<int>(SDEX_FUNC_COMP_PRE_GAIN));
    m.attr("SDEX_FUNC_COMP_THRESHOLD") = py::int_(static_cast<int>(SDEX_FUNC_COMP_THRESHOLD));
    m.attr("SDEX_FUNC_COMP_RATIO") = py::int_(static_cast<int>(SDEX_FUNC_COMP_RATIO));
    m.attr("SDEX_FUNC_COMP_ATTACK") = py::int_(static_cast<int>(SDEX_FUNC_COMP_ATTACK));
    m.attr("SDEX_FUNC_COMP_RELEASE") = py::int_(static_cast<int>(SDEX_FUNC_COMP_RELEASE));
    m.attr("SDEX_FUNC_COMP_MAKEUP") = py::int_(static_cast<int>(SDEX_FUNC_COMP_MAKEUP));
    m.attr("SDEX_FUNC_WAVEFORM_OP") = py::int_(static_cast<int>(SDEX_FUNC_WAVEFORM_OP));
    m.attr("SDEX_FUNC_MONO") = py::int_(static_cast<int>(SDEX_FUNC_MONO));
    m.attr("SDEX_FUNC_UNISON_VOICES") = py::int_(static_cast<int>(SDEX_FUNC_UNISON_VOICES));
    m.attr("SDEX_FUNC_UNISON_DETUNE") = py::int_(static_cast<int>(SDEX_FUNC_UNISON_DETUNE));
    m.attr("SDEX_FUNC_VELOCITY_SCALE") = py::int_(static_cast<int>(SDEX_FUNC_VELOCITY_SCALE));
    m.attr("SDEX_FUNC_GAIN") = py::int_(static_cast<int>(SDEX_FUNC_GAIN));
    m.attr("SDEX_FUNC_PB_RANGE_UP") = py::int_(static_cast<int>(SDEX_FUNC_PB_RANGE_UP));
    m.attr("SDEX_FUNC_PB_RANGE_DN") = py::int_(static_cast<int>(SDEX_FUNC_PB_RANGE_DN));
    m.attr("SDEX_FUNC_MONO_PRIORITY") = py::int_(static_cast<int>(SDEX_FUNC_MONO_PRIORITY));
}
