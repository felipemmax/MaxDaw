#pragma once

#include <string>
#include <vector>

#include "core/model/Project.h"
#include "core/notation/Notation.h"

// ASCII piano roll: the picture of a clip an agent can read. One row per pitch
// that is used (highest first), one column per grid step, '|' at bar lines.
//
//   beats 0-8, 1 column = 0.25 beat, O = note start, - = sustain
//        |1               |2
//   G4   |........O---....|O-------........|
//   E4   |....O---........|O-------........|
//   C4   |O---........O---|O-------........|

namespace maxdaw::notation {

struct PianoRollOptions {
  BarGrid grid = BarGrid::uniform();
  double start = 0;         // first beat shown (clip-relative)
  double end = 0;           // last beat shown; <= start means "to the end of the notes"
  double step = 0;          // beats per column; 0 = pick 1/4 beat or coarser to fit maxColumns
  int maxColumns = 192;     // an explicit `step` is coarsened too when it would exceed this
  int firstBar = 1;         // number of the clip's first bar (the project bar the clip starts in)
  bool drums = false;       // label rows with GM drum names
};

std::string renderPianoRoll(const std::vector<Note>& notes, const PianoRollOptions& options = {});

}  // namespace maxdaw::notation
