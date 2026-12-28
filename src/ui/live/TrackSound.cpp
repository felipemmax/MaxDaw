#include "ui/live/TrackSound.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <system_error>
#include <utility>

#include <juce_audio_formats/juce_audio_formats.h>

#include "core/model/TempoMap.h"
#include "core/session/MediaFolder.h"
#include "core/util/Files.h"
#include "ui/util/UiText.h"

namespace maxdaw::ui {

namespace {

constexpr float kNothing = 1e-4f;  // -80 dB
constexpr int kLookedAt = 512;     // frames of each
constexpr int kLookEvery = 4096;

double valueAt(const std::vector<TrackSound::Point>& points, double at) {
  if (at <= points.front().at) return points.front().value;
  if (at >= points.back().at) return points.back().value;
  const auto next = std::upper_bound(points.begin(), points.end(), at, [](double time, const TrackSound::Point& point) { return time < point.at; });
  const auto before = next - 1;
  const double span = next->at - before->at;
  return span <= 0 ? next->value : before->value + (next->value - before->value) * (at - before->at) / span;
}

// Where the audio of a project can be: in its media folder, or next to it.
std::vector<std::filesystem::path> foldersOf(const Project& project, const live::HostSeen& host) {
  std::vector<std::filesystem::path> folders = {host.media, host.directory};
  // A host of 0.4.0 does not say where its media folder is.
  if (host.media.empty() && !project.media.empty())
    if (const std::filesystem::path root = media::configuredRoot().path; !root.empty()) folders.front() = root / files::fromUtf8(project.media);
  return folders;
}

// Empty: in none of them.
std::filesystem::path find(const std::string& file, const std::vector<std::filesystem::path>& folders) {
  const std::filesystem::path path = files::fromUtf8(file);
  std::error_code ec;
  if (path.is_absolute()) return std::filesystem::is_regular_file(path, ec) ? path : std::filesystem::path();
  if (path.empty() || std::any_of(path.begin(), path.end(), [](const std::filesystem::path& part) { return part == ".."; })) return {};
  for (const std::filesystem::path& folder : folders)
    if (!folder.empty() && std::filesystem::is_regular_file(folder / path, ec)) return folder / path;
  return {};
}

std::unique_ptr<juce::AudioFormatReader> readerFor(const std::filesystem::path& file) {
  juce::AudioFormatManager formats;
  formats.registerBasicFormats();
  std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(juce::File(toJuce(files::toUtf8(file)))));
  if (reader != nullptr && (reader->lengthInSamples <= 0 || reader->sampleRate <= 0)) reader.reset();
  return reader;
}

class TrackSource final : public juce::PositionableAudioSource {
 public:
  explicit TrackSource(TrackSound sound) : sound_(std::move(sound)) {
    for (const TrackSound::Piece& piece : sound_.pieces) {
      Voice voice{piece, nullptr, nullptr, 0, -1};
      auto reader = readerFor(piece.file);
      if (reader == nullptr) continue;
      voice.rate = reader->sampleRate;
      voice.file = std::make_unique<juce::AudioFormatReaderSource>(reader.release(), true);
      voice.resampled = std::make_unique<juce::ResamplingAudioSource>(voice.file.get(), false, 2);
      voice.resampled->setResamplingRatio(voice.rate / TrackSound::kRate);
      voices_.push_back(std::move(voice));
    }
  }
  bool isEmpty() const { return voices_.empty(); }

  void prepareToPlay(int samples, double) override {
    piece_.setSize(2, std::max(samples, 1));
    for (Voice& voice : voices_) voice.resampled->prepareToPlay(samples, TrackSound::kRate);
  }
  void releaseResources() override {}
  void setNextReadPosition(juce::int64 position) override { position_ = position; }
  juce::int64 getNextReadPosition() const override { return position_; }
  juce::int64 getTotalLength() const override { return static_cast<juce::int64>(sound_.seconds * TrackSound::kRate); }
  bool isLooping() const override { return false; }

  void getNextAudioBlock(const juce::AudioSourceChannelInfo& info) override {
    info.clearActiveBufferRegion();
    if (piece_.getNumSamples() < info.numSamples) piece_.setSize(2, info.numSamples, false, false, true);
    for (Voice& voice : voices_) {
      const auto first = static_cast<juce::int64>(std::llround(voice.piece.at * TrackSound::kRate));
      const auto last = first + static_cast<juce::int64>(std::llround(voice.piece.length * TrackSound::kRate));
      const juce::int64 from = std::max(position_, first);
      const juce::int64 to = std::min(position_ + info.numSamples, last);
      if (from >= to) continue;
      if (voice.next != from) {
        voice.file->setNextReadPosition(static_cast<juce::int64>((voice.piece.offset + static_cast<double>(from - first) / TrackSound::kRate) * voice.rate));
        voice.resampled->flushBuffers();
      }
      const int count = static_cast<int>(to - from);
      piece_.clear();
      voice.resampled->getNextAudioBlock(juce::AudioSourceChannelInfo(&piece_, 0, count));
      voice.next = to;
      const auto gainAt = [&](juce::int64 sample) {
        const double in = static_cast<double>(sample - first) / TrackSound::kRate;
        const double left = static_cast<double>(last - sample) / TrackSound::kRate;
        double gain = voice.piece.gain;
        if (voice.piece.fadeIn > 0) gain *= std::clamp(in / voice.piece.fadeIn, 0.0, 1.0);
        if (voice.piece.fadeOut > 0) gain *= std::clamp(left / voice.piece.fadeOut, 0.0, 1.0);
        return static_cast<float>(gain);
      };
      for (int channel = 0; channel < info.buffer->getNumChannels(); ++channel)
        info.buffer->addFromWithRamp(channel, info.startSample + static_cast<int>(from - position_), piece_.getReadPointer(std::min(channel, 1)), count, gainAt(from), gainAt(to));
    }
    float gains[2][2] = {};
    sound_.gainsAt(static_cast<double>(position_) / TrackSound::kRate, gains[0][0], gains[1][0]);
    sound_.gainsAt(static_cast<double>(position_ + info.numSamples) / TrackSound::kRate, gains[0][1], gains[1][1]);
    for (int channel = 0; channel < std::min(2, info.buffer->getNumChannels()); ++channel)
      info.buffer->applyGainRamp(channel, info.startSample, info.numSamples, gains[channel][0], gains[channel][1]);
    position_ += info.numSamples;
  }

 private:
  struct Voice {
    TrackSound::Piece piece;
    std::unique_ptr<juce::AudioFormatReaderSource> file;
    std::unique_ptr<juce::ResamplingAudioSource> resampled;
    double rate = 0;
    juce::int64 next = -1;  // the sample of the song that it gives next
  };
  const TrackSound sound_;
  std::vector<Voice> voices_;
  juce::AudioBuffer<float> piece_{2, 1024};
  juce::int64 position_ = 0;
};

}  // namespace

std::shared_ptr<const TrackSound> TrackSound::of(const Project& project, const Track& track, const live::HostSeen& host) {
  TrackSound out;
  std::vector<std::filesystem::path> folders;
  for (const Clip& clip : track.clips) {
    if (clip.type != ClipType::Audio || clip.length <= 0) continue;
    if (folders.empty()) folders = foldersOf(project, host);
    Piece piece;
    piece.file = find(clip.file, folders);
    if (piece.file.empty()) return nullptr;
    piece.at = beatsToSeconds(project, clip.start);
    piece.length = beatsToSeconds(project, clip.end()) - piece.at;
    piece.offset = clip.offsetSec;
    piece.gain = juce::Decibels::decibelsToGain(static_cast<float>(clip.gainDb), static_cast<float>(kSilenceDb));
    piece.fadeIn = beatsToSeconds(project, clip.start + clip.fadeIn) - piece.at;
    piece.fadeOut = piece.at + piece.length - beatsToSeconds(project, clip.end() - clip.fadeOut);
    out.seconds = std::max(out.seconds, piece.at + piece.length);
    out.pieces.push_back(std::move(piece));
  }
  if (out.pieces.empty()) return nullptr;
  out.volumeDb = track.volumeDb;
  out.pan = track.pan;
  // The faders behind it, as far as they go.
  double behind = project.master.volumeDb;
  std::string to = track.output;
  for (std::size_t i = 0; i < project.tracks.size() && to != kMasterId; ++i) {
    const auto bus = std::find_if(project.tracks.begin(), project.tracks.end(), [&](const Track& each) { return each.id == to; });
    if (bus == project.tracks.end()) break;
    behind += bus->volumeDb;
    to = bus->output;
  }
  out.volumeDb += behind;
  for (const AutomationLane& lane : track.automation) {
    std::vector<Point>* const points = lane.target == "volume" ? &out.volumes : lane.target == "pan" ? &out.pans : nullptr;
    if (points == nullptr) continue;
    for (const AutomationPoint& point : lane.points) points->push_back({beatsToSeconds(project, point.beat), point.value + (points == &out.volumes ? behind : 0.0)});
  }
  return std::make_shared<const TrackSound>(std::move(out));
}

void TrackSound::gainsAt(double at, float& left, float& right) const {
  const double db = volumes.empty() ? volumeDb : valueAt(volumes, at);
  const double place = std::clamp(pans.empty() ? pan : valueAt(pans, at), -1.0, 1.0);
  const double fader = juce::Decibels::decibelsToGain(db, kSilenceDb);
  const double angle = (place + 1.0) * std::numbers::pi / 4.0;
  left = static_cast<float>(fader * std::numbers::sqrt2 * std::cos(angle));
  right = static_cast<float>(fader * std::numbers::sqrt2 * std::sin(angle));
}

std::unique_ptr<juce::PositionableAudioSource> TrackSound::open() const {
  auto source = std::make_unique<TrackSource>(*this);
  if (source->isEmpty()) return nullptr;
  return source;
}

TrackSound::Extent TrackSound::measure() const {
  Extent out;
  const auto source = open();
  if (source == nullptr) return out;
  source->prepareToPlay(kLookedAt, kRate);
  juce::AudioBuffer<float> block(2, kLookedAt);
  for (const Piece& piece : pieces) {
    const auto first = static_cast<juce::int64>(piece.at * kRate);
    const auto last = static_cast<juce::int64>((piece.at + piece.length) * kRate);
    for (juce::int64 at = first; at < last; at += kLookEvery) {
      source->setNextReadPosition(at);
      source->getNextAudioBlock(juce::AudioSourceChannelInfo(block));
      const float peak = block.getMagnitude(0, kLookedAt);
      if (peak <= kNothing) continue;
      const double from = static_cast<double>(at - kLookEvery) / kRate;
      if (out.peak == 0) out.from = out.to = std::max(0.0, from);
      out.from = std::min(out.from, std::max(0.0, from));
      out.to = std::max(out.to, static_cast<double>(at + kLookEvery) / kRate);
      out.peak = std::max(out.peak, peak);
    }
  }
  return out;
}

}  // namespace maxdaw::ui
