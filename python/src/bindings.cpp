#include <pybind11/pybind11.h>
#include <pybind11/numpy.h>
#include <pybind11/stl.h>
#include <vector>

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

    void set_normalizer(bool enable) { dexed_.setNormalizer(enable); }
    bool get_normalizer() { return dexed_.getNormalizer(); }

    void set_pitchbend_range(uint8_t range) { dexed_.setPitchbendRange(range); }
    uint8_t get_pitchbend_range() { return dexed_.getPitchbendRange(); }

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
        .def("set_pitchbend", &PyDexed::set_pitchbend, py::arg("value"))
        .def("get_pitchbend", &PyDexed::get_pitchbend)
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
        .def("set_compressor", &PyDexed::set_compressor, py::arg("enable"))
        .def("get_compressor", &PyDexed::get_compressor)
        .def("set_normalizer", &PyDexed::set_normalizer, py::arg("enable"),
             "Enable the DX7 voice output stage: every voice is "
             "quantized through the original's floating point DAC "
             "format (12 bit mantissa + scale exponent, per voice "
             "before the mix) - level preserving, adds the authentic "
             "quantization character")
        .def("get_normalizer", &PyDexed::get_normalizer)
        .def("set_pitchbend_range", &PyDexed::set_pitchbend_range, py::arg("range"))
        .def("get_pitchbend_range", &PyDexed::get_pitchbend_range)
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
        .def("set_voice_data_element", &PyDexed::set_voice_data_element, py::arg("address"), py::arg("value"))
        .def("get_voice_data_element", &PyDexed::get_voice_data_element, py::arg("address"))
        .def("refresh_voice", &PyDexed::refresh_voice)
        .def("get_sample_rate", &PyDexed::get_sample_rate)
        ;

    // Engine type constants
    m.attr("ENGINE_MSFA") = py::int_(0);
    m.attr("ENGINE_MKI") = py::int_(1);
    m.attr("ENGINE_OPL") = py::int_(2);

    // Voice parameter constants
    m.attr("VOICE_SIZE") = py::int_(156);
}
