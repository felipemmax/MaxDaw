#pragma once

#include <string>
#include <vector>

#include <juce_gui_basics/juce_gui_basics.h>

#include "core/model/Project.h"
#include "ui/util/UiState.h"

namespace maxdaw::ui {

// One comment as the arrange view draws it: the anchored range as a translucent band
// and a speech-bubble flag at its start. Painted directly (no component per comment);
// the owner keeps the list of its last paint for hit-testing and tooltips.
struct CommentMark {
  std::string id;
  juce::Colour colour;
  juce::Rectangle<float> band;  // the range (a 2 px line for a point, the clip for a whole clip)
  juce::Rectangle<float> flag;  // the clickable flag
  juce::String caption;         // text on the flag; empty when it only fits the glyph
  int replies = 0;
  bool point = false;
  bool wholeClip = false;
  bool bar = false;  // a thin solid bar (the project strip) instead of a translucent band
  bool resolved = false;
};

// Comments on track lanes: timed comments of tracks, clips and plugin slots, and
// whole-clip comments. `size` is the canvas size; rows follow UiState's scroll and
// track height. Flags of one lane are stacked so they do not hide each other.
std::vector<CommentMark> laneCommentMarks(const Project& project, const UiState& state, juce::Point<int> size);

// Project-level timed comments (no track, or the master) for the strip under the ruler.
std::vector<CommentMark> stripCommentMarks(const Project& project, const UiState& state, juce::Point<int> size);

void paintCommentBand(juce::Graphics& g, const CommentMark& mark);
void paintCommentFlag(juce::Graphics& g, const CommentMark& mark, bool hovered);

// The topmost mark whose flag contains `point`, or nullptr.
const CommentMark* commentMarkAt(const std::vector<CommentMark>& marks, juce::Point<float> point);

// The time selection over the lanes: a light band over the whole height, brighter on
// the selected tracks' rows, with edges.
void paintTimeSelection(juce::Graphics& g, const Project& project, const UiState& state, juce::Rectangle<int> area,
                        bool rowsAreTracks);

}  // namespace maxdaw::ui
