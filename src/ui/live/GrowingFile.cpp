#include "ui/live/GrowingFile.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <system_error>
#include <utility>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fstream>
#endif

namespace maxdaw::ui {

namespace {
constexpr std::int64_t kHeaderBytes = 44;  // live::floatWavHeader
constexpr std::int64_t kFrameBytes = 2 * sizeof(float);
constexpr int kBlockFrames = 4096;
constexpr juce::uint32 kGivenUpAfterMs = 20000;  // its host was ended from outside
}  // namespace

#if defined(_WIN32)
struct GrowingFile::Handle {
  HANDLE file = INVALID_HANDLE_VALUE;

  // The standard library would keep the host from renaming the file.
  explicit Handle(const std::filesystem::path& path)
      : file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr)) {}
  ~Handle() {
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
  }
  Handle(const Handle&) = delete;
  Handle& operator=(const Handle&) = delete;

  bool isOpen() const { return file != INVALID_HANDLE_VALUE; }
  std::int64_t size() {
    LARGE_INTEGER bytes{};
    return GetFileSizeEx(file, &bytes) != 0 ? bytes.QuadPart : 0;
  }
  std::int64_t read(std::int64_t offset, void* to, std::int64_t bytes) {
    LARGE_INTEGER place{};
    place.QuadPart = offset;
    DWORD got = 0;
    if (SetFilePointerEx(file, place, nullptr, FILE_BEGIN) == 0 || ReadFile(file, to, static_cast<DWORD>(bytes), &got, nullptr) == 0) return 0;
    return got;
  }
};
#else
struct GrowingFile::Handle {
  std::ifstream file;

  explicit Handle(const std::filesystem::path& path) : file(path, std::ios::binary) {}
  bool isOpen() const { return file.is_open(); }
  std::int64_t size() {
    file.clear();
    file.seekg(0, std::ios::end);
    return static_cast<std::int64_t>(file.tellg());
  }
  std::int64_t read(std::int64_t offset, void* to, std::int64_t bytes) {
    file.clear();
    file.seekg(offset);
    file.read(static_cast<char*>(to), bytes);
    return file.gcount();
  }
};
#endif

std::unique_ptr<GrowingFile> GrowingFile::open(const std::filesystem::path& part) {
  std::filesystem::path done = part;
  done.replace_extension(".wav");
  // It can be renamed between the two looks.
  for (const std::filesystem::path& path : {part, done, part}) {
    auto handle = std::make_unique<Handle>(path);
    if (!handle->isOpen()) continue;
    std::unique_ptr<GrowingFile> file(new GrowingFile(path, std::move(handle)));
    if (file->sampleRate_ > 0) return file;
  }
  return nullptr;
}

GrowingFile::GrowingFile(std::filesystem::path path, std::unique_ptr<Handle> handle)
    : path_(std::move(path)), handle_(std::move(handle)), block_(static_cast<std::size_t>(kBlockFrames) * 2), grewAt_(juce::Time::getMillisecondCounter()) {
  std::array<char, kHeaderBytes> header{};
  if (handle_->read(0, header.data(), kHeaderBytes) != kHeaderBytes || std::memcmp(header.data(), "RIFF", 4) != 0) return;
  sampleRate_ = juce::ByteOrder::littleEndianInt(header.data() + 24);
  look();
}

GrowingFile::~GrowingFile() = default;

void GrowingFile::look() {
  if (complete_) return;
  std::error_code ec;
  const bool there = std::filesystem::exists(path_, ec);  // before the header is read: it is written first
  const std::int64_t before = frames_;
  frames_ = std::max(frames_, (handle_->size() - kHeaderBytes) / kFrameBytes);
  std::array<char, 4> length{};
  const bool named = handle_->read(kHeaderBytes - 4, length.data(), 4) == 4 && juce::ByteOrder::littleEndianInt(length.data()) != 0;
  const juce::uint32 now = juce::Time::getMillisecondCounter();
  if (frames_ != before) grewAt_ = now;
  complete_ = named || !there || now - grewAt_ > kGivenUpAfterMs;
  if (complete_) frames_ = std::max(frames_, (handle_->size() - kHeaderBytes) / kFrameBytes);
}

int GrowingFile::read(std::int64_t frame, int count) {
  count = static_cast<int>(std::clamp<std::int64_t>(frames_ - frame, 0, std::min(count, kBlockFrames)));
  if (frame < 0 || count == 0) return 0;
  return static_cast<int>(handle_->read(kHeaderBytes + frame * kFrameBytes, block_.get(), count * kFrameBytes) / kFrameBytes);
}

float GrowingFile::peak(std::int64_t from, std::int64_t to) {
  float most = 0;
  while (from < to) {
    const int got = read(from, static_cast<int>(std::min<std::int64_t>(to - from, kBlockFrames)));
    if (got == 0) break;
    for (int i = 0; i < got * 2; ++i)
      if (std::isfinite(block_[i])) most = std::max(most, std::abs(block_[i]));
    from += got;
  }
  return most;
}

void GrowingFile::getNextAudioBlock(const juce::AudioSourceChannelInfo& info) {
  info.clearActiveBufferRegion();
  for (int done = static_cast<int>(std::clamp<std::int64_t>(-position_, 0, info.numSamples)); done < info.numSamples;) {
    const int got = read(position_ + done, info.numSamples - done);
    if (got == 0) break;
    for (int channel = 0; channel < std::min(2, info.buffer->getNumChannels()); ++channel) {
      float* to = info.buffer->getWritePointer(channel, info.startSample + done);
      for (int i = 0; i < got; ++i) to[i] = std::isfinite(block_[i * 2 + channel]) ? block_[i * 2 + channel] : 0.0f;
    }
    done += got;
  }
  position_ += info.numSamples;
}

}  // namespace maxdaw::ui
