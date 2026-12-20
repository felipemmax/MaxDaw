#include "core/midi/MidiFile.h"

#include <algorithm>
#include <cmath>
#include <deque>
#include <limits>
#include <map>

#include <juce_audio_basics/juce_audio_basics.h>

#include "core/commands/CommandError.h"
#include "core/model/TempoMap.h"
#include "core/model/Validation.h"
#include "core/notation/Notation.h"
#include "core/util/Files.h"

namespace maxdaw::midifile {

namespace {

constexpr int kDrumChannel = 10;

bool isPowerOfTwo(int n) { return n > 0 && (n & (n - 1)) == 0; }

int extraInt(const json& extra, const char* key, int fallback) {
  if (!extra.is_object()) return fallback;
  const auto it = extra.find(key);
  return it != extra.end() && it->is_number_integer() ? it->get<int>() : fallback;
}

// Keeps the last point of each beat, in order, and makes sure one sits at beat 0.
template <typename Point>
void normalisePoints(std::vector<Point>& points, const Point& fallback) {
  std::stable_sort(points.begin(), points.end(), [](const Point& a, const Point& b) { return a.beat < b.beat; });
  std::vector<Point> unique;
  for (const auto& point : points) {
    if (!unique.empty() && std::fabs(unique.back().beat - point.beat) < 1e-9) unique.back() = point;
    else unique.push_back(point);
  }
  if (unique.empty() || unique.front().beat > 1e-9) unique.insert(unique.begin(), fallback);
  unique.front().beat = 0;
  points = std::move(unique);
}

struct TimedMessage {
  long long tick = 0;
  int order = 0;  // at the same tick: note-offs, then everything else, then note-ons
  juce::MidiMessage message;
};

void addSorted(juce::MidiMessageSequence& sequence, std::vector<TimedMessage>& messages) {
  std::stable_sort(messages.begin(), messages.end(), [](const TimedMessage& a, const TimedMessage& b) {
    if (a.tick != b.tick) return a.tick < b.tick;
    return a.order < b.order;
  });
  for (auto& entry : messages) {
    entry.message.setTimeStamp(static_cast<double>(entry.tick));
    sequence.addEvent(entry.message);
  }
}

long long toTicks(double beats) { return std::llround(beats * kTicksPerQuarter); }

}  // namespace

Imported read(const std::vector<std::uint8_t>& bytes) {
  juce::MemoryInputStream stream(bytes.data(), bytes.size(), false);
  juce::MidiFile file;
  int format = 1;
  if (bytes.size() < 14 || !file.readFrom(stream, true, &format))
    throw CommandError(errc::invalid, "Not a Standard MIDI File",
                       "Expected a .mid/.midi file (it starts with the bytes 'MThd').");

  const short timeFormat = file.getTimeFormat();
  // Ticks per quarter note, or for SMPTE time the ticks in half a second (a beat at
  // 120 bpm, the tempo such files imply).
  double ticksPerBeat = 480;
  if (timeFormat > 0) {
    ticksPerBeat = timeFormat;
  } else {
    const int framesPerSecond = -(timeFormat >> 8);
    const int ticksPerFrame = timeFormat & 0xff;
    ticksPerBeat = std::max(1, framesPerSecond * ticksPerFrame) / 2.0;
  }
  const auto toBeat = [&](double tick) { return notation::snapBeat(std::max(0.0, tick) / ticksPerBeat); };

  Imported result;
  result.format = format;
  double lastTick = 0;

  for (int t = 0; t < file.getNumTracks(); ++t) {
    const juce::MidiMessageSequence* sequence = file.getTrack(t);
    if (sequence == nullptr) continue;

    std::string trackName;
    std::map<int, ImportedTrack> byChannel;
    struct Open {
      double beat;
      int velocity;
    };
    std::map<std::pair<int, int>, std::deque<Open>> open;  // (channel, pitch) -> sounding notes
    double trackEndTick = 0;

    for (int i = 0; i < sequence->getNumEvents(); ++i) {
      const juce::MidiMessage& message = sequence->getEventPointer(i)->message;
      const double tick = message.getTimeStamp();
      trackEndTick = std::max(trackEndTick, tick);
      const double beat = toBeat(tick);

      if (message.isTrackNameEvent()) {
        if (trackName.empty()) trackName = message.getTextFromTextMetaEvent().trim().toStdString();
      } else if (message.isTempoMetaEvent()) {
        const double secondsPerQuarter = message.getTempoSecondsPerQuarterNote();
        if (secondsPerQuarter > 0) {
          // A file stores whole microseconds per beat, so 90 bpm reads back as 89.99996.
          // Three decimals is finer than that step for every tempo and gives the
          // number that was meant.
          const double bpm = std::round(60.0 / secondsPerQuarter * 1000.0) / 1000.0;
          result.tempo.push_back(TempoPoint{beat, std::clamp(bpm, limits::minBpm, limits::maxBpm)});
          result.hasTempo = true;
        }
      } else if (message.isTimeSignatureMetaEvent()) {
        int numerator = 4, denominator = 4;
        message.getTimeSignatureInfo(numerator, denominator);
        if (numerator >= 1 && numerator <= limits::maxTimeSigNum && isPowerOfTwo(denominator) &&
            denominator <= limits::maxTimeSigDen) {
          result.timeSig.push_back(TimeSigPoint{beat, numerator, denominator});
          result.hasTimeSig = true;
        }
      } else if (message.getChannel() > 0) {
        const int channel = message.getChannel();
        ImportedTrack& track = byChannel[channel];
        track.channel = channel;
        if (message.isNoteOn()) {
          open[{channel, message.getNoteNumber()}].push_back(Open{beat, std::clamp<int>(message.getVelocity(), 1, 127)});
        } else if (message.isNoteOff()) {
          auto& sounding = open[{channel, message.getNoteNumber()}];
          if (!sounding.empty()) {
            const Open started = sounding.front();
            sounding.pop_front();
            const double length = beat - started.beat;
            track.notes.push_back(
                Note{started.beat, length > 1e-9 ? length : 1.0 / ticksPerBeat, message.getNoteNumber(), started.velocity});
          }
        } else if (message.isController()) {
          track.cc.push_back(CcEvent{beat, message.getControllerNumber(), message.getControllerValue()});
        } else if (message.isPitchWheel()) {
          track.bend.push_back(BendEvent{beat, message.getPitchWheelValue() - 8192});
        } else if (message.isProgramChange()) {
          if (track.program < 0) track.program = message.getProgramChangeNumber();
        }
      }
    }
    lastTick = std::max(lastTick, trackEndTick);

    // A note the file never switches off ends with its track.
    const double trackEnd = toBeat(trackEndTick);
    for (auto& [key, sounding] : open)
      for (const Open& started : sounding)
        byChannel[key.first].notes.push_back(
            Note{started.beat, std::max(trackEnd - started.beat, 1.0 / ticksPerBeat), key.second, started.velocity});

    std::size_t withEvents = 0;
    for (const auto& [channel, track] : byChannel)
      if (!track.notes.empty() || !track.cc.empty() || !track.bend.empty()) ++withEvents;
    for (auto& [channel, track] : byChannel) {
      if (track.notes.empty() && track.cc.empty() && track.bend.empty()) continue;
      track.drums = channel == kDrumChannel;
      if (withEvents > 1 || trackName.empty()) {
        const std::string suffix = track.drums ? "Drums" : "Channel " + std::to_string(channel);
        track.name = trackName.empty() ? suffix : trackName + " (" + suffix + ")";
      } else {
        track.name = trackName;
      }
      std::stable_sort(track.notes.begin(), track.notes.end(), [](const Note& a, const Note& b) {
        if (a.start != b.start) return a.start < b.start;
        return a.pitch < b.pitch;
      });
      result.tracks.push_back(std::move(track));
    }
  }

  normalisePoints(result.tempo, TempoPoint{0, 120});
  normalisePoints(result.timeSig, TimeSigPoint{0, 4, 4});
  result.lengthBeats = toBeat(lastTick);
  return result;
}

Imported readFile(const std::filesystem::path& path) { return read(files::readBytes(path)); }

std::vector<std::uint8_t> write(const Project& project, const ExportOptions& options, ExportSummary* summary) {
  const double rangeStart = options.range ? options.range->first : 0.0;
  const double rangeEnd = options.range ? options.range->second : std::numeric_limits<double>::infinity();
  if (options.range && !(rangeEnd > rangeStart && rangeStart >= 0))
    throw CommandError(errc::invalid, "midi.export: the range is empty",
                       "range is [start, end] in project beats with start < end.");

  std::vector<const Track*> tracks;
  if (options.tracks.empty()) {
    for (const auto& track : project.tracks)
      if (std::any_of(track.clips.begin(), track.clips.end(), [](const Clip& clip) { return clip.type == ClipType::Midi; }))
        tracks.push_back(&track);
  } else {
    for (const auto& id : options.tracks) tracks.push_back(&project.requireTrack(id));
  }

  // Length of the file: the range, or up to the end of the last exported clip.
  double end = 0;
  for (const Track* track : tracks)
    for (const auto& clip : track->clips)
      if (clip.type == ClipType::Midi) end = std::max(end, clip.end());
  end = options.range ? rangeEnd : end;
  const long long endTick = toTicks(std::max(0.0, end - rangeStart));

  juce::MidiFile file;
  file.setTicksPerQuarterNote(kTicksPerQuarter);

  {
    std::vector<TimedMessage> messages;
    messages.push_back({0, 1, juce::MidiMessage::textMetaEvent(3, juce::String::fromUTF8(project.name.c_str()))});
    // The tempo and signature in force at the range start open the file.
    const auto addTempo = [&](double beat, double bpm) {
      messages.push_back({toTicks(beat), 1, juce::MidiMessage::tempoMetaEvent(static_cast<int>(std::lround(60.0e6 / bpm)))});
    };
    addTempo(0, bpmAt(project, rangeStart));
    for (const auto& point : project.tempo)
      if (point.beat > rangeStart + 1e-9 && point.beat < rangeEnd) addTempo(point.beat - rangeStart, point.bpm);
    const TimeSig first = timeSigAt(project, rangeStart);
    messages.push_back({0, 1, juce::MidiMessage::timeSignatureMetaEvent(first.num, first.den)});
    for (const auto& point : project.timeSig)
      if (point.beat > rangeStart + 1e-9 && point.beat < rangeEnd)
        messages.push_back({toTicks(point.beat - rangeStart), 1, juce::MidiMessage::timeSignatureMetaEvent(point.num, point.den)});
    for (const auto& marker : project.markers)
      if (marker.beat >= rangeStart - 1e-9 && marker.beat < rangeEnd)
        messages.push_back({toTicks(marker.beat - rangeStart), 1,
                            juce::MidiMessage::textMetaEvent(6, juce::String::fromUTF8(marker.name.c_str()))});
    messages.push_back({endTick, 3, juce::MidiMessage::endOfTrack()});
    juce::MidiMessageSequence conductor;
    addSorted(conductor, messages);
    file.addTrack(conductor);
  }

  int noteCount = 0;
  for (const Track* track : tracks) {
    int channel = extraInt(track->extra, kExtraChannel, 1);
    if (channel < 1 || channel > 16) channel = 1;
    std::vector<TimedMessage> messages;
    messages.push_back({0, 1, juce::MidiMessage::textMetaEvent(3, juce::String::fromUTF8(track->name.c_str()))});
    if (const int program = extraInt(track->extra, kExtraProgram, -1); program >= 0 && program <= 127)
      messages.push_back({0, 1, juce::MidiMessage::programChange(channel, program)});

    for (const auto& clip : track->clips) {
      if (clip.type != ClipType::Midi) continue;
      const auto inWindow = [&](double clipBeat) {
        const double beat = clip.start + clipBeat;
        return clipBeat < clip.length - 1e-9 && beat >= rangeStart - 1e-9 && beat < rangeEnd - 1e-9;
      };
      for (const auto& note : clip.notes) {
        if (!inWindow(note.start)) continue;
        const double start = clip.start + note.start;
        const double stop = std::min({start + note.length, clip.end(), rangeEnd});
        const long long onTick = toTicks(start - rangeStart);
        const long long offTick = std::max(onTick + 1, toTicks(stop - rangeStart));
        messages.push_back({onTick, 2, juce::MidiMessage::noteOn(channel, note.pitch, static_cast<juce::uint8>(note.velocity))});
        messages.push_back({offTick, 0, juce::MidiMessage::noteOff(channel, note.pitch)});
        ++noteCount;
      }
      for (const auto& event : clip.cc)
        if (inWindow(event.beat))
          messages.push_back({toTicks(clip.start + event.beat - rangeStart), 1,
                              juce::MidiMessage::controllerEvent(channel, event.controller, event.value)});
      for (const auto& event : clip.bend)
        if (inWindow(event.beat))
          messages.push_back({toTicks(clip.start + event.beat - rangeStart), 1,
                              juce::MidiMessage::pitchWheel(channel, event.value + 8192)});
    }
    long long last = endTick;
    for (const auto& entry : messages) last = std::max(last, entry.tick);
    messages.push_back({last, 3, juce::MidiMessage::endOfTrack()});
    juce::MidiMessageSequence sequence;
    addSorted(sequence, messages);
    file.addTrack(sequence);
  }

  juce::MemoryOutputStream out;
  if (!file.writeTo(out, 1))
    throw CommandError(errc::io, "midi.export: could not encode the MIDI file", "");
  if (summary != nullptr) {
    summary->tracks = static_cast<int>(tracks.size());
    summary->notes = noteCount;
    summary->lengthBeats = std::max(0.0, end - rangeStart);
  }
  const auto* data = static_cast<const std::uint8_t*>(out.getData());
  return std::vector<std::uint8_t>(data, data + out.getDataSize());
}

}  // namespace maxdaw::midifile
