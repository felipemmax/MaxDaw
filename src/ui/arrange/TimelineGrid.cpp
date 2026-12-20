#include "ui/arrange/TimelineGrid.h"

#include <cmath>

#include "core/model/TempoMap.h"

namespace maxdaw::ui {

std::vector<GridLine> visibleGridLines(const Project& project, const UiState& state, int width) {
  std::vector<GridLine> lines;
  if (width <= 0) return lines;
  const double pixelsPerBeat = state.pixelsPerBeat();
  const double firstBeat = state.scrollBeats();
  const double lastBeat = state.xToBeat(width);

  // Thin out bar lines and bar numbers as the view zooms out (1, 2, 4, 8... bars).
  const double nominalBarPx = timeSigAt(project, firstBeat).barLength() * pixelsPerBeat;
  int lineStep = 1;
  while (nominalBarPx * lineStep < 14.0 && lineStep < 4096) lineStep *= 2;
  int labelStep = lineStep;
  while (nominalBarPx * labelStep < 52.0 && labelStep < 4096) labelStep *= 2;

  const double subdivision = snapStep(state.snap());
  int bar = beatToBarPosition(project, firstBeat).bar;
  double start = barToBeat(project, bar);
  for (int guard = 0; guard < 20000 && start <= lastBeat; ++guard) {
    const double next = barToBeat(project, bar + 1);
    if (next <= start) break;
    if ((bar - 1) % lineStep == 0) {
      GridLine line;
      line.beat = start;
      line.x = static_cast<float>(state.beatToX(start));
      line.level = GridLine::Level::Bar;
      line.bar = bar;
      line.label = (bar - 1) % labelStep == 0;
      lines.push_back(line);
    }
    if (lineStep == 1) {
      const double beatUnit = timeSigAt(project, start).beatUnit();
      const bool showBeats = beatUnit * pixelsPerBeat >= 9.0;
      const bool showSubs = subdivision > 0.0 && subdivision < beatUnit - 1e-9 && subdivision * pixelsPerBeat >= 7.0;
      const double step = showSubs ? subdivision : beatUnit;
      if (showBeats || showSubs) {
        const int count = static_cast<int>(std::ceil((next - start) / step - 1e-9));
        for (int i = 1; i < count; ++i) {
          const double beat = start + i * step;
          if (beat < firstBeat || beat > lastBeat) continue;
          const double inBeats = (beat - start) / beatUnit;
          const bool onBeat = std::abs(inBeats - std::round(inBeats)) < 1e-6;
          if (!onBeat && !showSubs) continue;
          if (onBeat && !showBeats) continue;
          GridLine line;
          line.beat = beat;
          line.x = static_cast<float>(state.beatToX(beat));
          line.level = onBeat ? GridLine::Level::Beat : GridLine::Level::Subdivision;
          lines.push_back(line);
        }
      }
    }
    start = next;
    ++bar;
  }
  return lines;
}

}  // namespace maxdaw::ui
