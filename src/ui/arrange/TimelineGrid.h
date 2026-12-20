#pragma once

#include <vector>

#include "core/model/Project.h"
#include "ui/util/UiState.h"

namespace maxdaw::ui {

// The vertical lines the ruler and the clip canvas draw, computed once per paint so
// both always agree on where a bar is.
struct GridLine {
  enum class Level { Bar, Beat, Subdivision };
  double beat = 0;
  float x = 0;
  Level level = Level::Bar;
  int bar = 0;        // 1-based bar number (bar lines only)
  bool label = false;  // the ruler prints the bar number here
};

// Lines visible in [0, width) for the current zoom and scroll.
std::vector<GridLine> visibleGridLines(const Project& project, const UiState& state, int width);

}  // namespace maxdaw::ui
