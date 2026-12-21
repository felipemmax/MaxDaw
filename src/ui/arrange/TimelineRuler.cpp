#include "ui/arrange/TimelineRuler.h"

#include "ui/Theme.h"
#include "ui/arrange/TimelineGrid.h"
#include "ui/comments/CommentModel.h"
#include "ui/util/UiText.h"

namespace maxdaw::ui {

TimelineRuler::TimelineRuler(Shell& shell) : shell_(shell) {
  setOpaque(true);
  shell_.session().addListener(this);
  shell_.state.addListener(this);
}

TimelineRuler::~TimelineRuler() {
  shell_.state.removeListener(this);
  shell_.session().removeListener(this);
}

void TimelineRuler::projectChanged(const ChangeSet& changes, const Project&) {
  if (changes.reset || changes.tempo || changes.transport) repaint();
}

void TimelineRuler::paint(juce::Graphics& g) {
  const Project& project = shell_.project();
  const UiState& state = shell_.state;
  g.fillAll(theme::panel);
  g.setColour(theme::background);
  g.fillRect(0, 0, getWidth(), kLoopLaneHeight);

  // Loop region (or the one being dragged out).
  double loopStart = project.loop.start;
  double loopEnd = project.loop.end;
  bool loopOn = project.loop.enabled;
  if (previewLoop_) {
    loopStart = previewLoop_->first;
    loopEnd = previewLoop_->second;
    loopOn = true;
  }
  if (loopEnd > loopStart) {
    const float x0 = static_cast<float>(state.beatToX(loopStart));
    const float x1 = static_cast<float>(state.beatToX(loopEnd));
    const juce::Colour colour = loopOn ? theme::accent : theme::textDim.withAlpha(0.5f);
    g.setColour(colour.withMultipliedAlpha(0.75f));
    g.fillRect(juce::Rectangle<float>(x0, 1.0f, x1 - x0, static_cast<float>(kLoopLaneHeight) - 2.0f));
    g.setColour(colour.brighter(0.4f));
    g.fillRect(juce::Rectangle<float>(x0, 0.0f, 2.0f, static_cast<float>(kLoopLaneHeight)));
    g.fillRect(juce::Rectangle<float>(x1 - 2.0f, 0.0f, 2.0f, static_cast<float>(kLoopLaneHeight)));
  }

  // The time selection, under the bar numbers.
  if (const TimeSelection& selection = state.timeSelection(); !selection.empty()) {
    const auto x0 = static_cast<float>(state.beatToX(selection.start));
    const auto x1 = static_cast<float>(state.beatToX(selection.end));
    const juce::Rectangle<float> area(x0, static_cast<float>(kLoopLaneHeight), x1 - x0,
                                      static_cast<float>(getHeight() - kLoopLaneHeight));
    g.setColour(theme::timeSelection.withAlpha(0.22f));
    g.fillRect(area);
    g.setColour(theme::timeSelection.withAlpha(0.85f));
    g.fillRect(area.withWidth(1.0f));
    g.fillRect(area.withLeft(x1 - 1.0f));
  }

  // Bars and beats.
  g.setFont(theme::font(11.0f));
  for (const auto& line : visibleGridLines(project, state, getWidth())) {
    switch (line.level) {
      case GridLine::Level::Bar:
        g.setColour(theme::gridBar.brighter(0.3f));
        g.fillRect(line.x, static_cast<float>(kLoopLaneHeight), 1.0f, static_cast<float>(getHeight() - kLoopLaneHeight));
        if (line.label) {
          g.setColour(theme::text);
          g.drawText(juce::String(line.bar), juce::Rectangle<float>(line.x + 4.0f, static_cast<float>(kLoopLaneHeight), 60.0f,
                                                                    static_cast<float>(getHeight() - kLoopLaneHeight - 2)),
                     juce::Justification::centredLeft, false);
        }
        break;
      case GridLine::Level::Beat:
        g.setColour(theme::gridBar);
        g.fillRect(line.x, static_cast<float>(getHeight() - 7), 1.0f, 7.0f);
        break;
      case GridLine::Level::Subdivision:
        g.setColour(theme::gridBeat.brighter(0.2f));
        g.fillRect(line.x, static_cast<float>(getHeight() - 4), 1.0f, 4.0f);
        break;
    }
  }

  // Markers: a flag with the name; a region marker also underlines its length.
  for (const auto& marker : project.markers) {
    const float x = static_cast<float>(state.beatToX(marker.beat));
    const float x1 = static_cast<float>(state.beatToX(marker.beat + marker.length));
    if (x1 < -200.0f || x > static_cast<float>(getWidth())) continue;
    g.setColour(theme::solo);
    if (marker.length > 0) g.fillRect(juce::Rectangle<float>(x, static_cast<float>(getHeight()) - 3.0f, x1 - x, 3.0f));
    g.fillRect(x, static_cast<float>(kLoopLaneHeight), 1.0f, static_cast<float>(getHeight() - kLoopLaneHeight));
    // The name sits on a tag of the marker colour, so it stays readable over the bar numbers.
    const juce::String name = toJuce(marker.name);
    if (name.isNotEmpty()) {
      const juce::Font font = theme::font(10.5f, true);
      juce::GlyphArrangement glyphs;
      glyphs.addLineOfText(font, name, 0.0f, 0.0f);
      const float width = std::min(140.0f, glyphs.getBoundingBox(0, -1, true).getWidth() + 9.0f);
      const juce::Rectangle<float> tag(x + 1.0f, static_cast<float>(kLoopLaneHeight) + 1.0f, width, 13.0f);
      g.fillRoundedRectangle(tag, 2.0f);
      g.setColour(juce::Colour(0xff1b1d21));
      g.setFont(font);
      g.drawText(name, tag.reduced(4.0f, 0.0f), juce::Justification::centredLeft, true);
    }
  }

  g.setColour(theme::background);
  g.fillRect(0, getHeight() - 1, getWidth(), 1);
}

double TimelineRuler::snapped(const juce::MouseEvent& e) const {
  const double beat = shell_.state.xToBeat(e.x);
  return e.mods.isAltDown() ? std::max(0.0, beat) : snapBeat(shell_.project(), shell_.state.snap(), beat);
}

TimelineRuler::Drag TimelineRuler::loopHandleAt(juce::Point<int> point) const {
  if (point.y >= kLoopLaneHeight) return Drag::None;
  const LoopRegion& loop = shell_.project().loop;
  if (loop.end <= loop.start) return Drag::None;
  if (std::abs(shell_.state.beatToX(loop.start) - point.x) <= 5.0) return Drag::LoopStart;
  if (std::abs(shell_.state.beatToX(loop.end) - point.x) <= 5.0) return Drag::LoopEnd;
  return Drag::None;
}

const Marker* TimelineRuler::markerAt(int x) const {
  for (const auto& marker : shell_.project().markers) {
    const double markerX = shell_.state.beatToX(marker.beat);
    if (x >= markerX - 3.0 && x <= markerX + 70.0) return &marker;
  }
  return nullptr;
}

void TimelineRuler::mouseMove(const juce::MouseEvent& e) {
  setMouseCursor(loopHandleAt(e.getPosition()) != Drag::None ? juce::MouseCursor::LeftRightResizeCursor
                                                             : juce::MouseCursor::NormalCursor);
}

void TimelineRuler::mouseDown(const juce::MouseEvent& e) {
  if (e.mods.isPopupMenu()) {
    showMenu(e);
    return;
  }
  const LoopRegion& loop = shell_.project().loop;
  drag_ = loopHandleAt(e.getPosition());
  if (drag_ == Drag::LoopStart) {
    dragAnchor_ = loop.end;
  } else if (drag_ == Drag::LoopEnd) {
    dragAnchor_ = loop.start;
  } else if (e.y < kLoopLaneHeight) {
    drag_ = Drag::LoopNew;
    dragAnchor_ = snapped(e);
  } else if (e.mods.isShiftDown()) {
    drag_ = Drag::TimeSelect;
    dragAnchor_ = snapped(e);
  } else {
    drag_ = Drag::Seek;
    actions::seek(shell_, snapped(e));
  }
}

void TimelineRuler::mouseDrag(const juce::MouseEvent& e) {
  if (drag_ == Drag::None) return;
  if (drag_ == Drag::Seek) {
    actions::seek(shell_, snapped(e));
    return;
  }
  if (drag_ == Drag::TimeSelect) {
    const double beat = snapped(e);
    TimeSelection selection;
    selection.start = std::min(beat, dragAnchor_);
    selection.end = std::max(beat, dragAnchor_);
    shell_.state.setTimeSelection(std::move(selection));
    return;
  }
  const double beat = snapped(e);
  previewLoop_ = std::make_pair(std::min(beat, dragAnchor_), std::max(beat, dragAnchor_));
  repaint();
}

void TimelineRuler::mouseUp(const juce::MouseEvent&) {
  if (previewLoop_ && previewLoop_->second > previewLoop_->first)
    shell_.runner.run("loop.set", json{{"start", previewLoop_->first}, {"end", previewLoop_->second}, {"enabled", true}});
  previewLoop_.reset();
  drag_ = Drag::None;
  repaint();
}

void TimelineRuler::mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) {
  if (auto* parent = getParentComponent()) parent->mouseWheelMove(e.getEventRelativeTo(parent), wheel);
}

void TimelineRuler::showMenu(const juce::MouseEvent& e) {
  Shell* s = &shell_;
  const double beat = snapped(e);
  const Project& project = shell_.project();
  juce::PopupMenu menu;
  menu.addItem("Add marker here", [s, beat] {
    const int number = static_cast<int>(s->project().markers.size()) + 1;
    s->runner.run("marker.add", json{{"beat", beat}, {"name", "Marker " + std::to_string(number)}});
  });
  if (const Marker* marker = markerAt(e.x)) {
    const std::string id = marker->id;
    menu.addItem("Remove marker '" + toJuce(marker->name) + "'", [s, id] { s->runner.run("marker.remove", json{{"marker", id}}); });
  }
  menu.addSeparator();
  const TimeSelection& selection = shell_.state.timeSelection();
  if (!selection.empty()) {
    CommentDraft onSelection;
    onSelection.anchor.start = selection.start;
    onSelection.anchor.end = selection.end;
    menu.addItem("Add project comment on " + rangeLabel(project, selection.start, selection.end) + "...",
                 [s, onSelection] { actions::newComment(*s, onSelection); });
    menu.addItem("Loop the time selection", [s] {
      const TimeSelection& current = s->state.timeSelection();
      if (!current.empty()) s->runner.run("loop.set", json{{"start", current.start}, {"end", current.end}, {"enabled", true}});
    });
  }
  CommentDraft here;
  here.anchor.start = beat;
  menu.addItem("Add project comment here (" + rangeLabel(project, beat, std::nullopt) + ")...",
               [s, here] { actions::newComment(*s, here); });
  menu.addSeparator();
  menu.addItem(project.loop.enabled ? "Disable loop" : "Enable loop",
               [s] { s->runner.run("loop.set", json{{"enabled", !s->project().loop.enabled}}); });
  menu.addItem("Loop the bar here", [s, beat] {
    const Project& p = s->project();
    const int bar = beatToBarPosition(p, beat).bar;
    s->runner.run("loop.set", json{{"start", barToBeat(p, bar)}, {"end", barToBeat(p, bar + 1)}, {"enabled", true}});
  });
  menu.showMenuAsync(juce::PopupMenu::Options());
}

}  // namespace maxdaw::ui
