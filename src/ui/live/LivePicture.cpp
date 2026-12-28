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

constexpr int kLowestLane = 24;
constexpr int kHighestLane = 58;
constexpr int kFamilyHeight = 17;
constexpr std::size_t kFamiliesFrom = 4;  // lanes: fewer are seen at once
constexpr int kButton = 19;
constexpr int kButtonGap = 3;
constexpr int kBarWidth = 4;  // in front of the name
constexpr int kLampRoom = 10;  // between the two, for the lamp of a recording
constexpr std::int64_t kGlowMs = 6000;
constexpr int kFramesPerSecond = 20;
constexpr double kShortest = 8;  // seconds that are shown at least
constexpr int kDragFrom = 4;     // pixels: less is a click, or a hand that shakes
constexpr float kNotHeard = 0.28f;
constexpr float kNotRecorded = 0.55f;

juce::String speak(const char* english, const char* portuguese) { return toJuce(live::say(english, portuguese)); }

void paintButton(juce::Graphics& g, juce::Rectangle<int> box, const juce::String& letter, bool on, juce::Colour colour) {
  g.setColour(on ? colour : look::raised.withAlpha(0.75f));
  g.fillRoundedRectangle(box.toFloat(), 4.0f);
  g.setColour(on ? look::night : look::textDim);
  g.setFont(theme::font(11.0f, true));
  g.drawText(letter, box, juce::Justification::centred, false);
}

}  // namespace

LivePicture::LivePicture(const SongWaves* waves) : waves_(waves) {
  addAndMakeVisible(notes_);
  notes_.setBufferedToImage(true);
}

void LivePicture::show(const live::Song* song, const LiveModel::Snapshot& snapshot) {
  SongLines next;
  std::vector<Glow> glows;
  std::vector<Sweep> sweeps;
  std::map<std::string, live::Take> takes;
  if (song != nullptr) {
    next = SongLines::of(*song, snapshot);
    for (const Lane& lane : next.lines)
      if (lane.data == nullptr || lane.data->clips.empty())
        if (const live::Take* take = song->findTake(lane.take)) takes[take->id] = *take;
    for (const live::FeedLine& line : song->feed)
      if (!line.human && line.pid != 0 && !line.tracks.empty() && live::nowMs() - line.at < kGlowMs)
        glows.push_back({line.pid, line.tracks, line.clips, line.at, line.by});
    for (const live::Doing& doing : song->doing) {
      const auto found = snapshot.projects.find(doing.pid);
      if (!doing.recording || found == snapshot.projects.end()) continue;
      const Project& project = *found->second;
      Sweep sweep{doing.pid, doing.sounding, doing.by, doing.take.id, beatsToSeconds(project, doing.startBeat), beatsToSeconds(project, doing.endBeat), beatsToSeconds(project, doing.beat), 0};
      sweep.shown = sweep.from;
      for (const Sweep& before : sweeps_)
        if (before.pid == sweep.pid && before.from == sweep.from && before.shown <= sweep.at) sweep.shown = before.shown;
      if (!doing.take.id.empty()) takes[doing.take.id] = doing.take;
      sweeps.push_back(std::move(sweep));
    }
  }
  for (std::optional<Selection>* selection : {&selection_, &anchor_})
    if (*selection) carryOver(**selection, next.lines);
  std::string shown;
  for (const Lane& lane : next.lines) {
    shown += lane.key + lane.take + std::to_string(reinterpret_cast<std::uintptr_t>(lane.data)) + (lane.isHeard() ? "+" : "-");
    if (const auto take = takes.find(lane.take); take != takes.end()) shown += std::to_string(take->second.seconds);
  }
  length_ = std::max(kShortest, next.seconds);
  song_ = std::move(next);
  takes_ = std::move(takes);
  glows_ = std::move(glows);
  sweeps_ = std::move(sweeps);
  shown += std::to_string(length_);
  if (anchor_ && laneOf(anchor_->lanes.front()) < 0) anchor_.reset();
  if (shown != shown_) {
    shown_ = std::move(shown);
    notes_.repaint();
  }
  layOut();
  placeHand();
  if (isMoving()) startTimerHz(kFramesPerSecond);
  repaint();
  if (selection_ && std::all_of(selection_->lanes.begin(), selection_->lanes.end(), [this](const std::string& key) { return laneOf(key) < 0; })) clearSelection();
}

void LivePicture::setPlayback(const Playback& playback) {
  const bool moves = playback.id != playback_.id || playback.at != playback_.at || playback.levels != playback_.levels;
  const bool another = playback.id != playback_.id;
  playback_ = playback;
  if (another) notes_.repaint();  // its button
  if (moves) repaint();
}

void LivePicture::setHearing(const TakePlayer::Hearing& hearing) {
  if (hearing == hearing_) return;
  hearing_ = hearing;
  notes_.repaint();
}

void LivePicture::wavesChanged() {
  notes_.repaint();
  repaint();
}

juce::String LivePicture::about() const {
  if (!selection_ || lanes().empty()) return {};
  std::vector<std::string> names;
  for (const Lane& lane : lanes()) {
    if (std::find(selection_->lanes.begin(), selection_->lanes.end(), lane.key) == selection_->lanes.end()) continue;
    if (names.empty() || names.back() != toStd(lane.name)) names.push_back(toStd(lane.name));
  }
  if (names.empty()) return {};
  std::string text = names.size() == lanes().size() && names.size() > 1 ? live::say("everything", "tudo") : live::nameList(names);
  if (selection_->to > selection_->from) text += ", " + live::barsText(*selection_->project, selection_->from, selection_->to);
  return toJuce(text);
}

void LivePicture::carryOver(Selection& selection, const std::vector<Lane>& next) const {
  const auto find = [](const std::vector<Lane>& all, const std::string& key) { return std::find_if(all.begin(), all.end(), [&](const Lane& lane) { return lane.key == key; }); };
  // A project that gets a folder is known by that from then on.
  const auto renew = [&](std::string& key) {
    if (find(next, key) != next.end()) return;
    const auto before = find(lanes(), key);
    if (before == lanes().end()) return;
    const auto now = std::find_if(next.begin(), next.end(), [&](const Lane& lane) {
      return std::any_of(lane.sources.begin(), lane.sources.end(), [&](const SongLine::Source& a) {
        return std::any_of(before->sources.begin(), before->sources.end(), [&](const SongLine::Source& b) { return a.pid == b.pid && a.number == b.number && a.track == b.track; });
      });
    });
    if (now != next.end()) key = now->key;
  };
  renew(selection.of);
  for (std::string& key : selection.lanes) renew(key);
  if (const auto lane = find(next, selection.of); lane != next.end() && lane->project != nullptr) selection.project = lane->project;
}

void LivePicture::clearSelection() {
  if (!selection_) return;
  selection_.reset();
  repaint();
  if (onSelection) onSelection();
}

std::vector<SongWaves::Wanted> LivePicture::wavesWanted() const {
  std::vector<SongWaves::Wanted> wanted;
  for (const Sweep& sweep : sweeps_)
    if (const auto take = takes_.find(sweep.take); take != takes_.end()) wanted.push_back(SongWaves::of(take->second));
  for (const Lane& lane : lanes()) {
    if (lane.sound != nullptr)
      for (const TrackSound::Piece& piece : lane.sound->pieces) wanted.push_back(SongWaves::of(piece.file));
    else if (const auto take = takes_.find(lane.take); take != takes_.end())
      wanted.push_back(SongWaves::of(take->second));
  }
  return wanted;
}

// --- where things are --------------------------------------------------------------------

void LivePicture::resized() {
  notes_.setBounds(getLocalBounds());
  layOut();
  placeHand();
}

look::TimeScale LivePicture::scale() const { return {look::TimeScale::namesIn(getWidth()), getWidth(), length_}; }

int LivePicture::heightNeeded() const { return kLowestLane * static_cast<int>(lanes().size()) + kFamilyHeight * static_cast<int>(families_.size()); }

void LivePicture::layOut() {
  families_.clear();
  std::vector<std::size_t> begins;  // of a family
  for (std::size_t i = 0; i < lanes().size(); ++i)
    if (i == 0 || lanes()[i].family != lanes()[i - 1].family) begins.push_back(i);
  const bool captions = lanes().size() >= kFamiliesFrom && begins.size() > 1;
  const int count = std::max(1, static_cast<int>(lanes().size()));
  const int height = juce::jlimit(kLowestLane, kHighestLane, (getHeight() - (captions ? kFamilyHeight * static_cast<int>(begins.size()) : 0)) / count);
  std::vector<juce::Rectangle<int>> places;
  int y = 0;
  for (std::size_t i = 0; i < lanes().size(); ++i) {
    if (captions && std::find(begins.begin(), begins.end(), i) != begins.end()) {
      families_.emplace_back(y, toJuce(live::familyName(lanes()[i].family)));
      y += kFamilyHeight;
    }
    places.push_back({0, y, getWidth(), height});
    y += height;
  }
  if (places == places_) return;
  places_ = std::move(places);
  notes_.repaint();
}

juce::Rectangle<int> LivePicture::boundsOf(int lane) const { return lane >= 0 && lane < static_cast<int>(places_.size()) ? places_[static_cast<std::size_t>(lane)] : juce::Rectangle<int>(); }

juce::Rectangle<int> LivePicture::playOf(int lane) const {
  const auto area = boundsOf(lane);
  if (area.isEmpty() || !lanes()[static_cast<std::size_t>(lane)].isHeard()) return {};
  return juce::Rectangle<int>(scale().names - kButton - 6, area.getY(), kButton, area.getHeight() - 1).withSizeKeepingCentre(kButton, kButton);
}

juce::Rectangle<int> LivePicture::soloOf(int lane) const {
  const auto area = boundsOf(lane);
  return juce::Rectangle<int>(scale().names - 6 - 2 * kButton - kButtonGap, area.getY(), kButton, area.getHeight() - 1).withSizeKeepingCentre(kButton, kButton);
}

juce::Rectangle<int> LivePicture::muteOf(int lane) const { return soloOf(lane).translated(-kButton - kButtonGap, 0); }

int LivePicture::laneAt(int y) const {
  for (std::size_t i = 0; i < places_.size(); ++i)
    if (y < places_[i].getBottom()) return static_cast<int>(i);
  return std::max(0, static_cast<int>(places_.size()) - 1);
}

int LivePicture::laneOf(const std::string& key) const {
  const auto found = std::find_if(lanes().begin(), lanes().end(), [&](const Lane& lane) { return lane.key == key; });
  return found == lanes().end() ? -1 : static_cast<int>(found - lanes().begin());
}

juce::Range<double> LivePicture::barAround(int lane, double seconds) const {
  const auto& own = lanes()[static_cast<std::size_t>(lane)].project;
  const auto& project = own != nullptr ? own : song_.ruler;
  if (project == nullptr) return {};
  // The end of the picture is already the bar after the last.
  const int bar = beatToBarPosition(*project, secondsToBeats(*project, std::clamp(seconds, 0.0, length_ - 0.001))).bar;
  return {barToBeat(*project, bar), barToBeat(*project, bar + 1)};
}

bool LivePicture::isSwept(const Lane& lane, const Sweep& sweep) const {
  return lane.isHeardIn(sweep.pid, sweep.sounding);
}

bool LivePicture::isAudible(const Lane& lane) const {
  if (lane.data != nullptr && lane.data->mute) return false;
  // Alone is only what is still there.
  const bool alone = std::any_of(lanes().begin(), lanes().end(), [this](const Lane& each) { return isAlone(each); });
  return alone ? isAlone(lane) : !isMuted(lane);
}

// --- the agent at work -------------------------------------------------------------------

void LivePicture::placeHand() {
  const look::TimeScale time = scale();
  std::optional<Hand> next;
  const auto put = [&](int lane, double seconds, const std::string& by, juce::Colour colour) {
    const auto area = boundsOf(lane);
    next = Hand{lanes()[static_cast<std::size_t>(lane)].key, {}, {time.xOf(seconds), static_cast<float>(area.getCentreY())}, toJuce(by), colour, 1.0f};
  };
  for (const Sweep& sweep : sweeps_)
    for (std::size_t i = 0; i < lanes().size() && !next; ++i)
      if (isSwept(lanes()[i], sweep)) put(static_cast<int>(i), sweep.shown, sweep.by, look::record);
  if (!next && !glows_.empty()) {
    const Glow& glow = *std::max_element(glows_.begin(), glows_.end(), [](const Glow& a, const Glow& b) { return a.at < b.at; });
    for (std::size_t i = 0; i < lanes().size() && !next; ++i) {
      const Lane& lane = lanes()[i];
      if (std::none_of(glow.tracks.begin(), glow.tracks.end(), [&](const std::string& track) { return lane.isFrom(glow.pid, track); })) continue;
      double at = 0;
      if (lane.data != nullptr && lane.project != nullptr)
        for (const Clip& clip : lane.data->clips)
          if (std::find(glow.clips.begin(), glow.clips.end(), clip.id) != glow.clips.end()) at = beatsToSeconds(*lane.project, clip.start);
      put(static_cast<int>(i), at, glow.by, look::cyan);
    }
  }
  if (next) next->at = hand_ ? hand_->at : next->to;
  hand_ = std::move(next);
}

bool LivePicture::isMoving() const { return !glows_.empty() || !sweeps_.empty(); }

void LivePicture::timerCallback() {
  const std::int64_t now = live::nowMs();
  std::erase_if(glows_, [&](const Glow& glow) { return now - glow.at >= kGlowMs; });
  for (Sweep& sweep : sweeps_) sweep.shown += (sweep.at - sweep.shown) * 0.25;
  placeHand();
  if (hand_) hand_->at += (hand_->to - hand_->at) * 0.3f;
  if (!isMoving()) stopTimer();
  repaint();
}

// --- painting ----------------------------------------------------------------------------

void LivePicture::paint(juce::Graphics& g) {
  if (!lanes().empty()) return;
  g.setColour(look::textDim);
  g.setFont(theme::font(14.0f));
  g.drawFittedText(speak("The instruments show here as soon as an agent writes or records something.", "Os instrumentos aparecem aqui assim que um agente escrever ou gravar alguma coisa."),
                   getLocalBounds().reduced(24), juce::Justification::centred, 3);
}

void LivePicture::Notes::paint(juce::Graphics& g) {
  const int names = owner_.scale().names;
  for (const auto& [y, name] : owner_.families_) {
    const juce::Rectangle<int> line(0, y, getWidth(), kFamilyHeight);
    g.setColour(look::textFaint);
    g.setFont(theme::font(10.5f, true));
    g.drawText(toJuce(files::upperCase(toStd(name))), line.withTrimmedLeft(10).withWidth(names - 14), juce::Justification::centredLeft, true);
    g.setColour(look::cardEdge.withAlpha(0.8f));
    g.fillRect(names, line.getCentreY(), getWidth() - names - look::TimeScale::kRest, 1);
  }
  for (int i = 0; i < static_cast<int>(owner_.lanes().size()); ++i) owner_.paintLane(g, i);
}

void LivePicture::paintNames(juce::Graphics& g, const Lane& lane, int index) const {
  auto area = boundsOf(index).withTrimmedBottom(1).withWidth(scale().names);
  const bool audible = isAudible(lane);
  g.setColour(lane.colour.withAlpha(audible ? 1.0f : 0.35f));
  g.fillRoundedRectangle(area.removeFromLeft(kBarWidth).toFloat().reduced(0.0f, 1.0f), 2.0f);
  paintButton(g, muteOf(index), "M", isMuted(lane), look::mute);
  paintButton(g, soloOf(index), "S", isAlone(lane), look::solo);
  if (const auto play = playOf(index); !play.isEmpty()) {
    const bool plays = !playback_.id.empty() && (playback_.id == lane.take || playback_.id == SongLines::trackId(lane));
    g.setColour(plays ? look::good : look::textDim);
    const auto box = play.toFloat().withSizeKeepingCentre(9.0f, 10.0f);
    if (plays)
      g.fillRoundedRectangle(box.withSizeKeepingCentre(8.0f, 8.0f), 1.5f);
    else
      g.fillPath(look::arrow(box));
  }
  g.setColour((audible && lane.isHeard() ? look::text : look::textDim).withAlpha(audible ? 1.0f : 0.6f));
  g.setFont(theme::font(12.5f));
  g.drawText(lane.name, area.withRight(muteOf(index).getX() - 4).withTrimmedLeft(kLampRoom), juce::Justification::centredLeft, true);
}

bool LivePicture::paintWave(juce::Graphics& g, const std::string& id, juce::Rectangle<float> box, double from, double seconds, juce::Colour ink, float loudest) const {
  const auto wave = waves_ == nullptr ? nullptr : waves_->find(id);
  if (wave == nullptr || wave->peaks.empty() || seconds <= 0 || box.getWidth() < 1) return false;
  const float top = loudest > 0 ? loudest : wave->highest;
  if (top <= 0) return true;  // silence
  const float half = box.getHeight() * 0.5f;
  const double perPixel = seconds / box.getWidth() * wave->perSecond;
  juce::Path upper;
  std::vector<float> heights;
  for (int x = 0; x <= static_cast<int>(box.getWidth()); ++x) {
    const auto first = static_cast<std::ptrdiff_t>(from * wave->perSecond + x * perPixel);
    const auto last = std::max(first + 1, static_cast<std::ptrdiff_t>(from * wave->perSecond + (x + 1) * perPixel));
    float peak = 0;
    for (std::ptrdiff_t i = std::max<std::ptrdiff_t>(0, first); i < std::min(last, static_cast<std::ptrdiff_t>(wave->peaks.size())); ++i) peak = std::max(peak, wave->peaks[static_cast<std::size_t>(i)]);
    // Quiet passages are to be seen too.
    heights.push_back(std::max(0.5f, half * std::pow(std::min(1.0f, peak / top), 0.6f)));
  }
  const float middle = box.getCentreY();
  upper.startNewSubPath(box.getX(), middle);
  for (std::size_t x = 0; x < heights.size(); ++x) upper.lineTo(box.getX() + static_cast<float>(x), middle - heights[x]);
  for (std::size_t x = heights.size(); x-- > 0;) upper.lineTo(box.getX() + static_cast<float>(x), middle + heights[x]);
  upper.closeSubPath();
  g.setColour(ink);
  g.fillPath(upper);
  return true;
}

void LivePicture::paintNotes(juce::Graphics& g, const Lane& lane, const Clip& clip, juce::Rectangle<float> box, juce::Colour ink) const {
  if (clip.notes.empty()) return;
  const look::TimeScale time = scale();
  const auto [low, high] = std::minmax_element(clip.notes.begin(), clip.notes.end(), [](const Note& a, const Note& b) { return a.pitch < b.pitch; });
  // At least an octave, so that one note is not a wall.
  const int span = std::max(12, high->pitch - low->pitch);
  const int bottom = low->pitch - (span - (high->pitch - low->pitch)) / 2;
  const auto inner = box.reduced(1.0f, 2.5f);
  const float row = inner.getHeight() / static_cast<float>(span + 1);
  g.setColour(ink);
  for (const Note& note : clip.notes) {
    if (note.start >= clip.length) continue;
    const float left = time.xOf(beatsToSeconds(*lane.project, clip.start + note.start));
    const float right = time.xOf(beatsToSeconds(*lane.project, clip.start + std::min(note.start + note.length, clip.length)));
    const float y = inner.getBottom() - (static_cast<float>(note.pitch - bottom) + 1.0f) * row;
    g.fillRect(left, y, std::max(1.2f, right - left - 0.5f), juce::jlimit(1.4f, 4.0f, row));
  }
}

void LivePicture::paintLane(juce::Graphics& g, int index) const {
  const Lane& lane = lanes()[static_cast<std::size_t>(index)];
  const look::TimeScale time = scale();
  const auto area = boundsOf(index).withTrimmedBottom(1);
  g.setColour(juce::Colours::white.withAlpha(0.022f));
  g.fillRoundedRectangle(area.withTrimmedLeft(time.names).withTrimmedRight(look::TimeScale::kRest / 2).toFloat(), 3.0f);
  paintNames(g, lane, index);

  const float alpha = !isAudible(lane) ? kNotHeard : lane.isHeard() ? 1.0f : kNotRecorded;
  const juce::Colour body = lane.colour.withMultipliedBrightness(0.34f).withAlpha(alpha);
  const juce::Colour ink = lane.colour.withMultipliedAlpha(alpha);
  const auto boxOf = [&](double from, double to) {
    return juce::Rectangle<float>(time.xOf(from), static_cast<float>(area.getY()) + 1.0f, std::max(2.0f, time.xOf(to) - time.xOf(from) - 1.0f), static_cast<float>(area.getHeight()) - 2.0f);
  };
  if (lane.data == nullptr || lane.data->clips.empty()) {
    const auto take = takes_.find(lane.take);
    if (take == takes_.end() || take->second.seconds <= 0) return;
    const auto box = boxOf(take->second.startSec, take->second.startSec + take->second.seconds);
    g.setColour(body);
    g.fillRoundedRectangle(box, 3.0f);
    paintWave(g, SongWaves::of(take->second).id, box.reduced(1.0f, 2.0f), 0, take->second.seconds, ink, 0);
    return;
  }
  float loudest = 0;
  if (lane.sound != nullptr && waves_ != nullptr)
    for (const TrackSound::Piece& piece : lane.sound->pieces)
      if (const auto wave = waves_->find(SongWaves::of(piece.file).id)) loudest = std::max(loudest, wave->highest);
  std::size_t piece = 0;
  for (const Clip& clip : lane.data->clips) {
    const double from = beatsToSeconds(*lane.project, clip.start);
    const double to = beatsToSeconds(*lane.project, clip.end());
    const auto box = boxOf(from, to);
    g.setColour(body);
    g.fillRoundedRectangle(box, 3.0f);
    if (clip.type != ClipType::Audio) {
      paintNotes(g, lane, clip, box, ink);
      continue;
    }
    // TrackSound::pieces are the audio clips, in the same order.
    const TrackSound::Piece* sound = lane.sound != nullptr && clip.length > 0 && piece < lane.sound->pieces.size() ? &lane.sound->pieces[piece++] : nullptr;
    if (sound != nullptr && paintWave(g, SongWaves::of(sound->file).id, box.reduced(1.0f, 2.0f), sound->offset, sound->length, ink, loudest)) continue;
    g.setColour(ink.withMultipliedAlpha(0.5f));
    g.fillRect(box.getX() + 2.0f, box.getCentreY(), std::max(0.0f, box.getWidth() - 4.0f), 1.0f);
  }
}

void LivePicture::paintOverChildren(juce::Graphics& g) {
  if (lanes().empty()) return;
  const std::int64_t now = live::nowMs();
  const look::TimeScale time = scale();
  for (int i = 0; i < static_cast<int>(lanes().size()); ++i) {
    const Lane& lane = lanes()[static_cast<std::size_t>(i)];
    const auto area = boundsOf(i).withTrimmedBottom(1);
    const auto top = static_cast<float>(area.getY());
    const auto height = static_cast<float>(area.getHeight());
    float light = 0;
    for (const Glow& glow : glows_) {
      if (std::none_of(glow.tracks.begin(), glow.tracks.end(), [&](const std::string& track) { return lane.isFrom(glow.pid, track); })) continue;
      const float strength = juce::jlimit(0.0f, 1.0f, 1.0f - static_cast<float>(now - glow.at) / static_cast<float>(kGlowMs));
      light = std::max(light, strength);
      if (lane.data == nullptr || lane.sources.front().pid != glow.pid) continue;
      for (const Clip& clip : lane.data->clips) {
        if (std::find(glow.clips.begin(), glow.clips.end(), clip.id) == glow.clips.end()) continue;
        const float x0 = time.xOf(beatsToSeconds(*lane.project, clip.start));
        const float x1 = time.xOf(beatsToSeconds(*lane.project, clip.end()));
        const juce::Rectangle<float> box(x0, top + 1.0f, std::max(2.0f, x1 - x0 - 1.0f), height - 2.0f);
        g.setColour(look::cyan.withAlpha(0.22f * strength));
        g.fillRoundedRectangle(box, 3.0f);
        g.setColour(look::cyan.withAlpha(0.9f * strength));
        g.drawRoundedRectangle(box, 3.0f, 1.5f);
      }
    }
    if (light > 0) {
      g.setGradientFill(juce::ColourGradient::horizontal(look::cyan.withAlpha(0.30f * light), 0.0f, look::cyan.withAlpha(0.0f), static_cast<float>(time.names)));
      g.fillRect(area.withWidth(time.names));
    }
    for (const Sweep& sweep : sweeps_) {
      if (!isSwept(lane, sweep)) continue;
      const float x0 = time.xOf(sweep.from);
      const float x = std::max(x0, time.xOf(sweep.shown));
      g.setGradientFill(juce::ColourGradient::horizontal(look::record.withAlpha(0.06f), x0, look::record.withAlpha(0.30f), std::max(x, x0 + 1.0f)));
      g.fillRect(x0, top, x - x0, height);
      if (const auto take = takes_.find(sweep.take); take != takes_.end())
        paintWave(g, SongWaves::of(take->second).id, {x0, top + 2.0f, x - x0, height - 4.0f}, 0, (x - x0) * length_ / time.room(), look::record.brighter(0.35f).withAlpha(0.85f), 0);
      g.setColour(look::record);
      g.fillRect(std::floor(x) - 1.0f, top, 2.0f, height);
      g.fillEllipse(juce::Rectangle<float>(6.0f, 6.0f).withCentre({static_cast<float>(kBarWidth) + kLampRoom * 0.45f, top + height / 2}));
    }
    // How loud it is at this moment, in front of its name.
    auto level = playback_.levels.find(lane.line);
    if (level == playback_.levels.end()) level = playback_.levels.find(lane.take);
    if (level == playback_.levels.end()) level = playback_.levels.find(SongLines::trackId(lane));
    if (level != playback_.levels.end() && level->second > 0.001f && !lane.line.empty()) {
      const float full = std::pow(std::min(1.0f, level->second), 0.45f);
      g.setColour(lane.colour.brighter(0.7f));
      g.fillRoundedRectangle(0.0f, top + height * (1.0f - full), static_cast<float>(kBarWidth), height * full, 2.0f);
      g.setGradientFill(juce::ColourGradient::horizontal(lane.colour.withAlpha(0.28f * full), 0.0f, lane.colour.withAlpha(0.0f), static_cast<float>(time.names)));
      g.fillRect(area.withWidth(time.names));
    }
  }
  if (!playback_.id.empty() && playback_.placed && playback_.at <= length_) {
    g.setColour(juce::Colours::white.withAlpha(0.85f));
    g.fillRect(time.xOf(playback_.at), 0.0f, 1.5f, static_cast<float>(places_.back().getBottom()));
  }
  if (selection_) {
    const auto& project = selection_->project != nullptr ? selection_->project : song_.ruler;
    const bool stretch = selection_->to > selection_->from && project != nullptr;
    const float x0 = stretch ? time.xOf(beatsToSeconds(*project, selection_->from)) : 0.0f;
    const float x1 = stretch ? time.xOf(beatsToSeconds(*project, selection_->to)) : static_cast<float>(getWidth());
    const auto selected = [this](int lane) {
      return lane < static_cast<int>(lanes().size()) &&
             std::find(selection_->lanes.begin(), selection_->lanes.end(), lanes()[static_cast<std::size_t>(lane)].key) != selection_->lanes.end();
    };
    for (int first = 0; first < static_cast<int>(lanes().size()); ++first) {
      if (!selected(first)) continue;
      int last = first;
      while (selected(last + 1)) ++last;
      const int top = boundsOf(first).getY();
      const juce::Rectangle<float> box(x0, static_cast<float>(top), x1 - x0, static_cast<float>(boundsOf(last).getBottom() - top - 1));
      g.setColour(look::violet.withAlpha(0.20f));
      g.fillRoundedRectangle(box, 3.0f);
      g.setColour(look::violet);
      g.drawRoundedRectangle(box.reduced(0.75f), 3.0f, 1.5f);
      first = last;
    }
  }
  if (hand_) {
    const juce::Point<float> at = hand_->at;
    for (const auto& [radius, alpha] : {std::pair(11.0f, 0.16f), std::pair(7.0f, 0.30f)}) {
      g.setColour(hand_->colour.withAlpha(alpha));
      g.fillEllipse(juce::Rectangle<float>(2 * radius, 2 * radius).withCentre(at));
    }
    g.setColour(juce::Colours::white);
    g.fillEllipse(juce::Rectangle<float>(6.0f, 6.0f).withCentre(at));
    if (hand_->by.isNotEmpty()) {
      const juce::Font font = theme::font(11.0f, true);
      const auto width = static_cast<float>(juce::GlyphArrangement::getStringWidthInt(font, hand_->by)) + 12.0f;
      juce::Rectangle<float> tag(at.x + 9.0f, at.y - 8.0f, width, 16.0f);
      if (tag.getRight() > static_cast<float>(getWidth())) tag.setX(at.x - 9.0f - width);
      g.setColour(hand_->colour);
      g.fillRoundedRectangle(tag, 5.0f);
      g.setColour(look::night);
      g.setFont(font);
      g.drawText(hand_->by, tag, juce::Justification::centred, false);
    }
  }
}

// --- pointing at something ---------------------------------------------------------------

juce::String LivePicture::getTooltip() {
  const auto at = getMouseXYRelative();
  if (lanes().empty() || at.x >= scale().names) return {};
  const int index = laneAt(at.y);
  const Lane& lane = lanes()[static_cast<std::size_t>(index)];
  if (muteOf(index).contains(at)) return (isMuted(lane) ? speak("Unmute ", "Voltar a ouvir ") : speak("Mute ", "Silenciar ")) + lane.name;
  if (soloOf(index).contains(at)) return isAlone(lane) ? speak("Hear the others again", "Voltar a ouvir os outros") : speak("Of the song, hear only ", "Na música, ouvir só ") + lane.name;
  if (playOf(index).contains(at)) return speak("Play by itself: ", "Tocar sozinho: ") + lane.name;
  return lane.name + (lane.isHeard() ? juce::String() : speak(": not recorded yet", ": ainda sem gravação"));
}

void LivePicture::mouseMove(const juce::MouseEvent& event) {
  bool hand = false;
  if (!lanes().empty()) {
    const int lane = laneAt(event.y);
    for (const auto& box : {muteOf(lane), soloOf(lane), playOf(lane)}) hand = hand || box.contains(event.getPosition());
  }
  setMouseCursor(hand ? juce::MouseCursor::PointingHandCursor : juce::MouseCursor::NormalCursor);
}

void LivePicture::mouseDown(const juce::MouseEvent& event) {
  anchor_.reset();
  if (lanes().empty() || event.y >= places_.back().getBottom()) {
    clearSelection();
    return;
  }
  const int lane = laneAt(event.y);
  const Lane& pointed = lanes()[static_cast<std::size_t>(lane)];
  const std::string line = pointed.line;  // a copy: what is called may replace the lanes
  const auto tell = [&](juce::Rectangle<int> box, const std::function<void(const std::string&)>& what) {
    if (!box.contains(event.getPosition())) return false;
    if (what) what(line);
    return true;
  };
  if (tell(muteOf(lane), onMute) || tell(soloOf(lane), onSolo) || tell(playOf(lane), onPlay)) return;
  pressed_ = event.getPosition();
  const auto& project = pointed.project != nullptr ? pointed.project : song_.ruler;
  if (event.x < scale().names || project == nullptr) {
    // The whole track.
    anchor_ = Selection{{pointed.key}, pointed.key, project, 0, 0};
  } else {
    const auto bar = barAround(lane, scale().secondsAt(event.x));
    anchor_ = Selection{{pointed.key}, pointed.key, project, bar.getStart(), bar.getEnd()};
  }
}

void LivePicture::mouseDrag(const juce::MouseEvent& event) {
  if (!anchor_ || (event.getDistanceFromDragStart() < kDragFrom && !selection_)) return;
  select(event.getPosition());
}

void LivePicture::mouseUp(const juce::MouseEvent& event) {
  if (!anchor_) return;
  const bool selects = event.getDistanceFromDragStart() >= kDragFrom || event.x < scale().names;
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
  for (int i = std::min(from, lane); i <= std::max(from, lane); ++i) next.lanes.push_back(lanes()[static_cast<std::size_t>(i)].key);
  if (pressed_.x >= scale().names && anchor_->to > anchor_->from) {
    const auto bar = barAround(from, scale().secondsAt(to.x));
    next.from = std::min(anchor_->from, bar.getStart());
    next.to = std::max(anchor_->to, bar.getEnd());
  }
  selection_ = next;
  repaint();
  if (onSelection) onSelection();
}

}  // namespace maxdaw::ui
