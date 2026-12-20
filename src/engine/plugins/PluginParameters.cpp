#include "engine/plugins/PluginParameters.h"

#include <algorithm>
#include <cmath>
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

json setText(juce::AudioProcessor& processor, int index, const std::string& text) {
  auto& parameter = at(processor, index);
  const juce::String wanted = juce::String::fromUTF8(text.c_str()).trim();
  float value = -1.0f;
  // Discrete parameters: match one of the value names first ("Saw", "On").
  if (parameter.isDiscrete() && parameter.getNumSteps() > 1 && parameter.getNumSteps() <= 512) {
    const int steps = parameter.getNumSteps();
    for (int step = 0; step < steps && value < 0.0f; ++step) {
      const float candidate = static_cast<float>(step) / static_cast<float>(steps - 1);
      if (parameter.getText(candidate, 64).trim().equalsIgnoreCase(wanted)) value = candidate;
    }
  }
  if (value < 0.0f) {
    if (!wanted.containsAnyOf("0123456789") && !parameter.isDiscrete())
      throw CommandError(errc::invalid, "'" + text + "' is not a value of parameter '" + utf8(parameter.getName(64)) + "'",
                         "Pass a number with or without its unit (the current text is '" + displayText(parameter) + "').");
    value = parameter.getValueForText(wanted);
    if (!std::isfinite(value))
      throw CommandError(errc::invalid, "The plugin could not read '" + text + "' as a value of '" + utf8(parameter.getName(64)) + "'",
                         "Set it with a normalised value (0..1) instead.");
  }
  parameter.setValueNotifyingHost(juce::jlimit(0.0f, 1.0f, value));
  return describe(processor, index);
}

json programs(juce::AudioProcessor& processor) {
  json items = json::array();
  const int count = processor.getNumPrograms();
  for (int i = 0; i < count; ++i) items.push_back(json{{"index", i}, {"name", utf8(processor.getProgramName(i))}});
  return json{{"current", processor.getCurrentProgram()}, {"programs", items}};
}

}  // namespace maxdaw::pluginparams
