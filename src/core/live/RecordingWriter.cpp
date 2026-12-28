#include "core/live/RecordingWriter.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <system_error>
#include <utility>

#include <juce_core/juce_core.h>

#include "core/live/ActivityWords.h"
#include "core/live/Instruments.h"
#include "core/util/Files.h"

namespace maxdaw::live {

namespace {

constexpr float kSilence = 1e-4F;  // -80 dBFS: what sample players leave between notes
constexpr std::uint64_t kFrameBytes = 2 * sizeof(float);
constexpr std::size_t kPast = 20;
constexpr double kTailSeconds = 60;
constexpr std::uintmax_t kStaysFree = 3ull << 30;  // of the drive: exports and saves need it more than a copy

std::string whatIsHeard(const RenderMonitor::Recording& recording, const Identity& who) {
  std::vector<std::string> names;
  for (const std::string& name : recording.sounding)
    if (saysSomething(name)) names.push_back(name);
  if (!names.empty()) return nameList(names);
  if (!who.part.empty()) return who.part;
  return saysSomething(recording.project) ? recording.project : who.instance;
}

// The others were muted to record these. A few that are muted, of many, were left out of the song.
bool isOfSome(const RenderMonitor::Recording& recording) {
  const std::size_t heard = recording.sounding.size();
  return recording.leftOut > (heard < 2 ? 0 : heard < kTracksOfSong ? heard : 2 * heard);
}

// One instrument alone is a take, unless it is the music of a project that has a name. That of
// a song which was named otherwise is one of its parts: "Violinos" of "Samuel".
bool isMix(const RenderMonitor::Recording& recording, const Identity& who) {
  return recording.wholeSong && !isOfSome(recording) && (recording.sounding.size() >= 2 || (who.part.empty() && isSongItself(recording.project, who.song)));
}

// Everything at once is the song and not each of its instruments, unless it is of some of them only.
bool isOfSong(const RenderMonitor::Recording& recording, const Identity& who) {
  const std::vector<std::string>& names = recording.sounding;
  if (!recording.everything || isOfSome(recording) || (names.size() < 2 && !isMix(recording, who))) return false;
  const bool enough = recording.tracks >= kTracksOfSong;
  // A song that has just begun is small too, but a small "Cordas" of "Samuel" is a part of it.
  if (who.part.empty()) return enough || who.song.empty() || isSongItself(recording.project, who.song) || familyOf(recording.project) == Family::Other;
  const Family own = familyOf(who.part);
  if (own == Family::Other) return enough || isSongItself(recording.project, who.song.empty() ? who.title : who.song);
  if (!enough) return false;
  // "samuel-piano" can be where all of the song is: then most are something else, as far as their
  // names say anything. "lofi-beat" with the project "Lofi Beat" has drums most of all.
  std::map<Family, int> families;
  for (const std::string& name : names) ++families[familyOf(name)];
  const int others = static_cast<int>(names.size()) - families[Family::Other] - families[own];
  const bool wholeName = isSongItself(recording.project, juce::String(who.instance).replaceCharacter('-', ' ').toStdString());
  return others > (wholeName ? 1 : families[own]);
}

bool isAlone(const RenderMonitor::Recording& recording) { return recording.sounding.size() <= 1; }

bool hasRoom(const RenderMonitor::Recording& recording) {
  std::error_code ec;
  std::filesystem::path folder = recordingsDirectory();
  while (!std::filesystem::is_directory(folder, ec) && folder.has_relative_path()) folder = folder.parent_path();
  const auto space = std::filesystem::space(folder, ec);
  if (ec) return true;  // writing will tell
  const double needed = (recording.seconds + kTailSeconds) * recording.sampleRate * static_cast<double>(kFrameBytes);
  return static_cast<double>(space.available) > needed + static_cast<double>(kStaysFree);
}

}  // namespace

std::vector<char> floatWavHeader(double sampleRate, std::uint64_t frames) {
  const auto dataBytes = static_cast<std::uint32_t>(std::min<std::uint64_t>(frames * kFrameBytes, std::numeric_limits<std::uint32_t>::max() - 64));
  const auto rate = static_cast<std::uint32_t>(std::lround(sampleRate));
  std::vector<char> header;
  const auto text = [&](const char* four) { header.insert(header.end(), four, four + 4); };
  const auto number = [&](std::uint32_t value, int bytes) {
    for (int i = 0; i < bytes; ++i) header.push_back(static_cast<char>((value >> (8 * i)) & 0xFFU));
  };
  text("RIFF");
  number(dataBytes + 36, 4);
  text("WAVE");
  text("fmt ");
  number(16, 4);
  number(3, 2);  // IEEE float
  number(2, 2);
  number(rate, 4);
  number(rate * static_cast<std::uint32_t>(kFrameBytes), 4);
  number(static_cast<std::uint32_t>(kFrameBytes), 2);
  number(32, 2);
  text("data");
  number(dataBytes, 4);
  return header;
}

RecordingWriter::RecordingWriter() : thread_([this] { run(); }) {}

RecordingWriter::~RecordingWriter() {
  {
    const std::lock_guard<std::mutex> lock(mutex_);
    ending_ = true;
  }
  wake_.notify_all();
  thread_.join();
}

std::optional<RecordingWriter::About> RecordingWriter::lastTo(const std::string& file) const {
  const std::lock_guard<std::mutex> lock(mutex_);
  const auto found = std::find_if(past_.begin(), past_.end(), [&](const About& one) { return one.file == file; });
  return found == past_.end() ? std::nullopt : std::optional<About>(*found);
}

void RecordingWriter::recordingBegins(const Recording& recording) {
  const Identity who = identity();
  about_ = {{}, whatIsHeard(recording, who), isMix(recording, who), isAlone(recording), /*silent=*/true};
  active_ = viewerRuns() && hasRoom(recording);
  const std::string id = active_ ? newId() : std::string();
  {
    const std::lock_guard<std::mutex> lock(mutex_);
    running_ = {id, about_.what, about_.mix, about_.alone, isOfSong(recording, who), recording.sounding, recording.startSec, recording.seconds};
  }
  if (active_) push({Job::Kind::Begin, recording, {}, {}, id});
}

std::optional<RecordingWriter::Running> RecordingWriter::running() const {
  const std::lock_guard<std::mutex> lock(mutex_);
  std::optional<Running> out = running_;
  // Instruments are loaded and settle before the first sound: until then there is no file to hear.
  if (out && out->id != begun_) out->id.clear();
  return out;
}

void RecordingWriter::recordingAudio(const float* left, const float* right, int numSamples) {
  if (about_.silent) {
    const auto sounds = [](float sample) { return std::abs(sample) > kSilence; };
    about_.silent = !std::any_of(left, left + std::max(0, numSamples), sounds) && !std::any_of(right, right + std::max(0, numSamples), sounds);
  }
  if (!active_ || numSamples <= 0) return;
  Job job;
  job.samples.resize(static_cast<std::size_t>(numSamples) * 2);
  for (int i = 0; i < numSamples; ++i) {
    job.samples[static_cast<std::size_t>(i) * 2] = left[i];
    job.samples[static_cast<std::size_t>(i) * 2 + 1] = right[i];
  }
  push(std::move(job));
}

void RecordingWriter::recordingEnds(const std::string& file) {
  if (active_) push({Job::Kind::End, {}, {}, file, {}});
  active_ = false;
  const std::lock_guard<std::mutex> lock(mutex_);
  running_.reset();
  if (file.empty()) return;
  std::erase_if(past_, [&](const About& one) { return one.file == file; });
  about_.file = file;
  past_.push_back(about_);
  if (past_.size() > kPast) past_.erase(past_.begin());
}

void RecordingWriter::push(Job job) {
  {
    const std::lock_guard<std::mutex> lock(mutex_);
    queue_.push_back(std::move(job));
  }
  wake_.notify_all();
}

void RecordingWriter::flush() {
  std::unique_lock<std::mutex> lock(mutex_);
  wake_.wait(lock, [&] { return queue_.empty() && !busy_; });
}

void RecordingWriter::run() {
  for (;;) {
    std::vector<Job> jobs;
    {
      std::unique_lock<std::mutex> lock(mutex_);
      busy_ = false;
      if (queue_.empty()) wake_.notify_all();  // flush()
      wake_.wait(lock, [&] { return ending_ || !queue_.empty(); });
      if (queue_.empty()) break;
      jobs.swap(queue_);
      busy_ = true;
    }
    for (const Job& job : jobs) {
      try {
        write(job);
      } catch (const std::exception&) {
        giveUp();
      }
    }
  }
  giveUp();
}

void RecordingWriter::giveUp() {
  if (part_.empty()) return;
  out_.close();
  std::error_code ec;
  std::filesystem::remove(part_, ec);
  part_.clear();
}

void RecordingWriter::write(const Job& job) {
  if (job.kind == Job::Kind::Begin) {
    giveUp();
    recording_ = job.recording;
    id_ = job.id;
    files::createDirectories(recordingsDirectory());
    part_ = recordingsDirectory() / (id_ + ".part");
    out_ = std::ofstream(part_, std::ios::binary | std::ios::trunc);
    const std::vector<char> header = floatWavHeader(recording_.sampleRate, 0);
    out_.write(header.data(), static_cast<std::streamsize>(header.size()));
    frames_ = lastSound_ = 0;
    firstSound_ = std::numeric_limits<std::uint64_t>::max();
    peak_ = 0;
    return;
  }
  if (part_.empty()) return;
  if (job.kind == Job::Kind::Audio) {
    out_.write(reinterpret_cast<const char*>(job.samples.data()), static_cast<std::streamsize>(job.samples.size() * sizeof(float)));
    if (frames_ == 0) out_.flush();
    if (!out_) {
      giveUp();
      return;
    }
    if (frames_ == 0) {
      const std::lock_guard<std::mutex> lock(mutex_);
      begun_ = id_;
    }
    for (std::size_t i = 0; i < job.samples.size(); ++i) {
      const float level = std::abs(job.samples[i]);
      peak_ = std::max(peak_, std::isfinite(level) ? level : 0.0F);
      if (level <= kSilence) continue;
      firstSound_ = std::min(firstSound_, frames_ + i / 2);
      lastSound_ = frames_ + i / 2 + 1;
    }
    frames_ += job.samples.size() / 2;
    return;
  }
  // A take that was given up, or in which nothing sounds, is not worth hearing.
  if (job.file.empty() || lastSound_ == 0) {
    giveUp();
    return;
  }
  const std::vector<char> header = floatWavHeader(recording_.sampleRate, frames_);
  out_.seekp(0);
  out_.write(header.data(), static_cast<std::streamsize>(header.size()));
  out_.close();
  if (!out_) {
    giveUp();
    return;
  }
  const Identity who = identity();
  const std::filesystem::path audio = recordingsDirectory() / (id_ + ".wav");
  if (!files::renameNoReplace(part_, audio)) {
    giveUp();
    return;
  }
  part_.clear();
  writeObject(recordingsDirectory() / (id_ + ".json"), {{"at", nowMs()},
                                                        {"by", recording_.by.name},
                                                        {"byKind", recording_.by.kind},
                                                        {"keys", who.keys},
                                                        {"title", who.title},
                                                        {"instance", who.instance},
                                                        {"part", who.part},
                                                        {"what", whatIsHeard(recording_, who)},
                                                        {"mix", isMix(recording_, who)},
                                                        {"alone", isAlone(recording_)},
                                                        {"audio", files::toUtf8(audio.filename())},
                                                        {"source", job.file},
                                                        {"seconds", static_cast<double>(frames_) / recording_.sampleRate},
                                                        {"soundFrom", static_cast<double>(firstSound_) / recording_.sampleRate},
                                                        {"soundTo", static_cast<double>(lastSound_) / recording_.sampleRate},
                                                        {"peak", peak_},
                                                        {"startBeat", recording_.startBeat},
                                                        {"startSec", recording_.startSec},
                                                        {"endBeat", recording_.endBeat}});
}

}  // namespace maxdaw::live
