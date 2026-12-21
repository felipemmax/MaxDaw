#include "core/model/Comments.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <ctime>
#include <vector>

#include "core/commands/CommandError.h"
#include "core/model/TempoMap.h"
#include "core/music/Theory.h"
#include "core/util/Text.h"

namespace maxdaw::comments {

namespace {

constexpr double kEps = 1e-6;
constexpr const char* kSeparator = " · ";

bool onBarLine(const Project& project, double beat) {
  const BarPosition position = beatToBarPosition(project, beat);
  return std::fabs(position.beat - 1.0) < kEps;
}

// "vst3:Kontakt 7" -> "Kontakt 7"
std::string pluginDisplayName(const std::string& plugin) {
  const auto colon = plugin.find(':');
  std::string name = colon == std::string::npos ? plugin : plugin.substr(colon + 1);
  const auto hash = name.find('#');
  if (hash != std::string::npos && hash > 0) name.resize(hash);
  return name;
}

std::string pitchText(int pitch) { return music::noteName(pitch); }

[[noreturn]] void badPosition(const std::string& message, const char* hint) {
  throw CommandError(errc::invalid, message, hint);
}

int parsePositiveInt(std::string_view text, const std::string& what, const char* hint) {
  if (text.empty() || text.size() > 6) badPosition(what + ": '" + std::string(text) + "' is not a bar number", hint);
  int value = 0;
  for (const char c : text) {
    if (c < '0' || c > '9') badPosition(what + ": '" + std::string(text) + "' is not a bar number", hint);
    value = value * 10 + (c - '0');
  }
  if (value < 1) badPosition(what + ": bars are numbered from 1", hint);
  return value;
}

}  // namespace

bool isValidKind(std::string_view kind) { return kind == kHuman || kind == kAgent; }
bool isValidAssignee(std::string_view assignee) { return assignee == kHuman || assignee == kAgent || assignee == kAny; }
bool isValidStatus(std::string_view status) {
  return status == commentStatus::open || status == commentStatus::done || status == commentStatus::wontdo;
}

bool isOrphaned(const Project& project, const Comment& comment) {
  const CommentAnchor& anchor = comment.anchor;
  if (!anchor.track.empty() && anchor.track != kMasterId && project.findTrack(anchor.track) == nullptr) return true;
  if (!anchor.clip.empty() && !project.findClip(anchor.clip)) return true;
  if (!anchor.slot.empty() && !project.findSlot(anchor.slot)) return true;
  return false;
}

Span absoluteSpan(const Project& project, const Comment& comment) {
  const CommentAnchor& anchor = comment.anchor;
  if (!anchor.start) return {};
  double offset = 0;
  if (!anchor.clip.empty()) {
    const auto ref = project.findClip(anchor.clip);
    if (!ref) return {};
    offset = ref.clip->start;
  }
  Span span;
  span.start = *anchor.start + offset;
  if (anchor.end) span.end = *anchor.end + offset;
  return span;
}

std::optional<std::pair<double, double>> extent(const Project& project, const Comment& comment) {
  const Span span = absoluteSpan(project, comment);
  if (span.start) return std::make_pair(*span.start, span.end.value_or(*span.start));
  if (!comment.anchor.clip.empty() && !comment.anchor.start) {
    if (const auto ref = project.findClip(comment.anchor.clip)) return std::make_pair(ref.clip->start, ref.clip->end());
  }
  return std::nullopt;
}

bool overlaps(const Project& project, const Comment& comment, double from, double to) {
  const auto range = extent(project, comment);
  if (!range) return true;
  if (range->second <= range->first) return range->first >= from - kEps && range->first < to - kEps;
  return range->first < to - kEps && range->second > from + kEps;
}

bool covers(const Project& project, const Comment& comment, double beat) {
  const auto range = extent(project, comment);
  if (!range) return true;
  if (range->second <= range->first) return std::fabs(range->first - beat) < kEps;
  return range->first <= beat + kEps && beat < range->second - kEps;
}

std::string barBeatText(const Project& project, double beat) {
  const BarPosition position = beatToBarPosition(project, beat);
  double whole = std::floor(position.beat + kEps);
  long long hundredths = std::llround((position.beat - whole) * 100.0);
  if (hundredths >= 100) {
    whole += 1;
    hundredths = 0;
  }
  std::string out = std::to_string(position.bar) + "." + std::to_string(static_cast<long long>(whole));
  if (hundredths > 0) {
    out += ".";
    if (hundredths < 10) out += "0";
    out += std::to_string(hundredths);
  }
  return out;
}

std::string positionText(const Project& project, double start, std::optional<double> end) {
  // A point always shows its beat ("bar 6.1"), so it never reads like all of bar 6.
  if (!end || *end <= start + kEps) return "bar " + barBeatText(project, start);
  if (onBarLine(project, start) && onBarLine(project, *end)) {
    const int first = beatToBarPosition(project, start).bar;
    const int last = beatToBarPosition(project, *end - kEps * 10).bar;
    return first == last ? "bar " + std::to_string(first) : "bars " + std::to_string(first) + "-" + std::to_string(last);
  }
  return "bars " + barBeatText(project, start) + "-" + barBeatText(project, *end);
}

std::string makeLabel(const Project& project, const Comment& comment) {
  const CommentAnchor& anchor = comment.anchor;
  std::vector<std::string> parts;

  const Track* track = nullptr;
  if (anchor.track == kMasterId) {
    parts.push_back("Master");
  } else if (!anchor.track.empty()) {
    track = project.findTrack(anchor.track);
    parts.push_back(track != nullptr ? track->name + " (" + track->id + ")" : "track " + anchor.track);
  }
  if (!anchor.clip.empty()) {
    const auto ref = project.findClip(anchor.clip);
    parts.push_back(ref ? "clip " + ref.clip->name + " (" + ref.clip->id + ")" : "clip " + anchor.clip);
  }
  if (!anchor.slot.empty()) {
    const auto ref = project.findSlot(anchor.slot);
    if (ref) {
      std::string slot = std::string(ref.isInstrument ? "" : "fx ") + pluginDisplayName(ref.slot->plugin);
      if (!ref.slot->preset.empty()) slot += " \"" + ref.slot->preset + "\"";
      parts.push_back(slot + " (" + ref.slot->id + ")");
    } else {
      parts.push_back("slot " + anchor.slot);
    }
    if (!anchor.param.empty()) parts.push_back("param " + anchor.param);
  }
  const Span span = absoluteSpan(project, comment);
  if (span.start) parts.push_back(positionText(project, *span.start, span.end));
  if (anchor.pitchLow || anchor.pitchHigh) {
    const int low = anchor.pitchLow.value_or(anchor.pitchHigh.value_or(0));
    const int high = anchor.pitchHigh.value_or(low);
    parts.push_back(low == high ? "note " + pitchText(low) : "notes " + pitchText(low) + "-" + pitchText(high));
  }
  if (parts.empty()) return "project";
  return text::join(parts, kSeparator);
}

std::string localLabel(const Project& project, const Comment& comment) {
  if (comment.anchor.track.empty() || comment.anchor.track == kMasterId) return makeLabel(project, comment);
  Comment local = comment;
  local.anchor.track.clear();
  const std::string label = makeLabel(project, local);
  return label == "project" ? "whole track" : label;
}

bool matchesAssignee(std::string_view assignee, std::string_view wanted) {
  return assignee == wanted || assignee == kAny || wanted == kAny;
}

std::string truncate(std::string_view text, std::size_t maxChars) {
  std::string out;
  std::size_t chars = 0;
  for (std::size_t i = 0; i < text.size();) {
    const auto lead = static_cast<unsigned char>(text[i]);
    const std::size_t length = lead < 0x80 ? 1 : (lead >> 5) == 0x6 ? 2 : (lead >> 4) == 0xE ? 3 : (lead >> 3) == 0x1E ? 4 : 1;
    if (chars == maxChars) {
      while (!out.empty() && out.back() == ' ') out.pop_back();
      return out + "…";
    }
    const char c = text[i];
    if (c == '\n' || c == '\r' || c == '\t') {
      if (out.empty() || out.back() != ' ') out += ' ';
    } else {
      out.append(text.substr(i, std::min(length, text.size() - i)));
    }
    i += length;
    ++chars;
  }
  return out;
}

std::vector<const Comment*> sorted(const Project& project) {
  struct Keyed {
    bool orphaned;
    double start;
    int track;
    long long id;
    const Comment* comment;
  };
  std::vector<Keyed> keyed;
  keyed.reserve(project.comments.size());
  for (const auto& comment : project.comments) {
    const auto range = extent(project, comment);
    const int track = comment.anchor.track.empty()       ? -2
                      : comment.anchor.track == kMasterId ? -1
                                                          : project.trackIndex(comment.anchor.track);
    keyed.push_back({isOrphaned(project, comment), range ? range->first : -1.0, track, idNumber(comment.id), &comment});
  }
  std::stable_sort(keyed.begin(), keyed.end(), [](const Keyed& a, const Keyed& b) {
    if (a.orphaned != b.orphaned) return !a.orphaned;
    if (a.start != b.start) return a.start < b.start;
    if (a.track != b.track) return a.track < b.track;
    return a.id < b.id;
  });
  std::vector<const Comment*> out;
  out.reserve(keyed.size());
  for (const auto& item : keyed) out.push_back(item.comment);
  return out;
}

std::string outlineLine(const Project& project, const Comment& comment, bool local, std::size_t maxTextChars) {
  const bool orphaned = isOrphaned(project, comment);
  const std::string where = orphaned ? comment.label : local ? localLabel(project, comment) : comment.label;
  std::string line = "! " + comment.id + " " + where + " → " + comment.assignee + ": " + truncate(comment.text, maxTextChars);
  line += " (" + comment.authorKind + ":" + comment.author;
  if (!comment.replies.empty())
    line += ", " + std::to_string(comment.replies.size()) + (comment.replies.size() == 1 ? " reply" : " replies");
  if (!comment.tags.empty()) line += ", #" + text::join(comment.tags, " #");
  line += ")";
  // An answered question: the answer is what the asker acts on.
  if (std::find(comment.tags.begin(), comment.tags.end(), kAnsweredTag) != comment.tags.end() && !comment.replies.empty())
    line += " answer (" + comment.replies.back().author + "): " + truncate(comment.replies.back().text, maxTextChars);
  return line;
}

bool sync(Project& project) {
  bool changed = false;
  for (auto& comment : project.comments) {
    CommentAnchor& anchor = comment.anchor;
    if (!anchor.clip.empty()) {
      if (const auto ref = project.findClip(anchor.clip); ref && anchor.track != ref.track->id) {
        anchor.track = ref.track->id;
        changed = true;
      }
    } else if (!anchor.slot.empty()) {
      if (const auto ref = project.findSlot(anchor.slot)) {
        const std::string owner = ref.track != nullptr ? ref.track->id : std::string(kMasterId);
        if (anchor.track != owner) {
          anchor.track = owner;
          changed = true;
        }
      }
    }
    if (isOrphaned(project, comment)) continue;
    std::string label = makeLabel(project, comment);
    if (label != comment.label) {
      comment.label = std::move(label);
      changed = true;
    }
  }
  return changed;
}

std::pair<double, double> barRange(const Project& project, int bar) {
  if (bar < 1)
    throw CommandError(errc::invalid, "bar " + std::to_string(bar) + " does not exist; bars are numbered from 1",
                       "Pass a bar number of 1 or more.");
  return {barToBeat(project, bar), barToBeat(project, bar + 1)};
}

std::pair<double, double> parseBars(const Project& project, std::string_view text) {
  constexpr const char* hint = "Write bars as '5' (all of bar 5) or '5-6' (from the start of bar 5 to the end of bar 6).";
  std::string trimmed;
  for (const char c : text)
    if (c != ' ') trimmed += c;
  const auto dash = trimmed.find('-');
  if (dash == std::string::npos) return barRange(project, parsePositiveInt(trimmed, "bars", hint));
  const int first = parsePositiveInt(std::string_view(trimmed).substr(0, dash), "bars", hint);
  const int last = parsePositiveInt(std::string_view(trimmed).substr(dash + 1), "bars", hint);
  if (last < first) badPosition("bars '" + std::string(text) + "' ends before it starts", hint);
  return {barToBeat(project, first), barToBeat(project, last + 1)};
}

double parseAt(const Project& project, std::string_view text) {
  constexpr const char* hint =
      "Write a position as bar.beat: '5' (start of bar 5), '5.3' (bar 5, beat 3), '5.2.50' (bar 5, halfway through beat 2).";
  std::vector<std::string> fields(1);
  for (const char c : text) {
    if (c == '.')
      fields.emplace_back();
    else if (c != ' ')
      fields.back() += c;
  }
  if (fields.size() > 3) badPosition("at '" + std::string(text) + "' has too many fields", hint);
  const int bar = parsePositiveInt(fields[0], "at", hint);
  double beat = 1;
  if (fields.size() > 1) beat = parsePositiveInt(fields[1], "at (beat)", hint);
  if (fields.size() > 2) {
    const std::string& ticks = fields[2];
    if (ticks.empty() || ticks.size() > 2 || !std::all_of(ticks.begin(), ticks.end(), [](char c) { return c >= '0' && c <= '9'; }))
      badPosition("at '" + std::string(text) + "': the third field is hundredths of a beat (00-99)", hint);
    beat += std::stoi(ticks) / (ticks.size() == 1 ? 10.0 : 100.0);
  }
  const double barStart = barToBeat(project, bar);
  const TimeSig sig = timeSigAt(project, barStart);
  if (beat >= sig.num + 1)
    badPosition("at '" + std::string(text) + "': bar " + std::to_string(bar) + " has " + std::to_string(sig.num) + " beats (" +
                    std::to_string(sig.num) + "/" + std::to_string(sig.den) + ")",
                hint);
  return barPositionToBeat(project, BarPosition{bar, beat});
}

std::string nowUtc() {
  const std::time_t now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
  std::tm utc{};
#if defined(_WIN32)
  gmtime_s(&utc, &now);
#else
  gmtime_r(&now, &utc);
#endif
  char buffer[32];
  std::strftime(buffer, sizeof buffer, "%Y-%m-%dT%H:%M:%SZ", &utc);
  return buffer;
}

long long idNumber(std::string_view id) {
  if (id.size() < 2 || id.size() > 18) return 0;
  long long n = 0;
  for (std::size_t i = 1; i < id.size(); ++i) {
    if (id[i] < '0' || id[i] > '9') return 0;
    n = n * 10 + (id[i] - '0');
  }
  return n;
}

}  // namespace maxdaw::comments
