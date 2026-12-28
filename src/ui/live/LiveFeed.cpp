#include "ui/live/LiveFeed.h"

#include <algorithm>
#include <set>

#include "core/live/ActivityWords.h"
#include "core/live/Language.h"
#include "ui/Theme.h"
#include "ui/util/UiText.h"

namespace maxdaw::ui {

namespace {

constexpr int kClockWidth = 44;
constexpr int kPlayWidth = 24;
constexpr int kGap = 5;
constexpr int kBubblePad = 7;
constexpr float kTextSize = 13.0f;

bool isTalk(const live::FeedLine& line) { return line.kind == "message" || line.kind == "reply" || line.kind == "say"; }

juce::Colour colourOf(const live::FeedLine& line) {
  if (line.kind == "message" && line.human) return theme::accent;
  if (line.kind == "message" || line.kind == "reply" || line.kind == "say") return theme::commentAgent;
  if (line.kind == "recording") return theme::record;
  if (line.kind == "sound") return theme::commentAny;
  if (line.kind == "project") return theme::meterLow;
  if (line.kind == "measure") return theme::commentDone;
  return line.human ? theme::accent : theme::solo;
}

}  // namespace

juce::String clockText(std::int64_t ms) {
  const juce::Time time(ms);
  const juce::Time now = juce::Time::getCurrentTime();
  const juce::String clock = time.formatted("%H:%M");
  return time.getYear() == now.getYear() && time.getDayOfYear() == now.getDayOfYear() ? clock : time.formatted("%d/%m ") + clock;
}

juce::String LiveFeed::fate(const live::Message& message) {
  const juce::String waits = message.holds() ? juce::String::fromUTF8(" \xc2\xb7 ") + toJuce(live::say("the work waits for you", "o trabalho espera você")) : juce::String();
  if (!message.replies.empty()) return toJuce(live::say("answered", "respondida")) + waits;
  if (message.read > 0) {
    std::vector<std::string> names;
    for (const live::Message::Reader& reader : message.readers)
      if (!reader.by.empty()) names.push_back(reader.by);
    if (names.empty() && !message.readBy.empty()) names.push_back(message.readBy);
    return toJuce(live::say("read", "lida") + (names.empty() ? std::string() : live::say(" by ", " por ") + live::nameList(names))) + " " + clockText(message.read) + waits;
  }
  if (message.isSettled()) return toJuce(live::say("over; the agent may go on", "encerrada; o agente pode continuar"));
  if (message.delivered > 0) return toJuce(live::say("delivered, not read yet", "entregue, ainda não lida"));
  return toJuce(message.stop ? live::say("the agent stops at its next command", "o agente para no próximo comando")
                             : live::say("sent; it arrives with the agent's next command", "enviada; chega com o próximo comando do agente"));
}

LiveFeed::LiveFeed() {
  viewport_.setViewedComponent(&rows_, false);
  viewport_.setScrollBarsShown(true, false);
  viewport_.setScrollBarThickness(9);
  addAndMakeVisible(viewport_);
}

void LiveFeed::show(const live::Song* song) {
  std::vector<Row> next;
  std::string key;
  if (song != nullptr) {
    std::map<std::string, const live::Message*> messages;
    for (const live::Message& message : song->messages) messages[message.id] = &message;
    std::set<std::string> agents;
    for (const live::FeedLine& line : song->feed)
      if (!line.human && !line.by.empty()) agents.insert(line.by);
    for (const live::FeedLine& line : song->feed) {
      Row row;
      row.line = line;
      row.clock = clockText(line.at);
      next.push_back(std::move(row));
    }
    for (Row& row : next) {
      row.text = toJuce(row.line.text);
      if (row.line.count > 1) row.text += juce::String::fromUTF8("  \xc3\x97") + juce::String(row.line.count);
      if (row.line.kind == "message") {
        const auto message = messages.find(row.line.message);
        if (message != messages.end()) {
          if (message->second->stop && !message->second->hold) row.text = toJuce(live::say("STOP: ", "PARE: ")) + row.text;
          if (!message->second->about.empty()) row.text = toJuce(message->second->about) + juce::String::fromUTF8(" \xe2\x80\x94 ") + row.text;
          row.below = fate(*message->second);
        }
        // One agent to the others.
        if (!row.line.human) row.text = toJuce(row.line.by) + ": " + row.text;
      } else if (row.line.human) {
        row.text = toJuce(live::say("You: ", "Você: ")) + row.text;
      } else if (row.line.kind == "reply" || (agents.size() > 1 && !row.line.by.empty())) {
        row.text = toJuce(row.line.by) + ": " + row.text;
      }
      key += toStd(row.text) + "|" + toStd(row.below) + "|" + std::to_string(row.line.at) + "|" + row.line.take + "\n";
    }
  }
  std::vector<std::string> keys = song != nullptr ? song->keys : std::vector<std::string>();
  const bool another = std::none_of(keys.begin(), keys.end(), [this](const std::string& each) { return std::find(song_.begin(), song_.end(), each) != song_.end(); });
  song_ = std::move(keys);
  if (key == shown_ && !another) return;
  const bool toEnd = another || isAtEnd();
  shown_ = std::move(key);
  all_ = std::move(next);
  layOut(toEnd);
}

void LiveFeed::setPlaying(const std::string& take) {
  if (take == playing_) return;
  playing_ = take;
  rows_.repaint();
}

juce::String LiveFeed::text() const {
  juce::StringArray lines;
  for (const Row& row : all_) lines.add(row.text + (row.below.isEmpty() ? juce::String() : " [" + row.below + "]"));
  return lines.joinIntoString("\n");
}

void LiveFeed::resized() {
  const bool toEnd = isAtEnd();
  viewport_.setBounds(getLocalBounds());
  layOut(toEnd);
}

bool LiveFeed::isAtEnd() const { return viewport_.getViewPositionY() + viewport_.getViewHeight() >= rows_.getHeight() - 24; }

void LiveFeed::layOut(bool toEnd) {
  const int width = std::max(80, viewport_.getMaximumVisibleWidth() > 0 ? viewport_.getWidth() - viewport_.getScrollBarThickness() - 2 : getWidth());
  int y = kGap;
  for (Row& row : all_) {
    const bool talk = isTalk(row.line);
    const int clockWidth = row.clock.length() > 5 ? kClockWidth + 34 : kClockWidth;
    const int textWidth = width - clockWidth - 12 - (row.line.take.empty() ? 0 : kPlayWidth) - (talk ? 2 * kBubblePad : 0) - 4;
    juce::AttributedString text;
    text.setWordWrap(juce::AttributedString::byWord);
    text.append(row.text, theme::font(kTextSize, row.line.kind == "say"), talk ? theme::text : theme::text.withAlpha(0.85f));
    if (row.below.isNotEmpty()) text.append("\n" + row.below, theme::font(11.0f), theme::textDim);
    row.layout = juce::TextLayout();
    row.layout.createLayout(text, static_cast<float>(std::max(40, textWidth)));
    row.top = y;
    row.height = static_cast<int>(std::ceil(row.layout.getHeight())) + (talk ? 2 * kBubblePad : 2);
    y += row.height + kGap;
  }
  rows_.setSize(width, std::max(y, viewport_.getHeight()));
  if (toEnd) viewport_.setViewPosition(0, std::max(0, rows_.getHeight() - viewport_.getViewHeight()));
  rows_.repaint();
}

const LiveFeed::Row* LiveFeed::rowAt(int y) const {
  for (const Row& row : all_)
    if (y >= row.top && y < row.top + row.height) return &row;
  return nullptr;
}

void LiveFeed::Rows::paint(juce::Graphics& g) {
  if (owner_.all_.empty()) {
    g.setColour(theme::textDim);
    g.setFont(theme::font(13.0f));
    g.drawFittedText(toJuce(live::say("What the agent does shows here, step by step.", "O que o agente faz aparece aqui, passo a passo.")),
                     getLocalBounds().reduced(16), juce::Justification::centred, 3);
    return;
  }
  const auto clip = g.getClipBounds();
  for (const Row& row : owner_.all_) {
    if (row.top + row.height < clip.getY() || row.top > clip.getBottom()) continue;
    juce::Rectangle<int> area(0, row.top, getWidth(), row.height);
    const bool talk = isTalk(row.line);
    const juce::Colour colour = colourOf(row.line);
    const bool playing = !row.line.take.empty() && row.line.take == owner_.playing_;
    auto clock = area.removeFromLeft(row.clock.length() > 5 ? kClockWidth + 34 : kClockWidth);
    g.setColour(theme::textDim.withAlpha(0.7f));
    g.setFont(theme::font(11.0f));
    g.drawText(row.clock, clock.withTrimmedLeft(8).withHeight(talk ? 18 + kBubblePad : 18), juce::Justification::centredLeft, false);
    if (talk) {
      const auto bubble = area.withTrimmedRight(4).toFloat();
      g.setColour(colour.withAlpha(0.13f));
      g.fillRoundedRectangle(bubble, 5.0f);
      g.setColour(colour);
      g.fillRoundedRectangle(bubble.withWidth(3.0f), 1.5f);
      area = area.reduced(kBubblePad).withTrimmedLeft(4);
    } else {
      g.setColour(colour);
      g.fillEllipse(static_cast<float>(area.getX()) + 1.0f, static_cast<float>(area.getY()) + 6.0f, 6.0f, 6.0f);
      area.removeFromLeft(12);
    }
    if (!row.line.take.empty()) {
      const auto box = area.removeFromRight(kPlayWidth).withHeight(18).toFloat().withSizeKeepingCentre(9.0f, 10.0f);
      g.setColour(playing ? theme::meterLow : theme::textDim);
      if (playing) {
        g.fillRect(box.withWidth(3.0f));
        g.fillRect(box.withLeft(box.getX() + 6.0f));
      } else {
        juce::Path arrow;
        arrow.addTriangle(box.getX(), box.getY(), box.getX(), box.getBottom(), box.getRight(), box.getCentreY());
        g.fillPath(arrow);
      }
    }
    row.layout.draw(g, area.toFloat());
  }
}

void LiveFeed::Rows::mouseMove(const juce::MouseEvent& event) {
  const Row* row = owner_.rowAt(event.y);
  setMouseCursor(row != nullptr && !row->line.take.empty() ? juce::MouseCursor::PointingHandCursor : juce::MouseCursor::NormalCursor);
}

void LiveFeed::Rows::mouseUp(const juce::MouseEvent& event) {
  const Row* row = owner_.rowAt(event.y);
  if (row != nullptr && !row->line.take.empty() && event.getDistanceFromDragStart() < 6 && owner_.onPlay) owner_.onPlay(row->line.take);
}

}  // namespace maxdaw::ui
