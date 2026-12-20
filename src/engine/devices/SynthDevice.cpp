#include <array>
#include <cmath>

#include "engine/devices/BuiltinDevice.h"
#include "engine/devices/Devices.h"
#include "engine/devices/DspUtil.h"

// builtin:synth — 16-voice subtractive synthesiser: two band-limited oscillators and
// noise into a state-variable filter with its own envelope, an amplitude ADSR and one
// LFO. Voices start at phase zero and the LFO restarts on reset(), so a render is
// reproducible sample for sample.

namespace maxdaw::devices {

namespace {

constexpr int kVoices = 16;
constexpr int kControlInterval = 16;  // samples between filter coefficient updates

enum Wave { kSine = 0, kTriangle, kSaw, kSquare, kPulse };

float polyBlep(float t, float dt) {
  if (t < dt) {
    t /= dt;
    return t + t - t * t - 1.0f;
  }
  if (t > 1.0f - dt) {
    t = (t - 1.0f) / dt;
    return t * t + t + t + 1.0f;
  }
  return 0.0f;
}

float oscillator(int wave, float phase, float dt) {
  switch (wave) {
    case kSine:
      return std::sin(static_cast<float>(dsp::kTwoPi) * phase);
    case kTriangle:
      return 4.0f * std::abs(phase - 0.5f) - 1.0f;
    case kSaw:
      return 2.0f * phase - 1.0f - polyBlep(phase, dt);
    case kSquare:
    case kPulse: {
      const float width = wave == kSquare ? 0.5f : 0.25f;
      float shifted = phase + 1.0f - width;
      if (shifted >= 1.0f) shifted -= 1.0f;
      return (phase < width ? 1.0f : -1.0f) + polyBlep(phase, dt) - polyBlep(shifted, dt);
    }
    default:
      return 0.0f;
  }
}

struct Voice {
  bool active = false;
  bool held = false;       // key is down
  bool sustained = false;  // key released while the sustain pedal was down
  int note = 60;
  float velocity = 1.0f;
  std::uint64_t age = 0;
  float phase1 = 0.0f, phase2 = 0.0f;
  float ic1 = 0.0f, ic2 = 0.0f;  // filter state
  float g = 0.1f, k = 1.0f;      // filter coefficients, refreshed at control rate
  int controlCounter = 0;
  dsp::Envelope amp, filter;
  dsp::Noise noise;
  float pan = 0.0f;
};

// Constant-ish spread of voices across the stereo field, scaled by the width param.
constexpr std::array<float, kVoices> kVoicePan = {0.0f,  -0.6f, 0.6f,  -0.3f, 0.3f,  -0.8f, 0.8f,  -0.15f,
                                                  0.15f, -0.45f, 0.45f, -0.7f, 0.7f,  -0.9f, 0.9f,  0.0f};

class SynthDevice final : public BuiltinDevice {
 public:
  SynthDevice() : BuiltinDevice("synth", "MaxDaw Synth", true) {
    const juce::StringArray waves{"sine", "triangle", "saw", "square", "pulse"};
    osc1Wave_ = addChoice("osc1Wave", "Osc 1 wave", waves, kSaw);
    osc1Octave_ = addFloat("osc1Octave", "Osc 1 octave", -2, 2, 0, "oct", 0, 1);
    osc1Level_ = addFloat("osc1Level", "Osc 1 level", 0, 1, 1);
    osc2Wave_ = addChoice("osc2Wave", "Osc 2 wave", waves, kSaw);
    osc2Semi_ = addFloat("osc2Semi", "Osc 2 semitones", -24, 24, 0, "st", 0, 1);
    osc2Detune_ = addFloat("osc2Detune", "Osc 2 detune", -50, 50, 7, "ct");
    osc2Level_ = addFloat("osc2Level", "Osc 2 level", 0, 1, 0.5f);
    noiseLevel_ = addFloat("noiseLevel", "Noise level", 0, 1, 0);
    filterType_ = addChoice("filterType", "Filter type", {"lowpass", "bandpass", "highpass"}, 0);
    cutoff_ = addFloat("cutoff", "Filter cutoff", 20, 20000, 4000, "Hz", 1000);
    resonance_ = addFloat("resonance", "Filter resonance", 0, 1, 0.2f);
    filterEnv_ = addFloat("filterEnv", "Filter envelope amount", -5, 5, 1.5f, "oct");
    keyTrack_ = addFloat("keyTrack", "Filter key tracking", 0, 1, 0.3f);
    fAttack_ = addFloat("filterAttack", "Filter attack", 0.001f, 5, 0.005f, "s", 0.3f);
    fDecay_ = addFloat("filterDecay", "Filter decay", 0.005f, 10, 0.4f, "s", 0.6f);
    fSustain_ = addFloat("filterSustain", "Filter sustain", 0, 1, 0.4f);
    fRelease_ = addFloat("filterRelease", "Filter release", 0.005f, 10, 0.3f, "s", 0.6f);
    aAttack_ = addFloat("attack", "Amp attack", 0.001f, 5, 0.005f, "s", 0.3f);
    aDecay_ = addFloat("decay", "Amp decay", 0.005f, 10, 0.3f, "s", 0.6f);
    aSustain_ = addFloat("sustain", "Amp sustain", 0, 1, 0.8f);
    aRelease_ = addFloat("release", "Amp release", 0.005f, 10, 0.25f, "s", 0.6f);
    velocity_ = addFloat("velocity", "Velocity sensitivity", 0, 1, 0.7f);
    lfoRate_ = addFloat("lfoRate", "LFO rate", 0.05f, 20, 5, "Hz", 3);
    vibrato_ = addFloat("vibrato", "LFO to pitch", 0, 100, 0, "ct");
    lfoCutoff_ = addFloat("lfoCutoff", "LFO to cutoff", 0, 3, 0, "oct");
    width_ = addFloat("width", "Stereo width", 0, 1, 0.4f);
    gain_ = addFloat("gain", "Output gain", -40, 12, -6, "dB");
    setPrograms(synthPrograms());
  }

  double getTailLengthSeconds() const override { return static_cast<double>(aRelease_->get()); }

  void prepareToPlay(double sampleRate, int) override {
    sampleRate_ = sampleRate;
    resetVoices();
  }

  void reset() override { resetVoices(); }

  void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override {
    juce::ScopedNoDenormals noDenormals;
    const int numSamples = buffer.getNumSamples();
    buffer.clear();
    if (buffer.getNumChannels() < 1 || numSamples == 0) return;
    float* left = buffer.getWritePointer(0);
    float* right = buffer.getNumChannels() > 1 ? buffer.getWritePointer(1) : nullptr;

    readParameters();
    int position = 0;
    for (const auto metadata : midi) {
      const int at = juce::jlimit(0, numSamples, metadata.samplePosition);
      if (at > position) render(left, right, position, at - position);
      position = at;
      handleMidi(metadata.getMessage());
    }
    if (numSamples > position) render(left, right, position, numSamples - position);
  }

 private:
  struct Settings {
    int wave1 = kSaw, wave2 = kSaw, filterType = 0;
    float ratio1 = 1, ratio2 = 1, level1 = 1, level2 = 0, noise = 0;
    float cutoff = 1000, resonance = 0, filterEnv = 0, keyTrack = 0;
    float velocity = 0, vibrato = 0, lfoCutoff = 0, lfoStep = 0, width = 0, gain = 1;
    float fa = 0, fd = 0, fs = 0, fr = 0, aa = 0, ad = 0, as = 0, ar = 0;
  };

  void readParameters() {
    Settings& s = settings_;
    s.wave1 = osc1Wave_->getIndex();
    s.wave2 = osc2Wave_->getIndex();
    s.filterType = filterType_->getIndex();
    s.ratio1 = std::pow(2.0f, std::round(osc1Octave_->get()));
    s.ratio2 = std::pow(2.0f, (std::round(osc2Semi_->get()) + osc2Detune_->get() * 0.01f) / 12.0f);
    s.level1 = osc1Level_->get();
    s.level2 = osc2Level_->get();
    s.noise = noiseLevel_->get();
    s.cutoff = cutoff_->get();
    s.resonance = resonance_->get();
    s.filterEnv = filterEnv_->get();
    s.keyTrack = keyTrack_->get();
    s.velocity = velocity_->get();
    s.vibrato = vibrato_->get();
    s.lfoCutoff = lfoCutoff_->get();
    s.lfoStep = static_cast<float>(lfoRate_->get() / sampleRate_);
    s.width = width_->get();
    s.gain = dsp::dbToGain(gain_->get()) * 0.3f;  // headroom for chords
    s.fa = fAttack_->get(); s.fd = fDecay_->get(); s.fs = fSustain_->get(); s.fr = fRelease_->get();
    s.aa = aAttack_->get(); s.ad = aDecay_->get(); s.as = aSustain_->get(); s.ar = aRelease_->get();
    // Running voices follow envelope edits too.
    for (auto& voice : voices_) {
      if (!voice.active) continue;
      voice.amp.set(s.aa, s.ad, s.as, s.ar);
      voice.filter.set(s.fa, s.fd, s.fs, s.fr);
    }
  }

  void resetVoices() {
    for (int i = 0; i < kVoices; ++i) {
      Voice& voice = voices_[static_cast<std::size_t>(i)];
      voice = Voice{};
      voice.amp.setSampleRate(sampleRate_);
      voice.filter.setSampleRate(sampleRate_);
      voice.pan = kVoicePan[static_cast<std::size_t>(i)];
    }
    lfoPhase_ = 0.0f;
    bend_ = 0.0f;
    pedal_ = false;
    counter_ = 0;
  }

  void handleMidi(const juce::MidiMessage& message) {
    if (message.isNoteOn()) {
      noteOn(message.getNoteNumber(), message.getFloatVelocity());
    } else if (message.isNoteOff()) {
      noteOff(message.getNoteNumber());
    } else if (message.isPitchWheel()) {
      bend_ = static_cast<float>(message.getPitchWheelValue() - 8192) / 8192.0f * 2.0f;  // +-2 semitones
    } else if (message.isSustainPedalOn()) {
      pedal_ = true;
    } else if (message.isSustainPedalOff()) {
      pedal_ = false;
      for (auto& voice : voices_)
        if (voice.active && voice.sustained) release(voice);
    } else if (message.isAllNotesOff()) {
      for (auto& voice : voices_)
        if (voice.active) release(voice);
    } else if (message.isAllSoundOff()) {
      for (auto& voice : voices_) {
        voice.active = false;
        voice.amp.kill();
      }
    }
  }

  void noteOn(int note, float velocity) {
    // A repeated note takes over from its previous voice.
    for (auto& voice : voices_)
      if (voice.active && voice.note == note && (voice.held || voice.sustained)) release(voice);

    Voice* target = nullptr;
    for (auto& voice : voices_) {
      if (!voice.active) {
        target = &voice;
        break;
      }
    }
    if (target == nullptr) {
      // Steal: prefer a voice that is already releasing, then the oldest.
      for (auto& voice : voices_) {
        const bool better = target == nullptr || (voice.amp.releasing() && !target->amp.releasing()) ||
                            (voice.amp.releasing() == target->amp.releasing() && voice.age < target->age);
        if (better) target = &voice;
      }
    }
    const Settings& s = settings_;
    Voice& voice = *target;
    voice.active = true;
    voice.held = true;
    voice.sustained = false;
    voice.note = note;
    voice.velocity = 1.0f - s.velocity + s.velocity * velocity;
    voice.age = ++counter_;
    voice.phase1 = 0.0f;
    voice.phase2 = 0.0f;
    voice.ic1 = voice.ic2 = 0.0f;
    voice.controlCounter = 0;
    voice.noise.seed(0x9E3779B9u + static_cast<std::uint32_t>(note) * 2654435761u);
    voice.amp.kill();
    voice.filter.kill();
    voice.amp.set(s.aa, s.ad, s.as, s.ar);
    voice.filter.set(s.fa, s.fd, s.fs, s.fr);
    voice.amp.noteOn();
    voice.filter.noteOn();
  }

  void noteOff(int note) {
    for (auto& voice : voices_) {
      if (!voice.active || voice.note != note || !voice.held) continue;
      voice.held = false;
      if (pedal_)
        voice.sustained = true;
      else
        release(voice);
    }
  }

  static void release(Voice& voice) {
    voice.held = false;
    voice.sustained = false;
    voice.amp.noteOff();
    voice.filter.noteOff();
  }

  void render(float* left, float* right, int start, int count) {
    const Settings& s = settings_;
    const float sr = static_cast<float>(sampleRate_);
    const float nyquistLimit = sr * 0.45f;
    for (int i = 0; i < count; ++i) {
      const float lfo = std::sin(static_cast<float>(dsp::kTwoPi) * lfoPhase_);
      lfoPhase_ += s.lfoStep;
      if (lfoPhase_ >= 1.0f) lfoPhase_ -= 1.0f;
      const float pitchMod = std::pow(2.0f, (bend_ + s.vibrato * 0.01f * lfo) / 12.0f);

      float outL = 0.0f, outR = 0.0f;
      for (auto& voice : voices_) {
        if (!voice.active) continue;
        const float ampLevel = voice.amp.next();
        const float filterLevel = voice.filter.next();
        if (!voice.amp.active()) {
          voice.active = false;
          continue;
        }
        const float baseHz = static_cast<float>(dsp::midiToHz(voice.note)) * pitchMod;
        const float dt1 = std::min(baseHz * s.ratio1 / sr, 0.45f);
        const float dt2 = std::min(baseHz * s.ratio2 / sr, 0.45f);
        float sample = s.level1 * oscillator(s.wave1, voice.phase1, dt1);
        if (s.level2 > 0.0f) sample += s.level2 * oscillator(s.wave2, voice.phase2, dt2);
        if (s.noise > 0.0f) sample += s.noise * voice.noise.next();
        voice.phase1 += dt1;
        if (voice.phase1 >= 1.0f) voice.phase1 -= 1.0f;
        voice.phase2 += dt2;
        if (voice.phase2 >= 1.0f) voice.phase2 -= 1.0f;

        if (voice.controlCounter-- <= 0) {
          voice.controlCounter = kControlInterval - 1;
          const float octaves = s.filterEnv * filterLevel + s.lfoCutoff * lfo +
                                s.keyTrack * static_cast<float>(voice.note - 60) / 12.0f;
          const float hz = juce::jlimit(20.0f, nyquistLimit, s.cutoff * std::pow(2.0f, octaves));
          voice.g = std::tan(static_cast<float>(dsp::kPi) * hz / sr);
          voice.k = 2.0f - 1.96f * s.resonance;
        }
        // Zavalishin TPT state-variable filter.
        const float a1 = 1.0f / (1.0f + voice.g * (voice.g + voice.k));
        const float a2 = voice.g * a1;
        const float a3 = voice.g * a2;
        const float v3 = sample - voice.ic2;
        const float v1 = a1 * voice.ic1 + a2 * v3;
        const float v2 = voice.ic2 + a2 * voice.ic1 + a3 * v3;
        voice.ic1 = 2.0f * v1 - voice.ic1;
        voice.ic2 = 2.0f * v2 - voice.ic2;
        const float filtered = s.filterType == 0 ? v2 : s.filterType == 1 ? v1 : sample - voice.k * v1 - v2;

        const float out = filtered * ampLevel * voice.velocity;
        const float pan = voice.pan * s.width;
        outL += out * (1.0f - std::max(pan, 0.0f));
        outR += out * (1.0f + std::min(pan, 0.0f));
      }
      left[start + i] = outL * s.gain;
      if (right != nullptr) right[start + i] = outR * s.gain;
    }
  }

  juce::AudioParameterChoice* osc1Wave_;
  juce::AudioParameterChoice* osc2Wave_;
  juce::AudioParameterChoice* filterType_;
  juce::AudioParameterFloat *osc1Octave_, *osc1Level_, *osc2Semi_, *osc2Detune_, *osc2Level_, *noiseLevel_;
  juce::AudioParameterFloat *cutoff_, *resonance_, *filterEnv_, *keyTrack_;
  juce::AudioParameterFloat *fAttack_, *fDecay_, *fSustain_, *fRelease_;
  juce::AudioParameterFloat *aAttack_, *aDecay_, *aSustain_, *aRelease_;
  juce::AudioParameterFloat *velocity_, *lfoRate_, *vibrato_, *lfoCutoff_, *width_, *gain_;

  double sampleRate_ = 48000.0;
  Settings settings_;
  std::array<Voice, kVoices> voices_;
  float lfoPhase_ = 0.0f;
  float bend_ = 0.0f;
  bool pedal_ = false;
  std::uint64_t counter_ = 0;
};

}  // namespace

std::vector<Program> synthPrograms() {
  // Wave indices: 0 sine, 1 triangle, 2 saw, 3 square, 4 pulse. Filter: 0 LP, 1 BP, 2 HP.
  return {
      {"Keys",
       {{"osc1Wave", 1.0f}, {"osc2Wave", 0.0f}, {"osc2Semi", 12.0f}, {"osc2Detune", 3.0f}, {"osc2Level", 0.35f},
        {"cutoff", 2500.0f}, {"resonance", 0.1f}, {"filterEnv", 2.0f}, {"filterDecay", 0.5f}, {"filterSustain", 0.2f},
        {"attack", 0.002f}, {"decay", 1.2f}, {"sustain", 0.35f}, {"release", 0.35f}, {"velocity", 0.8f}, {"width", 0.3f}},
       "Electric-piano-like keys: soft triangle body with a bell overtone, medium decay. Chords and comping.",
       {"keys", "piano", "electric piano", "chords"}, 36, 96},
      {"Warm Pad",
       {{"osc1Wave", 2.0f}, {"osc2Wave", 2.0f}, {"osc2Detune", 12.0f}, {"osc2Level", 0.9f}, {"cutoff", 900.0f},
        {"resonance", 0.15f}, {"filterEnv", 1.0f}, {"filterAttack", 0.8f}, {"filterDecay", 2.0f}, {"filterSustain", 0.7f},
        {"filterRelease", 1.5f}, {"attack", 0.6f}, {"decay", 1.0f}, {"sustain", 0.85f}, {"release", 1.6f},
        {"velocity", 0.3f}, {"lfoRate", 0.3f}, {"lfoCutoff", 0.25f}, {"width", 0.9f}},
       "Slow, wide detuned-saw pad. Long attack and release: use sustained chords, not fast lines.",
       {"pad", "warm", "sustained", "chords", "ambient"}, 36, 96},
      {"Sub Bass",
       {{"osc1Wave", 0.0f}, {"osc2Wave", 3.0f}, {"osc2Level", 0.25f}, {"osc2Detune", 0.0f}, {"cutoff", 400.0f},
        {"resonance", 0.1f}, {"filterEnv", 1.5f}, {"filterDecay", 0.2f}, {"filterSustain", 0.3f}, {"keyTrack", 0.5f},
        {"attack", 0.003f}, {"decay", 0.2f}, {"sustain", 0.9f}, {"release", 0.12f}, {"velocity", 0.4f}, {"width", 0.0f},
        {"gain", -3.0f}},
       "Clean sine/square sub bass, mono-compatible. Play single notes below C3.",
       {"bass", "sub", "mono", "low"}, 24, 60},
      {"Saw Bass",
       {{"osc1Wave", 2.0f}, {"osc2Wave", 3.0f}, {"osc2Semi", -12.0f}, {"osc2Detune", 0.0f}, {"osc2Level", 0.6f},
        {"cutoff", 500.0f}, {"resonance", 0.35f}, {"filterEnv", 3.0f}, {"filterDecay", 0.18f}, {"filterSustain", 0.15f},
        {"keyTrack", 0.4f}, {"attack", 0.002f}, {"decay", 0.3f}, {"sustain", 0.7f}, {"release", 0.1f},
        {"velocity", 0.6f}, {"width", 0.0f}, {"gain", -4.0f}},
       "Punchy filtered saw bass with a plucky filter envelope. Bass lines and riffs.",
       {"bass", "saw", "punchy", "synth bass"}, 24, 60},
      {"Lead",
       {{"osc1Wave", 2.0f}, {"osc2Wave", 4.0f}, {"osc2Detune", 9.0f}, {"osc2Level", 0.7f}, {"cutoff", 3000.0f},
        {"resonance", 0.3f}, {"filterEnv", 1.5f}, {"filterDecay", 0.3f}, {"filterSustain", 0.6f}, {"keyTrack", 0.6f},
        {"attack", 0.005f}, {"decay", 0.2f}, {"sustain", 0.8f}, {"release", 0.2f}, {"velocity", 0.5f},
        {"lfoRate", 5.5f}, {"vibrato", 12.0f}, {"width", 0.2f}, {"gain", -7.0f}},
       "Bright saw/pulse lead with light vibrato. Melodies and hooks.",
       {"lead", "bright", "melody", "mono line"}, 48, 96},
      {"Pluck",
       {{"osc1Wave", 2.0f}, {"osc2Wave", 3.0f}, {"osc2Semi", 12.0f}, {"osc2Detune", 5.0f}, {"osc2Level", 0.4f},
        {"cutoff", 700.0f}, {"resonance", 0.25f}, {"filterEnv", 4.0f}, {"filterDecay", 0.15f}, {"filterSustain", 0.0f},
        {"keyTrack", 0.5f}, {"attack", 0.001f}, {"decay", 0.35f}, {"sustain", 0.0f}, {"release", 0.3f},
        {"velocity", 0.8f}, {"width", 0.6f}},
       "Short percussive pluck, no sustain. Arpeggios and staccato patterns.",
       {"pluck", "short", "arpeggio", "staccato"}, 36, 96},
      {"Strings",
       {{"osc1Wave", 2.0f}, {"osc2Wave", 2.0f}, {"osc2Detune", 16.0f}, {"osc2Level", 1.0f}, {"cutoff", 2200.0f},
        {"resonance", 0.05f}, {"filterEnv", 0.6f}, {"filterAttack", 0.3f}, {"filterDecay", 1.0f}, {"filterSustain", 0.8f},
        {"attack", 0.18f}, {"decay", 0.5f}, {"sustain", 0.9f}, {"release", 0.6f}, {"velocity", 0.5f},
        {"lfoRate", 5.0f}, {"vibrato", 6.0f}, {"width", 0.8f}, {"gain", -8.0f}},
       "Synth string ensemble: detuned saws with a soft attack. Sustained harmony and lines.",
       {"strings", "ensemble", "sustained", "chords"}, 36, 96},
      {"Organ",
       {{"osc1Wave", 0.0f}, {"osc2Wave", 0.0f}, {"osc2Semi", 12.0f}, {"osc2Detune", 0.0f}, {"osc2Level", 0.6f},
        {"cutoff", 8000.0f}, {"filterEnv", 0.0f}, {"attack", 0.004f}, {"decay", 0.05f}, {"sustain", 1.0f},
        {"release", 0.05f}, {"velocity", 0.0f}, {"lfoRate", 6.0f}, {"vibrato", 4.0f}, {"width", 0.3f}},
       "Drawbar-style sine organ: instant attack, full sustain, no velocity response.",
       {"organ", "keys", "sustained"}, 36, 96},
      {"Brass",
       {{"osc1Wave", 2.0f}, {"osc2Wave", 2.0f}, {"osc2Detune", 6.0f}, {"osc2Level", 0.8f}, {"cutoff", 600.0f},
        {"resonance", 0.1f}, {"filterEnv", 2.5f}, {"filterAttack", 0.06f}, {"filterDecay", 0.4f}, {"filterSustain", 0.6f},
        {"attack", 0.04f}, {"decay", 0.3f}, {"sustain", 0.85f}, {"release", 0.2f}, {"velocity", 0.7f}, {"width", 0.5f},
        {"gain", -8.0f}},
       "Synth brass stab/section: the filter opens with the attack. Stabs and sustained chords.",
       {"brass", "stab", "section"}, 36, 84},
  };
}

std::unique_ptr<BuiltinDevice> createSynthDevice() { return std::make_unique<SynthDevice>(); }

}  // namespace maxdaw::devices
