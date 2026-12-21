#include "core/notation/Notation.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <memory>
#include <numeric>
#include <optional>

#include "core/commands/CommandError.h"
#include "core/model/TempoMap.h"
#include "core/music/Theory.h"
#include "core/util/Text.h"

namespace maxdaw::notation {

namespace {

constexpr double kEps = 1e-9;      // two beats closer than this are the same beat
constexpr double kLineEps = 1e-7;  // tolerance for "is on a bar line"
constexpr std::size_t kMaxNotes = 200000;
constexpr long long kMaxSteps = 2000000;
constexpr int kMaxRepeat = 1000;
constexpr int kMaxGroupDepth = 8;
constexpr std::size_t kMaxWarnings = 8;
constexpr double kMaxBeat = 1.0e7;

const char* const kItemHint =
    "Expected a note (C4, F#3, Bb2), a MIDI number (60), a drum name (kick, snare, hh, ...), a rest (r), "
    "a chord ([C4 E4 G4]), '|', '@beat' or '( ... )*N'.";
const char* const kSuffixHint =
    "After the pitch come ':duration' (w h q e s t, dotted q., triplet e3, or beats like 1.5), '!velocity' "
    "(1-127 or pp..ff), then '~' (do not advance) or '*N' (repeat). Example: C4:q!mf";

bool isSpace(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == ','; }
bool isDelimiter(char c) { return c == '|' || c == '(' || c == ')' || c == '[' || c == ']'; }
bool isDigit(char c) { return c >= '0' && c <= '9'; }
char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

std::optional<double> parseDecimal(std::string_view text) {
  if (text.empty()) return std::nullopt;
  bool digits = false, dot = false;
  for (const char c : text) {
    if (isDigit(c)) digits = true;
    else if (c == '.' && !dot) dot = true;
    else return std::nullopt;
  }
  if (!digits) return std::nullopt;
  std::string buffer(text);
  if (buffer.front() == '.') buffer.insert(buffer.begin(), '0');
  double value = 0;
  const auto result = std::from_chars(buffer.data(), buffer.data() + buffer.size(), value);
  if (result.ec != std::errc() || !std::isfinite(value)) return std::nullopt;
  return value;
}

// "1.5", ".5", "2/3". No sign, no exponent.
std::optional<double> parseNumber(std::string_view text) {
  const auto slash = text.find('/');
  if (slash == std::string_view::npos) return parseDecimal(text);
  const auto numerator = parseDecimal(text.substr(0, slash));
  const auto denominator = parseDecimal(text.substr(slash + 1));
  if (!numerator || !denominator || *denominator <= 0) return std::nullopt;
  return *numerator / *denominator;
}

std::optional<int> parseInteger(std::string_view text, int maxDigits = 7) {
  if (text.empty() || static_cast<int>(text.size()) > maxDigits) return std::nullopt;
  int value = 0;
  for (const char c : text) {
    if (!isDigit(c)) return std::nullopt;
    value = value * 10 + (c - '0');
  }
  return value;
}

// True when `value` is (within kEps) a multiple of 1/10000 or a fraction with a
// denominator up to 960: the values numberText spells without a long decimal tail.
bool isGridNumber(double value, long long* numeratorOut = nullptr, long long* denominatorOut = nullptr) {
  const double rounded = std::round(value * 1.0e4) / 1.0e4;
  if (std::fabs(value - rounded) < kEps) return true;
  for (int denominator = 3; denominator <= 960; ++denominator) {
    const double numerator = std::round(value * denominator);
    if (std::fabs(value - numerator / denominator) < kEps && numerator < 1.0e9) {
      if (numeratorOut != nullptr) *numeratorOut = static_cast<long long>(numerator);
      if (denominatorOut != nullptr) *denominatorOut = denominator;
      return true;
    }
  }
  return false;
}

double letterBeats(char c) {
  switch (lower(c)) {
    case 'w': return 4.0;
    case 'h': return 2.0;
    case 'q': return 1.0;
    case 'e': return 0.5;
    case 's': return 0.25;
    case 't': return 0.125;
    default: return 0.0;
  }
}

// One atom of a duration; `why` says what is wrong when it returns nullopt.
std::optional<double> parseDurationAtom(std::string_view atom, std::string& why) {
  if (atom.empty()) {
    why = "a duration is missing";
    return std::nullopt;
  }
  const double base = letterBeats(atom[0]);
  if (base > 0) {
    double value = base;
    std::size_t i = 1;
    if (i < atom.size() && atom[i] == '3') {
      value = value * 2.0 / 3.0;
      ++i;
    }
    double add = value / 2.0;
    while (i < atom.size() && atom[i] == '.') {
      value += add;
      add /= 2.0;
      ++i;
    }
    if (i != atom.size()) {
      why = "duration '" + std::string(atom) + "' has unexpected '" + std::string(atom.substr(i)) + "'";
      return std::nullopt;
    }
    return value;
  }
  const auto number = parseNumber(atom);
  if (!number) {
    why = "'" + std::string(atom) + "' is not a duration";
    return std::nullopt;
  }
  if (!(*number > 0)) {
    why = "a duration must be greater than 0";
    return std::nullopt;
  }
  if (*number > kMaxBeat) {
    why = "duration " + std::string(atom) + " is too long";
    return std::nullopt;
  }
  return *number;
}

std::optional<double> tryParseDuration(std::string_view text, std::string& why) {
  double total = 0;
  std::size_t begin = 0;
  while (true) {
    const auto plus = text.find('+', begin);
    const auto atom = text.substr(begin, plus == std::string_view::npos ? std::string_view::npos : plus - begin);
    const auto value = parseDurationAtom(atom, why);
    if (!value) return std::nullopt;
    total += *value;
    if (plus == std::string_view::npos) break;
    begin = plus + 1;
  }
  return total;
}

std::optional<int> tryParseVelocity(std::string_view text, std::string& why) {
  static constexpr std::array<std::pair<const char*, int>, 8> dynamics = {
      {{"ppp", 16}, {"pp", 33}, {"p", 49}, {"mp", 64}, {"mf", 80}, {"f", 96}, {"ff", 112}, {"fff", 127}}};
  if (text.empty()) {
    why = "a velocity is missing after '!'";
    return std::nullopt;
  }
  if (isDigit(text[0])) {
    const auto value = parseInteger(text, 4);
    if (!value) {
      why = "velocity '" + std::string(text) + "' is not a whole number";
      return std::nullopt;
    }
    if (*value < 1 || *value > 127) {
      why = "velocity " + std::to_string(*value) + " is outside 1..127";
      return std::nullopt;
    }
    return *value;
  }
  const std::string lowered = text::toLower(text);
  for (const auto& entry : dynamics)
    if (lowered == entry.first) return entry.second;
  why = "unknown velocity '" + std::string(text) + "'";
  return std::nullopt;
}

struct Suffixes {
  std::optional<double> duration;
  std::optional<int> velocity;
  bool hold = false;
  int repeat = 1;
};

class Parser {
 public:
  Parser(std::string_view text, const ParseOptions& options)
      : text_(text), grid_(options.grid), duration_(options.defaultDuration), velocity_(options.defaultVelocity) {}

  ParseResult run() {
    parseSequence(0, 0);
    std::stable_sort(result_.notes.begin(), result_.notes.end(), [](const Note& a, const Note& b) {
      if (a.start != b.start) return a.start < b.start;
      return a.pitch < b.pitch;
    });
    result_.cursor = cursor_;
    result_.end = std::max(result_.end, cursor_);
    return std::move(result_);
  }

 private:
  [[noreturn]] void fail(std::size_t offset, std::string_view token, const std::string& message,
                         const std::string& hint) const {
    // A window of the source around the problem, so the caller can find it without counting.
    const std::size_t begin = offset > 16 ? offset - 16 : 0;
    std::string near(text_.substr(begin, 40));
    for (char& c : near)
      if (c == '\n' || c == '\r' || c == '\t') c = ' ';
    std::string shown(token.substr(0, 32));
    throw CommandError(errc::invalid,
                       "notation: token " + std::to_string(tokenIndex_) + " '" + shown + "' (column " +
                           std::to_string(offset + 1) + "): " + message + ". Near: \"" +
                           (begin > 0 ? "..." : "") + near + (begin + 40 < text_.size() ? "..." : "") + "\"",
                       hint);
  }

  // Counts the work the text expands to: every item, every pass through a group and
  // every *N repeat, so no short text (nested empty groups) can keep the parser busy.
  void step(std::size_t offset, std::string_view token, long long count = 1) {
    steps_ += count;
    if (steps_ > kMaxSteps)
      fail(offset, token, "the repeats expand to more than " + std::to_string(kMaxSteps) + " items",
           "Use smaller repeat counts.");
  }

  void skipSpace() {
    while (pos_ < text_.size() && isSpace(text_[pos_])) ++pos_;
  }

  std::string_view readWord() {
    const std::size_t begin = pos_;
    while (pos_ < text_.size() && !isSpace(text_[pos_]) && !isDelimiter(text_[pos_])) ++pos_;
    return text_.substr(begin, pos_ - begin);
  }

  void advance(double amount, std::size_t offset, std::string_view token) {
    if (cursor_ + amount > kMaxBeat)
      fail(offset, token, "the cursor would pass beat " + numberText(kMaxBeat),
           "A clip's notation reaches at most beat " + numberText(kMaxBeat) + ": use fewer or shorter repeats.");
    cursor_ = snapBeat(cursor_ + amount);
    result_.end = std::max(result_.end, cursor_);
  }

  void addNote(std::size_t offset, std::string_view token, int pitch, double length, int velocity) {
    if (result_.notes.size() >= kMaxNotes)
      fail(offset, token, "more than " + std::to_string(kMaxNotes) + " notes", "Write the clip in several parts.");
    result_.notes.push_back(Note{cursor_, length, pitch, velocity});
    result_.end = std::max(result_.end, cursor_ + length);
  }

  // Parses the sequence from pos_ until the end of the text (depth 0) or the ')'
  // closing the group opened at `openOffset`.
  void parseSequence(int depth, std::size_t openOffset) {
    while (true) {
      skipSpace();
      if (pos_ >= text_.size()) {
        if (depth > 0) {
          tokenIndex_ = groupToken_;
          fail(openOffset, "(", "this group is never closed", "Add the matching ')' (optionally followed by *N).");
        }
        return;
      }
      const std::size_t offset = pos_;
      const char c = text_[pos_];
      ++tokenIndex_;
      if (c == ')') {
        if (depth == 0) fail(offset, ")", "')' without a matching '('", "Remove it, or open the group with '('.");
        ++pos_;
        return;
      }
      if (c == '|') {
        ++pos_;
        step(offset, "|");
        barLine(offset);
      } else if (c == '(') {
        ++pos_;
        group(depth, offset);
      } else if (c == '[') {
        chord(offset);
      } else if (c == ']') {
        fail(offset, "]", "']' without a matching '['", "A chord is written [C4 E4 G4]:h.");
      } else if (c == '@') {
        const std::string_view word = readWord();
        step(offset, word);
        moveCursor(offset, word);
      } else {
        const std::string_view word = readWord();
        step(offset, word);
        noteOrRest(offset, word);
      }
    }
  }

  void group(int depth, std::size_t openOffset) {
    if (depth >= kMaxGroupDepth)
      fail(openOffset, "(", "groups are nested more than " + std::to_string(kMaxGroupDepth) + " deep", "Flatten the groups.");
    step(openOffset, "(");
    const std::size_t bodyBegin = pos_;
    const int tokenAtOpen = tokenIndex_;
    groupToken_ = tokenAtOpen;
    parseSequence(depth + 1, openOffset);
    const std::size_t bodyEnd = pos_;  // just after ')'
    const int tokenAtClose = tokenIndex_;

    int count = 1;
    std::size_t after = bodyEnd;
    if (after < text_.size() && text_[after] == '*') {
      std::size_t digitsEnd = after + 1;
      while (digitsEnd < text_.size() && isDigit(text_[digitsEnd])) ++digitsEnd;
      const std::string_view digits = text_.substr(after + 1, digitsEnd - after - 1);
      const auto parsed = parseInteger(digits);
      if (!parsed || *parsed < 1 || *parsed > kMaxRepeat)
        fail(after, text_.substr(after, digitsEnd - after),
             "a repeat count must be a whole number from 1 to " + std::to_string(kMaxRepeat), "Write ( ... )*4.");
      count = *parsed;
      after = digitsEnd;
    }
    for (int i = 1; i < count; ++i) {
      pos_ = bodyBegin;
      tokenIndex_ = tokenAtOpen;
      groupToken_ = tokenAtOpen;
      step(openOffset, "(");
      parseSequence(depth + 1, openOffset);
    }
    pos_ = after;
    tokenIndex_ = tokenAtClose;
    if (pos_ < text_.size() && !isSpace(text_[pos_]) && !isDelimiter(text_[pos_]))
      fail(pos_, text_.substr(pos_, 1), "unexpected text right after a group", "Only *N may follow ')'.");
  }

  int barNumberAt(double beat) const {
    int bar = 1;
    double line = 0;
    while (bar < 100000) {
      line = grid_.next(line);
      if (line > beat + kLineEps) break;
      ++bar;
    }
    return bar;
  }

  void barLine(std::size_t offset) {
    if (grid_.isBarLine(cursor_)) {
      if (lastWasBar_) advance(grid_.next(cursor_) - cursor_, offset, "|");  // "| |" = one empty bar
    } else {
      const double lineAfterAnchor = grid_.next(anchor_);
      if (lineAfterAnchor < cursor_ - kLineEps && result_.warnings.size() < kMaxWarnings) {
        // Not an error (a note may be meant to ring across the bar line), but almost
        // always a miscounted bar, and the jump below then leaves a hole.
        const double barBegin = grid_.barStart(anchor_);
        const double target = grid_.next(cursor_);
        result_.warnings.push_back(
            "token " + std::to_string(tokenIndex_) + " '|' (column " + std::to_string(offset + 1) + "): bar " +
            std::to_string(barNumberAt(anchor_)) + " is overfull: it holds " + numberText(lineAfterAnchor - barBegin) +
            " beats but the notes before this '|' reach beat " + numberText(cursor_) + " (" +
            numberText(cursor_ - lineAfterAnchor) + " past the bar line at " + numberText(lineAfterAnchor) +
            "), so the '|' skipped to beat " + numberText(target) + " and left " + numberText(target - cursor_) +
            " beats silent. Check the durations in that bar (they are sticky) or remove the '|'.");
      }
      advance(grid_.next(cursor_) - cursor_, offset, "|");
    }
    anchor_ = cursor_;
    lastWasBar_ = true;
  }

  void moveCursor(std::size_t offset, std::string_view word) {
    const std::string_view body = word.substr(1);
    const char* const hint = "Write @8 (beat 8 of the clip), @+2 / @-1 (relative), or @b3 (start of bar 3), @b3+1.5.";
    double target = 0;
    if (!body.empty() && lower(body[0]) == 'b') {
      const auto plus = body.find('+');
      const auto bar = parseInteger(body.substr(1, plus == std::string_view::npos ? std::string_view::npos : plus - 1));
      if (!bar || *bar < 1 || *bar > 100000) fail(offset, word, "expected a bar number (1 or more) after '@b'", hint);
      for (int i = 1; i < *bar; ++i) target = grid_.next(target);
      if (plus != std::string_view::npos) {
        const auto extra = parseNumber(body.substr(plus + 1));
        if (!extra) fail(offset, word, "expected a number of beats after '+'", hint);
        target += *extra;
      }
    } else {
      const bool forward = !body.empty() && body[0] == '+';
      const bool backward = !body.empty() && body[0] == '-';
      const auto amount = parseNumber(body.substr(forward || backward ? 1 : 0));
      if (!amount) fail(offset, word, "expected a beat number after '@'", hint);
      target = forward ? cursor_ + *amount : backward ? cursor_ - *amount : *amount;
    }
    if (target < -kEps)
      fail(offset, word, "the cursor would move before the start of the clip (to beat " + numberText(target) + ")",
           "Beats are counted from the clip start, which is 0.");
    if (target > kMaxBeat) fail(offset, word, "beat " + numberText(target) + " is too far", hint);
    cursor_ = snapBeat(std::max(0.0, target));
    result_.end = std::max(result_.end, cursor_);
    anchor_ = cursor_;
    lastWasBar_ = false;
  }

  Suffixes parseSuffixes(std::string_view token, std::string_view suffix, std::size_t suffixOffset) {
    Suffixes result;
    std::size_t i = 0;
    const auto valueEnd = [&](std::size_t from) {
      std::size_t end = from;
      while (end < suffix.size() && suffix[end] != ':' && suffix[end] != '!' && suffix[end] != '~' && suffix[end] != '*')
        ++end;
      return end;
    };
    while (i < suffix.size()) {
      const char c = suffix[i];
      if (c == ':') {
        const std::size_t end = valueEnd(i + 1);
        if (result.duration) fail(suffixOffset + i, token, "two durations on one note", kSuffixHint);
        std::string why;
        result.duration = tryParseDuration(suffix.substr(i + 1, end - i - 1), why);
        if (!result.duration) fail(suffixOffset + i, token, why, kSuffixHint);
        i = end;
      } else if (c == '!') {
        const std::size_t end = valueEnd(i + 1);
        if (result.velocity) fail(suffixOffset + i, token, "two velocities on one note", kSuffixHint);
        std::string why;
        result.velocity = tryParseVelocity(suffix.substr(i + 1, end - i - 1), why);
        if (!result.velocity)
          fail(suffixOffset + i, token, why, "Velocity is !1..!127 or !ppp !pp !p !mp !mf !f !ff !fff.");
        i = end;
      } else if (c == '~') {
        if (i + 1 != suffix.size())
          fail(suffixOffset + i, token, "'~' must be the last character of the token",
               "Write C4:w~ to keep the cursor in place; it cannot be combined with *N.");
        result.hold = true;
        ++i;
      } else if (c == '*') {
        const auto count = parseInteger(suffix.substr(i + 1));
        if (!count || *count < 1 || *count > kMaxRepeat)
          fail(suffixOffset + i, token,
               "a repeat count must be a whole number from 1 to " + std::to_string(kMaxRepeat) +
                   " and end the token",
               "Write hh:e*8 for eight eighth-note hi-hats.");
        result.repeat = *count;
        i = suffix.size();
      } else {
        fail(suffixOffset + i, token, "unexpected '" + std::string(suffix.substr(i)) + "'", kSuffixHint);
      }
    }
    return result;
  }

  // Splits `rest` (what follows the pitch) into an optional colon-less duration
  // ("q" in C4q) and the suffixes, and parses both.
  Suffixes parseTail(std::string_view token, std::string_view rest, std::size_t restOffset) {
    std::size_t bareEnd = 0;
    while (bareEnd < rest.size() && rest[bareEnd] != ':' && rest[bareEnd] != '!' && rest[bareEnd] != '~' &&
           rest[bareEnd] != '*')
      ++bareEnd;
    std::optional<double> bare;
    if (bareEnd > 0) {
      const std::string_view text = rest.substr(0, bareEnd);
      std::string why;
      if (letterBeats(text[0]) > 0) bare = tryParseDuration(text, why);
      if (!bare) {
        const bool numeric = isDigit(text[0]) || text[0] == '.' || text[0] == '/';
        fail(restOffset, token, "unexpected '" + std::string(text) + "' after the pitch",
             numeric ? "A numeric duration needs a colon: C4:1.5 is C4 for 1.5 beats. " + std::string(kSuffixHint)
                     : std::string(kSuffixHint));
      }
    }
    Suffixes suffixes = parseSuffixes(token, rest.substr(bareEnd), restOffset + bareEnd);
    if (bare) {
      if (suffixes.duration) fail(restOffset, token, "two durations on one note", kSuffixHint);
      suffixes.duration = bare;
    }
    return suffixes;
  }

  // Reads the pitch at the start of `word`. Returns the pitch and how many bytes
  // it used; fails with a specific message otherwise.
  std::pair<int, std::size_t> parsePitch(std::size_t offset, std::string_view token, std::string_view word) {
    std::size_t headEnd = 0;
    while (headEnd < word.size() && word[headEnd] != ':' && word[headEnd] != '!' && word[headEnd] != '~' &&
           word[headEnd] != '*')
      ++headEnd;
    const std::string_view head = word.substr(0, headEnd);
    if (head.empty()) fail(offset, token, "a pitch is missing", kItemHint);

    if (isDigit(head[0])) {
      std::size_t digits = 0;
      while (digits < head.size() && isDigit(head[digits])) ++digits;
      const auto number = parseInteger(head.substr(0, digits));
      if (!number || *number > music::kMaxPitch)
        fail(offset, token, "MIDI note number " + std::string(head.substr(0, digits)) + " is outside 0..127",
             "A bare number is a pitch (60 = C4). Durations follow a colon: C4:2.");
      return {*number, digits};
    }
    if (const auto drum = music::drumPitch(head)) return {*drum, head.size()};

    if (const auto note = music::parseNoteName(head)) {
      if (note->pitch < music::kMinPitch || note->pitch > music::kMaxPitch)
        fail(offset, token, "note " + std::string(head.substr(0, note->consumed)) + " is outside the MIDI range C-1..G9",
             "C4 is middle C (60).");
      return {note->pitch, note->consumed};
    }
    if (const auto pitchClass = music::parsePitchClass(head)) {
      const std::string_view after = head.substr(pitchClass->consumed);
      if (after.empty())
        fail(offset, token, "note '" + std::string(head) + "' has no octave",
             "Write the octave after the letter: C4 is middle C (60), C3 an octave below.");
      if (after[0] == '\'' || after[0] == ',')
        fail(offset, token, "note '" + std::string(head) + "' uses ' or , for the octave",
             "Octaves are numbers here: C4 is middle C, C5 the octave above.");
      // Something like "Cmaj7" or "Am": a chord symbol, which has no octave or voicing.
      std::vector<std::string> drums;
      for (const auto& drum : music::drumNames()) drums.emplace_back(drum.name);
      const std::string guess = text::didYouMean(text::toLower(head), drums);
      fail(offset, token, "'" + std::string(head) + "' is not a note: an octave number must follow the note letter",
           guess.empty() ? "Chord symbols are not notation: spell the notes, e.g. [C4 E4 G4]:h "
                           "(music.chord lists the pitches of a chord name)."
                         : guess + " Notes need an octave, e.g. C4.");
    }

    std::vector<std::string> drums;
    for (const auto& drum : music::drumNames()) drums.emplace_back(drum.name);
    std::string guess = text::didYouMean(text::toLower(head), drums);
    if (!guess.empty()) guess += " ";
    fail(offset, token, "unknown note or drum name '" + std::string(head) + "'", guess + kItemHint);
  }

  void applySticky(const Suffixes& suffixes) {
    if (suffixes.duration) duration_ = *suffixes.duration;
    if (suffixes.velocity) velocity_ = *suffixes.velocity;
  }

  void noteOrRest(std::size_t offset, std::string_view word) {
    // A rest is "r" alone or followed by a duration; "ride" and "rim" are drums.
    const std::string_view head = word.substr(0, word.find_first_of(":!~*"));
    const bool restShape = head.size() == 1 || letterBeats(head.size() > 1 ? head[1] : ' ') > 0 ||
                           (head.size() > 1 && (isDigit(head[1]) || head[1] == '.'));
    if (lower(word[0]) == 'r' && restShape && !music::drumPitch(head)) {
      const Suffixes suffixes = parseTail(word, word.substr(1), offset + 1);
      if (suffixes.velocity) fail(offset, word, "a rest cannot have a velocity", "Write r:q for a quarter rest.");
      if (suffixes.hold) fail(offset, word, "a rest cannot be held with '~'", "Use @ to move the cursor instead.");
      applySticky(suffixes);
      step(offset, word, suffixes.repeat - 1);
      for (int i = 0; i < suffixes.repeat; ++i) advance(duration_, offset, word);
      lastWasBar_ = false;
      return;
    }

    const auto [pitch, used] = parsePitch(offset, word, word);
    const Suffixes suffixes = parseTail(word, word.substr(used), offset + used);
    applySticky(suffixes);
    step(offset, word, suffixes.repeat - 1);
    for (int i = 0; i < suffixes.repeat; ++i) {
      addNote(offset, word, pitch, duration_, velocity_);
      if (!suffixes.hold) advance(duration_, offset, word);
    }
    lastWasBar_ = false;
  }

  void chord(std::size_t offset) {
    const std::size_t close = text_.find(']', offset);
    const std::size_t nested = text_.find('[', offset + 1);
    if (close == std::string_view::npos || (nested != std::string_view::npos && nested < close))
      fail(offset, "[", "this chord is never closed", "Close it with ']' before the duration: [C4 E4 G4]:h.");

    struct Member {
      int pitch;
      std::optional<int> velocity;
    };
    std::vector<Member> members;
    std::size_t i = offset + 1;
    while (true) {
      while (i < close && isSpace(text_[i])) ++i;
      if (i >= close) break;
      std::size_t end = i;
      while (end < close && !isSpace(text_[end])) ++end;
      const std::string_view member = text_.substr(i, end - i);
      if (isDelimiter(member[0]))
        fail(i, member, "unexpected '" + std::string(member.substr(0, 1)) + "' inside a chord",
             "A chord holds pitches only: [C4 E4 G4]:h.");
      const auto [pitch, used] = parsePitch(i, member, member);
      const std::string_view rest = member.substr(used);
      Member parsed{pitch, std::nullopt};
      if (!rest.empty()) {
        if (rest[0] != '!')
          fail(i + used, member, "a note inside a chord cannot have its own duration or '~'",
               "Put the duration after the bracket ([C4 E4 G4]:h). For notes of different lengths that start "
               "together, hold the long one: C2:w~ [E4 G4]:q.");
        std::string why;
        parsed.velocity = tryParseVelocity(rest.substr(1), why);
        if (!parsed.velocity) fail(i + used, member, why, "Velocity is !1..!127 or !ppp !pp !p !mp !mf !f !ff !fff.");
      }
      const bool duplicate = std::any_of(members.begin(), members.end(), [&](const Member& m) { return m.pitch == pitch; });
      if (!duplicate) members.push_back(parsed);
      i = end;
    }
    pos_ = close + 1;
    const std::string_view suffixText = readWord();
    const std::string_view token = text_.substr(offset, pos_ - offset);
    step(offset, token);
    if (members.empty()) fail(offset, token, "empty chord", "Write the pitches between the brackets: [C4 E4 G4]:h.");
    if (!suffixText.empty() && suffixText[0] != ':' && suffixText[0] != '!' && suffixText[0] != '~' &&
        suffixText[0] != '*' && letterBeats(suffixText[0]) == 0)
      fail(close + 1, token, "unexpected '" + std::string(suffixText) + "' right after a chord",
           "Leave a space after ']' or add a suffix: [C4 E4 G4]:h!mf.");
    const Suffixes suffixes = parseTail(token, suffixText, close + 1);
    applySticky(suffixes);
    step(offset, token, suffixes.repeat - 1);
    for (int n = 0; n < suffixes.repeat; ++n) {
      for (const auto& member : members)
        addNote(offset, token, member.pitch, duration_, member.velocity.value_or(velocity_));
      if (!suffixes.hold) advance(duration_, offset, token);
    }
    lastWasBar_ = false;
  }

  std::string_view text_;
  const BarGrid& grid_;
  std::size_t pos_ = 0;
  int tokenIndex_ = 0;
  int groupToken_ = 0;
  long long steps_ = 0;

  double cursor_ = 0;
  double anchor_ = 0;  // where the current bar check started: the last '|' or '@', or 0
  bool lastWasBar_ = false;
  double duration_;
  int velocity_;
  ParseResult result_;
};

// --- printer ---------------------------------------------------------------------

struct NoteGroup {
  double start = 0;
  double length = 0;
  std::vector<Note> notes;  // ascending pitch
};

class Printer {
 public:
  explicit Printer(const PrintOptions& options)
      : options_(options), duration_(options.defaultDuration), velocity_(options.defaultVelocity) {}

  std::string run(const std::vector<Note>& notes) {
    const auto voices = buildVoices(notes);
    for (std::size_t v = 0; v < voices.size(); ++v) {
      const auto& voice = voices[v];
      if (v > 0) {
        flush();
        out_ += "\n";
        jumpTo(voice.front().start);
      }
      for (std::size_t g = 0; g < voice.size(); ++g) {
        moveTo(voice[g].start);
        emitGroup(voice[g]);
        if (g + 1 < voice.size() && options_.grid.isBarLine(cursor_)) {
          flush();
          token("|");
          anchor_ = cursor_;
          lastWasBar_ = true;
        }
      }
    }
    flush();
    return out_;
  }

 private:
  static std::vector<std::vector<NoteGroup>> buildVoices(const std::vector<Note>& notes) {
    std::vector<Note> sorted = notes;
    std::stable_sort(sorted.begin(), sorted.end(), [](const Note& a, const Note& b) {
      if (a.start != b.start) return a.start < b.start;
      if (a.length != b.length) return a.length < b.length;
      if (a.pitch != b.pitch) return a.pitch < b.pitch;
      return a.velocity > b.velocity;
    });

    std::vector<NoteGroup> groups;
    for (const auto& note : sorted) {
      NoteGroup* target = nullptr;
      if (!groups.empty()) {
        NoteGroup& last = groups.back();
        const bool sameSlot = std::fabs(last.start - note.start) < kEps && std::fabs(last.length - note.length) < kEps;
        const bool hasPitch = std::any_of(last.notes.begin(), last.notes.end(),
                                          [&](const Note& n) { return n.pitch == note.pitch; });
        if (sameSlot && !hasPitch) target = &last;
      }
      if (target == nullptr) {
        groups.push_back(NoteGroup{note.start, note.length, {}});
        target = &groups.back();
      }
      target->notes.push_back(note);
    }
    // Higher material first, so the first voice tends to be the top line.
    std::stable_sort(groups.begin(), groups.end(), [](const NoteGroup& a, const NoteGroup& b) {
      if (std::fabs(a.start - b.start) >= kEps) return a.start < b.start;
      if (a.notes.back().pitch != b.notes.back().pitch) return a.notes.back().pitch > b.notes.back().pitch;
      // Full order, so the text does not depend on the order of the input.
      if (std::fabs(a.length - b.length) >= kEps) return a.length > b.length;
      if (a.notes.size() != b.notes.size()) return a.notes.size() > b.notes.size();
      for (std::size_t i = a.notes.size(); i-- > 0;) {
        if (a.notes[i].pitch != b.notes[i].pitch) return a.notes[i].pitch > b.notes[i].pitch;
        if (a.notes[i].velocity != b.notes[i].velocity) return a.notes[i].velocity > b.notes[i].velocity;
      }
      return false;
    });

    std::vector<std::vector<NoteGroup>> voices;
    std::vector<double> voiceEnd;
    for (auto& group : groups) {
      std::size_t voice = 0;
      while (voice < voices.size() && voiceEnd[voice] > group.start + kEps) ++voice;
      if (voice == voices.size()) {
        voices.emplace_back();
        voiceEnd.push_back(0);
      }
      voiceEnd[voice] = group.start + group.length;
      voices[voice].push_back(std::move(group));
    }
    return voices;
  }

  void token(const std::string& text) {
    if (!out_.empty() && out_.back() != '\n') out_ += ' ';
    out_ += text;
  }

  // Writes the pending note token, with its repeat count.
  void flush() {
    if (pendingCount_ == 0) return;
    token(pendingCount_ > 1 ? pendingText_ + "*" + std::to_string(pendingCount_) : pendingText_);
    pendingCount_ = 0;
  }

  // The value the reader will get for a number written by numberText/durationText.
  static double readBack(const std::string& text) {
    std::string why;
    return tryParseDuration(text, why).value_or(0.0);
  }

  void jumpTo(double beat) {
    flush();
    const std::string text = numberText(std::max(0.0, beat));
    token("@" + text);
    cursor_ = snapBeat(parseNumber(text).value_or(0.0));
    anchor_ = cursor_;
    lastWasBar_ = false;
  }

  // A gap is written as a rest only when its length has a stable spelling (a grid
  // value). Anything else is an absolute jump, which reads back to the same double
  // no matter how the gap was computed.
  void rest(double gap, double target) {
    flush();
    if (!isGridNumber(gap)) {
      jumpTo(target);
      return;
    }
    const std::string text = durationText(gap);
    const double value = readBack(text);
    token(std::fabs(value - duration_) < kEps ? std::string("r") : "r:" + text);
    duration_ = value;
    cursor_ = snapBeat(cursor_ + value);
    lastWasBar_ = false;
  }

  void moveTo(double start) {
    if (std::fabs(start - cursor_) < kEps) return;
    flush();
    if (start < cursor_) {
      jumpTo(start);
      return;
    }
    const BarGrid& grid = options_.grid;
    if (start >= grid.next(cursor_) - kLineEps) {
      // The target is in a later bar.
      const bool onLine = grid.isBarLine(cursor_);
      const bool crossed = !onLine && grid.next(anchor_) < cursor_ - kLineEps;
      int lines = 0;
      for (double line = grid.next(cursor_); line <= start + kLineEps && lines <= 4; line = grid.next(line)) ++lines;
      if ((onLine && !lastWasBar_) || crossed || lines > 4) {
        jumpTo(grid.barStart(start));
      } else {
        while (grid.next(cursor_) <= start + kLineEps) {
          token("|");
          cursor_ = snapBeat(grid.next(cursor_));
          anchor_ = cursor_;
          lastWasBar_ = true;
        }
      }
    }
    if (start - cursor_ > kEps) rest(start - cursor_, start);
  }

  std::string pitchText(int pitch) const {
    if (options_.drums)
      if (const char* drum = music::drumNameForPitch(pitch)) return drum;
    return music::noteName(pitch, options_.flats);
  }

  void emitGroup(const NoteGroup& group) {
    // The chord's velocity is the most common one; the others are written per member.
    int velocity = group.notes.front().velocity;
    std::size_t best = 0;
    for (const auto& candidate : group.notes) {
      const auto count = static_cast<std::size_t>(std::count_if(
          group.notes.begin(), group.notes.end(), [&](const Note& n) { return n.velocity == candidate.velocity; }));
      if (count > best) {
        best = count;
        velocity = candidate.velocity;
      }
    }
    const std::string durText = durationText(group.length);
    const double length = readBack(durText);

    const bool sameAsPending = pendingCount_ > 0 && std::fabs(length - duration_) < kEps && velocity == velocity_ &&
                               pendingPitches_ == pitchesOf(group);
    if (sameAsPending) {
      ++pendingCount_;
    } else {
      flush();
      std::string text;
      if (group.notes.size() == 1) {
        text = pitchText(group.notes.front().pitch);
      } else {
        text = "[";
        for (std::size_t i = 0; i < group.notes.size(); ++i) {
          if (i > 0) text += ' ';
          text += pitchText(group.notes[i].pitch);
          if (group.notes[i].velocity != velocity) text += "!" + std::to_string(group.notes[i].velocity);
        }
        text += "]";
      }
      if (std::fabs(length - duration_) >= kEps) text += ":" + durText;
      if (velocity != velocity_) text += "!" + std::to_string(velocity);
      pendingText_ = std::move(text);
      pendingCount_ = 1;
      pendingPitches_ = pitchesOf(group);
    }
    duration_ = length;
    velocity_ = velocity;
    cursor_ = snapBeat(cursor_ + length);
    lastWasBar_ = false;
  }

  // Pitch and velocity of every member: two groups repeat only when these match.
  static std::vector<std::pair<int, int>> pitchesOf(const NoteGroup& group) {
    std::vector<std::pair<int, int>> out;
    for (const auto& note : group.notes) out.emplace_back(note.pitch, note.velocity);
    return out;
  }

  const PrintOptions& options_;
  std::string out_;
  double cursor_ = 0;
  double anchor_ = 0;
  bool lastWasBar_ = false;
  double duration_;
  int velocity_;

  std::string pendingText_;
  int pendingCount_ = 0;
  std::vector<std::pair<int, int>> pendingPitches_;
};

}  // namespace

// --- BarGrid -----------------------------------------------------------------------

BarGrid BarGrid::uniform(double barLength, double firstBarLine) {
  const double length = barLength > 0 ? barLength : 4.0;
  BarGrid grid;
  grid.next = [length, firstBarLine](double beat) {
    return firstBarLine + (std::floor((beat - firstBarLine) / length + kEps) + 1.0) * length;
  };
  return grid;
}

BarGrid BarGrid::forClip(const Project& project, double clipStart) {
  BarGrid grid;
  // A copy of the maps, not a reference: the grid may outlive the edit it was made in.
  auto maps = std::make_shared<Project>();
  maps->timeSig = project.timeSig;
  grid.next = [maps, clipStart](double beat) { return nextBarLine(*maps, clipStart + beat + 1e-8) - clipStart; };
  return grid;
}

bool BarGrid::isBarLine(double beat) const { return std::fabs(barStart(beat) - beat) < kLineEps; }

double BarGrid::barStart(double beat) const {
  const double ahead = next(beat - 2 * kLineEps);
  if (ahead <= beat + kLineEps) return ahead;
  // Step back until a bar line at or before `beat` shows up, then walk forward to
  // the last one.
  double reach = std::max(ahead - beat, 0.25);
  for (int i = 0; i < 64; ++i) {
    double line = next(beat - reach - 2 * kLineEps);
    if (line <= beat + kLineEps) {
      for (double following = next(line); following <= beat + kLineEps; following = next(line)) line = following;
      return line;
    }
    reach *= 2;
  }
  return beat;
}

// --- public API ---------------------------------------------------------------------

double snapBeat(double beat) {
  const double scaled = std::round(beat * 960.0);
  const double snapped = scaled / 960.0;
  return std::fabs(snapped - beat) < kEps ? snapped : beat;
}

ParseResult parse(std::string_view text, const ParseOptions& options) { return Parser(text, options).run(); }

std::string print(const std::vector<Note>& notes, const PrintOptions& options) { return Printer(options).run(notes); }

double parseDuration(std::string_view text) {
  std::string why;
  const auto value = tryParseDuration(text, why);
  if (!value)
    throw CommandError(errc::invalid, "Duration '" + std::string(text) + "': " + why,
                       "Use w h q e s t (4, 2, 1, 0.5, 0.25, 0.125 beats), a dot (q.), a triplet (e3), a sum (h+e) "
                       "or a number of beats (1.5, 2/3).");
  return *value;
}

namespace {
// Shortest decimal text that reads back to the same double, never with an exponent
// (the notation has none).
std::string fixedText(double value) {
  if (!std::isfinite(value) || value == 0.0) return "0";
  char buffer[400];
  const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value, std::chars_format::fixed);
  return std::string(buffer, result.ptr);
}
}  // namespace

std::string numberText(double value) {
  const double rounded = std::round(value * 1.0e4) / 1.0e4;
  if (std::fabs(value - rounded) < kEps) return fixedText(rounded);
  long long numerator = 0, denominator = 1;
  if (isGridNumber(value, &numerator, &denominator)) {
    const long long divisor = std::gcd(numerator, denominator);
    return std::to_string(numerator / divisor) + "/" + std::to_string(denominator / divisor);
  }
  return fixedText(value);
}

std::string durationText(double beats) {
  static constexpr std::array<char, 6> letters = {'w', 'h', 'q', 'e', 's', 't'};
  for (const char letter : letters) {
    const double base = letterBeats(letter);
    if (std::fabs(beats - base) < kEps) return std::string(1, letter);
    if (std::fabs(beats - base * 1.5) < kEps) return std::string(1, letter) + ".";
    if (std::fabs(beats - base * 2.0 / 3.0) < kEps) return std::string(1, letter) + "3";
  }
  return numberText(beats);
}

const char* grammarHelp() {
  return "NOTATION (tokens separated by whitespace; newlines are whitespace)\n"
         "\n"
         "    sequence = { item } ;\n"
         "    item     = note | chord | rest | cursor | bar | group ;\n"
         "    note     = pitch , suffixes ;\n"
         "    chord    = \"[\" , member , { ws , member } , \"]\" , suffixes ;\n"
         "    member   = pitch , [ \"!\" , velocity ] ;\n"
         "    rest     = \"r\" , [ [ \":\" ] , duration ] , [ \"*\" , count ] ;\n"
         "    cursor   = \"@\" , number | \"@+\" , number | \"@-\" , number\n"
         "             | \"@b\" , integer , [ \"+\" , number ] ;\n"
         "    bar      = \"|\" ;\n"
         "    group    = \"(\" , sequence , \")\" , [ \"*\" , count ] ;\n"
         "    suffixes = { \":\" , duration | \"!\" , velocity } , [ \"~\" | \"*\" , count ] ;\n"
         "    pitch    = letter , { accidental } , octave | integer | drum ;\n"
         "    letter   = \"A\"..\"G\" | \"a\"..\"g\" ;\n"
         "    accidental = \"#\" | \"b\" | \"x\" | sharp sign | flat sign ;\n"
         "    octave   = [ \"-\" ] , digits ;\n"
         "    duration = atom , { \"+\" , atom } ;\n"
         "    atom     = ( \"w\" | \"h\" | \"q\" | \"e\" | \"s\" | \"t\" ) , [ \"3\" ] , { \".\" } | number ;\n"
         "    velocity = integer | \"ppp\" | \"pp\" | \"p\" | \"mp\" | \"mf\" | \"f\" | \"ff\" | \"fff\" ;\n"
         "    number   = digits , [ \".\" , digits ] | digits , \"/\" , digits ;\n"
         "    count    = integer ;\n"
         "\n"
         "* A cursor starts at beat 0 of the clip (beats are quarter notes). A note or chord is placed at the "
         "cursor, which then advances by its duration; a rest only advances.\n"
         "* Pitch: C4 = 60 (middle C), range C-1..G9; names are case-insensitive (c4, Db3, F#2, Bb-1); a bare "
         "integer is a MIDI note number; drum names are the GM kit: kick snare hh ohh phh crash ride tomh tomm "
         "toml tomf clap rim (music.drums lists all).\n"
         "* Duration: w h q e s t = 4, 2, 1, 0.5, 0.25, 0.125 beats; '3' makes a triplet (e3 = 1/3 beat), each "
         "'.' adds half (q. = 1.5); '+' ties (h+e = 2.5); or a number of beats (:1.5, :2/3). The ':' may be "
         "dropped before a letter (C4q, rq) but never before a number.\n"
         "* Velocity: !1..!127 or !ppp !pp !p !mp !mf !f !ff !fff (16 33 49 64 80 96 112 127).\n"
         "* Duration and velocity are STICKY: when omitted they are those of the previous note, chord or rest "
         "(a rest carries a duration only). They start at q and 100.\n"
         "* Chord: [C4 E4 G4]:h puts all notes at the cursor and advances once. A member may have its own "
         "velocity ([C4 E4!60 G4]) but not its own duration.\n"
         "* '~' after a note or chord: do not advance, so the next item starts at the same beat: "
         "C2:w~ E4:q G4 C5 E5 holds a bass note under four quarters.\n"
         "* '@8' moves the cursor to beat 8 of the clip, '@+2' / '@-1' move it relatively, '@b3' goes to the "
         "start of the clip's bar 3 ('@b3+1.5' = 1.5 beats later). Write a second voice by going back: "
         "... @0 C2:w | G2.\n"
         "* '*N' repeats a note, chord or rest N times (hh:e*8); '( ... )*N' repeats a group as if it were "
         "written out N times.\n"
         "* '|' is a bar line. Mid-bar it advances to the next bar line (the rest of the bar is silent); on a "
         "bar line it does nothing, except right after another '|', where it skips one empty bar. It doubles "
         "as a check: when the notes since the previous bar line overflowed the bar, the result carries a "
         "'warnings' entry naming the bar, because the jump to the following bar line then leaves a hole.\n"
         "* Errors name the token, its column, what was expected and how to fix it; nothing is written.\n"
         "\n"
         "Examples: 'C4:q!mf E4 G4 [C4 E4 G4]:h | r:q kick:e hh hh snare' ; "
         "'(kick:e hh snare hh)*2 | [kick crash]:q hh:e*6' ; 'E4:q G4 C5 E5 @0 C2:w'.";
}

}  // namespace maxdaw::notation
