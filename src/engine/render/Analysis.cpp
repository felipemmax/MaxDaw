#include "engine/render/Analysis.h"

#include <algorithm>
#include <array>
#include <cmath>

#include <juce_dsp/juce_dsp.h>

namespace maxdaw::analysis {

namespace {

constexpr double kPi = 3.14159265358979323846;

double round1(double value) { return std::round(value * 10.0) / 10.0; }
double round2(double value) { return std::round(value * 100.0) / 100.0; }
double round3(double value) { return std::round(value * 1000.0) / 1000.0; }

double energyToLufs(double meanSquare) {
  return meanSquare <= 1e-12 ? kSilenceLufs : std::max(kSilenceLufs, -0.691 + 10.0 * std::log10(meanSquare));
}

const float* channelOrFirst(const juce::AudioBuffer<float>& audio, int channel) {
  return audio.getReadPointer(std::min(channel, audio.getNumChannels() - 1));
}

// Samples between two calls of a Checkpoint.
constexpr int kCheckpointSamples = 1 << 17;

void visit(const Checkpoint& checkpoint, int sample) {
  if (sample % kCheckpointSamples == 0 && checkpoint) checkpoint();
}

struct Biquad {
  double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
  double z1 = 0, z2 = 0;
  double process(double x) {
    const double y = b0 * x + z1;
    z1 = b1 * x - a1 * y + z2;
    z2 = b2 * x - a2 * y;
    return y;
  }
};

// The two K-weighting stages for any sample rate (the BS.1770 tables are for 48 kHz;
// these are the analogue prototypes they were derived from).
Biquad shelfFilter(double sampleRate) {
  const double f0 = 1681.974450955533;
  const double gainDb = 3.999843853973347;
  const double q = 0.7071752369554196;
  const double k = std::tan(kPi * f0 / sampleRate);
  const double vh = std::pow(10.0, gainDb / 20.0);
  const double vb = std::pow(vh, 0.4996667741545416);
  const double a0 = 1.0 + k / q + k * k;
  Biquad filter;
  filter.b0 = (vh + vb * k / q + k * k) / a0;
  filter.b1 = 2.0 * (k * k - vh) / a0;
  filter.b2 = (vh - vb * k / q + k * k) / a0;
  filter.a1 = 2.0 * (k * k - 1.0) / a0;
  filter.a2 = (1.0 - k / q + k * k) / a0;
  return filter;
}

Biquad highPassFilter(double sampleRate) {
  const double f0 = 38.13547087602444;
  const double q = 0.5003270373238773;
  const double k = std::tan(kPi * f0 / sampleRate);
  const double a0 = 1.0 + k / q + k * k;
  Biquad filter;
  filter.b0 = 1.0;
  filter.b1 = -2.0;
  filter.b2 = 1.0;
  filter.a1 = 2.0 * (k * k - 1.0) / a0;
  filter.a2 = (1.0 - k / q + k * k) / a0;
  return filter;
}

}  // namespace

double gainToDb(double gain) { return gain <= 3.2e-8 ? kSilenceDb : std::max(kSilenceDb, 20.0 * std::log10(gain)); }

Loudness measureLoudness(const juce::AudioBuffer<float>& audio, double sampleRate, const Checkpoint& checkpoint) {
  Loudness result;
  const int numSamples = audio.getNumSamples();
  if (numSamples == 0 || audio.getNumChannels() == 0 || sampleRate <= 0) return result;

  // Energy of the K-weighted signal (both channels summed) per 100 ms hop.
  const int hop = std::max(1, static_cast<int>(std::lround(sampleRate * 0.1)));
  result.hopSeconds = hop / sampleRate;
  const int hops = (numSamples + hop - 1) / hop;
  std::vector<double> hopEnergy(static_cast<std::size_t>(hops), 0.0);
  for (int channel = 0; channel < 2; ++channel) {
    // A mono buffer counts as one channel, as BS.1770 sums the channels that exist.
    if (channel >= audio.getNumChannels()) break;
    Biquad shelf = shelfFilter(sampleRate);
    Biquad highPass = highPassFilter(sampleRate);
    const float* data = audio.getReadPointer(channel);
    for (int i = 0; i < numSamples; ++i) {
      visit(checkpoint, i);
      const double weighted = highPass.process(shelf.process(data[i]));
      hopEnergy[static_cast<std::size_t>(i / hop)] += weighted * weighted;
    }
  }

  std::vector<double> blocks;  // mean square of each 400 ms block
  if (hops < 4) {
    double total = 0;
    for (const double energy : hopEnergy) total += energy;
    blocks.push_back(total / numSamples);
  } else {
    for (int first = 0; first + 4 <= hops; ++first) {
      // The last hop may be short; only complete 400 ms blocks count.
      if ((first + 4) * hop > numSamples) break;
      double total = 0;
      for (int h = 0; h < 4; ++h) total += hopEnergy[static_cast<std::size_t>(first + h)];
      blocks.push_back(total / (4.0 * hop));
    }
    if (blocks.empty()) {
      double total = 0;
      for (const double energy : hopEnergy) total += energy;
      blocks.push_back(total / numSamples);
    }
  }

  result.momentary.reserve(blocks.size());
  for (const double block : blocks) {
    const double lufs = energyToLufs(block);
    result.momentary.push_back(lufs);
    result.maxMomentary = std::max(result.maxMomentary, lufs);
  }

  const auto gatedMean = [&](double thresholdLufs, bool& any) {
    double sum = 0;
    int count = 0;
    for (const double block : blocks) {
      if (block <= 0 || -0.691 + 10.0 * std::log10(block) <= thresholdLufs) continue;
      sum += block;
      ++count;
    }
    any = count > 0;
    return any ? sum / count : 0.0;
  };
  bool any = false;
  const double absoluteMean = gatedMean(kSilenceLufs, any);
  if (!any) return result;
  const double relativeThreshold = -0.691 + 10.0 * std::log10(absoluteMean) - 10.0;
  const double gated = gatedMean(std::max(kSilenceLufs, relativeThreshold), any);
  result.integrated = any ? energyToLufs(gated) : kSilenceLufs;
  return result;
}

double truePeakDb(const juce::AudioBuffer<float>& audio, const Checkpoint& checkpoint) {
  // 4x polyphase interpolator: 12 taps per phase, Blackman-windowed sinc.
  constexpr int kFactor = 4;
  constexpr int kHalf = 6;
  static const auto phases = [] {
    std::array<std::array<double, 2 * kHalf>, kFactor> table{};
    for (int phase = 0; phase < kFactor; ++phase) {
      const double fraction = static_cast<double>(phase) / kFactor;
      double sum = 0;
      for (int tap = 0; tap < 2 * kHalf; ++tap) {
        const double x = (tap - kHalf + 1) - fraction;
        const double t = x / kHalf;
        double value = 0;
        if (std::abs(t) < 1.0) {
          const double window = 0.42 + 0.5 * std::cos(kPi * t) + 0.08 * std::cos(2.0 * kPi * t);
          value = (std::abs(x) < 1e-12 ? 1.0 : std::sin(kPi * x) / (kPi * x)) * window;
        }
        table[static_cast<std::size_t>(phase)][static_cast<std::size_t>(tap)] = value;
        sum += value;
      }
      for (auto& value : table[static_cast<std::size_t>(phase)]) value /= sum;
    }
    return table;
  }();

  double peak = 0;
  const int numSamples = audio.getNumSamples();
  for (int channel = 0; channel < audio.getNumChannels(); ++channel) {
    const float* data = audio.getReadPointer(channel);
    for (int i = 0; i < numSamples; ++i) peak = std::max(peak, static_cast<double>(std::abs(data[i])));
  }
  for (int channel = 0; channel < audio.getNumChannels(); ++channel) {
    const float* data = audio.getReadPointer(channel);
    for (int i = kHalf; i + kHalf < numSamples; ++i) {
      visit(checkpoint, i);
      // An inter-sample peak sits between large samples: skip the quiet stretches.
      const double nearby = std::max(std::abs(data[i]), std::abs(data[i + 1]));
      if (nearby < 0.5 * peak) continue;
      for (int phase = 1; phase < kFactor; ++phase) {
        const auto& taps = phases[static_cast<std::size_t>(phase)];
        double value = 0;
        for (int tap = 0; tap < 2 * kHalf; ++tap)
          value += data[i - kHalf + 1 + tap] * taps[static_cast<std::size_t>(tap)];
        peak = std::max(peak, std::abs(value));
      }
    }
  }
  return gainToDb(peak);
}

void LevelAccumulator::add(const float* left, const float* right, int numSamples) {
  const int window = std::max(1, windowSamples);
  for (int i = 0; i < numSamples; ++i) {
    const double l = left[i];
    const double r = right[i];
    const double magnitude = std::max(std::abs(l), std::abs(r));
    const double square = 0.5 * (l * l + r * r);
    peak = std::max(peak, magnitude);
    sumSquares += square;
    windowPeak_ = std::max(windowPeak_, magnitude);
    windowSum_ += square;
    ++samples;
    if (++windowFill_ >= window) closeWindow();
  }
}

void LevelAccumulator::closeWindow() {
  if (windowFill_ == 0) return;
  if (gainToDb(windowPeak_) > kQuietDb) {
    activeSumSquares += windowSum_;
    activeSamples += windowFill_;
    lastActiveEnd = samples;
  }
  if (keepEnvelope) envelope.push_back(static_cast<float>(windowPeak_));
  windowPeak_ = 0;
  windowSum_ = 0;
  windowFill_ = 0;
}

void LevelAccumulator::finish() { closeWindow(); }

void LevelAccumulator::applyGain(double gain) {
  const double magnitude = std::abs(gain);
  peak *= magnitude;
  sumSquares *= gain * gain;
  activeSumSquares *= gain * gain;
  windowPeak_ *= magnitude;
  windowSum_ *= gain * gain;
  for (auto& value : envelope) value = static_cast<float>(value * magnitude);
}

json LevelAccumulator::toJson(double sampleRate) const {
  const double peakDb = gainToDb(peak);
  const double rms = samples > 0 ? std::sqrt(sumSquares / static_cast<double>(samples)) : 0.0;
  json out = {{"peakDb", round1(peakDb)}, {"rmsDb", round1(gainToDb(rms))}, {"silent", peakDb < kSilentPeakDb}};
  if (sampleRate > 0) {
    out["activeSec"] = round2(static_cast<double>(activeSamples) / sampleRate);
    if (activeSamples > 0)
      out["activeRmsDb"] = round1(gainToDb(std::sqrt(activeSumSquares / static_cast<double>(activeSamples))));
  }
  return out;
}

json analyze(const juce::AudioBuffer<float>& audio, double sampleRate, const AnalyzeOptions& options) {
  const int numSamples = audio.getNumSamples();
  const int channels = audio.getNumChannels();
  json report = {{"durationSec", round3(sampleRate > 0 ? numSamples / sampleRate : 0.0)},
                 {"sampleRate", sampleRate},
                 {"channels", channels}};
  if (numSamples == 0 || channels == 0 || sampleRate <= 0) {
    report.update({{"peakDb", kSilenceDb}, {"truePeakDb", kSilenceDb}, {"rmsDb", kSilenceDb},
                   {"lufs", kSilenceLufs}, {"clipping", false}, {"silent", true}});
    return report;
  }
  const float* left = audio.getReadPointer(0);
  const float* right = channelOrFirst(audio, 1);

  // --- levels ------------------------------------------------------------------------
  double peak = 0;
  double sumLL = 0, sumRR = 0, sumLR = 0, sumL = 0, sumR = 0;
  std::int64_t clipped = 0;
  for (int i = 0; i < numSamples; ++i) {
    visit(options.checkpoint, i);
    const double l = left[i];
    const double r = right[i];
    peak = std::max({peak, std::abs(l), std::abs(r)});
    if (std::abs(l) >= 0.9999) ++clipped;
    if (channels > 1 && std::abs(r) >= 0.9999) ++clipped;
    sumLL += l * l;
    sumRR += r * r;
    sumLR += l * r;
    sumL += l;
    sumR += r;
  }
  const double rms = std::sqrt((sumLL + sumRR) / (2.0 * numSamples));
  const double peakDb = gainToDb(peak);
  const double rmsDb = gainToDb(rms);
  const bool silent = peakDb < kSilentPeakDb;
  const Loudness loudness = measureLoudness(audio, sampleRate, options.checkpoint);

  report["peakDb"] = round1(peakDb);
  report["truePeakDb"] = round1(std::max(truePeakDb(audio, options.checkpoint), peakDb));
  report["rmsDb"] = round1(rmsDb);
  report["crestDb"] = silent ? 0.0 : round1(peakDb - rmsDb);
  report["lufs"] = round1(loudness.integrated);
  report["dcOffset"] = std::round(0.5 * (sumL + sumR) / numSamples * 1e5) / 1e5;
  report["clipping"] = clipped > 0;
  if (clipped > 0) report["clippedSamples"] = clipped;
  report["silent"] = silent;

  // --- silence -----------------------------------------------------------------------
  {
    const double threshold = std::pow(10.0, kQuietDb / 20.0);
    const int window = std::max(1, static_cast<int>(sampleRate * 0.01));
    const int windows = (numSamples + window - 1) / window;
    std::vector<char> quiet(static_cast<std::size_t>(windows), 1);
    for (int w = 0; w < windows; ++w) {
      const int end = std::min(numSamples, (w + 1) * window);
      for (int i = w * window; i < end; ++i) {
        if (std::abs(left[i]) > threshold || std::abs(right[i]) > threshold) {
          quiet[static_cast<std::size_t>(w)] = 0;
          break;
        }
      }
    }
    const double windowSeconds = window / sampleRate;
    const double duration = numSamples / sampleRate;
    int firstLoud = 0;
    while (firstLoud < windows && quiet[static_cast<std::size_t>(firstLoud)]) ++firstLoud;
    int lastLoud = windows - 1;
    while (lastLoud >= 0 && quiet[static_cast<std::size_t>(lastLoud)]) --lastLoud;
    json regions = json::array();
    int runStart = -1;
    for (int w = 0; w <= windows; ++w) {
      const bool isQuiet = w < windows && quiet[static_cast<std::size_t>(w)];
      if (isQuiet && runStart < 0) runStart = w;
      if (!isQuiet && runStart >= 0) {
        const double from = runStart * windowSeconds;
        const double to = std::min(duration, w * windowSeconds);
        if (to - from >= 0.5 && regions.size() < 32) regions.push_back({round2(from), round2(to)});
        runStart = -1;
      }
    }
    report["silence"] = {
        {"leadingSec", round2(std::min(duration, firstLoud * windowSeconds))},
        {"trailingSec", round2(lastLoud < 0 ? duration : std::max(0.0, duration - (lastLoud + 1) * windowSeconds))},
        {"regions", regions}};
  }

  // --- loudness over time --------------------------------------------------------------
  {
    const std::size_t count = loudness.momentary.size();
    std::size_t group = std::max<std::size_t>(1, (count + 63) / 64);
    if (options.loudnessStepSec > 0) {
      group = std::max<std::size_t>(1, static_cast<std::size_t>(std::lround(options.loudnessStepSec / loudness.hopSeconds)));
      group = std::max(group, (count + 1999) / 2000);
    }
    json curve = json::array();
    for (std::size_t first = 0; first < count; first += group) {
      // Averaging in the energy domain, as loudness does.
      double energy = 0;
      const std::size_t end = std::min(count, first + group);
      for (std::size_t i = first; i < end; ++i) energy += std::pow(10.0, (loudness.momentary[i] + 0.691) / 10.0);
      curve.push_back(round1(energyToLufs(energy / static_cast<double>(end - first))));
    }
    report["loudness"] = {{"stepSec", round3(loudness.hopSeconds * static_cast<double>(group))},
                          {"lufs", curve},
                          {"maxMomentaryLufs", round1(loudness.maxMomentary)}};
  }

  // --- spectral balance ----------------------------------------------------------------
  {
    constexpr int kOrder = 12;
    constexpr int kSize = 1 << kOrder;
    juce::dsp::FFT fft(kOrder);
    std::vector<float> frame(static_cast<std::size_t>(2 * kSize));
    std::vector<float> window(static_cast<std::size_t>(kSize));
    for (int i = 0; i < kSize; ++i)
      window[static_cast<std::size_t>(i)] = static_cast<float>(0.5 - 0.5 * std::cos(2.0 * kPi * i / (kSize - 1)));
    struct Band {
      const char* name;
      double low;
      double high;
      double energy;
    };
    std::array<Band, 6> bands = {{{"subDb", 20, 60, 0},
                                  {"bassDb", 60, 250, 0},
                                  {"lowMidDb", 250, 500, 0},
                                  {"midDb", 500, 2000, 0},
                                  {"highMidDb", 2000, 6000, 0},
                                  {"highDb", 6000, 20000, 0}}};
    double total = 0;
    double weighted = 0;
    double midSquares = 0;  // of the whole mid signal, for the absolute band levels
    for (int i = 0; i < numSamples; ++i) {
      const double mid = 0.5 * (static_cast<double>(left[i]) + static_cast<double>(right[i]));
      midSquares += mid * mid;
    }
    const double midMeanSquare = midSquares / numSamples;
    const double binHz = sampleRate / kSize;
    for (int start = 0; start < numSamples; start += kSize / 2) {
      visit(options.checkpoint, start);
      std::fill(frame.begin(), frame.end(), 0.0f);
      const int available = std::min(kSize, numSamples - start);
      for (int i = 0; i < available; ++i)
        frame[static_cast<std::size_t>(i)] =
            0.5f * (left[start + i] + right[start + i]) * window[static_cast<std::size_t>(i)];
      fft.performFrequencyOnlyForwardTransform(frame.data());
      for (int bin = 1; bin < kSize / 2; ++bin) {
        const double frequency = bin * binHz;
        const double magnitude = frame[static_cast<std::size_t>(bin)];
        const double energy = magnitude * magnitude;
        if (frequency < 20.0 || frequency > 20000.0) continue;
        total += energy;
        weighted += energy * frequency;
        for (auto& band : bands)
          if (frequency >= band.low && frequency < band.high) band.energy += energy;
      }
      if (available < kSize) break;
    }
    json spectrum = json::object();
    json absolute = json::object();
    for (const auto& band : bands) {
      const bool none = total <= 1e-20 || band.energy <= 0;
      spectrum[band.name] = none ? kSilenceDb : round1(std::max(kSilenceDb, 10.0 * std::log10(band.energy / total)));
      // The band's share of the mid signal's power, as an RMS level.
      std::string key = band.name;
      key.resize(key.size() - 2);  // "subDb" -> "sub"
      absolute[key] = none ? kSilenceDb
                           : round1(std::max(kSilenceDb, 10.0 * std::log10(std::max(1e-30, midMeanSquare * band.energy / total))));
    }
    spectrum["bandRmsDb"] = absolute;
    spectrum["centroidHz"] = total <= 1e-20 ? 0.0 : std::round(weighted / total);
    report["spectrum"] = spectrum;
  }

  // --- stereo --------------------------------------------------------------------------
  {
    const double denominator = std::sqrt(sumLL * sumRR);
    const double correlation = denominator <= 1e-20 ? (channels > 1 ? 0.0 : 1.0) : sumLR / denominator;
    const double mid = 0.25 * (sumLL + sumRR + 2.0 * sumLR);
    const double side = 0.25 * (sumLL + sumRR - 2.0 * sumLR);
    report["stereo"] = {
        {"correlation", round2(channels > 1 ? correlation : 1.0)},
        {"width", round2(mid + side <= 1e-20 ? 0.0 : std::max(0.0, side) / (mid + side))},
        {"balanceDb", sumLL <= 1e-20 || sumRR <= 1e-20 ? 0.0 : round1(10.0 * std::log10(sumRR / sumLL))}};
  }
  return report;
}

}  // namespace maxdaw::analysis
