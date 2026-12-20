#include <array>
#include <cmath>
#include <optional>

#include <juce_audio_formats/juce_audio_formats.h>

#include "core/commands/CommandError.h"
#include "core/util/Files.h"
#include "engine/devices/BuiltinDevice.h"
#include "engine/devices/Devices.h"
#include "engine/devices/DspUtil.h"

// builtin:sampler — plays one audio file across the keyboard (pitched relative to
// the root note), or a folder of files whose names carry their note ("C3.wav",
// "Piano F#2.flac", "kick_36.wav"); a key then plays the nearest sample.
//
// The samples are loaded into memory on the message thread and handed to the
// audio thread behind a spin lock that the audio thread only ever tries.

namespace maxdaw::devices {

namespace {

constexpr int kVoices = 24;
constexpr double kMaxSeconds = 600.0;

struct Zone {
  int rootNote = 60;
  double sampleRate = 48000.0;
  juce::AudioBuffer<float> audio;  // 1 or 2 channels
  std::string file;
};

struct SampleSet {
  std::vector<Zone> zones;  // sorted by root note
};

// "C3", "F#2", "Bb-1" or a MIDI number at a word boundary of the file name.
std::optional<int> noteFromName(const juce::String& stem) {
  std::optional<int> found;
  const auto isBoundary = [&](int index) {
    if (index < 0 || index >= stem.length()) return true;
    return !juce::CharacterFunctions::isLetterOrDigit(stem[index]);
  };
  for (int i = 0; i < stem.length(); ++i) {
    if (!isBoundary(i - 1)) continue;
    const juce::juce_wchar letter = juce::CharacterFunctions::toUpperCase(stem[i]);
    if (letter >= 'A' && letter <= 'G') {
      static const int semitones[] = {9, 11, 0, 2, 4, 5, 7};
      int value = semitones[letter - 'A'];
      int j = i + 1;
      if (j < stem.length() && stem[j] == '#') { ++value; ++j; }
      else if (j < stem.length() && stem[j] == 'b' && j + 1 < stem.length() &&
               (juce::CharacterFunctions::isDigit(stem[j + 1]) || stem[j + 1] == '-')) { --value; ++j; }
      int sign = 1;
      if (j < stem.length() && stem[j] == '-') { sign = -1; ++j; }
      if (j < stem.length() && juce::CharacterFunctions::isDigit(stem[j]) && isBoundary(j + 1)) {
        const int octave = sign * static_cast<int>(stem[j] - '0');
        const int note = (octave + 1) * 12 + value;  // C4 = 60
        if (note >= 0 && note <= 127) found = note;
      }
    }
  }
  if (found) return found;
  for (int i = 0; i < stem.length(); ++i) {
    if (!isBoundary(i - 1) || !juce::CharacterFunctions::isDigit(stem[i])) continue;
    int j = i;
    int value = 0;
    while (j < stem.length() && juce::CharacterFunctions::isDigit(stem[j]) && j - i < 4) value = value * 10 + static_cast<int>(stem[j++] - '0');
    if (isBoundary(j) && value >= 0 && value <= 127) found = value;
  }
  return found;
}

Zone loadZone(juce::AudioFormatManager& formats, const juce::File& file) {
  const std::string path = file.getFullPathName().toStdString();
  if (!file.existsAsFile()) throw CommandError(errc::notFound, "No audio file at " + path);
  std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
  if (reader == nullptr)
    throw CommandError(errc::invalid, "Cannot read " + path + " as audio", "Use a WAV, AIFF, FLAC, OGG or MP3 file.");
  const auto maxLength = static_cast<juce::int64>(kMaxSeconds * reader->sampleRate);
  const int length = static_cast<int>(std::min(reader->lengthInSamples, maxLength));
  Zone zone;
  zone.sampleRate = reader->sampleRate;
  zone.file = path;
  zone.audio.setSize(std::min(2, static_cast<int>(reader->numChannels)), length + 1);  // +1: guard for interpolation
  zone.audio.clear();
  reader->read(&zone.audio, 0, length, 0, true, true);
  return zone;
}

struct Voice {
  bool active = false;
  bool held = false;
  int note = 60;
  int zone = 0;
  double position = 0.0;
  double step = 1.0;
  float velocity = 1.0f;
  std::uint64_t age = 0;
  dsp::Envelope amp;
};

class SamplerDevice final : public BuiltinDevice {
 public:
  SamplerDevice() : BuiltinDevice("sampler", "MaxDaw Sampler", true) {
    root_ = addFloat("rootNote", "Root note", 0, 127, 60, "", 0, 1);
    tune_ = addFloat("tune", "Tune", -24, 24, 0, "st");
    attack_ = addFloat("attack", "Attack", 0.0f, 5, 0.002f, "s", 0.3f);
    decay_ = addFloat("decay", "Decay", 0.005f, 10, 0.3f, "s", 0.6f);
    sustain_ = addFloat("sustain", "Sustain", 0, 1, 1);
    release_ = addFloat("release", "Release", 0.005f, 10, 0.2f, "s", 0.6f);
    velocity_ = addFloat("velocity", "Velocity sensitivity", 0, 1, 0.8f);
    oneShot_ = addBool("oneShot", "One shot (ignore note off)", false);
    gain_ = addFloat("gain", "Output gain", -40, 24, 0, "dB");
    formats_.registerBasicFormats();
  }

  std::vector<std::string> propertyNames() const override { return {"file", "folder"}; }

  std::string property(std::string_view name) const override {
    if (name == "file") return file_;
    if (name == "folder") return folder_;
    return BuiltinDevice::property(name);
  }

  void setProperty(std::string_view name, const std::string& value) override {
    if (name == "file") {
      loadFile(value);
    } else if (name == "folder") {
      loadFolder(value);
    } else {
      BuiltinDevice::setProperty(name, value);
    }
  }

  double getTailLengthSeconds() const override { return static_cast<double>(release_->get()); }

  void prepareToPlay(double sampleRate, int) override {
    sampleRate_ = sampleRate;
    reset();
  }

  void reset() override {
    for (auto& voice : voices_) {
      voice = Voice{};
      voice.amp.setSampleRate(sampleRate_);
    }
    pedal_ = false;
    counter_ = 0;
  }

  void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override {
    juce::ScopedNoDenormals noDenormals;
    const int numSamples = buffer.getNumSamples();
    buffer.clear();
    if (buffer.getNumChannels() < 1 || numSamples == 0) return;
    // The message thread holds the lock only while it swaps a pointer.
    const juce::SpinLock::ScopedTryLockType lock(samplesLock_);
    if (!lock.isLocked() || samples_ == nullptr || samples_->zones.empty()) return;
    const SampleSet& set = *samples_;
    if (playing_ != samples_.get()) {
      // Different samples than the voices were started on: their zone indices are stale.
      for (auto& voice : voices_) voice.active = false;
      playing_ = samples_.get();
    }

    float* left = buffer.getWritePointer(0);
    float* right = buffer.getNumChannels() > 1 ? buffer.getWritePointer(1) : nullptr;
    int position = 0;
    for (const auto metadata : midi) {
      const int at = juce::jlimit(0, numSamples, metadata.samplePosition);
      if (at > position) render(set, left, right, position, at - position);
      position = at;
      handleMidi(set, metadata.getMessage());
    }
    if (numSamples > position) render(set, left, right, position, numSamples - position);
  }

 protected:
  json extraState() const override { return json{{"file", file_}, {"folder", folder_}}; }

  void restoreExtraState(const json& state) override {
    const std::string file = state.value("file", std::string());
    const std::string folder = state.value("folder", std::string());
    // A missing sample must not make the project unloadable: the device stays silent
    // and keeps the path, so saving again does not lose it.
    try {
      if (!folder.empty())
        loadFolder(folder);
      else if (!file.empty())
        loadFile(file);
      else
        install(nullptr, {}, {});
    } catch (const CommandError&) {
      install(nullptr, file, folder);
    }
  }

 private:
  void install(std::shared_ptr<const SampleSet> set, std::string file, std::string folder) {
    {
      const juce::SpinLock::ScopedLockType lock(samplesLock_);
      samples_.swap(set);
    }
    file_ = std::move(file);
    folder_ = std::move(folder);
  }

  void loadFile(const std::string& path) {
    if (path.empty()) {
      install(nullptr, {}, {});
      return;
    }
    auto set = std::make_shared<SampleSet>();
    set->zones.push_back(loadZone(formats_, juce::File(juce::String::fromUTF8(path.c_str()))));
    set->zones.front().rootNote = -1;  // follows the rootNote parameter
    install(std::move(set), path, {});
  }

  void loadFolder(const std::string& path) {
    const juce::File folder(juce::String::fromUTF8(path.c_str()));
    if (!folder.isDirectory()) throw CommandError(errc::notFound, "No folder at " + path);
    auto set = std::make_shared<SampleSet>();
    auto files = folder.findChildFiles(juce::File::findFiles, false, formats_.getWildcardForAllFormats());
    files.sort();
    for (const auto& file : files) {
      const auto note = noteFromName(file.getFileNameWithoutExtension());
      if (!note) continue;
      Zone zone = loadZone(formats_, file);
      zone.rootNote = *note;
      set->zones.push_back(std::move(zone));
    }
    if (set->zones.empty())
      throw CommandError(errc::invalid, "No audio file in " + path + " has a note in its name",
                         "Name the files by note, e.g. C3.wav, F#2.wav or 60.wav.");
    std::stable_sort(set->zones.begin(), set->zones.end(), [](const Zone& a, const Zone& b) { return a.rootNote < b.rootNote; });
    install(std::move(set), {}, path);
  }

  void handleMidi(const SampleSet& set, const juce::MidiMessage& message) {
    if (message.isNoteOn()) {
      noteOn(set, message.getNoteNumber(), message.getFloatVelocity());
    } else if (message.isNoteOff()) {
      if (oneShot_->get()) return;
      for (auto& voice : voices_) {
        if (!voice.active || !voice.held || voice.note != message.getNoteNumber()) continue;
        voice.held = false;
        if (!pedal_) voice.amp.noteOff();
      }
    } else if (message.isSustainPedalOn()) {
      pedal_ = true;
    } else if (message.isSustainPedalOff()) {
      pedal_ = false;
      for (auto& voice : voices_)
        if (voice.active && !voice.held) voice.amp.noteOff();
    } else if (message.isAllNotesOff() || message.isAllSoundOff()) {
      for (auto& voice : voices_) {
        if (message.isAllSoundOff())
          voice.active = false;
        else if (voice.active)
          voice.amp.noteOff();
      }
    }
  }

  void noteOn(const SampleSet& set, int note, float velocity) {
    const int paramRoot = static_cast<int>(std::round(root_->get()));
    int best = 0;
    int bestDistance = 1000;
    for (int i = 0; i < static_cast<int>(set.zones.size()); ++i) {
      const int root = set.zones[static_cast<std::size_t>(i)].rootNote;
      const int distance = std::abs(note - (root < 0 ? paramRoot : root));
      if (distance < bestDistance) {
        bestDistance = distance;
        best = i;
      }
    }
    const Zone& zone = set.zones[static_cast<std::size_t>(best)];
    const int root = zone.rootNote < 0 ? paramRoot : zone.rootNote;

    Voice* target = nullptr;
    for (auto& voice : voices_) {
      if (!voice.active) {
        target = &voice;
        break;
      }
      if (target == nullptr || voice.age < target->age) target = &voice;
    }
    Voice& voice = *target;
    voice.active = true;
    voice.held = true;
    voice.note = note;
    voice.zone = best;
    voice.position = 0.0;
    voice.step = std::pow(2.0, (static_cast<double>(note - root) + static_cast<double>(tune_->get())) / 12.0) *
                 zone.sampleRate / sampleRate_;
    const float sensitivity = velocity_->get();
    voice.velocity = 1.0f - sensitivity + sensitivity * velocity;
    voice.age = ++counter_;
    voice.amp.kill();
    voice.amp.set(attack_->get(), decay_->get(), sustain_->get(), release_->get());
    voice.amp.noteOn();
  }

  void render(const SampleSet& set, float* left, float* right, int start, int count) {
    const float gain = dsp::dbToGain(gain_->get());
    for (auto& voice : voices_) {
      if (!voice.active) continue;
      const Zone& zone = set.zones[static_cast<std::size_t>(voice.zone)];
      const int length = zone.audio.getNumSamples() - 1;
      const float* sourceL = zone.audio.getReadPointer(0);
      const float* sourceR = zone.audio.getNumChannels() > 1 ? zone.audio.getReadPointer(1) : sourceL;
      for (int i = 0; i < count; ++i) {
        const int index = static_cast<int>(voice.position);
        if (index >= length) {
          voice.active = false;
          break;
        }
        const float level = voice.amp.next() * voice.velocity * gain;
        if (!voice.amp.active()) {
          voice.active = false;
          break;
        }
        const float fraction = static_cast<float>(voice.position - static_cast<double>(index));
        left[start + i] += (sourceL[index] + (sourceL[index + 1] - sourceL[index]) * fraction) * level;
        if (right != nullptr) right[start + i] += (sourceR[index] + (sourceR[index + 1] - sourceR[index]) * fraction) * level;
        voice.position += voice.step;
      }
    }
  }

  juce::AudioParameterFloat *root_, *tune_, *attack_, *decay_, *sustain_, *release_, *velocity_, *gain_;
  juce::AudioParameterBool* oneShot_;

  juce::AudioFormatManager formats_;
  juce::SpinLock samplesLock_;
  std::shared_ptr<const SampleSet> samples_;
  const SampleSet* playing_ = nullptr;  // audio thread only
  std::string file_, folder_;           // message thread only

  double sampleRate_ = 48000.0;
  std::array<Voice, kVoices> voices_;
  bool pedal_ = false;
  std::uint64_t counter_ = 0;
};

}  // namespace

std::unique_ptr<BuiltinDevice> createSamplerDevice() { return std::make_unique<SamplerDevice>(); }

}  // namespace maxdaw::devices
