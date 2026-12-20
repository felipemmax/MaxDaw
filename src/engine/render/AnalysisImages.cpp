#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include <juce_dsp/juce_dsp.h>
#include <juce_graphics/juce_graphics.h>

#include "core/commands/CommandError.h"
#include "core/util/Files.h"
#include "core/util/Text.h"
#include "engine/render/Analysis.h"

namespace maxdaw::analysis {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr int kWidth = 1200;
constexpr int kHeight = 400;

using Colour = std::uint32_t;  // 0xRRGGBB
constexpr Colour kBackground = 0x101216;
constexpr Colour kAxis = 0x8A93A0;
constexpr Colour kGrid = 0x2A2F38;
constexpr Colour kText = 0xD8DEE8;

// 5x7 glyphs, one byte per row, bit 4 = leftmost pixel. Text is drawn in capitals:
// the images must be legible to a vision model without depending on system fonts or
// on JUCE's text rendering, which needs a GUI thread.
struct Glyph {
  char character;
  std::array<std::uint8_t, 7> rows;
};
constexpr Glyph kGlyphs[] = {
    {'0', {0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E}}, {'1', {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E}},
    {'2', {0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F}}, {'3', {0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E}},
    {'4', {0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02}}, {'5', {0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E}},
    {'6', {0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E}}, {'7', {0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08}},
    {'8', {0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E}}, {'9', {0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C}},
    {'.', {0x00, 0x00, 0x00, 0x00, 0x00, 0x0C, 0x0C}}, {'-', {0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00}},
    {':', {0x00, 0x0C, 0x0C, 0x00, 0x0C, 0x0C, 0x00}}, {'/', {0x01, 0x02, 0x02, 0x04, 0x08, 0x08, 0x10}},
    {'+', {0x00, 0x04, 0x04, 0x1F, 0x04, 0x04, 0x00}}, {'A', {0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}},
    {'B', {0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E}}, {'C', {0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E}},
    {'D', {0x1C, 0x12, 0x11, 0x11, 0x11, 0x12, 0x1C}}, {'E', {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F}},
    {'F', {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10}}, {'G', {0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F}},
    {'H', {0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}}, {'I', {0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E}},
    {'J', {0x07, 0x02, 0x02, 0x02, 0x02, 0x12, 0x0C}}, {'K', {0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11}},
    {'L', {0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F}}, {'M', {0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11}},
    {'N', {0x11, 0x11, 0x19, 0x15, 0x13, 0x11, 0x11}}, {'O', {0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}},
    {'P', {0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10}}, {'Q', {0x0E, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0D}},
    {'R', {0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11}}, {'S', {0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E}},
    {'T', {0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04}}, {'U', {0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}},
    {'V', {0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04}}, {'W', {0x11, 0x11, 0x11, 0x15, 0x15, 0x15, 0x0A}},
    {'X', {0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11}}, {'Y', {0x11, 0x11, 0x11, 0x0A, 0x04, 0x04, 0x04}},
    {'Z', {0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F}},
};

class Canvas {
 public:
  Canvas() : pixels_(static_cast<std::size_t>(kWidth * kHeight), kBackground) {}

  void set(int x, int y, Colour colour) {
    if (x >= 0 && x < kWidth && y >= 0 && y < kHeight) pixels_[static_cast<std::size_t>(y * kWidth + x)] = colour;
  }
  void horizontal(int x0, int x1, int y, Colour colour) {
    for (int x = x0; x <= x1; ++x) set(x, y, colour);
  }
  void vertical(int x, int y0, int y1, Colour colour) {
    for (int y = y0; y <= y1; ++y) set(x, y, colour);
  }

  static int textWidth(const std::string& text, int scale = 2) { return static_cast<int>(text.size()) * 6 * scale; }

  void text(int x, int y, const std::string& content, Colour colour = kText, int scale = 2) {
    for (const char raw : content) {
      const char c = raw >= 'a' && raw <= 'z' ? static_cast<char>(raw - 'a' + 'A') : raw;
      for (const auto& glyph : kGlyphs) {
        if (glyph.character != c) continue;
        for (int row = 0; row < 7; ++row)
          for (int column = 0; column < 5; ++column)
            if ((glyph.rows[static_cast<std::size_t>(row)] >> (4 - column)) & 1)
              for (int dy = 0; dy < scale; ++dy)
                for (int dx = 0; dx < scale; ++dx) set(x + column * scale + dx, y + row * scale + dy, colour);
        break;
      }
      x += 6 * scale;
    }
  }

  void write(const std::filesystem::path& file) const {
    juce::Image image(juce::Image::RGB, kWidth, kHeight, false, juce::SoftwareImageType());
    {
      juce::Image::BitmapData data(image, juce::Image::BitmapData::writeOnly);
      for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
          const Colour colour = pixels_[static_cast<std::size_t>(y * kWidth + x)];
          data.setPixelColour(x, y,
                              juce::Colour(static_cast<std::uint8_t>(colour >> 16),
                                           static_cast<std::uint8_t>(colour >> 8), static_cast<std::uint8_t>(colour)));
        }
      }
    }
    files::createDirectories(std::filesystem::absolute(file).parent_path());
    const juce::File target(juce::String::fromUTF8(files::toUtf8(std::filesystem::absolute(file)).c_str()));
    target.deleteFile();
    juce::FileOutputStream stream(target);
    juce::PNGImageFormat png;
    if (!stream.openedOk() || !png.writeImageToStream(image, stream))
      throw CommandError(errc::io, "Could not write image " + files::toUtf8(file),
                         "Check that the directory exists and is writable.");
  }

 private:
  std::vector<Colour> pixels_;
};

Colour mix(Colour a, Colour b, double t) {
  const auto channel = [&](int shift) {
    const double from = (a >> shift) & 0xFF;
    const double to = (b >> shift) & 0xFF;
    return static_cast<Colour>(std::lround(from + (to - from) * t)) << shift;
  };
  return channel(16) | channel(8) | channel(0);
}

// 0 = black ... 1 = white, through purple, red and yellow.
Colour heat(double value) {
  static constexpr std::array<Colour, 6> stops = {0x000004, 0x3B0F70, 0x8C2981, 0xDE4968, 0xFE9F6D, 0xFCFDBF};
  const double scaled = std::clamp(value, 0.0, 1.0) * (stops.size() - 1);
  const auto index = std::min(static_cast<std::size_t>(scaled), stops.size() - 2);
  return mix(stops[index], stops[index + 1], scaled - static_cast<double>(index));
}

std::string timeLabel(double seconds, double step) {
  if (seconds >= 60.0 && step >= 1.0) {
    const int whole = static_cast<int>(std::lround(seconds));
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%d:%02d", whole / 60, whole % 60);
    return buffer;
  }
  return text::formatNumber(seconds, 2) + "S";
}

// Time axis under a plot spanning [x0, x1] pixels and `duration` seconds.
void drawTimeAxis(Canvas& canvas, int x0, int x1, int y0, int y1, double duration) {
  static constexpr double steps[] = {0.01, 0.02, 0.05, 0.1, 0.2, 0.5, 1, 2, 5, 10, 15, 30, 60, 120, 300, 600, 1800};
  double step = steps[std::size(steps) - 1];
  for (const double candidate : steps) {
    if (duration / candidate <= 12.0) {
      step = candidate;
      break;
    }
  }
  canvas.horizontal(x0, x1, y1 + 1, kAxis);
  for (double t = 0; t <= duration + 1e-9; t += step) {
    const int x = x0 + static_cast<int>(std::lround((x1 - x0) * (duration > 0 ? t / duration : 0.0)));
    for (int y = y0; y <= y1; y += 4) canvas.set(x, y, kGrid);
    canvas.vertical(x, y1 + 1, y1 + 5, kAxis);
    const std::string label = timeLabel(t, step);
    canvas.text(std::clamp(x - Canvas::textWidth(label) / 2, 2, kWidth - Canvas::textWidth(label) - 2), y1 + 10, label);
  }
}

const float* channelOrFirst(const juce::AudioBuffer<float>& audio, int channel) {
  return audio.getReadPointer(std::min(channel, audio.getNumChannels() - 1));
}

}  // namespace

void writeSpectrogramPng(const juce::AudioBuffer<float>& audio, double sampleRate, const std::filesystem::path& file) {
  Canvas canvas;
  const int x0 = 70, x1 = kWidth - 70, y0 = 28, y1 = kHeight - 40;
  const int plotWidth = x1 - x0 + 1;
  const int plotHeight = y1 - y0 + 1;
  const int numSamples = audio.getNumSamples();
  const double duration = sampleRate > 0 ? numSamples / sampleRate : 0.0;
  const double lowest = 30.0;
  const double highest = std::max(lowest * 2.0, std::min(20000.0, sampleRate * 0.5));
  constexpr double kFloorDb = -90.0;

  canvas.text(x0, 6, "SPECTROGRAM  " + text::formatNumber(duration, 2) + "S  L+R  HZ / TIME  COLOUR " +
                         text::formatNumber(kFloorDb) + "..0 DB");

  if (numSamples > 0 && audio.getNumChannels() > 0) {
    constexpr int kOrder = 12;
    constexpr int kSize = 1 << kOrder;
    juce::dsp::FFT fft(kOrder);
    std::vector<float> frame(static_cast<std::size_t>(2 * kSize));
    std::vector<float> window(static_cast<std::size_t>(kSize));
    for (int i = 0; i < kSize; ++i)
      window[static_cast<std::size_t>(i)] = static_cast<float>(0.5 - 0.5 * std::cos(2.0 * kPi * i / (kSize - 1)));
    const float* left = audio.getReadPointer(0);
    const float* right = channelOrFirst(audio, 1);
    std::vector<float> column(static_cast<std::size_t>(kSize / 2));
    const double binHz = sampleRate / kSize;
    // Frequency at the top edge of pixel row `row` (row 0 is the top of the plot).
    const auto frequencyAt = [&](double row) {
      return lowest * std::pow(highest / lowest, 1.0 - row / plotHeight);
    };

    for (int x = 0; x < plotWidth; ++x) {
      // A column may span more audio than one frame: keep the loudest of a few frames.
      std::fill(column.begin(), column.end(), 0.0f);
      const double from = static_cast<double>(x) / plotWidth * numSamples;
      const double to = static_cast<double>(x + 1) / plotWidth * numSamples;
      const int frames = std::clamp(static_cast<int>((to - from) / (kSize / 2)), 1, 4);
      for (int f = 0; f < frames; ++f) {
        const auto centre = static_cast<int>(from + (to - from) * (f + 0.5) / frames);
        const int start = centre - kSize / 2;
        std::fill(frame.begin(), frame.end(), 0.0f);
        for (int i = 0; i < kSize; ++i) {
          const int sample = start + i;
          if (sample < 0 || sample >= numSamples) continue;
          frame[static_cast<std::size_t>(i)] = 0.5f * (left[sample] + right[sample]) * window[static_cast<std::size_t>(i)];
        }
        fft.performFrequencyOnlyForwardTransform(frame.data());
        for (int bin = 0; bin < kSize / 2; ++bin)
          column[static_cast<std::size_t>(bin)] =
              std::max(column[static_cast<std::size_t>(bin)], frame[static_cast<std::size_t>(bin)]);
      }
      for (int row = 0; row < plotHeight; ++row) {
        const double high = frequencyAt(row) / binHz;
        const double low = frequencyAt(row + 1.0) / binHz;
        const int firstBin = std::clamp(static_cast<int>(std::floor(low)), 0, kSize / 2 - 1);
        const int lastBin = std::clamp(static_cast<int>(std::ceil(high)), firstBin, kSize / 2 - 1);
        float magnitude = 0;
        if (lastBin - firstBin <= 1) {
          // Fewer bins than pixels down here: interpolate instead of drawing steps.
          const double position = std::clamp(0.5 * (low + high), 0.0, kSize / 2 - 1.001);
          const auto bin = static_cast<std::size_t>(position);
          const auto blend = static_cast<float>(position - static_cast<double>(bin));
          magnitude = column[bin] + (column[bin + 1] - column[bin]) * blend;
        } else {
          for (int bin = firstBin; bin <= lastBin; ++bin)
            magnitude = std::max(magnitude, column[static_cast<std::size_t>(bin)]);
        }
        // A full-scale sine reads 0 dB: a Hann window passes a quarter of N.
        const double db = 20.0 * std::log10(std::max(1e-9, static_cast<double>(magnitude) * 4.0 / kSize));
        canvas.set(x0 + x, y0 + row, heat((db - kFloorDb) / -kFloorDb));
      }
    }
  }

  // Axes on top of the plot.
  canvas.vertical(x0 - 1, y0, y1 + 1, kAxis);
  for (const double frequency : {50.0, 100.0, 200.0, 500.0, 1000.0, 2000.0, 5000.0, 10000.0, 20000.0}) {
    if (frequency < lowest || frequency > highest) continue;
    const int y = y0 + static_cast<int>(std::lround(plotHeight * (1.0 - std::log(frequency / lowest) / std::log(highest / lowest))));
    canvas.horizontal(x0 - 5, x0 - 1, y, kAxis);
    const std::string label =
        frequency >= 1000.0 ? text::formatNumber(frequency / 1000.0) + "K" : text::formatNumber(frequency);
    canvas.text(x0 - 8 - Canvas::textWidth(label), std::clamp(y - 7, 0, kHeight - 14), label);
  }
  drawTimeAxis(canvas, x0, x1, y0, y1, duration);

  // Colour scale.
  const int barX = x1 + 14;
  for (int y = y0; y <= y1; ++y) {
    const Colour colour = heat(1.0 - static_cast<double>(y - y0) / plotHeight);
    canvas.horizontal(barX, barX + 9, y, colour);
  }
  canvas.text(barX + 14, y0, "0");
  canvas.text(barX + 14, (y0 + y1) / 2 - 7, text::formatNumber(kFloorDb / 2));
  canvas.text(barX + 14, y1 - 13, text::formatNumber(kFloorDb));
  canvas.write(file);
}

void writeWaveformPng(const juce::AudioBuffer<float>& audio, double sampleRate, const std::filesystem::path& file) {
  Canvas canvas;
  const int x0 = 70, x1 = kWidth - 20, y0 = 28, y1 = kHeight - 40;
  const int plotWidth = x1 - x0 + 1;
  const int numSamples = audio.getNumSamples();
  const double duration = sampleRate > 0 ? numSamples / sampleRate : 0.0;
  const int lanes = std::clamp(audio.getNumChannels(), 1, 2);
  const int laneHeight = (y1 - y0 + 1) / lanes;
  constexpr Colour kPeak = 0x3E6FA8;
  constexpr Colour kRms = 0x9CC8FF;
  constexpr Colour kClip = 0xFF5050;

  double peak = 0;
  for (int channel = 0; channel < audio.getNumChannels(); ++channel)
    peak = std::max(peak, static_cast<double>(audio.getMagnitude(channel, 0, numSamples)));
  canvas.text(x0, 6, "WAVEFORM  " + text::formatNumber(duration, 2) + "S  PEAK " +
                         text::formatNumber(gainToDb(peak), 1) + " DBFS  LIGHT: RMS  DARK: PEAK  RED: CLIPPED");

  for (int lane = 0; lane < lanes; ++lane) {
    const int top = y0 + lane * laneHeight;
    const int middle = top + laneHeight / 2;
    const int half = laneHeight / 2 - 4;
    // Amplitude grid: full scale, -6 dB and -12 dB on both sides of the centre line.
    struct Level {
      double amplitude;
      const char* label;
    };
    for (const Level& level : {Level{1.0, "0"}, Level{0.5, "-6"}, Level{0.25, "-12"}}) {
      const double amplitude = level.amplitude;
      const std::string label = level.label;
      for (const int sign : {-1, 1}) {
        const int y = middle - sign * static_cast<int>(std::lround(half * amplitude));
        for (int x = x0; x <= x1; x += 4) canvas.set(x, y, kGrid);
        if (sign == 1) canvas.text(x0 - 8 - Canvas::textWidth(label), y - 7, label);
      }
    }
    canvas.horizontal(x0, x1, middle, kGrid);
    canvas.text(4, middle - 7, lanes == 1 ? "M" : lane == 0 ? "L" : "R");
    if (numSamples == 0 || audio.getNumChannels() == 0) continue;

    const float* data = audio.getReadPointer(lane);
    for (int x = 0; x < plotWidth; ++x) {
      const auto from = static_cast<int>(static_cast<double>(x) / plotWidth * numSamples);
      const int to = std::max(from + 1, static_cast<int>(static_cast<double>(x + 1) / plotWidth * numSamples));
      float low = 0, high = 0;
      double sum = 0;
      int count = 0;
      for (int i = from; i < std::min(to, numSamples); ++i, ++count) {
        low = std::min(low, data[i]);
        high = std::max(high, data[i]);
        sum += static_cast<double>(data[i]) * data[i];
      }
      if (count == 0) continue;
      const double rms = std::sqrt(sum / count);
      const bool clipped = high >= 0.9999f || low <= -0.9999f;
      const auto toY = [&](double amplitude) {
        return middle - static_cast<int>(std::lround(half * std::clamp(amplitude, -1.0, 1.0)));
      };
      canvas.vertical(x0 + x, toY(high), toY(low), clipped ? kClip : kPeak);
      canvas.vertical(x0 + x, toY(rms), toY(-rms), kRms);
    }
  }
  canvas.vertical(x0 - 1, y0, y1 + 1, kAxis);
  drawTimeAxis(canvas, x0, x1, y0, y1, duration);
  canvas.write(file);
}

}  // namespace maxdaw::analysis
