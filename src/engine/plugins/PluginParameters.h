#pragma once

#include <string>

#include <juce_audio_processors/juce_audio_processors.h>

#include "core/Json.h"

// Parameter access shared by the plugin.* commands and the self-test: the same
// code path for built-in devices and hosted plugins.

namespace maxdaw::pluginparams {

// {"index", "id", "name", "value" (0..1), "text", "steps"? (discrete only)}
json describe(juce::AudioProcessor& processor, int index);

// Index of the parameter named by `ref`: an index (number or digits), a parameter
// id, or a name (exact, then case-insensitive, then a unique partial match).
// Throws CommandError E_NOT_FOUND / E_INVALID with candidates in the hint.
int find(juce::AudioProcessor& processor, const json& ref);

// {"total", "offset", "params": [...], "more"?}; `query` filters by words in name/id.
json list(juce::AudioProcessor& processor, const std::string& query, int offset, int limit);

// Sets by normalised value or by text ("-6 dB", "Saw", "440"). Returns describe().
json setValue(juce::AudioProcessor& processor, int index, double value);
json setText(juce::AudioProcessor& processor, int index, const std::string& text);

// Factory programs: [{"index", "name"}] and the current one.
json programs(juce::AudioProcessor& processor);

}  // namespace maxdaw::pluginparams
