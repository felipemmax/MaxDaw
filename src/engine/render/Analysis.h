#pragma once

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include <juce_audio_basics/juce_audio_basics.h>

#include "core/Json.h"

// Measurements for agents that cannot hear. Everything works on a finished buffer
// (mono or stereo) and is deterministic. Loudness sums the channels that exist, so a
// mono buffer reads 3 LU lower than the same signal on both sides of a stereo one.

namespace maxdaw::analysis {

inline constexpr double kSilenceDb = -150.0;    // what "no signal" reads as, in dBFS
inline constexpr double kSilenceLufs = -70.0;   // the absolute gate of BS.1770: nothing is quieter
inline constexpr double kSilentPeakDb = -90.0;  // a buffer that never exceeds this is "silent"

struct Loudness {
  double integrated = kSilenceLufs;    // LUFS, gated (ITU-R BS.1770-4)
  double maxMomentary = kSilenceLufs;  // loudest 400 ms window
  double hopSeconds = 0.1;
  std::vector<double> momentary;  // one 400 ms window every `hopSeconds`
};

// Integrated loudness per ITU-R BS.1770-4: K-weighting (shelf + high-pass, derived
// for the actual sample rate), 400 ms blocks with 75 % overlap, absolute gate at
// -70 LUFS and relative gate 10 LU below the ungated level. A signal shorter than one
// block is measured as a single ungated block.
Loudness measureLoudness(const juce::AudioBuffer<float>& audio, double sampleRate);

// Inter-sample ("true") peak in dBFS: the signal oversampled four times with a
// windowed-sinc interpolator, as BS.1770 Annex 2 describes.
double truePeakDb(const juce::AudioBuffer<float>& audio);

// The full report:
//   durationSec, sampleRate, channels,
//   peakDb, truePeakDb, rmsDb, crestDb, lufs, dcOffset, clipping, clippedSamples, silent,
//   silence:  {leadingSec, trailingSec, regions: [[startSec, endSec], ...]}   (gaps >= 0.5 s below -60 dBFS)
//   loudness: {stepSec, lufs: [...], maxMomentaryLufs}                        (at most 64 points)
//   spectrum: {subDb, bassDb, lowMidDb, midDb, highMidDb, highDb, centroidHz} (dB relative to the total energy)
//   stereo:   {correlation, width, balanceDb}
// Bands: sub 20-60 Hz, bass 60-250, lowMid 250-500, mid 500-2k, highMid 2k-6k, high 6k-20k.
// width = side / (mid + side) energy, 0 for mono, 0.5 for uncorrelated channels, 1 for
// out-of-phase; balanceDb > 0 means the right channel is louder.
json analyze(const juce::AudioBuffer<float>& audio, double sampleRate);

// Streaming peak/RMS of one signal, for per-track levels.
struct LevelAccumulator {
  double peak = 0;
  double sumSquares = 0;
  std::int64_t samples = 0;

  void add(const float* left, const float* right, int numSamples);
  // As if every sample added so far had been multiplied by `gain`.
  void applyGain(double gain) {
    peak *= std::abs(gain);
    sumSquares *= gain * gain;
  }
  // {"peakDb", "rmsDb", "silent"}
  json toJson() const;
};

double gainToDb(double gain);

// 1200x400 PNGs with labelled axes, drawn without any GUI dependency so they work on
// a worker thread of a headless host. Throw CommandError E_IO when the file cannot
// be written.
//   spectrogram: time left to right, frequency 30 Hz .. 20 kHz on a log axis, level
//                as colour from -90 dB (black) through purple, red and yellow to 0 dB (white).
//   waveform:    peak envelope (light) and RMS (solid) per channel, left on top.
void writeSpectrogramPng(const juce::AudioBuffer<float>& audio, double sampleRate, const std::filesystem::path& file);
void writeWaveformPng(const juce::AudioBuffer<float>& audio, double sampleRate, const std::filesystem::path& file);

}  // namespace maxdaw::analysis
