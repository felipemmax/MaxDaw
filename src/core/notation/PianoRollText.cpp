#include "core/notation/PianoRollText.h"

#include <algorithm>
#include <cmath>
#include <set>

#include "core/music/Theory.h"

namespace maxdaw::notation {

namespace {
constexpr double kEps = 1e-7;
}

std::string renderPianoRoll(const std::vector<Note>& notes, const PianoRollOptions& options) {
  const double start = std::max(0.0, options.start);
  double end = options.end;
  if (!(end > start)) {
    end = start;
    for (const auto& note : notes) end = std::max(end, note.start + note.length);
    // Show whole bars.
    if (end > start && !options.grid.isBarLine(end)) end = options.grid.next(end);
  }
  if (!(end > start)) return "(no notes)\n";

  const int maxColumns = std::max(8, options.maxColumns);
  double step = options.step > 0 ? options.step : 0.25;
  while ((end - start) / step > maxColumns + kEps) step *= 2;
  const int columns = static_cast<int>(std::ceil((end - start) / step - kEps));

  std::set<int, std::greater<>> pitches;
  for (const auto& note : notes)
    if (note.start < end - kEps && note.start + note.length > start + kEps) pitches.insert(note.pitch);

  const auto label = [&](int pitch) {
    if (options.drums)
      if (const char* drum = music::drumNameForPitch(pitch)) return std::string(drum);
    return music::noteName(pitch);
  };
  std::size_t labelWidth = 4;
  for (const int pitch : pitches) labelWidth = std::max(labelWidth, label(pitch).size());

  // Bar lines sit before the column that starts on them.
  std::vector<bool> barBefore(static_cast<std::size_t>(columns) + 1, false);
  for (int column = 0; column <= columns; ++column)
    barBefore[static_cast<std::size_t>(column)] = options.grid.isBarLine(start + column * step);

  // Bar number of the first shown bar: count the clip's bar lines up to `start`.
  int bar = options.firstBar;
  for (double line = options.grid.next(0); line <= start + kEps && bar < 1000000; line = options.grid.next(line)) ++bar;

  std::string out = "beats " + numberText(start) + "-" + numberText(end) + ", 1 column = " + numberText(step) +
                    " beat, O = note start, - = sustain, | = bar line\n";

  std::vector<std::pair<std::size_t, std::string>> pendingNumbers;
  // Same layout as a row, with the bar numbers written over the blank cells.
  std::string header(labelWidth + 1, ' ');
  for (int column = 0; column < columns; ++column) {
    const bool barHere = barBefore[static_cast<std::size_t>(column)];
    if (barHere) header += '|';
    else if (column == 0) header += ' ';
    const std::size_t cellAt = header.size();
    header += ' ';
    if (barHere || column == 0) {
      const std::string number = std::to_string(bar++);
      pendingNumbers.emplace_back(cellAt, number);
    }
  }
  for (const auto& [at, number] : pendingNumbers) {
    if (header.size() < at + number.size()) header.resize(at + number.size(), ' ');
    bool fits = true;
    for (std::size_t i = 0; i < number.size(); ++i) fits = fits && header[at + i] == ' ';
    if (fits) header.replace(at, number.size(), number);
  }
  while (!header.empty() && header.back() == ' ') header.pop_back();
  out += header + "\n";

  for (const int pitch : pitches) {
    std::string row = label(pitch);
    row.resize(labelWidth + 1, ' ');
    for (int column = 0; column < columns; ++column) {
      if (barBefore[static_cast<std::size_t>(column)]) row += '|';
      else if (column == 0) row += ' ';
      const double from = start + column * step;
      const double to = from + step;
      char cell = '.';
      for (const auto& note : notes) {
        if (note.pitch != pitch) continue;
        if (note.start >= from - kEps && note.start < to - kEps) {
          cell = 'O';
          break;
        }
        if (note.start < from - kEps && note.start + note.length > from + kEps) cell = '-';
      }
      row += cell;
    }
    if (barBefore[static_cast<std::size_t>(columns)]) row += '|';
    out += row + "\n";
  }
  if (pitches.empty()) out += "(no notes in this range)\n";
  return out;
}

}  // namespace maxdaw::notation
