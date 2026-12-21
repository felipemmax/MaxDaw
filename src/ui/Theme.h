#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

// Shared palette and metrics so every UI module looks like one application.
// Use these instead of literal colours. Extend here when a new role is needed.

namespace maxdaw::theme {

inline const juce::Colour background{0xff1b1d21};      // window / empty areas
inline const juce::Colour panel{0xff24272c};           // headers, toolbars, mixer strips
inline const juce::Colour panelRaised{0xff2e3238};     // buttons, fields
inline const juce::Colour lane{0xff202327};            // arrange / piano-roll lanes
inline const juce::Colour laneAlt{0xff1d2023};         // alternating lane (black keys, odd bars)
inline const juce::Colour gridBar{0xff4a4f57};         // bar lines
inline const juce::Colour gridBeat{0xff34383e};        // beat lines
inline const juce::Colour gridSub{0xff2a2d32};         // subdivision lines
inline const juce::Colour text{0xffe6e8eb};
inline const juce::Colour textDim{0xff9aa0a8};
inline const juce::Colour accent{0xff4f9dde};          // selection, focus, default track colour
inline const juce::Colour playhead{0xfff2f2f2};
inline const juce::Colour record{0xffe5484d};
inline const juce::Colour solo{0xffe9b949};
inline const juce::Colour mute{0xff5b8def};
inline const juce::Colour meterLow{0xff46a758};
inline const juce::Colour meterMid{0xffe9b949};
inline const juce::Colour meterHigh{0xffe5484d};
// Comments: an open request for the agent, an open one for the human, one for either,
// and a resolved one (done / won't do).
inline const juce::Colour commentAgent{0xfff29a38};
inline const juce::Colour commentHuman{0xffa98bf5};
inline const juce::Colour commentAny{0xff4fbfae};
inline const juce::Colour commentDone{0xff7d838c};
// The arrange view's time selection (a range of beats, optionally on some tracks).
inline const juce::Colour timeSelection{0xffc8dcf2};

inline constexpr int trackHeaderWidth = 260;
inline constexpr int trackHeight = 72;
inline constexpr int rulerHeight = 28;
inline constexpr int commentStripHeight = 16;  // project-level comments, under the arrange ruler
inline constexpr int transportHeight = 44;
inline constexpr int pianoKeyWidth = 64;

inline juce::Font font(float size = 13.0f, bool bold = false) {
  return juce::Font(juce::FontOptions(size, bold ? juce::Font::bold : juce::Font::plain));
}

// A track's colour from its "#RRGGBB" string; the accent when empty or malformed.
inline juce::Colour trackColour(const juce::String& hex) {
  if (hex.length() == 7 && hex.startsWithChar('#')) return juce::Colour(0xff000000u | (juce::uint32)hex.substring(1).getHexValue32());
  return accent;
}

}  // namespace maxdaw::theme
