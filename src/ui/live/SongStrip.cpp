#include "ui/live/SongStrip.h"

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

#include "core/live/ActivityWords.h"
#include "core/live/Language.h"
#include "core/model/TempoMap.h"
#include "ui/Theme.h"
#include "ui/util/UiText.h"

namespace maxdaw::ui {

namespace {

constexpr int kPlayButton = 38;
constexpr int kLowestNote = 24;
constexpr int kHighestNote = 100;
constexpr float kLeastBetweenBars = 34.0f;
constexpr int kFramesPerSecond = 20;

juce::String speak(const char* english, const char* portuguese) { return toJuce(live::say(english, portuguese)); }

}  // namespace

SongStrip::SongStrip(const SongWaves* waves) : waves_(waves) {
  addAndMakeVisible(sound_);
  sound_.setBufferedToImage(true);
}

void SongStrip::show(const SongLines& song, look::TimeScale scale, const std::optional<live::Take>& mix, const juce::String& detail) {
  std::string shown = std::to_string(scale.names) + "," + std::to_string(scale.width) + "," + std::to_string(scale.seconds) + "," + (mix ? mix->id : std::string());
  for (const SongLine& line : song.lines) shown += "," + line.key + std::to_string(reinterpret_cast<std::uintptr_t>(line.data));
  song_ = song;
  song_.main = nullptr;  // that one lives with the snapshot
  scale_ = scale;
  mix_ = mix;
  detail_ = detail;
  if (shown != shown_) {
    shown_ = std::move(shown);
    sound_.repaint();
  }
  repaint();
}

void SongStrip::setMaking(std::optional<Sweep> making) {
  if (!making && !making_) return;
  if (making && making_) making->follow(*making_);
  making_ = std::move(making);
  if (making_)
    startTimerHz(kFramesPerSecond);
  else
    stopTimer();
  repaint();
}

void SongStrip::timerCallback() {
  making_->move();
  repaint();
}

void SongStrip::setPlayback(const Playback& playback, bool plays, bool all, float level) {
  const bool same = playback.id == playback_.id && playback.at == playback_.at && plays == plays_ && all == all_ && std::abs(level - level_) < 0.005f;
  playback_ = playback;
  plays_ = plays;
  all_ = all;
  level_ = level;
  if (!same) repaint();
}

void SongStrip::wavesChanged() { sound_.repaint(); }

void SongStrip::resized() { sound_.setBounds(getLocalBounds()); }

juce::Rectangle<int> SongStrip::soundArea() const { return getLocalBounds().withTrimmedTop(kRuler).withTrimmedLeft(scale_.names).withTrimmedRight(look::TimeScale::kRest).reduced(0, 2); }

juce::Rectangle<int> SongStrip::playButton() const {
  const int size = std::min(kPlayButton, getHeight() - kRuler - 6);
  return juce::Rectangle<int>(10, kRuler, size, getHeight() - kRuler).withSizeKeepingCentre(size, size);
}

juce::Rectangle<int> SongStrip::allButton() const {
  if (all_) return {};
  const int width = juce::GlyphArrangement::getStringWidthInt(theme::font(11.0f, true), speak("Hear all", "Ouvir todos")) + 14;
  return {scale_.names - 8 - width, kRuler + (getHeight() - kRuler) / 2 - 18, width, 18};  // beside the title
}

juce::String SongStrip::getTooltip() {
  const auto at = getMouseXYRelative();
  if (playButton().contains(at)) return plays_ ? speak("Stop (Ctrl+Space)", "Parar (Ctrl+Espaço)") : speak("Hear the song (Ctrl+Space)", "Ouvir a música (Ctrl+Espaço)");
  if (allButton().contains(at)) return speak("Nothing muted, nothing alone", "Tira todos os M e S");
  return {};
}

// --- painting ----------------------------------------------------------------------------

void SongStrip::Sound::paint(juce::Graphics& g) {
  owner_.paintRuler(g);
  g.setColour(juce::Colours::white.withAlpha(0.03f));
  g.fillRoundedRectangle(owner_.soundArea().toFloat(), 5.0f);
  if (!owner_.paintMix(g)) owner_.paintLines(g);
}

void SongStrip::paintRuler(juce::Graphics& g) const {
  g.setFont(theme::font(10.5f));
  const auto mark = [&](double seconds, const juce::String& text) {
    const float x = scale_.xOf(seconds);
    g.setColour(look::cardEdge.brighter(0.25f));
    g.fillRect(x, 6.0f, 1.0f, static_cast<float>(kRuler - 6));
    g.setColour(look::textDim);
    g.drawText(text, juce::Rectangle<float>(x + 4.0f, 1.0f, 40.0f, static_cast<float>(kRuler) - 1.0f), juce::Justification::centredLeft, false);
  };
  if (song_.lines.empty()) return;
  if (song_.ruler == nullptr) {
    // Nobody knows its bars.
    double step = 5;
    while (step / scale_.seconds * scale_.room() < 2 * kLeastBetweenBars) step *= 2;
    for (double at = 0; at < scale_.seconds; at += step) mark(at, toJuce(live::clockText(at)));
    return;
  }
  const Project& project = *song_.ruler;
  const int last = beatToBarPosition(project, secondsToBeats(project, scale_.seconds - 0.001)).bar;
  int step = 1;
  while (step < last && scale_.xOf(beatsToSeconds(project, barToBeat(project, 1 + step))) - scale_.xOf(0) < kLeastBetweenBars) step *= 2;
  for (int bar = 1; bar <= last; bar += step) mark(beatsToSeconds(project, barToBeat(project, bar)), juce::String(bar));
}

std::shared_ptr<const SongWaves::Wave> SongStrip::waveOf(const live::Take& take) const {
  auto wave = waves_ == nullptr || take.id.empty() ? nullptr : waves_->find(SongWaves::of(take).id);
  return wave == nullptr || wave->peaks.empty() || wave->highest <= 0 ? nullptr : wave;
}

bool SongStrip::paintMix(juce::Graphics& g) const {
  const auto wave = mix_ ? waveOf(*mix_) : nullptr;
  if (wave == nullptr) return false;
  const auto area = soundArea().toFloat();
  g.setGradientFill(juce::ColourGradient::horizontal(look::violet, area.getX(), look::cyan, area.getRight()));
  paintBars(g, *wave, mix_->startSec, area.getX(), area.getRight());
  return true;
}

// Bars with a little space between them: it is the one thing here that does not look like a lane.
void SongStrip::paintBars(juce::Graphics& g, const SongWaves::Wave& wave, double startSec, float left, float right) const {
  constexpr float kBar = 3.0f;
  const auto area = soundArea().toFloat().reduced(0.0f, 3.0f);
  const float half = area.getHeight() * 0.5f;
  const float middle = area.getCentreY();
  for (float x = area.getX(); x < right; x += kBar) {
    if (x < left) continue;
    const double from = (static_cast<double>(x - area.getX()) / scale_.room() * scale_.seconds - startSec) * wave.perSecond;
    const double to = from + static_cast<double>(kBar) / scale_.room() * scale_.seconds * wave.perSecond;
    float peak = 0;
    for (auto i = static_cast<std::ptrdiff_t>(std::max(0.0, from)); i < std::min(std::max(static_cast<std::ptrdiff_t>(to), static_cast<std::ptrdiff_t>(from) + 1), static_cast<std::ptrdiff_t>(wave.peaks.size())); ++i)
      peak = std::max(peak, wave.peaks[static_cast<std::size_t>(i)]);
    if (peak <= 0) continue;
    const float height = std::max(1.0f, half * std::pow(peak / wave.highest, 0.8f));
    g.fillRoundedRectangle(x, middle - height, kBar - 1.0f, 2 * height, 1.0f);
  }
}

void SongStrip::paintMaking(juce::Graphics& g) const {
  const auto area = soundArea().toFloat();
  const float left = std::min(scale_.xOf(making_->from), area.getRight());
  const float right = juce::jlimit(left, area.getRight(), scale_.xOf(making_->shown));
  const auto done = area.withLeft(left).withRight(right);
  const auto wave = waveOf(making_->take);
  if (wave != nullptr) {
    // It takes the place of the mix before it, as far as it has come.
    g.setColour(look::card.withAlpha(0.88f));
    g.fillRect(done);
  }
  g.setGradientFill(juce::ColourGradient::horizontal(look::record.withAlpha(0.06f), left, look::record.withAlpha(0.30f), std::max(right, left + 1.0f)));
  g.fillRect(done);
  if (wave != nullptr) {
    g.setColour(look::record.brighter(0.35f));
    paintBars(g, *wave, making_->take.startSec, left, right);
  }
  g.setColour(look::record);
  g.fillRect(std::floor(right) - 1.0f, area.getY(), 2.0f, area.getHeight());
}

void SongStrip::paintLines(juce::Graphics& g) const {
  const auto area = soundArea().toFloat().reduced(0.0f, 3.0f);
  const float row = area.getHeight() / static_cast<float>(kHighestNote - kLowestNote + 1);
  for (const SongLine& line : song_.lines) {
    if (line.data == nullptr || line.data->mute) continue;
    g.setColour(line.colour.withAlpha(0.8f));
    std::size_t piece = 0;
    for (const Clip& clip : line.data->clips) {
      if (clip.type == ClipType::Audio) {
        const TrackSound::Piece* sound = line.sound != nullptr && clip.length > 0 && piece < line.sound->pieces.size() ? &line.sound->pieces[piece++] : nullptr;
        const auto wave = sound == nullptr || waves_ == nullptr ? nullptr : waves_->find(SongWaves::of(sound->file).id);
        if (wave == nullptr || wave->highest <= 0) continue;
        g.setColour(line.colour.withAlpha(0.16f));
        const float left = scale_.xOf(sound->at);
        const float right = scale_.xOf(sound->at + sound->length);
        for (float x = left; x < right; x += 2.0f) {
          const auto at = static_cast<std::size_t>((sound->offset + static_cast<double>(x - left) / scale_.room() * scale_.seconds) * wave->perSecond);
          if (at >= wave->peaks.size()) break;
          const float height = area.getHeight() * 0.5f * wave->peaks[at] / wave->highest;
          g.fillRect(x, area.getCentreY() - height, 1.5f, 2 * height);
        }
        continue;
      }
      for (const Note& note : clip.notes) {
        if (note.start >= clip.length) continue;
        const float left = scale_.xOf(beatsToSeconds(*line.project, clip.start + note.start));
        const float right = scale_.xOf(beatsToSeconds(*line.project, clip.start + std::min(note.start + note.length, clip.length)));
        const float y = area.getBottom() - static_cast<float>(std::clamp(note.pitch, kLowestNote, kHighestNote) - kLowestNote + 1) * row;
        g.fillRect(left, y, std::max(1.0f, right - left - 0.5f), std::max(1.3f, row));
      }
    }
  }
}

void SongStrip::paint(juce::Graphics& g) {
  const auto button = playButton().toFloat();
  const bool playable = !song_.lines.empty() || mix_;
  if (plays_ && level_ > 0.001f) {
    // It breathes with the music.
    const float full = std::pow(std::min(1.0f, level_), 0.5f);
    g.setColour(look::cyan.withAlpha(0.30f * full));
    g.fillEllipse(button.expanded(5.0f * full));
  }
  juce::ColourGradient fill(look::violet, button.getTopLeft(), look::cyan.withMultipliedBrightness(0.9f), button.getBottomRight(), false);
  if (!playable) fill.multiplyOpacity(0.3f);
  g.setGradientFill(fill);
  g.fillEllipse(button);
  g.setColour(juce::Colours::white.withAlpha(playable ? 1.0f : 0.4f));
  if (plays_)
    g.fillRoundedRectangle(button.withSizeKeepingCentre(button.getWidth() * 0.32f, button.getWidth() * 0.32f), 2.0f);
  else
    g.fillPath(look::arrow(button.withSizeKeepingCentre(button.getWidth() * 0.34f, button.getWidth() * 0.40f).translated(button.getWidth() * 0.04f, 0.0f)));

  auto text = juce::Rectangle<int>(playButton().getRight() + 10, kRuler, scale_.names - playButton().getRight() - 18, getHeight() - kRuler).withSizeKeepingCentre(scale_.names - playButton().getRight() - 18, 38);
  auto title = text.removeFromTop(20);
  if (const auto all = allButton(); !all.isEmpty()) title.setRight(all.getX() - 4);
  g.setColour(look::text);
  g.setFont(theme::font(15.0f, true));
  g.drawText(speak("The song", "A música"), title, juce::Justification::centredLeft, true);
  g.setColour(look::textDim);
  g.setFont(theme::font(11.5f));
  g.drawText(detail_, text, juce::Justification::centredLeft, true);
  if (const auto all = allButton(); !all.isEmpty()) {
    g.setColour(look::solo);
    g.fillRoundedRectangle(all.toFloat(), 9.0f);
    g.setColour(look::night);
    g.setFont(theme::font(11.0f, true));
    g.drawText(speak("Hear all", "Ouvir todos"), all, juce::Justification::centred, false);
  }
}

void SongStrip::paintOverChildren(juce::Graphics& g) {
  if (making_) paintMaking(g);
  paintPlayhead(g);
  if (making_) look::drawHand(g, {std::min(scale_.xOf(making_->shown), static_cast<float>(soundArea().getRight())), static_cast<float>(soundArea().getCentreY())}, toJuce(making_->by), look::record, getWidth());
}

void SongStrip::paintPlayhead(juce::Graphics& g) const {
  if (playback_.id.empty() || !playback_.placed || playback_.at > scale_.seconds) return;
  const float x = scale_.xOf(playback_.at);
  const auto area = soundArea().toFloat();
  // What is still to come is darker.
  g.setColour(look::card.withAlpha(0.45f));
  g.fillRect(area.withLeft(std::min(x, area.getRight())));
  g.setColour(juce::Colours::white.withAlpha(0.9f));
  g.fillRect(x, static_cast<float>(kRuler) - 4.0f, 1.5f, static_cast<float>(getHeight() - kRuler) + 4.0f);
  juce::Path head;
  head.addTriangle(x - 4.5f, static_cast<float>(kRuler) - 9.0f, x + 6.0f, static_cast<float>(kRuler) - 9.0f, x + 0.75f, static_cast<float>(kRuler) - 2.0f);
  g.fillPath(head);
}

// --- the mouse ---------------------------------------------------------------------------

void SongStrip::seekTo(int x) {
  if (onSeek) onSeek(scale_.secondsAt(x));
}

void SongStrip::mouseMove(const juce::MouseEvent& event) {
  const bool hand = playButton().contains(event.getPosition()) || allButton().contains(event.getPosition()) || (event.x >= scale_.names && !song_.lines.empty());
  setMouseCursor(hand ? juce::MouseCursor::PointingHandCursor : juce::MouseCursor::NormalCursor);
}

void SongStrip::mouseDown(const juce::MouseEvent& event) {
  if (allButton().contains(event.getPosition())) {
    if (onAll) onAll();
  } else if (playButton().contains(event.getPosition())) {
    if (onPlay) onPlay();
  } else if (event.x >= scale_.names && !song_.lines.empty()) {
    seekTo(event.x);
  }
}

void SongStrip::mouseDrag(const juce::MouseEvent& event) {
  // Only what plays follows the mouse: each place would begin the song anew.
  if (event.getMouseDownX() >= scale_.names && plays_ && std::abs(event.getDistanceFromDragStartX()) > 3) seekTo(event.x);
}

}  // namespace maxdaw::ui
