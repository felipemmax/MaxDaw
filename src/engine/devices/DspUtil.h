#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

// Small DSP building blocks shared by the built-in devices. Everything here is
// allocation-free and has no hidden state (no global random source, no clock), so
// a device built from these renders the same samples for the same input.

namespace maxdaw::devices::dsp {

inline constexpr double kPi = 3.14159265358979323846;
inline constexpr double kTwoPi = 2.0 * kPi;

inline float dbToGain(float db) { return db <= -100.0f ? 0.0f : std::pow(10.0f, db * 0.05f); }
inline float gainToDb(float gain) { return gain <= 1.0e-5f ? -100.0f : 20.0f * std::log10(gain); }
inline double midiToHz(double note) { return 440.0 * std::pow(2.0, (note - 69.0) / 12.0); }

// Coefficient of a one-pole smoother that covers ~63% of a step in `seconds`.
inline float onePoleCoef(double seconds, double sampleRate) {
  if (seconds <= 0.0 || sampleRate <= 0.0) return 1.0f;
  return static_cast<float>(1.0 - std::exp(-1.0 / (seconds * sampleRate)));
}

// Linear congruential generator: the devices' only noise source, seeded explicitly.
class Noise {
 public:
  Noise() = default;
  void seed(std::uint32_t seed) { state_ = seed; }
  // Uniform in [-1, 1).
  float next() {
    state_ = state_ * 1664525u + 1013904223u;
    return static_cast<float>(static_cast<std::int32_t>(state_)) * (1.0f / 2147483648.0f);
  }

 private:
  std::uint32_t state_ = 0x1234567u;
};

// RBJ cookbook biquad, transposed direct form II.
class Biquad {
 public:
  void reset() { z1_ = z2_ = 0.0f; }

  void setLowPass(double freq, double q, double sampleRate) { set(Type::LowPass, freq, q, 0.0, sampleRate); }
  void setHighPass(double freq, double q, double sampleRate) { set(Type::HighPass, freq, q, 0.0, sampleRate); }
  void setBandPass(double freq, double q, double sampleRate) { set(Type::BandPass, freq, q, 0.0, sampleRate); }
  void setPeak(double freq, double q, double gainDb, double sampleRate) { set(Type::Peak, freq, q, gainDb, sampleRate); }
  void setLowShelf(double freq, double q, double gainDb, double sampleRate) { set(Type::LowShelf, freq, q, gainDb, sampleRate); }
  void setHighShelf(double freq, double q, double gainDb, double sampleRate) { set(Type::HighShelf, freq, q, gainDb, sampleRate); }

  float process(float x) {
    const float y = b0_ * x + z1_;
    z1_ = b1_ * x - a1_ * y + z2_;
    z2_ = b2_ * x - a2_ * y;
    return y;
  }

 private:
  enum class Type { LowPass, HighPass, BandPass, Peak, LowShelf, HighShelf };

  void set(Type type, double freq, double q, double gainDb, double sampleRate) {
    freq = std::clamp(freq, 10.0, sampleRate * 0.49);
    q = std::max(q, 0.05);
    const double w0 = kTwoPi * freq / sampleRate;
    const double cosW = std::cos(w0);
    const double sinW = std::sin(w0);
    const double alpha = sinW / (2.0 * q);
    const double a = std::pow(10.0, gainDb / 40.0);
    double b0 = 1, b1 = 0, b2 = 0, a0 = 1, a1 = 0, a2 = 0;
    switch (type) {
      case Type::LowPass:
        b0 = (1 - cosW) / 2; b1 = 1 - cosW; b2 = (1 - cosW) / 2;
        a0 = 1 + alpha; a1 = -2 * cosW; a2 = 1 - alpha;
        break;
      case Type::HighPass:
        b0 = (1 + cosW) / 2; b1 = -(1 + cosW); b2 = (1 + cosW) / 2;
        a0 = 1 + alpha; a1 = -2 * cosW; a2 = 1 - alpha;
        break;
      case Type::BandPass:
        b0 = alpha; b1 = 0; b2 = -alpha;
        a0 = 1 + alpha; a1 = -2 * cosW; a2 = 1 - alpha;
        break;
      case Type::Peak:
        b0 = 1 + alpha * a; b1 = -2 * cosW; b2 = 1 - alpha * a;
        a0 = 1 + alpha / a; a1 = -2 * cosW; a2 = 1 - alpha / a;
        break;
      case Type::LowShelf: {
        const double s = 2 * std::sqrt(a) * alpha;
        b0 = a * ((a + 1) - (a - 1) * cosW + s); b1 = 2 * a * ((a - 1) - (a + 1) * cosW); b2 = a * ((a + 1) - (a - 1) * cosW - s);
        a0 = (a + 1) + (a - 1) * cosW + s; a1 = -2 * ((a - 1) + (a + 1) * cosW); a2 = (a + 1) + (a - 1) * cosW - s;
        break;
      }
      case Type::HighShelf: {
        const double s = 2 * std::sqrt(a) * alpha;
        b0 = a * ((a + 1) + (a - 1) * cosW + s); b1 = -2 * a * ((a - 1) + (a + 1) * cosW); b2 = a * ((a + 1) + (a - 1) * cosW - s);
        a0 = (a + 1) - (a - 1) * cosW + s; a1 = 2 * ((a - 1) - (a + 1) * cosW); a2 = (a + 1) - (a - 1) * cosW - s;
        break;
      }
    }
    b0_ = static_cast<float>(b0 / a0);
    b1_ = static_cast<float>(b1 / a0);
    b2_ = static_cast<float>(b2 / a0);
    a1_ = static_cast<float>(a1 / a0);
    a2_ = static_cast<float>(a2 / a0);
  }

  float b0_ = 1, b1_ = 0, b2_ = 0, a1_ = 0, a2_ = 0;
  float z1_ = 0, z2_ = 0;
};

// Attack/decay/sustain/release with a linear attack and exponential decay and
// release (times are the ~-60 dB times of the exponential segments).
class Envelope {
 public:
  void setSampleRate(double sampleRate) { sampleRate_ = sampleRate; }
  void set(float attackSec, float decaySec, float sustain, float releaseSec) {
    attackStep_ = attackSec <= 0.0005f ? 1.0f : static_cast<float>(1.0 / (attackSec * sampleRate_));
    decayCoef_ = segmentCoef(decaySec);
    releaseCoef_ = segmentCoef(releaseSec);
    sustain_ = std::clamp(sustain, 0.0f, 1.0f);
  }
  void noteOn() { stage_ = Stage::Attack; }
  void noteOff() {
    if (stage_ != Stage::Idle) stage_ = Stage::Release;
  }
  void kill() {
    stage_ = Stage::Idle;
    level_ = 0.0f;
  }
  bool active() const { return stage_ != Stage::Idle; }
  bool releasing() const { return stage_ == Stage::Release; }
  float level() const { return level_; }

  float next() {
    switch (stage_) {
      case Stage::Idle:
        return 0.0f;
      case Stage::Attack:
        level_ += attackStep_;
        if (level_ >= 1.0f) {
          level_ = 1.0f;
          stage_ = Stage::Decay;
        }
        break;
      case Stage::Decay:
        level_ += (sustain_ - level_) * decayCoef_;
        break;
      case Stage::Release:
        level_ -= level_ * releaseCoef_;
        if (level_ < 1.0e-4f) kill();
        break;
    }
    return level_;
  }

 private:
  enum class Stage { Idle, Attack, Decay, Release };

  float segmentCoef(float seconds) const {
    if (seconds <= 0.0005f) return 1.0f;
    // -60 dB after `seconds`: exp(-6.9 / (seconds * sampleRate)) per sample.
    return static_cast<float>(1.0 - std::exp(-6.9 / (static_cast<double>(seconds) * sampleRate_)));
  }

  double sampleRate_ = 48000.0;
  Stage stage_ = Stage::Idle;
  float level_ = 0.0f;
  float attackStep_ = 1.0f, decayCoef_ = 1.0f, releaseCoef_ = 1.0f, sustain_ = 1.0f;
};

}  // namespace maxdaw::devices::dsp
