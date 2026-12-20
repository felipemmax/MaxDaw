#pragma once

#include <cmath>
#include <string>

#include <juce_gui_basics/juce_gui_basics.h>

#include "core/model/Project.h"
#include "core/model/TempoMap.h"

// Text conversions used all over the UI. Every std::string in the model is UTF-8;
// always cross the boundary through toJuce / toStd so accented names survive.

namespace maxdaw::ui {

inline juce::String toJuce(const std::string& text) {
  return juce::String::fromUTF8(text.data(), static_cast<int>(text.size()));
}

inline std::string toStd(const juce::String& text) { return text.toStdString(); }

inline constexpr double kSilenceDb = -150.0;
// Faders bottom out here; anything at or below is shown as -inf and stored as silence.
inline constexpr double kFaderMinDb = -72.0;
inline constexpr double kFaderMaxDb = 12.0;

inline juce::String formatDb(double db) {
  if (db <= kFaderMinDb) return juce::String::fromUTF8("-\xe2\x88\x9e");
  const juce::String text(db, 1);
  return db > 0 ? "+" + text : text;
}

inline juce::String formatPan(double pan) {
  const int percent = juce::roundToInt(std::abs(pan) * 100.0);
  if (percent == 0) return "C";
  return juce::String(percent) + (pan < 0 ? "L" : "R");
}

// "3.2.50": bar, counted beat, hundredths of that beat.
inline juce::String formatBarBeat(const Project& project, double beat) {
  const BarPosition position = beatToBarPosition(project, std::max(0.0, beat));
  int whole = static_cast<int>(std::floor(position.beat + 1e-9));
  int hundredths = static_cast<int>(std::floor((position.beat - whole) * 100.0 + 1e-6));
  hundredths = juce::jlimit(0, 99, hundredths);
  return juce::String(position.bar) + "." + juce::String(whole) + "." + juce::String(hundredths).paddedLeft('0', 2);
}

// "1:04.250"
inline juce::String formatTime(double seconds) {
  seconds = std::max(0.0, seconds);
  const int minutes = static_cast<int>(seconds / 60.0);
  const double rest = seconds - minutes * 60.0;
  return juce::String(minutes) + ":" + juce::String(rest, 3).paddedLeft('0', 6);
}

// What to call a plugin slot on a button: the library preset when it has one,
// otherwise the plugin name without its format prefix.
inline juce::String slotDisplayName(const PluginSlot& slot) {
  if (!slot.preset.empty()) return toJuce(slot.preset);
  const auto colon = slot.plugin.find(':');
  return toJuce(colon == std::string::npos ? slot.plugin : slot.plugin.substr(colon + 1));
}

}  // namespace maxdaw::ui
