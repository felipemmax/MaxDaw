#include "ui/live/LiveThought.h"

#include <algorithm>
#include <cmath>

#include "core/live/ActivityWords.h"
#include "core/live/Language.h"
#include "core/util/Files.h"
#include "ui/Theme.h"
#include "ui/live/LiveFeed.h"
#include "ui/live/LiveLook.h"
#include "ui/util/UiText.h"
#include "ui/util/Widgets.h"

namespace maxdaw::ui {

namespace {

constexpr int kPad = 14;
constexpr int kLight = 46;
constexpr int kHead = 48;
constexpr int kLineHeight = 17;
constexpr int kStepsHeight = 24;
constexpr int kMostLines = 5;  // of the thought
constexpr float kThoughtSize = 15.5f;
constexpr int kMostOthers = 3;
constexpr int kFramesPerSecond = 20;
constexpr double kWritingSec = 1.2;  // a thought is there after that, however long
constexpr std::int64_t kBusyOutsideMs = 5 * 60 * 1000;

juce::String speak(const char* english, const char* portuguese) { return toJuce(live::say(english, portuguese)); }

juce::String capitalised(const juce::String& text) { return toJuce(files::upperCase(toStd(text.substring(0, 1)))) + text.substring(1); }

juce::String percent(double fraction) { return fraction < 0 ? juce::String() : juce::String(juce::roundToInt(fraction * 100)) + "%"; }

juce::Font thoughtFont() { return theme::font(kThoughtSize); }

}  // namespace

void LiveThought::show(const live::Song* song, const LiveModel::Snapshot& snapshot) {
  const juce::String before = thought_;
  headline_.clear();
  detail_.clear();
  thought_.clear();
  next_.clear();
  others_.clear();
  fraction_ = -1;
  step_ = of_ = 0;
  mood_ = Mood::Quiet;
  inItsWords_ = false;
  if (song == nullptr) {
    headline_ = speak("No agent is at work", "Nenhum agente trabalhando");
    detail_ = speak("Ask one for music: what it does shows here.", "Peça uma música a um agente: o que ele fizer aparece aqui.");
    stopTimer();
    repaint();
    return;
  }
  const auto line = [&](const live::Doing& doing) { return capitalised(toJuce(doing.what.empty() ? doing.text : doing.text + " " + doing.what)); };
  if (!song->doing.empty()) {
    // What can be heard and seen growing comes before what is only being prepared.
    const auto first = std::find_if(song->doing.begin(), song->doing.end(), [](const live::Doing& doing) { return doing.recording; });
    const live::Doing& doing = first != song->doing.end() ? *first : song->doing.front();
    mood_ = doing.recording ? Mood::Records : Mood::Writes;
    headline_ = line(doing);
    fraction_ = doing.fraction;
    juce::StringArray about;
    if (doing.recording)
      if (const auto found = snapshot.projects.find(doing.pid); found != snapshot.projects.end() && doing.endBeat > doing.startBeat)
        about.add(toJuce(live::barsText(*found->second, doing.startBeat, doing.endBeat)));
    if (doing.fraction >= 0) about.add(percent(doing.fraction));
    if (!doing.by.empty()) about.add(toJuce(doing.by));
    detail_ = about.joinIntoString(juce::String::fromUTF8("  \xc2\xb7  "));
    for (const live::Doing& other : song->doing)
      if (&other != &doing) others_.add(line(other) + (other.fraction < 0 ? juce::String() : "  " + percent(other.fraction)));
  } else if (std::any_of(song->messages.begin(), song->messages.end(), [](const live::Message& message) { return message.holds() && message.read != 0; })) {
    mood_ = Mood::Waits;
    headline_ = speak("The agent waits for you", "O agente espera você");
    detail_ = speak("Last change: ", "Última mudança: ") + clockText(song->lastWork);
  } else if (song->running()) {
    mood_ = Mood::Thinks;
    headline_ = speak("The agent is thinking", "O agente está pensando");
    detail_ = speak("Last change: ", "Última mudança: ") + clockText(song->lastWork);
  } else if (live::nowMs() - song->lastWork < kBusyOutsideMs) {
    mood_ = Mood::Thinks;
    headline_ = speak("Between two recordings", "Entre uma gravação e outra");
    detail_ = speak("The agent works outside MaxDaw. Last seen: ", "O agente está trabalhando fora do MaxDaw. Visto por último: ") + clockText(song->lastWork);
  } else {
    headline_ = speak("Nothing is running", "Nada em andamento");
    detail_ = speak("Last seen: ", "Visto por último: ") + clockText(song->lastWork);
  }

  // Its own words, whichever came last: what it said by itself, or in answer to the human. One that
  // says nothing is still understood by what it does.
  std::int64_t saidAt = song->saidText.empty() ? 0 : song->saidAt;
  if (!song->saidText.empty()) thought_ = toJuce(song->saidText);
  for (const live::FeedLine& each : song->feed)
    if (!each.human && each.kind == "reply" && !each.text.empty() && each.at >= saidAt) {  // the oldest first
      saidAt = each.at;
      thought_ = toJuce(each.text);
    }
  inItsWords_ = thought_.isNotEmpty();
  if (!inItsWords_) {
    const auto last = std::find_if(song->feed.rbegin(), song->feed.rend(), [](const live::FeedLine& each) { return !each.human && !each.text.empty() && each.kind != "message"; });
    if (last != song->feed.rend()) thought_ = speak("Last step: ", "Último passo: ") + toJuce(last->text);
  }
  if (mood_ != Mood::Quiet && !song->saidNext.empty()) next_ = toJuce(song->saidNext);
  step_ = song->step;
  of_ = song->of;

  if (thought_ != before) written_ = before.isEmpty() || !inItsWords_ ? 1e9 : 0;
  if (isLively() || written_ < thought_.length())
    startTimerHz(kFramesPerSecond);
  else
    stopTimer();
  repaint();
}

void LiveThought::setLevel(float level) { level_ = std::max(level, level_ * 0.8f); }

void LiveThought::timerCallback() {
  if (!isShowing()) return;
  turned_ += (mood_ == Mood::Records ? 1.6 : mood_ == Mood::Writes ? 1.2 : 0.7) / kFramesPerSecond;
  const bool writes = written_ < thought_.length();
  if (writes) written_ += std::max(2.0, thought_.length() / (kWritingSec * kFramesPerSecond));
  if (!isLively() && !writes) stopTimer();
  if (writes)
    repaint();
  else
    repaint(0, 0, kPad + kLight + 12, kPad + kLight + 12);
}

juce::String LiveThought::shownThought() const { return !isShowing() || written_ >= thought_.length() ? thought_ : thought_.substring(0, static_cast<int>(written_)); }

juce::Colour LiveThought::colour() const {
  switch (mood_) {
    case Mood::Records: return look::record;
    case Mood::Writes: return look::cyan;
    case Mood::Thinks: return look::violet;
    case Mood::Waits: return look::waits;
    case Mood::Quiet: break;
  }
  return look::textFaint;
}

int LiveThought::leastHeight() const { return 2 * kPad + kHead; }

int LiveThought::heightFor(int width) const {
  int height = leastHeight();
  const int room = std::max(60, width - 2 * kPad);
  if (thought_.isNotEmpty()) height += 8 + std::min(kMostLines * static_cast<int>(thoughtFont().getHeight() + 2), wrappedHeight(thought_, thoughtFont(), room));
  if (next_.isNotEmpty()) height += 6 + std::min(2 * kLineHeight, wrappedHeight(speak("Then: ", "Depois: ") + next_, theme::font(12.5f), room));
  if (step_ > 0) height += kStepsHeight + 4;
  if (!others_.isEmpty()) height += 6 + kLineHeight * std::min(kMostOthers, others_.size());
  return height;
}

void LiveThought::paintLight(juce::Graphics& g, juce::Rectangle<float> area) const {
  const juce::Colour base = colour();
  const juce::Point<float> centre = area.getCentre();
  const float radius = area.getWidth() * 0.5f;
  const auto breath = static_cast<float>(isLively() ? 0.5 + 0.5 * std::sin(turned_ * 2.4) : 0.3);
  const float heard = std::pow(std::min(1.0f, level_), 0.5f);
  {
    juce::ColourGradient glow(base.withAlpha(0.30f + 0.20f * breath + 0.25f * heard), centre, base.withAlpha(0.0f), centre.translated(radius * 1.15f, 0.0f), true);
    g.setGradientFill(glow);
    g.fillEllipse(area.expanded(radius * 0.15f));
  }
  const float core = radius * (0.40f + 0.05f * breath + 0.12f * heard);
  juce::ColourGradient fill(base.brighter(0.9f), centre.translated(-core * 0.35f, -core * 0.4f), base.darker(0.35f), centre.translated(core, core), true);
  g.setGradientFill(fill);
  g.fillEllipse(juce::Rectangle<float>(2 * core, 2 * core).withCentre(centre));

  const float ring = radius * 0.80f;
  if (mood_ == Mood::Records && fraction_ >= 0) {
    juce::Path all;
    all.addCentredArc(centre.x, centre.y, ring, ring, 0, 0, juce::MathConstants<float>::twoPi, true);
    g.setColour(base.withAlpha(0.22f));
    g.strokePath(all, juce::PathStrokeType(3.0f));
    juce::Path done;
    done.addCentredArc(centre.x, centre.y, ring, ring, 0, 0, juce::MathConstants<float>::twoPi * static_cast<float>(std::clamp(fraction_, 0.0, 1.0)), true);
    g.setColour(base.brighter(0.2f));
    g.strokePath(done, juce::PathStrokeType(3.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
  } else if (isLively()) {
    // Thoughts that go round.
    for (int i = 0; i < 3; ++i) {
      const double angle = turned_ * (1.6 + 0.5 * i) + i * juce::MathConstants<double>::twoPi / 3;
      const float distance = ring * (1.0f - 0.12f * static_cast<float>(i));
      const juce::Point<float> at(centre.x + distance * static_cast<float>(std::cos(angle)), centre.y + distance * static_cast<float>(std::sin(angle)) * 0.86f);
      const float size = 4.6f - 0.8f * static_cast<float>(i);
      g.setColour((i == 1 ? look::cyan : base.brighter(0.5f)).withAlpha(0.95f));
      g.fillEllipse(juce::Rectangle<float>(size, size).withCentre(at));
    }
  } else if (mood_ == Mood::Waits) {
    g.setColour(look::night);
    g.fillRoundedRectangle(juce::Rectangle<float>(3.0f, 10.0f).withCentre(centre.translated(-3.0f, 0.0f)), 1.0f);
    g.fillRoundedRectangle(juce::Rectangle<float>(3.0f, 10.0f).withCentre(centre.translated(3.0f, 0.0f)), 1.0f);
  }
}

void LiveThought::paint(juce::Graphics& g) {
  look::drawCard(g, getLocalBounds(), isLively() || mood_ == Mood::Waits ? colour().withAlpha(0.45f) : look::cardEdge);
  auto area = getLocalBounds().reduced(kPad);
  auto head = area.removeFromTop(kHead);
  paintLight(g, head.removeFromLeft(kLight).toFloat().withSizeKeepingCentre(static_cast<float>(kLight), static_cast<float>(kLight)));
  head.removeFromLeft(12);
  g.setColour(look::text);
  g.setFont(theme::font(17.0f, true));
  auto title = head.removeFromTop(26);
  // Without the room to say what else runs, that something does.
  const int needed = heightFor(getWidth());
  if (!others_.isEmpty() && getHeight() < needed) {
    const juce::String more = "+" + juce::String(others_.size());
    g.setFont(theme::font(12.0f));
    g.setColour(look::textDim);
    g.drawText(more, title.removeFromRight(28), juce::Justification::centredRight, false);
    g.setColour(look::text);
    g.setFont(theme::font(17.0f, true));
  }
  g.drawText(headline_, title, juce::Justification::centredLeft, true);
  g.setFont(theme::font(12.5f));
  // In a small window what it thinks says more than bars and percent.
  if (thought_.isNotEmpty() && inItsWords_ && area.getHeight() < 8 + 18) {
    g.setColour(look::text);
    g.drawFittedText(shownThought(), head.getUnion(area.withLeft(head.getX())), juce::Justification::topLeft, 2, 1.0f);
    return;
  }
  g.setColour(look::textDim);
  g.drawText(detail_, head.removeFromTop(18), juce::Justification::centredLeft, true);

  if (thought_.isNotEmpty() && area.getHeight() >= 8 + 18) {
    area.removeFromTop(8);
    const int lines = std::min(kMostLines, std::max(1, area.getHeight() / static_cast<int>(thoughtFont().getHeight() + 2)));
    const int height = std::min({area.getHeight(), lines * static_cast<int>(thoughtFont().getHeight() + 2), wrappedHeight(thought_, thoughtFont(), area.getWidth())});
    g.setColour(inItsWords_ ? look::text : look::textDim);
    g.setFont(thoughtFont());
    g.drawFittedText(shownThought(), area.removeFromTop(height), juce::Justification::topLeft, lines, 1.0f);
  }
  if (next_.isNotEmpty() && area.getHeight() >= 6 + kLineHeight) {
    area.removeFromTop(6);
    const juce::String text = speak("Then: ", "Depois: ") + next_;
    const int height = std::min({area.getHeight(), 2 * kLineHeight, wrappedHeight(text, theme::font(12.5f), area.getWidth())});
    g.setColour(look::textDim);
    g.setFont(theme::font(12.5f));
    g.drawFittedText(text, area.removeFromTop(height), juce::Justification::topLeft, 2, 1.0f);
  }
  if (step_ > 0 && area.getHeight() >= kStepsHeight + 4) {
    area.removeFromTop(4);
    auto steps = area.removeFromTop(kStepsHeight);
    const juce::String text = speak("Step ", "Etapa ") + juce::String(step_) + (of_ > 0 ? speak(" of ", " de ") + juce::String(of_) : juce::String());
    g.setColour(look::textDim);
    g.setFont(theme::font(12.0f, true));
    const int width = juce::GlyphArrangement::getStringWidthInt(theme::font(12.0f, true), text) + 12;
    g.drawText(text, steps.removeFromLeft(width), juce::Justification::centredLeft, false);
    if (of_ > 0 && of_ <= 60 && steps.getWidth() > 40) {
      const float each = static_cast<float>(steps.getWidth()) / static_cast<float>(of_);
      for (int i = 0; i < of_; ++i) {
        const juce::Rectangle<float> box(static_cast<float>(steps.getX()) + each * static_cast<float>(i), static_cast<float>(steps.getCentreY()) - 2.5f, std::max(1.0f, each - 3.0f), 5.0f);
        g.setColour(i + 1 < step_ ? look::violet : i + 1 == step_ ? look::cyan : look::raised);
        g.fillRoundedRectangle(box, 2.5f);
      }
    }
  }
  if (!others_.isEmpty() && area.getHeight() >= 6 + kLineHeight) {
    area.removeFromTop(6);
    const int room = std::min(kMostOthers, area.getHeight() / kLineHeight);
    g.setColour(look::textDim);
    g.setFont(theme::font(12.0f));
    for (int i = 0; i < std::min(room, others_.size()); ++i) {
      const int rest = others_.size() - i;
      const bool isLast = i == room - 1 && rest > 1;
      g.drawText("+ " + (isLast ? juce::String(rest) + speak(" more at the same time", " ao mesmo tempo") : others_[i]), area.removeFromTop(kLineHeight), juce::Justification::centredLeft, true);
    }
  }
}

}  // namespace maxdaw::ui
