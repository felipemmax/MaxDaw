#include "core/live/Language.h"

#include <juce_core/juce_core.h>

#include "core/util/AppPaths.h"

namespace maxdaw::live {

bool speaksPortuguese() {
  static const juce::String display = juce::SystemStats::getDisplayLanguage();
  const std::string chosen = environmentVariable("MAXDAW_LANG");
  return (chosen.empty() ? display : juce::String(chosen)).startsWithIgnoreCase("pt");
}

}  // namespace maxdaw::live
