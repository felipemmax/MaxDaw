#pragma once

#include <functional>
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

// Sets by normalised value. Returns describe().
json setValue(juce::AudioProcessor& processor, int index, double value);

// Sets by text ("-6 dB", "50 ms", "Saw", "440"): a value name, else the plugin's own
// parser when the text it then shows reads back as the request (up to its rounding;
// ms/s and Hz/kHz convert), else a search over the texts the parameter shows. Plugins
// whose getText ignores the value asked are probed live: set, `flush` (so the plugin
// processes the change), read. Returns describe() after `flush`, plus "requested" when
// the nearest value it could take shows something else. E_INVALID (nothing changed)
// when the text is outside the parameter's range or in other units.
json setText(juce::AudioProcessor& processor, int index, const std::string& text, const std::function<void()>& flush);

// Factory programs: {"current", "currentName", "total", "programs": [{"index", "name"}]},
// filtered by words in `query` (all must appear in the name) and paged by
// offset/limit ("matched" when filtered, "more" when cut). "categories" summarises
// names of the form "Category - Name" (Hype's) as {category: count} when no query is given.
json programs(juce::AudioProcessor& processor, const std::string& query = {}, int offset = 0, int limit = 100000);

// The current program's name when the plugin has more than one program, else "".
std::string currentProgramName(juce::AudioProcessor& processor);

}  // namespace maxdaw::pluginparams
