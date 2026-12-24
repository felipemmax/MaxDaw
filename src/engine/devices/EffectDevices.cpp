#include <array>
#include <cmath>
#include <vector>

#include <juce_dsp/juce_dsp.h>

#include "engine/devices/BuiltinDevice.h"
#include "engine/devices/Devices.h"
#include "engine/devices/DspUtil.h"
#include "engine/plugins/PluginBuses.h"

// The built-in effects: gain, eq, compressor, limiter, reverb, delay, chorus.
// All are stereo in / stereo out and start from silence after reset(). The compressor
// also has a sidechain input.

namespace maxdaw::devices {

namespace {

// Effects are handed a stereo buffer; anything else is passed through untouched.
bool isStereo(const juce::AudioBuffer<float>& buffer) { return buffer.getNumChannels() >= 2 && buffer.getNumSamples() > 0; }

// --- builtin:gain -----------------------------------------------------------------
class GainDevice final : public BuiltinDevice {
 public:
  GainDevice() : BuiltinDevice("gain", "MaxDaw Gain", false) {
    gain_ = addFloat("gain", "Gain", -60, 24, 0, "dB");
    pan_ = addFloat("pan", "Pan", -1, 1, 0);
    width_ = addFloat("width", "Stereo width", 0, 2, 1);
    invert_ = addBool("invert", "Invert polarity", false);
  }

  void prepareToPlay(double sampleRate, int) override {
    coef_ = dsp::onePoleCoef(0.01, sampleRate);
    reset();
  }
  void reset() override { primed_ = false; }

  void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override {
    if (!isStereo(buffer)) return;
    const float gain = dsp::dbToGain(gain_->get()) * (invert_->get() ? -1.0f : 1.0f);
    const float pan = pan_->get();
    const float targetL = gain * std::min(1.0f, 1.0f - pan);
    const float targetR = gain * std::min(1.0f, 1.0f + pan);
    const float side = width_->get();
    if (!primed_) {
      currentL_ = targetL;
      currentR_ = targetR;
      primed_ = true;
    }
    float* left = buffer.getWritePointer(0);
    float* right = buffer.getWritePointer(1);
    for (int i = 0; i < buffer.getNumSamples(); ++i) {
      currentL_ += (targetL - currentL_) * coef_;
      currentR_ += (targetR - currentR_) * coef_;
      const float mid = (left[i] + right[i]) * 0.5f;
      const float sideSignal = (left[i] - right[i]) * 0.5f * side;
      left[i] = (mid + sideSignal) * currentL_;
      right[i] = (mid - sideSignal) * currentR_;
    }
  }

 private:
  FloatParameter *gain_, *pan_, *width_;
  juce::AudioParameterBool* invert_;
  float coef_ = 1.0f, currentL_ = 1.0f, currentR_ = 1.0f;
  bool primed_ = false;
};

// --- builtin:eq -------------------------------------------------------------------
class EqDevice final : public BuiltinDevice {
 public:
  EqDevice() : BuiltinDevice("eq", "MaxDaw EQ", false) {
    lowCut_ = addFloat("lowCut", "Low cut", 10, 1000, 10, "Hz", 80);
    lowFreq_ = addFloat("lowFreq", "Low shelf frequency", 20, 1000, 100, "Hz", 150);
    lowGain_ = addFloat("lowGain", "Low shelf gain", -24, 24, 0, "dB");
    mid1Freq_ = addFloat("lowMidFreq", "Low-mid frequency", 40, 8000, 400, "Hz", 600);
    mid1Gain_ = addFloat("lowMidGain", "Low-mid gain", -24, 24, 0, "dB");
    mid1Q_ = addFloat("lowMidQ", "Low-mid Q", 0.2f, 10, 1, "", 1.5f);
    mid2Freq_ = addFloat("highMidFreq", "High-mid frequency", 200, 16000, 2500, "Hz", 2500);
    mid2Gain_ = addFloat("highMidGain", "High-mid gain", -24, 24, 0, "dB");
    mid2Q_ = addFloat("highMidQ", "High-mid Q", 0.2f, 10, 1, "", 1.5f);
    highFreq_ = addFloat("highFreq", "High shelf frequency", 1000, 20000, 8000, "Hz", 6000);
    highGain_ = addFloat("highGain", "High shelf gain", -24, 24, 0, "dB");
    output_ = addFloat("output", "Output gain", -24, 24, 0, "dB");
  }

  void prepareToPlay(double sampleRate, int) override {
    sampleRate_ = sampleRate;
    reset();
  }
  void reset() override {
    for (auto& channel : filters_)
      for (auto& filter : channel) filter.reset();
  }

  void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override {
    if (!isStereo(buffer)) return;
    juce::ScopedNoDenormals noDenormals;
    for (auto& channel : filters_) {
      channel[0].setHighPass(lowCut_->get(), 0.707, sampleRate_);
      channel[1].setLowShelf(lowFreq_->get(), 0.707, lowGain_->get(), sampleRate_);
      channel[2].setPeak(mid1Freq_->get(), mid1Q_->get(), mid1Gain_->get(), sampleRate_);
      channel[3].setPeak(mid2Freq_->get(), mid2Q_->get(), mid2Gain_->get(), sampleRate_);
      channel[4].setHighShelf(highFreq_->get(), 0.707, highGain_->get(), sampleRate_);
    }
    const bool lowCutOn = lowCut_->get() > 10.5f;
    const float gain = dsp::dbToGain(output_->get());
    for (int ch = 0; ch < 2; ++ch) {
      float* data = buffer.getWritePointer(ch);
      auto& bands = filters_[static_cast<std::size_t>(ch)];
      for (int i = 0; i < buffer.getNumSamples(); ++i) {
        float x = data[i];
        if (lowCutOn) x = bands[0].process(x);
        for (std::size_t band = 1; band < bands.size(); ++band) x = bands[band].process(x);
        data[i] = x * gain;
      }
    }
  }

 private:
  FloatParameter *lowCut_, *lowFreq_, *lowGain_, *mid1Freq_, *mid1Gain_, *mid1Q_;
  FloatParameter *mid2Freq_, *mid2Gain_, *mid2Q_, *highFreq_, *highGain_, *output_;
  double sampleRate_ = 48000.0;
  std::array<std::array<dsp::Biquad, 5>, 2> filters_;
};

// --- builtin:compressor -------------------------------------------------------------
class CompressorDevice final : public BuiltinDevice {
 public:
  CompressorDevice() : BuiltinDevice("compressor", "MaxDaw Compressor", false, {.sidechain = true}) {
    threshold_ = addFloat("threshold", "Threshold", -60, 0, -18, "dB");
    ratio_ = addFloat("ratio", "Ratio", 1, 20, 4, ":1", 4);
    attack_ = addFloat("attack", "Attack", 0.1f, 200, 10, "ms", 15);
    release_ = addFloat("release", "Release", 5, 2000, 120, "ms", 200);
    knee_ = addFloat("knee", "Knee", 0, 24, 6, "dB");
    makeup_ = addFloat("makeup", "Makeup gain", -12, 36, 0, "dB");
    mix_ = addFloat("mix", "Dry/wet mix", 0, 1, 1);
  }

  void prepareToPlay(double sampleRate, int) override {
    sampleRate_ = sampleRate;
    reset();
  }
  void reset() override { reductionDb_ = held_ = 0.0f; }

  void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override {
    if (!isStereo(buffer)) return;
    const float threshold = threshold_->get();
    const float slope = 1.0f - 1.0f / ratio_->get();
    const float knee = knee_->get();
    const float attack = dsp::onePoleCoef(attack_->get() * 0.001, sampleRate_);
    const float release = dsp::onePoleCoef(release_->get() * 0.001, sampleRate_);
    const float makeup = dsp::dbToGain(makeup_->get());
    const float mix = mix_->get();
    float* left = buffer.getWritePointer(0);
    float* right = buffer.getWritePointer(1);
    // With the sidechain on, its signal is measured instead of the one compressed.
    const BusSpan key = sidechainSpan(*this);
    const bool keyed = key.count == 2 && key.first + 2 <= buffer.getNumChannels();
    const float* keyLeft = keyed ? buffer.getReadPointer(key.first) : left;
    const float* keyRight = keyed ? buffer.getReadPointer(key.first + 1) : right;
    for (int i = 0; i < buffer.getNumSamples(); ++i) {
      const float peak = std::max(std::abs(keyLeft[i]), std::abs(keyRight[i]));
      const float over = dsp::gainToDb(peak) - threshold;
      // Soft knee: quadratic blend across `knee` dB centred on the threshold.
      float target = 0.0f;
      if (knee > 0.0f && over > -knee * 0.5f && over < knee * 0.5f)
        target = slope * (over + knee * 0.5f) * (over + knee * 0.5f) / (2.0f * knee);
      else if (over > 0.0f)
        target = slope * over;
      // Decoupled peak detector: hold the wanted reduction and let it fall at the
      // release rate, then approach it at the attack rate. A steady tone therefore
      // settles at the reduction its peaks ask for instead of following each cycle.
      held_ = std::max(target, held_ + (target - held_) * release);
      reductionDb_ += (held_ - reductionDb_) * attack;
      const float gain = dsp::dbToGain(-reductionDb_) * makeup;
      left[i] = left[i] * (1.0f - mix) + left[i] * gain * mix;
      right[i] = right[i] * (1.0f - mix) + right[i] * gain * mix;
    }
  }

 private:
  FloatParameter *threshold_, *ratio_, *attack_, *release_, *knee_, *makeup_, *mix_;
  double sampleRate_ = 48000.0;
  float reductionDb_ = 0.0f, held_ = 0.0f;
};

// --- builtin:limiter ----------------------------------------------------------------
// Look-ahead brickwall limiter. The required gain is held over the look-ahead
// window (sliding minimum) and then averaged over the same window, so the gain
// applied to the delayed signal reaches the needed value smoothly and never late.
class LimiterDevice final : public BuiltinDevice {
 public:
  LimiterDevice() : BuiltinDevice("limiter", "MaxDaw Limiter", false) {
    input_ = addFloat("input", "Input gain", -12, 36, 0, "dB");
    ceiling_ = addFloat("ceiling", "Ceiling", -24, 0, -0.3f, "dB");
    release_ = addFloat("release", "Release", 5, 1000, 80, "ms", 100);
  }

  void prepareToPlay(double sampleRate, int) override {
    sampleRate_ = sampleRate;
    window_ = std::max(8, static_cast<int>(sampleRate * 0.0015));
    delayL_.assign(static_cast<std::size_t>(window_), 0.0f);
    delayR_.assign(static_cast<std::size_t>(window_), 0.0f);
    required_.assign(static_cast<std::size_t>(window_ + 1), 1.0f);
    held_.assign(static_cast<std::size_t>(window_), 1.0f);
    setLatencySamples(window_);
    reset();
  }

  void reset() override {
    std::fill(delayL_.begin(), delayL_.end(), 0.0f);
    std::fill(delayR_.begin(), delayR_.end(), 0.0f);
    std::fill(required_.begin(), required_.end(), 1.0f);
    std::fill(held_.begin(), held_.end(), 1.0f);
    heldSum_ = static_cast<double>(window_);
    delayIndex_ = requiredIndex_ = heldIndex_ = 0;
    released_ = 1.0f;
  }

  void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override {
    if (!isStereo(buffer) || delayL_.empty()) return;
    const float input = dsp::dbToGain(input_->get());
    const float ceiling = dsp::dbToGain(ceiling_->get());
    const float release = dsp::onePoleCoef(release_->get() * 0.001, sampleRate_);
    float* left = buffer.getWritePointer(0);
    float* right = buffer.getWritePointer(1);
    for (int i = 0; i < buffer.getNumSamples(); ++i) {
      const float inL = left[i] * input;
      const float inR = right[i] * input;
      const float peak = std::max(std::abs(inL), std::abs(inR));
      const float needed = peak > ceiling ? ceiling / peak : 1.0f;
      // Release: recover towards unity, but never above what this sample needs.
      released_ = std::min(needed, released_ + (1.0f - released_) * release);

      required_[static_cast<std::size_t>(requiredIndex_)] = released_;
      requiredIndex_ = (requiredIndex_ + 1) % (window_ + 1);
      float minimum = 1.0f;
      for (const float value : required_) minimum = std::min(minimum, value);

      heldSum_ += static_cast<double>(minimum) - static_cast<double>(held_[static_cast<std::size_t>(heldIndex_)]);
      held_[static_cast<std::size_t>(heldIndex_)] = minimum;
      heldIndex_ = (heldIndex_ + 1) % window_;
      const float gain = static_cast<float>(heldSum_ / static_cast<double>(window_));

      const auto slot = static_cast<std::size_t>(delayIndex_);
      const float outL = delayL_[slot] * gain;
      const float outR = delayR_[slot] * gain;
      delayL_[slot] = inL;
      delayR_[slot] = inR;
      delayIndex_ = (delayIndex_ + 1) % window_;
      left[i] = juce::jlimit(-ceiling, ceiling, outL);
      right[i] = juce::jlimit(-ceiling, ceiling, outR);
    }
  }

 private:
  FloatParameter *input_, *ceiling_, *release_;
  double sampleRate_ = 48000.0;
  int window_ = 0;
  std::vector<float> delayL_, delayR_, required_, held_;
  double heldSum_ = 0.0;
  int delayIndex_ = 0, requiredIndex_ = 0, heldIndex_ = 0;
  float released_ = 1.0f;
};

// --- builtin:reverb -----------------------------------------------------------------
class ReverbDevice final : public BuiltinDevice {
 public:
  ReverbDevice() : BuiltinDevice("reverb", "MaxDaw Reverb", false) {
    size_ = addFloat("size", "Room size", 0, 1, 0.6f);
    damping_ = addFloat("damping", "Damping", 0, 1, 0.5f);
    width_ = addFloat("width", "Stereo width", 0, 1, 1);
    preDelay_ = addFloat("preDelay", "Pre-delay", 0, 200, 10, "ms");
    lowCut_ = addFloat("lowCut", "Wet low cut", 20, 1000, 120, "Hz", 150);
    mix_ = addFloat("mix", "Dry/wet mix", 0, 1, 0.25f);
  }

  double getTailLengthSeconds() const override { return 1.0 + 6.0 * static_cast<double>(size_->get()); }

  void prepareToPlay(double sampleRate, int samplesPerBlock) override {
    sampleRate_ = sampleRate;
    reverb_.setSampleRate(sampleRate);
    preDelayLength_ = static_cast<int>(sampleRate * 0.2) + 1;
    preL_.assign(static_cast<std::size_t>(preDelayLength_), 0.0f);
    preR_.assign(static_cast<std::size_t>(preDelayLength_), 0.0f);
    wet_.setSize(2, std::max(samplesPerBlock, 16));
    reset();
  }

  void reset() override {
    reverb_.reset();
    std::fill(preL_.begin(), preL_.end(), 0.0f);
    std::fill(preR_.begin(), preR_.end(), 0.0f);
    preIndex_ = 0;
    cutL_.reset();
    cutR_.reset();
  }

  void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override {
    if (!isStereo(buffer) || preL_.empty()) return;
    juce::ScopedNoDenormals noDenormals;
    juce::Reverb::Parameters parameters;
    parameters.roomSize = size_->get();
    parameters.damping = damping_->get();
    parameters.width = width_->get();
    parameters.wetLevel = 1.0f;
    parameters.dryLevel = 0.0f;
    parameters.freezeMode = 0.0f;
    reverb_.setParameters(parameters);
    cutL_.setHighPass(lowCut_->get(), 0.707, sampleRate_);
    cutR_.setHighPass(lowCut_->get(), 0.707, sampleRate_);
    const int delay = juce::jlimit(0, preDelayLength_ - 1, static_cast<int>(preDelay_->get() * 0.001 * sampleRate_));
    const float mix = mix_->get();

    float* left = buffer.getWritePointer(0);
    float* right = buffer.getWritePointer(1);
    int done = 0;
    while (done < buffer.getNumSamples()) {
      const int count = std::min(buffer.getNumSamples() - done, wet_.getNumSamples());
      float* wetL = wet_.getWritePointer(0);
      float* wetR = wet_.getWritePointer(1);
      for (int i = 0; i < count; ++i) {
        const auto write = static_cast<std::size_t>(preIndex_);
        preL_[write] = left[done + i];
        preR_[write] = right[done + i];
        const auto read = static_cast<std::size_t>((preIndex_ - delay + preDelayLength_) % preDelayLength_);
        wetL[i] = preL_[read];
        wetR[i] = preR_[read];
        preIndex_ = (preIndex_ + 1) % preDelayLength_;
      }
      reverb_.processStereo(wetL, wetR, count);
      for (int i = 0; i < count; ++i) {
        left[done + i] = left[done + i] * (1.0f - mix) + cutL_.process(wetL[i]) * mix;
        right[done + i] = right[done + i] * (1.0f - mix) + cutR_.process(wetR[i]) * mix;
      }
      done += count;
    }
  }

 private:
  FloatParameter *size_, *damping_, *width_, *preDelay_, *lowCut_, *mix_;
  double sampleRate_ = 48000.0;
  juce::Reverb reverb_;
  std::vector<float> preL_, preR_;
  int preDelayLength_ = 0, preIndex_ = 0;
  juce::AudioBuffer<float> wet_;
  dsp::Biquad cutL_, cutR_;
};

// --- builtin:delay ------------------------------------------------------------------
class DelayDevice final : public BuiltinDevice {
 public:
  DelayDevice() : BuiltinDevice("delay", "MaxDaw Delay", false) {
    time_ = addFloat("time", "Delay time", 1, 2000, 375, "ms", 400);
    feedback_ = addFloat("feedback", "Feedback", 0, 0.95f, 0.35f);
    pingPong_ = addBool("pingPong", "Ping-pong", false);
    lowCut_ = addFloat("lowCut", "Feedback low cut", 20, 2000, 150, "Hz", 250);
    highCut_ = addFloat("highCut", "Feedback high cut", 500, 20000, 6000, "Hz", 4000);
    mix_ = addFloat("mix", "Dry/wet mix", 0, 1, 0.25f);
  }

  double getTailLengthSeconds() const override {
    // Time for the feedback to fall by 60 dB.
    const double feedback = std::max(0.01, static_cast<double>(feedback_->get()));
    return static_cast<double>(time_->get()) * 0.001 * (1.0 + std::log(0.001) / std::log(feedback));
  }

  void prepareToPlay(double sampleRate, int) override {
    sampleRate_ = sampleRate;
    length_ = static_cast<int>(sampleRate * 2.05) + 4;
    bufferL_.assign(static_cast<std::size_t>(length_), 0.0f);
    bufferR_.assign(static_cast<std::size_t>(length_), 0.0f);
    smoothing_ = dsp::onePoleCoef(0.05, sampleRate);
    reset();
  }

  void reset() override {
    std::fill(bufferL_.begin(), bufferL_.end(), 0.0f);
    std::fill(bufferR_.begin(), bufferR_.end(), 0.0f);
    writeIndex_ = 0;
    currentDelay_ = -1.0f;
    for (auto& filter : filters_) filter.reset();
  }

  void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override {
    if (!isStereo(buffer) || bufferL_.empty()) return;
    juce::ScopedNoDenormals noDenormals;
    const float targetDelay = static_cast<float>(time_->get() * 0.001 * sampleRate_);
    if (currentDelay_ < 0.0f) currentDelay_ = targetDelay;
    const float feedback = feedback_->get();
    const bool pingPong = pingPong_->get();
    const float mix = mix_->get();
    filters_[0].setHighPass(lowCut_->get(), 0.707, sampleRate_);
    filters_[1].setHighPass(lowCut_->get(), 0.707, sampleRate_);
    filters_[2].setLowPass(highCut_->get(), 0.707, sampleRate_);
    filters_[3].setLowPass(highCut_->get(), 0.707, sampleRate_);

    float* left = buffer.getWritePointer(0);
    float* right = buffer.getWritePointer(1);
    for (int i = 0; i < buffer.getNumSamples(); ++i) {
      currentDelay_ += (targetDelay - currentDelay_) * smoothing_;
      float readPosition = static_cast<float>(writeIndex_) - currentDelay_;
      if (readPosition < 0.0f) readPosition += static_cast<float>(length_);
      const int index = static_cast<int>(readPosition);
      const float fraction = readPosition - static_cast<float>(index);
      const auto a = static_cast<std::size_t>(index % length_);
      const auto b = static_cast<std::size_t>((index + 1) % length_);
      const float wetL = bufferL_[a] + (bufferL_[b] - bufferL_[a]) * fraction;
      const float wetR = bufferR_[a] + (bufferR_[b] - bufferR_[a]) * fraction;

      const float backL = filters_[2].process(filters_[0].process(wetL)) * feedback;
      const float backR = filters_[3].process(filters_[1].process(wetR)) * feedback;
      const auto write = static_cast<std::size_t>(writeIndex_);
      if (pingPong) {
        // The input enters on the left; the echoes then alternate sides.
        bufferL_[write] = (left[i] + right[i]) * 0.5f + backR;
        bufferR_[write] = backL;
      } else {
        bufferL_[write] = left[i] + backL;
        bufferR_[write] = right[i] + backR;
      }
      writeIndex_ = (writeIndex_ + 1) % length_;
      left[i] = left[i] * (1.0f - mix) + wetL * mix;
      right[i] = right[i] * (1.0f - mix) + wetR * mix;
    }
  }

 private:
  FloatParameter *time_, *feedback_, *lowCut_, *highCut_, *mix_;
  juce::AudioParameterBool* pingPong_;
  double sampleRate_ = 48000.0;
  int length_ = 0, writeIndex_ = 0;
  std::vector<float> bufferL_, bufferR_;
  float currentDelay_ = -1.0f, smoothing_ = 1.0f;
  std::array<dsp::Biquad, 4> filters_;
};

// --- builtin:chorus -----------------------------------------------------------------
class ChorusDevice final : public BuiltinDevice {
 public:
  ChorusDevice() : BuiltinDevice("chorus", "MaxDaw Chorus", false) {
    rate_ = addFloat("rate", "Rate", 0.05f, 10, 0.8f, "Hz", 1);
    depth_ = addFloat("depth", "Depth", 0, 1, 0.3f);
    delay_ = addFloat("delay", "Centre delay", 1, 50, 8, "ms", 10);
    feedback_ = addFloat("feedback", "Feedback", -0.9f, 0.9f, 0.1f);
    mix_ = addFloat("mix", "Dry/wet mix", 0, 1, 0.4f);
  }

  void prepareToPlay(double sampleRate, int samplesPerBlock) override {
    juce::dsp::ProcessSpec spec;
    spec.sampleRate = sampleRate;
    spec.maximumBlockSize = static_cast<juce::uint32>(std::max(samplesPerBlock, 16));
    spec.numChannels = 2;
    chorus_.prepare(spec);
    reset();
  }

  void reset() override {
    // Settings first: reset() then starts from them instead of gliding there, so
    // a render after reset() equals a render after prepareToPlay().
    applySettings();
    chorus_.reset();
  }

  void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override {
    if (!isStereo(buffer)) return;
    juce::ScopedNoDenormals noDenormals;
    applySettings();
    juce::dsp::AudioBlock<float> block(buffer.getArrayOfWritePointers(), 2, static_cast<std::size_t>(buffer.getNumSamples()));
    juce::dsp::ProcessContextReplacing<float> context(block);
    chorus_.process(context);
  }

 private:
  void applySettings() {
    chorus_.setRate(rate_->get());
    chorus_.setDepth(depth_->get());
    chorus_.setCentreDelay(delay_->get());
    chorus_.setFeedback(feedback_->get());
    chorus_.setMix(mix_->get());
  }

  FloatParameter *rate_, *depth_, *delay_, *feedback_, *mix_;
  juce::dsp::Chorus<float> chorus_;
};

}  // namespace

std::unique_ptr<BuiltinDevice> createGainDevice() { return std::make_unique<GainDevice>(); }
std::unique_ptr<BuiltinDevice> createEqDevice() { return std::make_unique<EqDevice>(); }
std::unique_ptr<BuiltinDevice> createCompressorDevice() { return std::make_unique<CompressorDevice>(); }
std::unique_ptr<BuiltinDevice> createLimiterDevice() { return std::make_unique<LimiterDevice>(); }
std::unique_ptr<BuiltinDevice> createReverbDevice() { return std::make_unique<ReverbDevice>(); }
std::unique_ptr<BuiltinDevice> createDelayDevice() { return std::make_unique<DelayDevice>(); }
std::unique_ptr<BuiltinDevice> createChorusDevice() { return std::make_unique<ChorusDevice>(); }

}  // namespace maxdaw::devices
