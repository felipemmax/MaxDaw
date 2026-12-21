#include <algorithm>
#include <array>
#include <cmath>

#include "ui/pianoroll/PianoRollEditor.h"

// Painting. Every pane paints only what intersects the clip rectangle it is asked
// for, and finds the notes for that time range through the start-sorted index, so
// the cost follows what is on screen and not the size of the clip.

namespace maxdaw::pianoroll {

namespace {

constexpr int kMaxNoteLabels = 400;

// Rows of white keys are a touch lighter than the theme's lane so the black-key
// rows read as stripes; both stay within the theme's lane family.
const juce::Colour kWhiteRow = theme::lane.brighter(0.06f);
const juce::Colour kBlackRow = theme::laneAlt.darker(0.18f);

void verticalLine(juce::Graphics& g, float x, juce::Rectangle<int> area, float thickness = 1.0f) {
  g.fillRect(x, static_cast<float>(area.getY()), thickness, static_cast<float>(area.getHeight()));
}

}  // namespace

void Editor::paintPane(Pane which, juce::Graphics& g) {
  switch (which) {
    case Pane::Corner:
      paintCorner(g);
      break;
    case Pane::Ruler:
      paintRuler(g);
      break;
    case Pane::Keys:
      paintKeys(g);
      break;
    case Pane::Grid:
      paintGrid(g);
      break;
    case Pane::Divider:
      g.fillAll(theme::panel);
      g.setColour(theme::gridBar);
      g.fillRect(0, 0, pane(Pane::Divider).getWidth(), 1);
      break;
    case Pane::LaneHeader:
      paintLaneHeader(g);
      break;
    case Pane::Lane:
      paintLane(g);
      break;
    case Pane::Comments:
      paintCommentStrip(g);
      break;
  }
}

void Editor::rebuildNoteColours() {
  const juce::Colour base = trackColour();
  if (base == noteColourBase_ && noteColours_.size() == 128) return;
  noteColourBase_ = base;
  noteColours_.resize(128);
  const float brightness = std::max(0.75f, base.getBrightness());
  for (int v = 0; v < 128; ++v) {
    const float t = static_cast<float>(v) / 127.0f;
    noteColours_[static_cast<std::size_t>(v)] =
        base.withBrightness(brightness * (0.5f + 0.5f * t)).withMultipliedSaturation(0.75f + 0.25f * t);
  }
}

// Bar, beat and grid lines for the time range inside the clip rectangle. Lines
// that would be closer than a few pixels are left out, coarsest kept.
void Editor::paintTimeLines(juce::Graphics& g, juce::Rectangle<int> area, bool subdivisions) {
  const juce::Rectangle<int> dirty = g.getClipBounds();
  const double from = std::max(0.0, xToBeat(static_cast<float>(dirty.getX() - 1)));
  const double to = xToBeat(static_cast<float>(dirty.getRight() + 1));
  if (to <= from) return;
  const std::vector<BarInfo> bars = barsInRange(context_.session.project(), from, to);

  for (const BarInfo& bar : bars) {
    const double beatUnit = bar.sig.beatUnit();
    const double barPixels = (bar.end - bar.start) * pixelsPerBeat_;
    const bool showBeats = beatUnit * pixelsPerBeat_ >= 6.0;
    double step = gridStep();
    if (!grid_.triplet && !grid_.dotted)
      while (step * pixelsPerBeat_ < 5.0 && step < beatUnit) step *= 2.0;
    if (subdivisions && showBeats && step * pixelsPerBeat_ >= 5.0) {
      g.setColour(theme::gridSub);
      for (int k = std::max(1, static_cast<int>(std::ceil((from - bar.start) / step)));; ++k) {
        const double beat = bar.start + k * step;
        if (beat >= bar.end - 1e-6 || beat > to) break;
        const double inBeats = (beat - bar.start) / beatUnit;
        if (std::abs(inBeats - std::round(inBeats)) < 1e-6) continue;  // a beat line goes here
        verticalLine(g, std::round(beatToX(beat)), area);
      }
    }
    if (showBeats) {
      g.setColour(theme::gridBeat);
      for (int k = 1; k < bar.sig.num; ++k) {
        const double beat = bar.start + k * beatUnit;
        if (beat >= bar.end - 1e-6) break;
        if (beat < from || beat > to) continue;
        verticalLine(g, std::round(beatToX(beat)), area);
      }
    }
    int stride = 1;
    while (barPixels * stride < 8.0) stride *= 2;
    if ((bar.bar - 1) % stride == 0) {
      g.setColour(theme::gridBar);
      verticalLine(g, std::round(beatToX(bar.start)), area);
    }
  }
}

void Editor::paintOutsideClip(juce::Graphics& g, juce::Rectangle<int> area, const Clip& clipData) {
  const double length = gesture_.mode == Mode::ClipLength ? gesture_.clipLength : clipData.length;
  const int startX = static_cast<int>(std::round(beatToX(clipData.start)));
  const int endX = static_cast<int>(std::round(beatToX(clipData.start + length)));
  g.setColour(colours::outsideClip);
  if (startX > area.getX()) g.fillRect(area.withRight(std::min(startX, area.getRight())));
  if (endX < area.getRight()) g.fillRect(area.withLeft(std::max(endX, area.getX())));
}

std::vector<Note> Editor::previewNotes() const {
  std::vector<Note> notes;
  switch (gesture_.mode) {
    case Mode::Move:
      if (!gesture_.moved) break;
      notes = gesture_.originals;
      for (Note& note : notes) {
        note.start += gesture_.dBeats;
        note.pitch += gesture_.dPitch;
      }
      break;
    case Mode::ResizeLeft:
      notes = gesture_.originals;
      for (Note& note : notes) {
        note.start += gesture_.dBeats;
        note.length -= gesture_.dBeats;
      }
      break;
    case Mode::ResizeRight:
      notes = gesture_.originals;
      for (Note& note : notes) note.length += gesture_.dLength;
      break;
    case Mode::Draw:
      notes.push_back(gesture_.anchor);
      break;
    default:
      break;
  }
  return notes;
}

void Editor::paintNote(juce::Graphics& g, const Clip& clipData, const Note& note, bool selected, float alpha) {
  const float x0 = std::round(beatToX(clipData.start + note.start));
  const float x1 = std::round(beatToX(clipData.start + note.start + note.length));
  const float gap = rowHeight_ >= 6 ? 1.0f : 0.0f;
  const float y = pitchToY(note.pitch) + gap;
  const float height = static_cast<float>(rowHeight_) - gap;
  const float width = std::max(2.0f, x1 - x0 - 1.0f);
  const float clipEndX = std::round(beatToX(clipData.end()));
  const juce::Colour base = selected ? colours::noteSelected
                                     : noteColours_[static_cast<std::size_t>(juce::jlimit(0, 127, note.velocity))];

  // The part of a note past the end of the clip is not played: it is drawn dimmed.
  const float insideWidth = juce::jlimit(0.0f, width, clipEndX - x0);
  if (insideWidth > 0.0f) {
    g.setColour(base.withMultipliedAlpha(alpha));
    g.fillRect(x0, y, insideWidth, height);
  }
  if (insideWidth < width) {
    g.setColour(base.withMultipliedAlpha(alpha * 0.3f));
    g.fillRect(x0 + insideWidth, y, width - insideWidth, height);
  }
  if (width >= 4.0f && height >= 5.0f) {
    g.setColour((selected ? colours::noteSelectedEdge : base.darker(0.55f)).withMultipliedAlpha(alpha));
    g.drawRect(x0, y, width, height, 1.0f);
  }
}

void Editor::paintGrid(juce::Graphics& g) {
  const ConstClipRef ref = clip();
  const juce::Rectangle<int> bounds = pane(Pane::Grid).getLocalBounds();
  const juce::Rectangle<int> dirty = g.getClipBounds();
  if (!ref) {
    g.fillAll(theme::lane);
    return;
  }
  const Clip& clipData = *ref.clip;
  // Every change reaches projectChanged first; these only keep a paint that comes
  // before it (or a colour change it did not report) from reading past the notes.
  if (index_.size() != clipData.notes.size()) index_.rebuild(clipData.notes);
  rebuildNoteColours();

  // Rows.
  g.fillAll(kWhiteRow);
  const int topPitch = yToPitch(static_cast<float>(dirty.getY()));
  const int bottomPitch = yToPitch(static_cast<float>(dirty.getBottom()));
  for (int pitch = bottomPitch; pitch <= topPitch; ++pitch) {
    const int y = static_cast<int>(pitchToY(pitch));
    if (isBlackKey(pitch)) {
      g.setColour(kBlackRow);
      g.fillRect(dirty.getX(), y, dirty.getWidth(), rowHeight_);
    }
    const int degree = pitch % 12;
    if (degree == 0 || (degree == 5 && rowHeight_ >= 6)) {
      g.setColour(degree == 0 ? colours::octaveLine : theme::gridSub);
      g.fillRect(dirty.getX(), y + rowHeight_ - 1, dirty.getWidth(), 1);
    }
  }
  if (hoverPitch_ >= bottomPitch && hoverPitch_ <= topPitch && gesture_.mode == Mode::None) {
    g.setColour(juce::Colours::white.withAlpha(0.035f));
    g.fillRect(dirty.getX(), static_cast<int>(pitchToY(hoverPitch_)), dirty.getWidth(), rowHeight_);
  }

  paintTimeLines(g, bounds, true);
  paintOutsideClip(g, bounds, clipData);
  paintTimeSelection(g, bounds, false);
  // Comments: translucent areas under the notes, their edges over them (below).
  paintCommentAreas(g, false);

  // Notes: unselected first, the selection on top.
  const double from = xToBeat(static_cast<float>(dirty.getX() - 2)) - clipData.start;
  const double to = xToBeat(static_cast<float>(dirty.getRight() + 2)) - clipData.start;
  const std::vector<Note>& notes = clipData.notes;
  std::vector<int> onTop;
  index_.forEachInRange(from, to, [&](int index) {
    const Note& note = notes[static_cast<std::size_t>(index)];
    if (note.pitch < bottomPitch || note.pitch > topPitch || note.start + note.length < from) return;
    if (isHidden(index)) return;
    if (isSelected(index))
      onTop.push_back(index);
    else
      paintNote(g, clipData, note, false, 1.0f);
  });
  for (const int index : onTop) paintNote(g, clipData, notes[static_cast<std::size_t>(index)], true, 1.0f);
  const std::vector<Note> previews = previewNotes();
  for (const Note& note : previews) paintNote(g, clipData, note, true, 0.85f);

  // Labels, only where a note is big enough to hold one.
  if (rowHeight_ >= 12) {
    const bool drums = drumNames();
    g.setFont(theme::font(static_cast<float>(std::min(11, rowHeight_ - 2))));
    int labels = 0;
    const auto label = [&](const Note& note, bool selected) {
      const float x0 = std::round(beatToX(clipData.start + note.start));
      const float x1 = std::round(beatToX(clipData.start + note.start + note.length));
      if (x1 - x0 < 26.0f || labels >= kMaxNoteLabels) return;
      ++labels;
      const juce::Colour fill =
          selected ? colours::noteSelected : noteColours_[static_cast<std::size_t>(juce::jlimit(0, 127, note.velocity))];
      g.setColour(fill.getPerceivedBrightness() > 0.5f ? juce::Colours::black.withAlpha(0.8f)
                                                       : juce::Colours::white.withAlpha(0.85f));
      const char* drum = drums ? gmDrumName(note.pitch) : "";
      const juce::String text = drum[0] != 0 ? juce::String(drum) : juce::String(pitchName(note.pitch));
      g.drawText(text,
                 juce::Rectangle<float>(x0 + 3.0f, pitchToY(note.pitch) + 1.0f, x1 - x0 - 5.0f,
                                        static_cast<float>(rowHeight_) - 1.0f),
                 juce::Justification::centredLeft, false);
    };
    index_.forEachInRange(from, to, [&](int index) {
      const Note& note = notes[static_cast<std::size_t>(index)];
      if (note.pitch < bottomPitch || note.pitch > topPitch || isHidden(index)) return;
      label(note, isSelected(index));
    });
    for (const Note& note : previews) label(note, true);
  }
  paintCommentAreas(g, true);

  // Clip end (the length handle), edit cursor, rubber band.
  const double clipLength = gesture_.mode == Mode::ClipLength ? gesture_.clipLength : clipData.length;
  g.setColour(colours::clipEnd.withAlpha(gesture_.mode == Mode::ClipLength ? 0.95f : 0.55f));
  verticalLine(g, std::round(beatToX(clipData.start + clipLength)) - 1.0f, bounds, 2.0f);
  g.setColour(colours::editCursor.withAlpha(0.85f));
  verticalLine(g, std::round(beatToX(editCursor_)), bounds);
  if (gesture_.mode == Mode::RubberBand && gesture_.moved) {
    const juce::Rectangle<float> band = rubberBand();
    g.setColour(colours::rubberBand.withAlpha(0.16f));
    g.fillRect(band);
    g.setColour(colours::rubberBand);
    g.drawRect(band, 1.0f);
  }

  if (errorText_.isNotEmpty()) {
    const juce::Rectangle<int> strip = bounds.withTop(bounds.getBottom() - 22);
    g.setColour(theme::panel.withAlpha(0.94f));
    g.fillRect(strip);
    g.setColour(theme::record);
    g.fillRect(strip.withWidth(3));
    g.setFont(theme::font(12.0f));
    g.drawText(errorText_, strip.withTrimmedLeft(10).withTrimmedRight(6), juce::Justification::centredLeft, true);
  }
}

void Editor::paintRuler(juce::Graphics& g) {
  const juce::Rectangle<int> bounds = pane(Pane::Ruler).getLocalBounds();
  g.fillAll(theme::panel);
  const ConstClipRef ref = clip();
  if (!ref) return;
  const Project& project = context_.session.project();
  const int height = bounds.getHeight();
  const juce::Rectangle<int> dirty = g.getClipBounds();
  const double from = std::max(0.0, xToBeat(static_cast<float>(dirty.getX() - 80)));
  const double to = xToBeat(static_cast<float>(dirty.getRight() + 1));

  // The clip's extent as a band in the track colour.
  const double clipLength = gesture_.mode == Mode::ClipLength ? gesture_.clipLength : ref.clip->length;
  const float clipX0 = std::round(beatToX(ref.clip->start));
  const float clipX1 = std::round(beatToX(ref.clip->start + clipLength));
  g.setColour(trackColour().withAlpha(0.28f));
  g.fillRect(clipX0, 0.0f, clipX1 - clipX0, static_cast<float>(height));
  g.setColour(trackColour());
  g.fillRect(clipX0, static_cast<float>(height - 3), clipX1 - clipX0, 3.0f);
  paintTimeSelection(g, bounds, true);

  g.setFont(theme::font(11.0f));
  for (const BarInfo& bar : barsInRange(project, from, to)) {
    const double barPixels = (bar.end - bar.start) * pixelsPerBeat_;
    int stride = 1;
    while (barPixels * stride < 34.0) stride *= 2;
    const float x = std::round(beatToX(bar.start));
    if ((bar.bar - 1) % stride == 0) {
      g.setColour(theme::gridBar.brighter(0.3f));
      g.fillRect(x, 0.0f, 1.0f, static_cast<float>(height));
      g.setColour(theme::text);
      g.drawText(juce::String(bar.bar), juce::Rectangle<float>(x + 4.0f, 0.0f, 60.0f, static_cast<float>(height - 4)),
                 juce::Justification::centredLeft, false);
    } else if (barPixels >= 6.0) {
      g.setColour(theme::gridBar);
      g.fillRect(x, static_cast<float>(height - 7), 1.0f, 7.0f);
    }
    // Beat ticks, with "bar.beat" once there is room for the text.
    const double beatPixels = bar.sig.beatUnit() * pixelsPerBeat_;
    if (beatPixels < 7.0) continue;
    for (int k = 1; k < bar.sig.num; ++k) {
      const double beat = bar.start + k * bar.sig.beatUnit();
      if (beat >= bar.end - 1e-6) break;
      const float beatX = std::round(beatToX(beat));
      g.setColour(theme::gridBar);
      g.fillRect(beatX, static_cast<float>(height - 6), 1.0f, 6.0f);
      if (beatPixels >= 44.0) {
        g.setColour(theme::textDim);
        g.drawText(juce::String(bar.bar) + "." + juce::String(k + 1),
                   juce::Rectangle<float>(beatX + 4.0f, 0.0f, 60.0f, static_cast<float>(height - 4)),
                   juce::Justification::centredLeft, false);
      }
    }
  }

  // Clip length handle.
  g.setColour(colours::clipEnd);
  g.fillRect(clipX1 - 2.0f, 0.0f, 2.0f, static_cast<float>(height));
  juce::Path grip;
  grip.addTriangle(clipX1 - 9.0f, static_cast<float>(height) * 0.5f, clipX1 - 2.0f, 2.0f, clipX1 - 2.0f,
                   static_cast<float>(height) - 2.0f);
  g.fillPath(grip);

  // Edit cursor.
  const float cursorX = std::round(beatToX(editCursor_));
  g.setColour(colours::editCursor);
  juce::Path marker;
  marker.addTriangle(cursorX - 5.0f, 0.0f, cursorX + 6.0f, 0.0f, cursorX + 0.5f, 7.0f);
  g.fillPath(marker);
  g.fillRect(cursorX, 0.0f, 1.0f, static_cast<float>(height));

  g.setColour(theme::gridBar);
  g.fillRect(0, height - 1, bounds.getWidth(), 1);
}

void Editor::paintCorner(juce::Graphics& g) {
  const juce::Rectangle<int> bounds = pane(Pane::Corner).getLocalBounds();
  g.fillAll(theme::panel);
  const ConstClipRef ref = clip();
  if (!ref) return;
  g.setColour(trackColour());
  g.fillRect(bounds.withWidth(3));
  g.setColour(theme::textDim);
  g.setFont(theme::font(11.0f));
  const juce::String name = juce::String::fromUTF8(ref.clip->name.empty() ? ref.clip->id.c_str() : ref.clip->name.c_str());
  g.drawText(name, bounds.withTrimmedLeft(7).withTrimmedRight(2), juce::Justification::centredLeft, true);
  g.setColour(theme::gridBar);
  g.fillRect(0, bounds.getHeight() - 1, bounds.getWidth(), 1);
  g.fillRect(bounds.getWidth() - 1, 0, 1, bounds.getHeight());
}

void Editor::paintKeys(juce::Graphics& g) {
  const juce::Rectangle<int> bounds = pane(Pane::Keys).getLocalBounds();
  const juce::Rectangle<int> dirty = g.getClipBounds();
  const int width = bounds.getWidth();
  const int topPitch = yToPitch(static_cast<float>(dirty.getY()));
  const int bottomPitch = yToPitch(static_cast<float>(dirty.getBottom()));
  const bool drums = drumNames();

  if (drums) {
    // A drum instrument: one named row per sound instead of a keyboard.
    g.fillAll(theme::panel);
    g.setFont(theme::font(static_cast<float>(juce::jlimit(8, 11, rowHeight_ - 1))));
    for (int pitch = bottomPitch; pitch <= topPitch; ++pitch) {
      const int y = static_cast<int>(pitchToY(pitch));
      const char* name = gmDrumName(pitch);
      if (pitch == pressedKey_ || pitch == hoverPitch_) {
        g.setColour(pitch == pressedKey_ ? theme::accent : theme::panelRaised);
        g.fillRect(0, y, width, rowHeight_);
      }
      g.setColour(theme::gridSub);
      g.fillRect(0, y + rowHeight_ - 1, width, 1);
      if (rowHeight_ < 9) continue;
      g.setColour(name[0] != 0 ? theme::text : theme::textDim.withAlpha(0.6f));
      g.drawText(name[0] != 0 ? juce::String(name) : juce::String(pitchName(pitch)),
                 juce::Rectangle<int>(5, y, width - 8, rowHeight_ - 1), juce::Justification::centredLeft, false);
    }
  } else {
    g.fillAll(colours::whiteKey);
    const int blackWidth = width * 5 / 8;
    for (int pitch = bottomPitch; pitch <= topPitch; ++pitch) {
      const int y = static_cast<int>(pitchToY(pitch));
      const int degree = pitch % 12;
      const bool black = isBlackKey(pitch);
      if (pitch == pressedKey_ || pitch == hoverPitch_) {
        // The whole row lights up, so the key lines up with the grid row it plays.
        g.setColour(pitch == pressedKey_ ? theme::accent : theme::accent.withAlpha(0.3f));
        g.fillRect(0, y, width, rowHeight_);
      }
      if (black) {
        g.setColour(pitch == pressedKey_ ? theme::accent.darker(0.5f) : colours::blackKey);
        g.fillRect(0, y, blackWidth, rowHeight_);
        // Two white keys meet behind a black key: their boundary runs along its middle.
        g.setColour(colours::keyLine);
        g.fillRect(blackWidth, y + rowHeight_ / 2, width - blackWidth, 1);
      } else if (degree == 0 || degree == 5) {
        g.setColour(colours::keyLine);
        g.fillRect(0, y + rowHeight_ - 1, width, 1);
      }
    }
    // Octave names on every C.
    g.setColour(colours::keyText);
    g.setFont(theme::font(static_cast<float>(juce::jlimit(9, 11, rowHeight_ + 1)), true));
    for (int pitch = bottomPitch - 1; pitch <= topPitch + 1; ++pitch) {
      if (pitch < 0 || pitch > 127 || pitch % 12 != 0) continue;
      const int y = static_cast<int>(pitchToY(pitch));
      const int textHeight = std::max(rowHeight_, 11);
      g.drawText(juce::String(pitchName(pitch)),
                 juce::Rectangle<int>(blackWidth, y + rowHeight_ - textHeight, width - blackWidth - 4, textHeight),
                 juce::Justification::centredRight, false);
    }
  }
  g.setColour(theme::background);
  g.fillRect(width - 1, dirty.getY(), 1, dirty.getHeight());
}

float Editor::laneValueToY(double fraction) const {
  const int height = pane(Pane::Lane).getHeight();
  return static_cast<float>(height - 2 - fraction * (height - 7));
}

double Editor::laneYToFraction(float y) const {
  const int height = pane(Pane::Lane).getHeight();
  return juce::jlimit(0.0, 1.0, (height - 2 - static_cast<double>(y)) / std::max(1, height - 7));
}

int Editor::laneValueAt(float y) const {
  const double value = laneMin() + laneYToFraction(y) * (laneMax() - laneMin());
  return juce::jlimit(laneMin(), laneMax(), static_cast<int>(std::lround(value)));
}

int Editor::laneController() const {
  switch (lane_) {
    case LaneKind::Modulation:
      return 1;
    case LaneKind::Sustain:
      return 64;
    case LaneKind::Expression:
      return 11;
    default:
      return -1;
  }
}

juce::String Editor::laneName() const {
  switch (lane_) {
    case LaneKind::Modulation:
      return "CC1 mod wheel";
    case LaneKind::Sustain:
      return "CC64 sustain";
    case LaneKind::Expression:
      return "CC11 expression";
    case LaneKind::PitchBend:
      return "Pitch bend";
    case LaneKind::Velocity:
      break;
  }
  return "Velocity";
}

std::vector<Editor::ControllerPoint> Editor::lanePoints(const Clip& clipData) const {
  std::vector<ControllerPoint> points;
  if (lane_ == LaneKind::PitchBend) {
    for (const BendEvent& event : clipData.bend) points.push_back({event.beat, event.value});
  } else {
    const int controller = laneController();
    for (const CcEvent& event : clipData.cc)
      if (event.controller == controller) points.push_back({event.beat, event.value});
  }
  std::stable_sort(points.begin(), points.end(),
                   [](const ControllerPoint& a, const ControllerPoint& b) { return a.beat < b.beat; });
  return points;
}

void Editor::paintLane(juce::Graphics& g) {
  const juce::Rectangle<int> bounds = pane(Pane::Lane).getLocalBounds();
  const juce::Rectangle<int> dirty = g.getClipBounds();
  g.fillAll(theme::lane);
  const ConstClipRef ref = clip();
  if (!ref) return;
  const Clip& clipData = *ref.clip;
  if (index_.size() != clipData.notes.size()) index_.rebuild(clipData.notes);
  rebuildNoteColours();
  const float bottom = laneValueToY(0.0);

  g.setColour(theme::gridSub);
  for (const double guide : {0.25, 0.5, 0.75, 1.0})
    g.fillRect(static_cast<float>(dirty.getX()), std::round(laneValueToY(guide)), static_cast<float>(dirty.getWidth()), 1.0f);
  paintTimeLines(g, bounds, false);
  paintOutsideClip(g, bounds, clipData);

  if (lane_ == LaneKind::Velocity) {
    const double from = xToBeat(static_cast<float>(dirty.getX() - 8)) - clipData.start;
    const double to = xToBeat(static_cast<float>(dirty.getRight() + 2)) - clipData.start;
    const std::vector<Note>& notes = clipData.notes;
    // Velocities a gesture is previewing, by note index.
    std::vector<int> preview;
    if ((gesture_.mode == Mode::VelocityDrag || gesture_.mode == Mode::VelocityLine) &&
        gesture_.velocities.size() == gesture_.indices.size()) {
      preview.assign(notes.size(), -1);
      for (std::size_t i = 0; i < gesture_.indices.size(); ++i) {
        const int index = gesture_.indices[i];
        if (index >= 0 && static_cast<std::size_t>(index) < preview.size())
          preview[static_cast<std::size_t>(index)] = gesture_.velocities[i];
      }
    }
    const auto velocityOf = [&](int index) {
      if (!preview.empty() && preview[static_cast<std::size_t>(index)] >= 0) return preview[static_cast<std::size_t>(index)];
      return notes[static_cast<std::size_t>(index)].velocity;
    };
    const auto bar = [&](int index, bool selected) {
      const Note& note = notes[static_cast<std::size_t>(index)];
      const int velocity = velocityOf(index);
      const float x = std::round(beatToX(clipData.start + note.start));
      const float noteWidth = static_cast<float>(note.length * pixelsPerBeat_) - 1.0f;
      const float width = juce::jlimit(2.0f, 6.0f, noteWidth);
      const float y = laneValueToY(velocity / 127.0);
      juce::Colour colour = selected ? colours::noteSelected
                                     : noteColours_[static_cast<std::size_t>(juce::jlimit(0, 127, velocity))];
      if (note.start >= clipData.length) colour = colour.withMultipliedAlpha(0.3f);  // never played
      g.setColour(colour);
      g.fillRect(x, y, width, bottom - y);
      // A cap as wide as the note (up to a point) tells chords and long notes apart.
      g.fillRect(x, y, juce::jlimit(width, 9.0f, noteWidth), 2.0f);
    };
    // Taller bars first, so the top of every bar of a chord stays visible; the
    // selection over everything else. A counting sort: every note may be on screen.
    std::vector<int> visible;
    index_.forEachInRange(from, to, [&](int index) { visible.push_back(index); });
    const auto order = [&](int index) {
      return (isSelected(index) ? 128 : 0) + 127 - juce::jlimit(0, 127, velocityOf(index));
    };
    std::array<std::size_t, 257> slot{};
    for (const int index : visible) ++slot[static_cast<std::size_t>(order(index)) + 1];
    for (std::size_t k = 0; k < 256; ++k) slot[k + 1] += slot[k];
    std::vector<int> sorted(visible.size());
    for (const int index : visible) sorted[slot[static_cast<std::size_t>(order(index))]++] = index;
    for (const int index : sorted) bar(index, isSelected(index));
    if (gesture_.mode == Mode::VelocityLine && gesture_.moved) {
      g.setColour(colours::editCursor);
      g.drawLine(juce::Line<float>(gesture_.down, gesture_.current), 1.5f);
    }
  } else {
    const std::vector<ControllerPoint> points = lanePoints(clipData);
    const double range = laneMax() - laneMin();
    const float baseline = lane_ == LaneKind::PitchBend ? laneValueToY(0.5) : bottom;
    const juce::Colour colour = trackColour();
    for (std::size_t i = 0; i < points.size(); ++i) {
      const float x0 = std::round(beatToX(clipData.start + points[i].beat));
      const float x1 = i + 1 < points.size() ? std::round(beatToX(clipData.start + points[i + 1].beat))
                                             : static_cast<float>(bounds.getRight());
      if (x1 < static_cast<float>(dirty.getX()) || x0 > static_cast<float>(dirty.getRight())) continue;
      const float y = laneValueToY((points[i].value - laneMin()) / range);
      g.setColour(colour.withAlpha(0.3f));
      g.fillRect(x0, std::min(y, baseline), x1 - x0, std::abs(baseline - y));
      g.setColour(colour.brighter(0.2f));
      g.fillRect(x0, y - 1.0f, x1 - x0, 2.0f);
      g.fillRect(x0 - 1.0f, y - 2.5f, 4.0f, 5.0f);
    }
    if (lane_ == LaneKind::PitchBend) {
      g.setColour(theme::gridBar);
      g.fillRect(static_cast<float>(dirty.getX()), std::round(baseline), static_cast<float>(dirty.getWidth()), 1.0f);
    }
    if (gesture_.mode == Mode::ControllerDraw) {
      g.setColour(colours::noteSelected.withAlpha(0.85f));
      const float slotWidth = std::max(2.0f, static_cast<float>(gesture_.slotBeats * pixelsPerBeat_) - 1.0f);
      for (const auto& [slot, value] : gesture_.drawn) {
        const float x = std::round(beatToX(clipData.start + static_cast<double>(slot) * gesture_.slotBeats));
        const float y = laneValueToY((value - laneMin()) / range);
        g.fillRect(x, std::min(y, baseline), slotWidth, std::max(2.0f, std::abs(baseline - y)));
      }
    } else if (gesture_.mode == Mode::ControllerErase) {
      const float x0 = beatToX(clipData.start + gesture_.rangeFrom);
      const float x1 = beatToX(clipData.start + gesture_.rangeTo);
      g.setColour(theme::record.withAlpha(0.22f));
      g.fillRect(x0, 0.0f, x1 - x0, static_cast<float>(bounds.getHeight()));
    } else if (points.empty()) {
      g.setColour(theme::textDim.withAlpha(0.7f));
      g.setFont(theme::font(11.0f));
      g.drawText("No " + laneName() + " events. Drag to draw; right-drag erases.", bounds.reduced(8, 0),
                 juce::Justification::centredLeft, true);
    }
  }

  g.setColour(colours::editCursor.withAlpha(0.6f));
  verticalLine(g, std::round(beatToX(editCursor_)), bounds);
}

void Editor::paintLaneHeader(juce::Graphics& g) {
  const juce::Rectangle<int> bounds = pane(Pane::LaneHeader).getLocalBounds();
  g.fillAll(theme::panel);
  g.setColour(theme::textDim);
  g.setFont(theme::font(9.0f));
  const int width = bounds.getWidth() - 5;
  const auto mark = [&](double fraction, int value) {
    const int y = static_cast<int>(laneValueToY(fraction));
    if (y - 6 < 24) return;  // the lane selector sits at the top
    g.drawText(juce::String(value), juce::Rectangle<int>(0, y - 6, width, 11), juce::Justification::centredRight, false);
  };
  mark(1.0, laneMax());
  mark(0.5, lane_ == LaneKind::PitchBend ? 0 : 64);
  if (bounds.getHeight() >= 44) mark(0.02, lane_ == LaneKind::PitchBend ? laneMin() : 0);
  g.setColour(theme::background);
  g.fillRect(bounds.getWidth() - 1, 0, 1, bounds.getHeight());
}

}  // namespace maxdaw::pianoroll
