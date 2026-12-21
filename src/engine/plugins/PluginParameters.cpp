#include "engine/plugins/PluginParameters.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <map>
#include <optional>
#include <vector>

#include "core/commands/CommandError.h"

namespace maxdaw::pluginparams {

namespace {

std::string utf8(const juce::String& text) { return text.toStdString(); }

std::string idOf(juce::AudioProcessorParameter& parameter) {
  if (auto* hosted = dynamic_cast<juce::HostedAudioProcessorParameter*>(&parameter)) return utf8(hosted->getParameterID());
  return std::to_string(parameter.getParameterIndex());
}

std::string displayText(juce::AudioProcessorParameter& parameter) {
  juce::String text = parameter.getText(parameter.getValue(), 64).trim();
  if (text.isEmpty()) text = parameter.getCurrentValueAsText().trim();
  const juce::String label = parameter.getLabel().trim();
  if (label.isNotEmpty() && !text.endsWithIgnoreCase(label)) text << " " << label;
  return utf8(text);
}

std::string lower(const juce::String& text) { return utf8(text.toLowerCase()); }

bool containsAllWords(const std::string& haystack, const std::string& needle) {
  std::size_t start = 0;
  while (start < needle.size()) {
    std::size_t end = needle.find(' ', start);
    if (end == std::string::npos) end = needle.size();
    if (end > start && haystack.find(needle.substr(start, end - start)) == std::string::npos) return false;
    start = end + 1;
  }
  return true;
}

juce::AudioProcessorParameter& at(juce::AudioProcessor& processor, int index) {
  const auto& parameters = processor.getParameters();
  if (index < 0 || index >= parameters.size())
    throw CommandError(errc::notFound, "No parameter with index " + std::to_string(index),
                       "The plugin has " + std::to_string(parameters.size()) + " parameters (0-based); list them with plugin.params.");
  return *parameters.getUnchecked(index);
}

}  // namespace

json describe(juce::AudioProcessor& processor, int index) {
  auto& parameter = at(processor, index);
  json j = {{"index", index},
            {"id", idOf(parameter)},
            {"name", utf8(parameter.getName(64))},
            {"value", std::round(static_cast<double>(parameter.getValue()) * 1.0e6) / 1.0e6},
            {"text", displayText(parameter)}};
  if (parameter.isDiscrete()) j["steps"] = parameter.getNumSteps();
  return j;
}

int find(juce::AudioProcessor& processor, const json& ref) {
  const auto& parameters = processor.getParameters();
  if (ref.is_number_integer()) {
    at(processor, ref.get<int>());
    return ref.get<int>();
  }
  if (!ref.is_string())
    throw CommandError(errc::invalid, "param must be a parameter index or name", "See plugin.params for both.");
  const juce::String wanted = juce::String::fromUTF8(ref.get<std::string>().c_str()).trim();
  if (wanted.isNotEmpty() && wanted.containsOnly("0123456789")) {
    at(processor, wanted.getIntValue());
    return wanted.getIntValue();
  }

  // Exact id, exact name, same ignoring case, then a partial match if only one fits.
  for (int i = 0; i < parameters.size(); ++i)
    if (juce::String::fromUTF8(idOf(*parameters.getUnchecked(i)).c_str()) == wanted) return i;
  for (int i = 0; i < parameters.size(); ++i)
    if (parameters.getUnchecked(i)->getName(128) == wanted) return i;
  for (int i = 0; i < parameters.size(); ++i)
    if (parameters.getUnchecked(i)->getName(128).equalsIgnoreCase(wanted)) return i;
  for (int i = 0; i < parameters.size(); ++i)
    if (juce::String::fromUTF8(idOf(*parameters.getUnchecked(i)).c_str()).equalsIgnoreCase(wanted)) return i;

  std::vector<int> partial;
  const std::string needle = lower(wanted);
  for (int i = 0; i < parameters.size(); ++i) {
    auto& parameter = *parameters.getUnchecked(i);
    if (containsAllWords(lower(parameter.getName(128)) + " " + lower(juce::String(idOf(parameter))), needle)) partial.push_back(i);
  }
  if (partial.size() == 1) return partial.front();

  std::string names;
  for (std::size_t i = 0; i < partial.size() && i < 8; ++i)
    names += (i > 0 ? ", " : "") + ("'" + utf8(parameters.getUnchecked(partial[i])->getName(64)) + "' (" + std::to_string(partial[i]) + ")");
  if (partial.empty())
    throw CommandError(errc::notFound, "No parameter matches '" + utf8(wanted) + "'",
                       "Search with plugin.params --query <words>; then pass the index or the exact name.");
  throw CommandError(errc::invalid, "'" + utf8(wanted) + "' matches " + std::to_string(partial.size()) + " parameters",
                     "Be more specific or pass the index: " + names + (partial.size() > 8 ? ", ..." : "") + ".");
}

json list(juce::AudioProcessor& processor, const std::string& query, int offset, int limit) {
  const auto& parameters = processor.getParameters();
  const std::string needle = lower(juce::String::fromUTF8(query.c_str()).trim());
  std::vector<int> matches;
  for (int i = 0; i < parameters.size(); ++i) {
    auto& parameter = *parameters.getUnchecked(i);
    if (needle.empty() || containsAllWords(lower(parameter.getName(128)) + " " + lower(juce::String(idOf(parameter))), needle))
      matches.push_back(i);
  }
  json items = json::array();
  const int begin = std::clamp(offset, 0, static_cast<int>(matches.size()));
  const int end = std::clamp(begin + limit, begin, static_cast<int>(matches.size()));
  for (int i = begin; i < end; ++i) items.push_back(describe(processor, matches[static_cast<std::size_t>(i)]));
  json result = {{"total", parameters.size()}, {"offset", begin}, {"params", items}};
  if (!needle.empty()) result["matched"] = matches.size();
  if (end < static_cast<int>(matches.size())) result["more"] = static_cast<int>(matches.size()) - end;
  return result;
}

json setValue(juce::AudioProcessor& processor, int index, double value) {
  auto& parameter = at(processor, index);
  parameter.setValueNotifyingHost(static_cast<float>(std::clamp(value, 0.0, 1.0)));
  return describe(processor, index);
}

// --- text to value ---------------------------------------------------------------------
//
// A plugin's own text parser cannot be trusted: JUCE's VST3 fallback keeps the digits of
// "-10 dB" and clamps -10 to 0..1, so the value lands at one end of the range. A value
// is accepted only when the text it displays reads back as what was asked; otherwise
// the display texts are searched.

namespace {

// A display text read as a number and a unit: "-10.0 dB" = (-10, "db"), "250 ms" =
// (250, "ms"), "-Inf dB" = (-inf, "db"), "4:1" = (4, "").
struct Quantity {
  bool ok = false;
  double number = 0.0;
  std::string unit;
  int decimals = 0;  // digits after the decimal point as written
};

Quantity parseQuantity(const juce::String& raw) {
  std::string text = raw.trim().toLowerCase().toStdString();
  // "0,5" (a decimal comma) but not "1,000".
  if (text.find('.') == std::string::npos && std::count(text.begin(), text.end(), ',') == 1) {
    const std::size_t comma = text.find(',');
    if (comma + 4 != text.size() || !std::isdigit(static_cast<unsigned char>(text[comma + 3]))) text[comma] = '.';
  }
  Quantity q;
  std::size_t i = 0;
  double sign = 1.0;
  if (i < text.size() && (text[i] == '-' || text[i] == '+')) {
    sign = text[i] == '-' ? -1.0 : 1.0;
    ++i;
  }
  std::size_t end = i;
  if (text.compare(i, 3, "inf") == 0) {
    q.number = sign * std::numeric_limits<double>::infinity();
    end = i + 3;
  } else {
    bool digits = false;
    bool point = false;
    while (end < text.size() && (std::isdigit(static_cast<unsigned char>(text[end])) || (text[end] == '.' && !point))) {
      if (text[end] == '.')
        point = true;
      else if (point)
        ++q.decimals;
      digits = digits || text[end] != '.';
      ++end;
    }
    if (!digits) return q;
    q.number = sign * std::strtod(text.substr(i, end - i).c_str(), nullptr);
  }
  while (end < text.size() && text[end] == ' ') ++end;
  std::size_t unitEnd = end;
  // Letters, %, and the UTF-8 bytes of µ and °.
  while (unitEnd < text.size() && (std::isalpha(static_cast<unsigned char>(text[unitEnd])) || text[unitEnd] == '%' ||
                                   static_cast<unsigned char>(text[unitEnd]) >= 0x80))
    ++unitEnd;
  q.unit = text.substr(end, unitEnd - end);
  q.ok = true;
  return q;
}

struct Unit {
  std::string family;  // what can be compared: "time", "freq", or the unit itself
  double scale = 1.0;  // to the family's base unit (seconds, hertz)
};

Unit unitOf(const std::string& unit) {
  if (unit == "ms") return {"time", 1e-3};
  if (unit == "s" || unit == "sec" || unit == "secs") return {"time", 1.0};
  if (unit == "us" || unit == "\xc2\xb5s" || unit == "\xce\xbcs") return {"time", 1e-6};
  if (unit == "min") return {"time", 60.0};
  if (unit == "hz") return {"freq", 1.0};
  if (unit == "khz") return {"freq", 1e3};
  return {unit, 1.0};
}

// The text a parameter shows for `value`, with its label, as describe() shows it.
juce::String textFor(juce::AudioProcessorParameter& parameter, float value) {
  juce::String text = parameter.getText(value, 64).trim();
  const juce::String label = parameter.getLabel().trim();
  if (label.isNotEmpty() && text.isNotEmpty() && !text.endsWithIgnoreCase(label)) text << " " << label;
  return text;
}

// Reads the text for a value. Most plugins format any value on request; some only
// ever show their current value (getText ignores its argument), and are probed live:
// set, let the plugin process the change (flush), read.
class Probe {
 public:
  Probe(juce::AudioProcessorParameter& parameter, const std::function<void()>& flush) : parameter_(parameter), flush_(flush) {
    const juce::String first = textFor(parameter, 0.0f);
    bool varies = false;
    for (const float v : {0.25f, 0.5f, 0.75f, 1.0f}) varies = varies || textFor(parameter, v) != first;
    live_ = !varies && flush_ != nullptr;
    original_ = parameter.getValue();
  }

  bool live() const { return live_; }

  juce::String text(float value) {
    if (!live_) return textFor(parameter_, value);
    parameter_.setValueNotifyingHost(value);
    flush_();
    return textFor(parameter_, parameter_.getValue());
  }

  void restore() {
    if (!live_) return;
    parameter_.setValueNotifyingHost(original_);
    flush_();
  }

 private:
  juce::AudioProcessorParameter& parameter_;
  const std::function<void()>& flush_;
  bool live_ = false;
  float original_ = 0.0f;
};

struct Sample {
  float value = 0.0f;
  juce::String text;
  Quantity quantity;
};

// A wanted quantity in one interpretation: its number in the family's base unit.
struct Target {
  std::string family;
  double base = 0.0;
  std::string displayUnit;  // a unitless request is read in this display unit
};

// The sample's number in the target's terms, or nullopt when not comparable.
std::optional<double> comparable(const Quantity& q, const Target& target) {
  if (!q.ok) return std::nullopt;
  const Unit unit = unitOf(q.unit);
  if (!target.displayUnit.empty() || target.family.empty()) {
    if (q.unit != target.displayUnit) return std::nullopt;
    return q.number;
  }
  if (!q.unit.empty() && unit.family != target.family) return std::nullopt;
  return q.number * unit.scale;
}

// True when `shown` (a display text) says what `request` asks, up to the display's
// rounding: "-10.0 dB" for "-10 dB", "0.05 s" for "50 ms", "250 ms" for "250".
bool sameQuantity(const Quantity& request, const Quantity& shown) {
  if (!request.ok || !shown.ok) return false;
  if (std::isinf(request.number) || std::isinf(shown.number)) return request.number == shown.number;
  const Unit want = unitOf(request.unit);
  const Unit got = unitOf(shown.unit);
  if (!request.unit.empty() && !shown.unit.empty() && want.family != got.family) return false;
  // A unitless request is in the display's unit; otherwise compare in base units.
  const double scale = request.unit.empty() ? 1.0 : (shown.unit.empty() ? want.scale : got.scale);
  const double target = request.unit.empty() ? request.number : request.number * want.scale;
  const double number = shown.number * scale;
  const double resolution = 0.5 * std::pow(10.0, -shown.decimals) * scale;
  return std::abs(number - target) <= resolution + 0.005 * std::abs(target) + 1e-9;
}

struct Found {
  float value = 0.0f;
  double error = std::numeric_limits<double>::infinity();
};

// Bisects [lo, hi], where the target lies between the two samples' numbers.
Found bisect(Probe& probe, Sample lo, Sample hi, const Target& target, double wanted) {
  Found best;
  const auto consider = [&](const Sample& s) {
    if (const auto number = comparable(s.quantity, target)) {
      const double error = std::isinf(wanted) ? (*number == wanted ? 0.0 : std::numeric_limits<double>::infinity())
                                              : std::abs(*number - wanted);
      if (error < best.error) best = {s.value, error};
    }
  };
  consider(lo);
  consider(hi);
  const auto loNumber = comparable(lo.quantity, target);
  const bool rising = loNumber && *loNumber < wanted;
  for (int i = 0; i < 24 && best.error > 0.0; ++i) {
    Sample mid;
    mid.value = 0.5f * (lo.value + hi.value);
    if (mid.value == lo.value || mid.value == hi.value) break;
    mid.text = probe.text(mid.value);
    mid.quantity = parseQuantity(mid.text);
    const auto number = comparable(mid.quantity, target);
    if (!number) break;
    consider(mid);
    if ((*number < wanted) == rising)
      lo = mid;
    else
      hi = mid;
  }
  return best;
}

std::string rangeText(const std::vector<Sample>& samples) {
  const Sample* first = nullptr;
  const Sample* last = nullptr;
  for (const auto& s : samples)
    if (s.quantity.ok) {
      if (first == nullptr) first = &s;
      last = &s;
    }
  if (first == nullptr) return {};
  return "'" + first->text.toStdString() + "' to '" + last->text.toStdString() + "'";
}

}  // namespace

json setText(juce::AudioProcessor& processor, int index, const std::string& text, const std::function<void()>& flush) {
  auto& parameter = at(processor, index);
  const std::string name = utf8(parameter.getName(64));
  const juce::String wanted = juce::String::fromUTF8(text.c_str()).trim();
  const Quantity request = parseQuantity(wanted);
  const auto finish = [&](float value) {
    parameter.setValueNotifyingHost(juce::jlimit(0.0f, 1.0f, value));
    if (flush) flush();  // the text read back is the one the plugin now shows
    json result = describe(processor, index);
    const juce::String shown = juce::String::fromUTF8(result["text"].get<std::string>().c_str());
    // The nearest value the parameter can take (its steps or rounding) is not the one asked.
    if (!shown.equalsIgnoreCase(wanted) && !sameQuantity(request, parseQuantity(shown))) result["requested"] = text;
    return result;
  };

  Probe probe(parameter, flush);
  // The plugin's own parser, when what it then displays is what was asked.
  if (request.ok && !probe.live()) {
    const float parsed = parameter.getValueForText(wanted);
    if (std::isfinite(parsed) && parsed >= 0.0f && parsed <= 1.0f &&
        sameQuantity(request, parseQuantity(textFor(parameter, parsed))))
      return finish(parsed);
  }
  // Discrete parameters: one of the value names ("Saw", "On").
  const int steps = parameter.isDiscrete() ? parameter.getNumSteps() : 0;
  std::vector<Sample> samples;
  const int count = steps > 1 && steps <= 512 ? steps : (probe.live() ? 41 : 201);
  for (int i = 0; i < count; ++i) {
    Sample s;
    s.value = static_cast<float>(i) / static_cast<float>(count - 1);
    s.text = probe.text(s.value);
    s.quantity = parseQuantity(s.text);
    if (s.text.equalsIgnoreCase(wanted) || parameter.getText(s.value, 64).trim().equalsIgnoreCase(wanted)) {
      probe.restore();
      return finish(s.value);
    }
    samples.push_back(std::move(s));
  }

  if (!request.ok) {
    probe.restore();
    std::string some;
    for (std::size_t i = 0; i < samples.size() && i < 4; ++i)
      some += (i > 0 ? ", '" : "'") + samples[i * (samples.size() - 1) / 3].text.toStdString() + "'";
    throw CommandError(errc::invalid, "'" + text + "' is not a value of parameter '" + name + "'",
                       "It shows values such as " + some + "; pass one of those, a number with its unit, or --value 0..1.");
  }

  // Search the display texts: each interpretation of the request (a unitless number is
  // read in each unit the parameter displays), every bracketing pair of samples.
  std::vector<Target> targets;
  if (!request.unit.empty()) {
    const Unit unit = unitOf(request.unit);
    targets.push_back(Target{unit.family, request.number * unit.scale, {}});
  } else {
    std::vector<std::string> units;
    for (const auto& s : samples)
      if (s.quantity.ok && std::find(units.begin(), units.end(), s.quantity.unit) == units.end()) units.push_back(s.quantity.unit);
    for (const auto& unit : units) targets.push_back(Target{{}, request.number, unit});
  }
  Found best;
  bool anyComparable = false;
  for (const auto& target : targets) {
    const double wantedNumber = target.base;
    for (std::size_t i = 0; i + 1 < samples.size(); ++i) {
      const auto a = comparable(samples[i].quantity, target);
      const auto b = comparable(samples[i + 1].quantity, target);
      if (!a || !b) continue;
      anyComparable = true;
      const bool brackets = std::isinf(wantedNumber) ? (*a == wantedNumber || *b == wantedNumber)
                                                     : (std::min(*a, *b) <= wantedNumber && wantedNumber <= std::max(*a, *b));
      if (!brackets) continue;
      const Found found = bisect(probe, samples[i], samples[i + 1], target, wantedNumber);
      if (found.error < best.error) best = found;
      if (best.error == 0.0) break;
    }
  }
  probe.restore();
  if (std::isfinite(best.error)) return finish(best.value);

  const std::string range = rangeText(samples);
  if (range.empty())
    throw CommandError(errc::invalid, "The texts of parameter '" + name + "' are not numbers, so '" + text + "' cannot be found",
                       "Set it with --value 0..1 and check the text plugin.getParam returns.");
  if (!anyComparable)
    throw CommandError(errc::invalid, "'" + text + "' is not in the units of parameter '" + name + "', which shows " + range,
                       "Pass a value in its units, or --value 0..1.");
  throw CommandError(errc::invalid, "'" + text + "' is outside the range of parameter '" + name + "': " + range,
                     "Pass a value in that range, or --value 0..1.");
}

json programs(juce::AudioProcessor& processor, const std::string& query, int offset, int limit) {
  const int count = processor.getNumPrograms();
  const std::string needle = lower(juce::String::fromUTF8(query.c_str()).trim());
  std::vector<int> matches;
  std::map<std::string, int> categories;
  int categorised = 0;
  for (int i = 0; i < count; ++i) {
    const juce::String program = processor.getProgramName(i);
    if (needle.empty()) {
      // "Lead Soft - Lonely Lead": the part before " - " is a category.
      if (const int dash = program.indexOf(" - "); dash > 0) {
        ++categories[utf8(program.substring(0, dash).trim())];
        ++categorised;
      }
    }
    if (needle.empty() || containsAllWords(lower(program), needle)) matches.push_back(i);
  }
  json items = json::array();
  const int begin = std::clamp(offset, 0, static_cast<int>(matches.size()));
  const int end = std::clamp(begin + limit, begin, static_cast<int>(matches.size()));
  for (int i = begin; i < end; ++i) {
    const int index = matches[static_cast<std::size_t>(i)];
    items.push_back(json{{"index", index}, {"name", utf8(processor.getProgramName(index))}});
  }
  const int current = processor.getCurrentProgram();
  json result = {{"current", current}};
  if (current >= 0 && current < count) result["currentName"] = utf8(processor.getProgramName(current));
  result["total"] = count;
  if (!needle.empty()) result["matched"] = matches.size();
  if (begin > 0) result["offset"] = begin;
  result["programs"] = items;
  if (end < static_cast<int>(matches.size())) result["more"] = static_cast<int>(matches.size()) - end;
  // Worth listing only when most names follow the pattern and the list was cut.
  if (needle.empty() && categorised * 2 > count && categories.size() > 1 && end < static_cast<int>(matches.size()))
    result["categories"] = categories;
  return result;
}

std::string currentProgramName(juce::AudioProcessor& processor) {
  const int count = processor.getNumPrograms();
  const int current = processor.getCurrentProgram();
  if (count <= 1 || current < 0 || current >= count) return {};
  return utf8(processor.getProgramName(current).trim());
}

}  // namespace maxdaw::pluginparams
