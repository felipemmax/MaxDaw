#include <cmath>
#include <cstdint>
#include <vector>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "GraphTestSupport.h"
#include "engine/render/Analysis.h"
#include "engine/render/OfflineRender.h"

using namespace maxdaw;
using Catch::Approx;

namespace {

constexpr double kPi = 3.14159265358979323846;

double dbToGain(double db) { return std::pow(10.0, db / 20.0); }

juce::AudioBuffer<float> sine(double hz, double seconds, double peakDb, double sampleRate = 48000, int channels = 2,
                              double phase = 0) {
  const int total = static_cast<int>(seconds * sampleRate);
  juce::AudioBuffer<float> buffer(channels, total);
  const double gain = dbToGain(peakDb);
  for (int i = 0; i < total; ++i) {
    const auto value = static_cast<float>(gain * std::sin(2.0 * kPi * hz * i / sampleRate + phase));
    for (int ch = 0; ch < channels; ++ch) buffer.setSample(ch, i, value);
  }
  return buffer;
}

// Deterministic white noise in -1..1.
juce::AudioBuffer<float> noise(double seconds, double gain, std::uint32_t seed, int channels = 2, bool sameOnBoth = false) {
  const int total = static_cast<int>(seconds * 48000);
  juce::AudioBuffer<float> buffer(channels, total);
  std::uint32_t state = seed;
  const auto next = [&] {
    state = state * 1664525u + 1013904223u;
    return static_cast<float>(gain * (static_cast<double>(state >> 8) / 8388608.0 - 1.0));
  };
  for (int i = 0; i < total; ++i) {
    const float first = next();
    buffer.setSample(0, i, first);
    for (int ch = 1; ch < channels; ++ch) buffer.setSample(ch, i, sameOnBoth ? first : next());
  }
  return buffer;
}

void append(juce::AudioBuffer<float>& target, const juce::AudioBuffer<float>& more) {
  const int before = target.getNumSamples();
  target.setSize(target.getNumChannels(), before + more.getNumSamples(), true);
  for (int ch = 0; ch < target.getNumChannels(); ++ch) target.copyFrom(ch, before, more, ch, 0, more.getNumSamples());
}

}  // namespace

TEST_CASE("integrated loudness matches the EBU reference signals", "[analysis]") {
  // EBU Tech 3341, case 1 and 2: a stereo 1 kHz sine at -23 / -33 dBFS reads -23 / -33 LUFS.
  CHECK(analysis::measureLoudness(sine(997, 20, -23), 48000).integrated == Approx(-23.0).margin(0.1));
  CHECK(analysis::measureLoudness(sine(1000, 20, -33), 48000).integrated == Approx(-33.0).margin(0.1));
  CHECK(analysis::measureLoudness(sine(997, 10, -18), 48000).integrated == Approx(-18.0).margin(0.1));

  SECTION("the K-weighting filter is derived for the sample rate") {
    CHECK(analysis::measureLoudness(sine(997, 10, -23, 44100), 44100).integrated == Approx(-23.0).margin(0.1));
    CHECK(analysis::measureLoudness(sine(997, 10, -23, 96000), 96000).integrated == Approx(-23.0).margin(0.1));
  }
  SECTION("one channel alone is 3 LU quieter") {
    CHECK(analysis::measureLoudness(sine(997, 10, -23, 48000, 1), 48000).integrated == Approx(-26.0).margin(0.1));
  }
  SECTION("K-weighting: bass counts less, presence counts more") {
    CHECK(analysis::measureLoudness(sine(60, 10, -23), 48000).integrated < -25.5);
    const double presence = analysis::measureLoudness(sine(4000, 10, -23), 48000).integrated;
    CHECK(presence > -22.0);
    CHECK(presence < -19.0);
  }
  SECTION("relative gate: quiet passages do not pull the reading down (Tech 3341 case 3)") {
    auto signal = sine(1000, 10, -36);
    append(signal, sine(1000, 60, -23));
    append(signal, sine(1000, 10, -36));
    CHECK(analysis::measureLoudness(signal, 48000).integrated == Approx(-23.0).margin(0.1));
  }
  SECTION("absolute gate: silence around the programme is ignored") {
    juce::AudioBuffer<float> signal(2, 48000 * 10);
    signal.clear();
    append(signal, sine(1000, 10, -23));
    juce::AudioBuffer<float> silence(2, 48000 * 10);
    silence.clear();
    append(signal, silence);
    const auto loudness = analysis::measureLoudness(signal, 48000);
    // 97 whole blocks of programme plus 3 + 3 partly filled ones at its edges (3/4, 1/2
    // and 1/4 of the energy), which pass both gates: 10 log10(100 / 103) = -0.13 LU.
    CHECK(loudness.integrated == Approx(-23.13).margin(0.05));
    CHECK(loudness.maxMomentary == Approx(-23.0).margin(0.1));
    CHECK(loudness.momentary.front() == analysis::kSilenceLufs);
  }
  SECTION("silence and very short signals") {
    juce::AudioBuffer<float> silence(2, 48000);
    silence.clear();
    CHECK(analysis::measureLoudness(silence, 48000).integrated == analysis::kSilenceLufs);
    CHECK(analysis::measureLoudness(sine(1000, 0.1, -23), 48000).integrated == Approx(-23.0).margin(0.5));
    CHECK(analysis::measureLoudness(juce::AudioBuffer<float>(2, 0), 48000).integrated == analysis::kSilenceLufs);
  }
}

TEST_CASE("true peak finds what sample peaks miss", "[analysis]") {
  // fs/4 sine sampled 45 degrees off its crests: every sample is 3 dB below the real peak.
  const auto between = sine(12000, 1, 0, 48000, 2, kPi / 4);
  CHECK(analysis::gainToDb(between.getMagnitude(0, between.getNumSamples())) == Approx(-3.01).margin(0.01));
  CHECK(analysis::truePeakDb(between) == Approx(0.0).margin(0.2));
  // A low sine has no inter-sample peaks worth mentioning.
  CHECK(analysis::truePeakDb(sine(100, 1, -6)) == Approx(-6.0).margin(0.05));
  CHECK(analysis::gainToDb(0.0) == analysis::kSilenceDb);
  CHECK(analysis::gainToDb(1.0) == 0.0);
}

TEST_CASE("the report describes level, dynamics, silence, spectrum and stereo image", "[analysis]") {
  SECTION("a sine") {
    const json report = analysis::analyze(sine(997, 4, -18), 48000);
    CHECK(report["durationSec"] == 4.0);
    CHECK(report["channels"] == 2);
    CHECK(report["peakDb"] == -18.0);
    CHECK(report["truePeakDb"] == Approx(-18.0).margin(0.1));
    CHECK(report["rmsDb"] == Approx(-21.0).margin(0.05));
    CHECK(report["crestDb"] == Approx(3.0).margin(0.05));
    CHECK(report["lufs"] == Approx(-18.0).margin(0.1));
    CHECK(report["dcOffset"] == Approx(0.0).margin(1e-4));
    CHECK(report["clipping"] == false);
    CHECK(report["silent"] == false);
    CHECK(report["silence"]["leadingSec"] == 0.0);
    CHECK(report["silence"]["regions"].empty());
    CHECK(report["spectrum"]["midDb"].get<double>() > -0.1);
    CHECK(report["spectrum"]["bassDb"].get<double>() < -40.0);
    CHECK(report["spectrum"]["highDb"].get<double>() < -40.0);
    CHECK(report["spectrum"]["centroidHz"] == Approx(997.0).epsilon(0.05));
    CHECK(report["stereo"]["correlation"] == 1.0);
    CHECK(report["stereo"]["width"] == 0.0);
    CHECK(report["stereo"]["balanceDb"] == 0.0);
    CHECK(report["loudness"]["lufs"].size() > 4);
    CHECK(report["loudness"]["lufs"].size() <= 64);
  }
  SECTION("each band lights up for a tone inside it") {
    const std::pair<double, const char*> tones[] = {{40, "subDb"},    {120, "bassDb"},      {350, "lowMidDb"},
                                                    {1000, "midDb"},  {4000, "highMidDb"}, {10000, "highDb"}};
    for (const auto& tone : tones) {
      INFO(tone.first << " Hz");
      const json spectrum = analysis::analyze(sine(tone.first, 2, -12), 48000)["spectrum"];
      for (const char* band : {"subDb", "bassDb", "lowMidDb", "midDb", "highMidDb", "highDb"}) {
        if (std::string(band) == tone.second)
          CHECK(spectrum[band].get<double>() > -0.5);
        else
          CHECK(spectrum[band].get<double>() < -25.0);
      }
    }
  }
  SECTION("clipping, DC offset") {
    auto buffer = sine(200, 1, 6);  // +6 dBFS sine, then clamped as a converter would
    for (int ch = 0; ch < 2; ++ch)
      for (int i = 0; i < buffer.getNumSamples(); ++i)
        buffer.setSample(ch, i, std::clamp(buffer.getSample(ch, i), -1.0f, 1.0f) * 0.5f + 0.5f);
    json report = analysis::analyze(buffer, 48000);
    CHECK(report["clipping"] == true);
    CHECK(report["clippedSamples"].get<int>() > 1000);
    CHECK(report["dcOffset"] == Approx(0.5).margin(0.01));
    CHECK(report["peakDb"] == 0.0);

    report = analysis::analyze(sine(200, 1, -0.5), 48000);  // loud, but not clipped
    CHECK(report["clipping"] == false);
    CHECK_FALSE(report.contains("clippedSamples"));
  }
  SECTION("silence: all of it, or regions inside") {
    juce::AudioBuffer<float> buffer(2, 48000);
    buffer.clear();
    json report = analysis::analyze(buffer, 48000);
    CHECK(report["silent"] == true);
    CHECK(report["peakDb"] == analysis::kSilenceDb);
    CHECK(report["lufs"] == analysis::kSilenceLufs);

    // 997 Hz, where K-weighting reads a stereo sine's peak level as its loudness.
    append(buffer, sine(997, 1, -12));  // 1..2 s
    juce::AudioBuffer<float> gap(2, 96000);
    gap.clear();
    append(buffer, gap);                // 2..4 s
    append(buffer, sine(997, 1, -12));  // 4..5 s
    juce::AudioBuffer<float> tail(2, 24000);
    tail.clear();
    append(buffer, tail);               // 5..5.5 s
    report = analysis::analyze(buffer, 48000);
    CHECK(report["silent"] == false);
    CHECK(report["silence"]["leadingSec"] == Approx(1.0).margin(0.03));
    CHECK(report["silence"]["trailingSec"] == Approx(0.5).margin(0.03));
    REQUIRE(report["silence"]["regions"].size() == 3);
    CHECK(report["silence"]["regions"][1][0] == Approx(2.0).margin(0.03));
    CHECK(report["silence"]["regions"][1][1] == Approx(4.0).margin(0.03));
    // The loudness curve shows the shape: quiet, loud, quiet, loud.
    const json curve = report["loudness"]["lufs"];
    CHECK(curve.front() == analysis::kSilenceLufs);
    CHECK(report["loudness"]["maxMomentaryLufs"] == Approx(-12.0).margin(0.3));
  }
  SECTION("stereo image") {
    const json wide = analysis::analyze(noise(2, 0.25, 7), 48000)["stereo"];
    CHECK(wide["correlation"] == Approx(0.0).margin(0.05));
    CHECK(wide["width"] == Approx(0.5).margin(0.05));

    const json mono = analysis::analyze(noise(2, 0.25, 7, 2, true), 48000)["stereo"];
    CHECK(mono["correlation"] == 1.0);
    CHECK(mono["width"] == 0.0);

    auto inverted = noise(2, 0.25, 7, 2, true);
    inverted.applyGain(1, 0, inverted.getNumSamples(), -1.0f);
    const json out = analysis::analyze(inverted, 48000)["stereo"];
    CHECK(out["correlation"] == -1.0);
    CHECK(out["width"] == 1.0);

    auto right = noise(2, 0.25, 7, 2, true);
    right.applyGain(0, 0, right.getNumSamples(), 0.5f);
    CHECK(analysis::analyze(right, 48000)["stereo"]["balanceDb"] == Approx(6.0).margin(0.1));

    CHECK(analysis::analyze(noise(1, 0.25, 7, 1), 48000)["stereo"]["width"] == 0.0);
  }
  SECTION("white noise spreads over the bands roughly by bandwidth") {
    const json spectrum = analysis::analyze(noise(4, 0.25, 99), 48000)["spectrum"];
    // 6-20 kHz holds 14/20 of the audible band: about -1.5 dB; 20-60 Hz about -27 dB.
    CHECK(spectrum["highDb"].get<double>() == Approx(-1.5).margin(1.0));
    CHECK(spectrum["subDb"].get<double>() == Approx(-27.0).margin(4.0));
    CHECK(spectrum["centroidHz"].get<double>() > 5000.0);
  }
}

TEST_CASE("per-track levels accumulate block by block", "[analysis]") {
  analysis::LevelAccumulator level;
  CHECK(level.toJson()["silent"] == true);
  CHECK(level.toJson()["peakDb"] == analysis::kSilenceDb);
  const auto tone = sine(997, 1, -20);
  for (int start = 0; start < tone.getNumSamples(); start += 512) {
    const int count = std::min(512, tone.getNumSamples() - start);
    level.add(tone.getReadPointer(0) + start, tone.getReadPointer(1) + start, count);
  }
  const json report = level.toJson();
  CHECK(report["peakDb"] == -20.0);
  CHECK(report["rmsDb"] == Approx(-23.0).margin(0.05));
  CHECK(report["silent"] == false);
}

TEST_CASE("band levels in absolute terms and a loudness curve at the step asked for", "[analysis]") {
  // A -18 dBFS peak sine is -21 dB RMS: all of it in its band, whatever the level.
  json spectrum = analysis::analyze(sine(120, 4, -18), 48000)["spectrum"];
  CHECK(spectrum["bandRmsDb"]["bass"].get<double>() == Approx(-21.0).margin(0.3));
  CHECK(spectrum["bandRmsDb"]["high"].get<double>() < -60.0);
  spectrum = analysis::analyze(sine(120, 4, -30), 48000)["spectrum"];
  CHECK(spectrum["bandRmsDb"]["bass"].get<double>() == Approx(-33.0).margin(0.3));
  CHECK(spectrum["bassDb"].get<double>() > -0.5);  // the relative share does not move

  const auto signal = sine(997, 20, -18);
  const json coarse = analysis::analyze(signal, 48000)["loudness"];
  CHECK(coarse["lufs"].size() <= 64);
  analysis::AnalyzeOptions options;
  options.loudnessStepSec = 0.5;
  const json fine = analysis::analyze(signal, 48000, options)["loudness"];
  CHECK(fine["stepSec"] == Approx(0.5).margin(0.05));
  CHECK(fine["lufs"].size() == Approx(40).margin(2));
  CHECK(fine["lufs"].back() == Approx(-18.0).margin(0.3));
}

TEST_CASE("per-track levels also measure the part where the track plays", "[analysis]") {
  analysis::LevelAccumulator level;
  // 1 s of tone, then 3 s of silence: the overall RMS is 6 dB lower than while it plays.
  const auto tone = sine(997, 1, -20);
  juce::AudioBuffer<float> silence(2, 3 * 48000);
  silence.clear();
  const std::vector<const juce::AudioBuffer<float>*> parts = {&tone, &silence};
  for (const auto* part : parts)
    for (int start = 0; start < part->getNumSamples(); start += 512) {
      const int count = std::min(512, part->getNumSamples() - start);
      level.add(part->getReadPointer(0) + start, part->getReadPointer(1) + start, count);
    }
  level.finish();
  const json report = level.toJson(48000);
  CHECK(report["rmsDb"] == Approx(-29.0).margin(0.1));
  CHECK(report["activeSec"] == Approx(1.0).margin(0.01));
  CHECK(report["activeRmsDb"] == Approx(-23.0).margin(0.1));
  CHECK(level.lastActiveEnd == 48000);
  CHECK_FALSE(level.toJson().contains("activeSec"));  // without a sample rate
}

TEST_CASE("spectrogram and waveform pictures are valid PNGs of the documented size", "[analysis]") {
  test::TempDir dir;
  auto audio = sine(440, 2, -6);
  append(audio, noise(1, 0.3, 3));
  const auto check = [&](const std::filesystem::path& file) {
    const auto bytes = files::readBytes(file);
    REQUIRE(bytes.size() > 1000);
    const std::uint8_t signature[] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    CHECK(std::equal(std::begin(signature), std::end(signature), bytes.begin()));
    const juce::Image image = juce::PNGImageFormat::loadFrom(bytes.data(), bytes.size());
    REQUIRE(image.isValid());
    CHECK(image.getWidth() == 1200);
    CHECK(image.getHeight() == 400);
    return image;
  };

  analysis::writeSpectrogramPng(audio, 48000, dir.path() / "nested" / "spec.png");  // directories are created
  const juce::Image spectrogram = check(dir.path() / "nested" / "spec.png");
  // The picture is not blank: the tone gives a bright line, the top of the first two
  // seconds stays dark, and the noise lights up the whole height.
  int bright = 0, dark = 0;
  for (int y = 0; y < 400; ++y) {
    const float value = spectrogram.getPixelAt(400, y).getBrightness();
    bright += value > 0.7f ? 1 : 0;
    dark += value < 0.15f ? 1 : 0;
  }
  CHECK(bright > 2);
  CHECK(dark > 150);
  int noisy = 0;
  for (int y = 0; y < 400; ++y) noisy += spectrogram.getPixelAt(1000, y).getBrightness() > 0.25f ? 1 : 0;
  CHECK(noisy > 200);

  analysis::writeWaveformPng(audio, 48000, dir.path() / "wave.png");
  check(dir.path() / "wave.png");
  // Mono and empty input are fine too.
  analysis::writeWaveformPng(sine(440, 1, -6, 48000, 1), 48000, dir.path() / "mono.png");
  check(dir.path() / "mono.png");
  analysis::writeSpectrogramPng(juce::AudioBuffer<float>(2, 0), 48000, dir.path() / "empty.png");
  check(dir.path() / "empty.png");
}

TEST_CASE("audio files are written deterministically and read back exactly", "[analysis][render]") {
  test::TempDir dir;
  const auto audio = noise(0.5, 0.5, 11);
  writeAudioFile(audio, 48000, dir.path() / "a.wav", "wav", 32);
  writeAudioFile(audio, 48000, dir.path() / "b.wav", "wav", 32);
  CHECK((files::readBytes(dir.path() / "a.wav") == files::readBytes(dir.path() / "b.wav")));
  double rate = 0;
  const auto back = readAudioFile(dir.path() / "a.wav", rate);
  CHECK(rate == 48000.0);
  REQUIRE(back.getNumSamples() == audio.getNumSamples());
  bool same = true;
  for (int i = 0; i < audio.getNumSamples() && same; ++i)
    same = back.getSample(0, i) == audio.getSample(0, i) && back.getSample(1, i) == audio.getSample(1, i);
  CHECK(same);

  // Overwriting a longer file leaves nothing of it behind.
  writeAudioFile(noise(0.1, 0.5, 11), 48000, dir.path() / "a.wav", "wav", 16);
  CHECK(readAudioFile(dir.path() / "a.wav", rate).getNumSamples() == 4800);

  writeAudioFile(audio, 44100, dir.path() / "c.flac", "flac", 24);
  const auto flac = readAudioFile(dir.path() / "c.flac", rate);
  CHECK(rate == 44100.0);
  CHECK(flac.getSample(1, 1234) == Approx(audio.getSample(1, 1234)).margin(1e-6));

  CHECK(test::expectError([&] { writeAudioFile(audio, 48000, dir.path() / "x.wav", "wav", 20); }).code == errc::invalid);
  CHECK(test::expectError([&] { writeAudioFile(audio, 48000, dir.path() / "x.ogg", "ogg", 16); }).code == errc::invalid);
  CHECK(test::expectError([&] { readAudioFile(dir.path() / "x.wav", rate); }).code == errc::notFound);
  files::writeBytesAtomic(dir.path() / "junk.wav", {1, 2, 3, 4});
  CHECK(test::expectError([&] { readAudioFile(dir.path() / "junk.wav", rate); }).code == errc::invalid);
}
