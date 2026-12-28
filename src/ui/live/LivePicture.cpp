#include "ui/live/LivePicture.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <utility>

#include "core/live/ActivityWords.h"
#include "core/live/Language.h"
#include "core/model/TempoMap.h"
#include "core/util/Files.h"
#include "ui/Theme.h"
#include "ui/util/UiText.h"

namespace maxdaw::ui {

namespace {

constexpr int kNamesWidth = 132;
constexpr int kRulerHeight = 20;
constexpr int kLowestLane = 22;
constexpr int kHighestLane = 64;
constexpr std::int64_t kGlowMs = 6000;
constexpr int kFramesPerSecond = 20;
constexpr std::size_t kTellingName = 3;  // scripts call every track "k"
constexpr double kShortest = 8;          // seconds that are shown at least
constexpr int kDragFrom = 4;             // pixels: less is a click, or a hand that shakes

juce::Path triangle(juce::Rectangle<float> box) {
  juce::Path path;
  path.addTriangle(box.getX(), box.getY(), box.getX(), box.getBottom(), box.getRight(), box.getCentreY());
  return path;
}

}  // namespace

LivePicture::LivePicture() {
  addAndMakeVisible(notes_);
  notes_.setBufferedToImage(true);
}

void LivePicture::show(const live::Song* song, const LiveModel::Snapshot& snapshot) {
  std::vector<Lane> lanes;
  std::vector<Glow> glows;
  std::vector<Sweep> sweeps;
  std::string shown;
  std::shared_ptr<const Project> ruler;
  double length = kShortest;
  if (song != nullptr) {
    // What there is to hear of an instrument: what the agent has handed over, else the newest
    // recording of all of it, else the newest one.
    std::map<std::string, std::string> takes;
    for (const live::Take& take : song->together()) takes.emplace(files::lowerCase(take.what), take.id);
    for (const live::Take& take : song->recordings)
      if (!take.what.empty()) takes.emplace(files::lowerCase(take.what), take.id);
    const auto takeOf = [&](const std::string& name) {
      const auto found = takes.find(files::lowerCase(name));
      return found == takes.end() ? std::string() : found->second;
    };
    std::size_t number = 0;
    double longest = -1;
    for (const live::HostSeen* host : hostsToShow(*song, snapshot.projects)) {
      const auto project = snapshot.projects.at(host->pid);
      const std::size_t part = number++;
      double end = 0;
      for (const Track& track : project->tracks) {
        Lane lane;
        lane.pid = host->pid;
        lane.number = host->number;
        lane.track = track.id;
        lane.key = partOf(*host) + "\n" + track.id;
        lane.project = project;
        lane.data = &track;
        lane.colour = theme::trackColour(toJuce(track.color));
        lane.name = toJuce(track.name);
        if (!host->part.empty()) {
          if (track.name.size() < kTellingName)
            lane.name = toJuce(host->part);
          else if (project->tracks.size() > 1)
            lane.name = toJuce(host->part + ": " + track.name);
          lane.take = takeOf(host->part);  // recordings of such a host are of its part
          // The first track of every project has the same colour.
          if (track.color == defaultTrackColor(0)) lane.colour = theme::trackColour(toJuce(defaultTrackColor(part)));
        } else {
          lane.take = takeOf(track.name);
        }
        for (const Clip& clip : track.clips) end = std::max(end, beatsToSeconds(*project, clip.end()));
        lanes.push_back(std::move(lane));
      }
      length = std::max(length, end);
      if (end > longest) {
        longest = end;
        ruler = project;
      }
      shown += std::to_string(host->pid) + ":" + std::to_string(reinterpret_cast<std::uintptr_t>(project.get())) + ";";
    }
    for (const live::FeedLine& line : song->feed)
      if (!line.human && line.pid != 0 && !line.tracks.empty() && live::nowMs() - line.at < kGlowMs)
        glows.push_back({line.pid, line.tracks, line.clips, line.at});
    for (const live::Doing& doing : song->doing) {
      const auto found = snapshot.projects.find(doing.pid);
      if (!doing.recording || found == snapshot.projects.end()) continue;
      Sweep sweep{doing.pid, beatsToSeconds(*found->second, doing.startBeat), beatsToSeconds(*found->second, doing.endBeat),
                  beatsToSeconds(*found->second, doing.beat), 0};
      sweep.shown = sweep.from;
      for (const Sweep& before : sweeps_)
        if (before.pid == sweep.pid && before.from == sweep.from && before.shown <= sweep.at) sweep.shown = before.shown;
      sweeps.push_back(sweep);
    }
  }
  for (std::optional<Selection>* selection : {&selection_, &anchor_})
    if (*selection) carryOver(**selection, lanes);
  lanes_ = std::move(lanes);
  ruler_ = std::move(ruler);
  glows_ = std::move(glows);
  sweeps_ = std::move(sweeps);
  length_ = length;
  for (const Lane& lane : lanes_) shown += lane.take.empty() ? "-" : "+";
  if (anchor_ && laneOf(anchor_->lanes.front()) < 0) anchor_.reset();
  if (shown != shown_) {
    shown_ = std::move(shown);
    notes_.repaint();
  }
  if (!glows_.empty() || !sweeps_.empty()) startTimerHz(kFramesPerSecond);
  repaint();
  if (selection_ && std::all_of(selection_->lanes.begin(), selection_->lanes.end(), [this](const std::string& key) { return laneOf(key) < 0; })) clearSelection();
}

int LivePicture::heightNeeded() const { return kRulerHeight + kLowestLane * static_cast<int>(lanes_.size()); }

juce::String LivePicture::about() const {
  if (!selection_ || lanes_.empty()) return {};
  std::vector<std::string> names;
  for (const Lane& lane : lanes_) {
    if (std::find(selection_->lanes.begin(), selection_->lanes.end(), lane.key) == selection_->lanes.end()) continue;
    if (names.empty() || names.back() != toStd(lane.name)) names.push_back(toStd(lane.name));
  }
  if (names.empty()) return {};
  std::string text = names.size() == lanes_.size() && names.size() > 1 ? live::say("everything", "tudo") : live::nameList(names);
  if (selection_->to > selection_->from) text += ", " + live::barsText(*selection_->project, selection_->from, selection_->to);
  return toJuce(text);
}

void LivePicture::carryOver(Selection& selection, const std::vector<Lane>& lanes) const {
  const auto find = [](const std::vector<Lane>& all, const std::string& key) { return std::find_if(all.begin(), all.end(), [&](const Lane& lane) { return lane.key == key; }); };
  // A project that gets a folder is known by that from then on.
  const auto renew = [&](std::string& key) {
    if (find(lanes, key) != lanes.end()) return;
    const auto before = find(lanes_, key);
    if (before == lanes_.end()) return;
    const auto now = std::find_if(lanes.begin(), lanes.end(), [&](const Lane& lane) { return lane.pid == before->pid && lane.number == before->number && lane.track == before->track; });
    if (now != lanes.end()) key = now->key;
  };
  renew(selection.of);
  for (std::string& key : selection.lanes) renew(key);
  if (const auto lane = find(lanes, selection.of); lane != lanes.end()) selection.project = lane->project;
}

void LivePicture::clearSelection() {
  if (!selection_) return;
  selection_.reset();
  repaint();
  if (onSelection) onSelection();
}

// --- where things are --------------------------------------------------------------------

void LivePicture::resized() { notes_.setBounds(getLocalBounds()); }

juce::Rectangle<int> LivePicture::laneArea(int index) const {
  const int count = std::max(1, static_cast<int>(lanes_.size()));
  const int height = juce::jlimit(kLowestLane, kHighestLane, (getHeight() - kRulerHeight) / count);
  return {0, kRulerHeight + index * height, getWidth(), height};
}

int LivePicture::laneAt(int y) const {
  return lanes_.empty() ? 0 : juce::jlimit(0, static_cast<int>(lanes_.size()) - 1, (y - kRulerHeight) / laneArea(0).getHeight());
}

int LivePicture::laneOf(const std::string& key) const {
  const auto found = std::find_if(lanes_.begin(), lanes_.end(), [&](const Lane& lane) { return lane.key == key; });
  return found == lanes_.end() ? -1 : static_cast<int>(found - lanes_.begin());
}

float LivePicture::xOf(double seconds) const {
  return static_cast<float>(kNamesWidth + seconds / std::max(length_, 0.1) * (getWidth() - kNamesWidth - 6));
}

double LivePicture::secondsAt(int x) const {
  return juce::jlimit(0.0, length_, (x - kNamesWidth) * length_ / std::max(1, getWidth() - kNamesWidth - 6));
}

juce::Range<double> LivePicture::barAround(int lane, double seconds) const {
  const Project& project = *lanes_[static_cast<std::size_t>(lane)].project;
  // The end of the picture is already the bar after the last.
  const int bar = beatToBarPosition(project, secondsToBeats(project, std::clamp(seconds, 0.0, length_ - 0.001))).bar;
  return {barToBeat(project, bar), barToBeat(project, bar + 1)};
}

// --- painting ----------------------------------------------------------------------------

void LivePicture::paint(juce::Graphics& g) {
  g.fillAll(theme::background);
  if (!lanes_.empty()) return;
  g.setColour(theme::textDim);
  g.setFont(theme::font(14.0f));
  g.drawFittedText(toJuce(live::say("The song shows here as soon as an agent writes or records something.",
                                    "A música aparece aqui assim que um agente escrever ou gravar alguma coisa.")),
                   getLocalBounds().reduced(24), juce::Justification::centred, 3);
}

void LivePicture::Notes::paint(juce::Graphics& g) {
  if (owner_.lanes_.empty()) return;
  owner_.paintRuler(g);
  for (int i = 0; i < static_cast<int>(owner_.lanes_.size()); ++i)
    owner_.paintLane(g, owner_.lanes_[static_cast<std::size_t>(i)], owner_.laneArea(i), i % 2 == 0);
}

void LivePicture::paintRuler(juce::Graphics& g) const {
  g.setColour(theme::panel);
  g.fillRect(0, 0, getWidth(), kRulerHeight);
  // The bars of the longest project; others may have a tempo of their own.
  const Project& project = *ruler_;
  const int last = beatToBarPosition(project, secondsToBeats(project, length_ - 0.001)).bar;
  int step = 1;
  while (step < last && xOf(beatsToSeconds(project, barToBeat(project, 1 + step))) - xOf(0) < 34.0f) step *= 2;
  g.setFont(theme::font(10.5f));
  for (int bar = 1; bar <= last; bar += step) {
    const float x = xOf(beatsToSeconds(project, barToBeat(project, bar)));
    g.setColour(theme::gridBar);
    g.fillRect(x, 4.0f, 1.0f, static_cast<float>(kRulerHeight - 4));
    g.setColour(theme::textDim);
    g.drawText(juce::String(bar), juce::Rectangle<float>(x + 3.0f, 0.0f, 32.0f, static_cast<float>(kRulerHeight)), juce::Justification::centredLeft, false);
  }
}

void LivePicture::paintLane(juce::Graphics& g, const Lane& lane, juce::Rectangle<int> area, bool even) const {
  g.setColour(even ? theme::lane : theme::laneAlt);
  g.fillRect(area.withTrimmedBottom(1));

  auto name = area.removeFromLeft(kNamesWidth).withTrimmedBottom(1);
  g.setColour(theme::panel);
  g.fillRect(name);
  g.setColour(lane.colour.withAlpha(lane.data->mute ? 0.35f : 1.0f));
  g.fillRect(name.removeFromLeft(3));
  if (!lane.take.empty()) {
    g.setColour(theme::textDim);
    g.fillPath(triangle(name.removeFromRight(18).toFloat().withSizeKeepingCentre(8.0f, 9.0f)));
  }
  g.setColour(lane.data->mute ? theme::textDim : theme::text);
  g.setFont(theme::font(12.0f));
  g.drawText(lane.name, name.reduced(6, 0), juce::Justification::centredLeft, true);

  const Project& project = *lane.project;
  const float alpha = lane.data->mute ? 0.4f : 1.0f;
  for (const Clip& clip : lane.data->clips) {
    const float x0 = xOf(beatsToSeconds(project, clip.start));
    const float x1 = xOf(beatsToSeconds(project, clip.end()));
    const juce::Rectangle<float> box(x0, static_cast<float>(area.getY()) + 1.0f, std::max(2.0f, x1 - x0 - 1.0f), static_cast<float>(area.getHeight()) - 3.0f);
    g.setColour(lane.colour.withMultipliedSaturation(0.75f).withMultipliedBrightness(0.45f).withAlpha(alpha));
    g.fillRoundedRectangle(box, 2.5f);
    g.setColour(lane.colour.brighter(0.6f).withAlpha(alpha));
    if (clip.type == ClipType::Audio) {
      g.fillRect(box.getX() + 2.0f, box.getCentreY(), std::max(0.0f, box.getWidth() - 4.0f), 1.0f);
      if (box.getWidth() > 40.0f) {
        g.setFont(theme::font(10.5f));
        g.drawText(toJuce(clip.name.empty() ? clip.file : clip.name), box.reduced(4.0f, 0.0f).withTrimmedBottom(box.getHeight() * 0.45f), juce::Justification::centredLeft, true);
      }
      continue;
    }
    if (clip.notes.empty()) continue;
    const auto [low, high] = std::minmax_element(clip.notes.begin(), clip.notes.end(), [](const Note& a, const Note& b) { return a.pitch < b.pitch; });
    // At least an octave, so that one note is not a wall.
    const int span = std::max(12, high->pitch - low->pitch);
    const int bottom = low->pitch - (span - (high->pitch - low->pitch)) / 2;
    const auto inner = box.reduced(1.0f, 2.5f);
    const float row = inner.getHeight() / static_cast<float>(span + 1);
    for (const Note& note : clip.notes) {
      if (note.start >= clip.length) continue;
      const float left = xOf(beatsToSeconds(project, clip.start + note.start));
      const float right = xOf(beatsToSeconds(project, clip.start + std::min(note.start + note.length, clip.length)));
      const float y = inner.getBottom() - (static_cast<float>(note.pitch - bottom) + 1.0f) * row;
      g.fillRect(left, y, std::max(1.2f, right - left - 0.5f), juce::jlimit(1.2f, 4.0f, row));
    }
  }
}

void LivePicture::paintOverChildren(juce::Graphics& g) {
  if (lanes_.empty()) return;
  const std::int64_t now = live::nowMs();
  for (int i = 0; i < static_cast<int>(lanes_.size()); ++i) {
    const Lane& lane = lanes_[static_cast<std::size_t>(i)];
    const auto area = laneArea(i).withTrimmedBottom(1);
    float light = 0;
    for (const Glow& glow : glows_) {
      if (glow.pid != lane.pid || std::find(glow.tracks.begin(), glow.tracks.end(), lane.track) == glow.tracks.end()) continue;
      const float strength = juce::jlimit(0.0f, 1.0f, 1.0f - static_cast<float>(now - glow.at) / static_cast<float>(kGlowMs));
      light = std::max(light, strength);
      for (const Clip& clip : lane.data->clips) {
        if (std::find(glow.clips.begin(), glow.clips.end(), clip.id) == glow.clips.end()) continue;
        const float x0 = xOf(beatsToSeconds(*lane.project, clip.start));
        const float x1 = xOf(beatsToSeconds(*lane.project, clip.end()));
        const juce::Rectangle<float> box(x0, static_cast<float>(area.getY()) + 1.0f, std::max(2.0f, x1 - x0 - 1.0f), static_cast<float>(area.getHeight()) - 2.0f);
        g.setColour(theme::solo.withAlpha(0.28f * strength));
        g.fillRoundedRectangle(box, 2.5f);
        g.setColour(theme::solo.withAlpha(0.9f * strength));
        g.drawRoundedRectangle(box, 2.5f, 1.5f);
      }
    }
    if (light > 0) {
      g.setColour(theme::solo.withAlpha(0.22f * light));
      g.fillRect(area.withWidth(kNamesWidth));
    }
    for (const Sweep& sweep : sweeps_) {
      if (sweep.pid != lane.pid) continue;
      const float x0 = xOf(sweep.from);
      const float x = xOf(sweep.shown);
      g.setColour(theme::record.withAlpha(0.16f));
      g.fillRect(x0, static_cast<float>(area.getY()), std::max(0.0f, x - x0), static_cast<float>(area.getHeight()));
      g.setColour(theme::record);
      g.fillRect(x - 1.0f, static_cast<float>(area.getY()), 2.0f, static_cast<float>(area.getHeight()));
    }
  }
  if (selection_) {
    const bool stretch = selection_->to > selection_->from;
    const float x0 = stretch ? xOf(beatsToSeconds(*selection_->project, selection_->from)) : 0.0f;
    const float x1 = stretch ? xOf(beatsToSeconds(*selection_->project, selection_->to)) : static_cast<float>(getWidth());
    const auto selected = [this](int lane) {
      return lane < static_cast<int>(lanes_.size()) &&
             std::find(selection_->lanes.begin(), selection_->lanes.end(), lanes_[static_cast<std::size_t>(lane)].key) != selection_->lanes.end();
    };
    for (int first = 0; first < static_cast<int>(lanes_.size()); ++first) {
      if (!selected(first)) continue;
      int last = first;
      while (selected(last + 1)) ++last;
      const int top = laneArea(first).getY();
      const juce::Rectangle<float> box(x0, static_cast<float>(top), x1 - x0, static_cast<float>(laneArea(last).getBottom() - top - 1));
      g.setColour(theme::timeSelection.withAlpha(0.18f));
      g.fillRect(box);
      g.setColour(theme::timeSelection.withAlpha(0.9f));
      g.drawRect(box, 1.5f);
      first = last;
    }
  }
}

void LivePicture::timerCallback() {
  const std::int64_t now = live::nowMs();
  std::erase_if(glows_, [&](const Glow& glow) { return now - glow.at >= kGlowMs; });
  for (Sweep& sweep : sweeps_) sweep.shown += (sweep.at - sweep.shown) * 0.25;
  if (glows_.empty() && sweeps_.empty()) stopTimer();
  repaint();
}

// --- pointing at something ---------------------------------------------------------------

void LivePicture::mouseMove(const juce::MouseEvent& event) {
  const bool playable = !lanes_.empty() && event.y >= kRulerHeight && event.x < kNamesWidth && event.x > kNamesWidth - 22 &&
                        !lanes_[static_cast<std::size_t>(laneAt(event.y))].take.empty();
  setMouseCursor(playable ? juce::MouseCursor::PointingHandCursor : juce::MouseCursor::NormalCursor);
}

void LivePicture::mouseDown(const juce::MouseEvent& event) {
  anchor_.reset();
  if (lanes_.empty() || event.y >= laneArea(static_cast<int>(lanes_.size()) - 1).getBottom()) {
    clearSelection();
    return;
  }
  const int lane = laneAt(event.y);
  const Lane& pointed = lanes_[static_cast<std::size_t>(lane)];
  if (event.x < kNamesWidth && event.x > kNamesWidth - 22 && !pointed.take.empty() && onPlay) {
    onPlay(std::string(pointed.take));  // a copy: playing may replace the lanes
    return;
  }
  pressed_ = event.getPosition();
  if (event.x < kNamesWidth) {
    // The whole track.
    anchor_ = Selection{{pointed.key}, pointed.key, pointed.project, 0, 0};
  } else {
    const auto bar = barAround(lane, secondsAt(event.x));
    anchor_ = Selection{{pointed.key}, pointed.key, pointed.project, bar.getStart(), bar.getEnd()};
  }
}

void LivePicture::mouseDrag(const juce::MouseEvent& event) {
  if (!anchor_ || (event.getDistanceFromDragStart() < kDragFrom && !selection_)) return;
  select(event.getPosition());
}

void LivePicture::mouseUp(const juce::MouseEvent& event) {
  if (!anchor_) return;
  const bool selects = event.getDistanceFromDragStart() >= kDragFrom || event.x < kNamesWidth;
  if (selects) select(event.getPosition());
  anchor_.reset();
  if (!selects)
    clearSelection();  // a click beside it
  else if (onSelection)
    onSelection();  // now that the mouse is up
}

void LivePicture::select(juce::Point<int> to) {
  const int from = laneOf(anchor_->lanes.front());
  if (from < 0) return;
  // Straight along one lane stays in it, also when the lanes have moved a little meanwhile.
  const int lane = std::abs(to.y - pressed_.y) < kDragFrom ? from : laneAt(to.y);
  Selection next = *anchor_;
  next.lanes.clear();
  for (int i = std::min(from, lane); i <= std::max(from, lane); ++i) next.lanes.push_back(lanes_[static_cast<std::size_t>(i)].key);
  if (pressed_.x >= kNamesWidth) {
    const auto bar = barAround(from, secondsAt(to.x));
    next.from = std::min(anchor_->from, bar.getStart());
    next.to = std::max(anchor_->to, bar.getEnd());
  }
  selection_ = next;
  repaint();
  if (onSelection) onSelection();
}

}  // namespace maxdaw::ui
