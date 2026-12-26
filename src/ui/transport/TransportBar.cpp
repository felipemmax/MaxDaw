#include "ui/transport/TransportBar.h"

#include "core/model/TempoMap.h"
#include "ui/Theme.h"
#include "ui/util/UiText.h"

namespace maxdaw::ui {

namespace {

void styleCaption(juce::Label& label, const juce::String& text) {
  label.setText(text, juce::dontSendNotification);
  label.setFont(theme::font(10.0f));
  label.setColour(juce::Label::textColourId, theme::textDim);
  label.setJustificationType(juce::Justification::centredLeft);
  label.setInterceptsMouseClicks(false, false);
}

void styleField(juce::Label& label, bool editable) {
  label.setFont(theme::font(15.0f, true));
  label.setJustificationType(juce::Justification::centredLeft);
  label.setColour(juce::Label::backgroundColourId, theme::background);
  label.setColour(juce::Label::outlineColourId, theme::gridBeat);
  label.setEditable(editable, editable, false);
  label.setBorderSize(juce::BorderSize<int>(1, 6, 1, 4));
}

}  // namespace

TransportBar::TransportBar(Shell& shell) : shell_(shell) {
  for (auto* button : {&home_, &play_, &stop_, &record_, &loop_, &metronome_}) addAndMakeVisible(button);
  home_.onClick = [this] { goHome(); };
  play_.onClick = [this] { togglePlay(); };
  stop_.onClick = [this] { stop(); };
  record_.onClick = [this] { record(); };
  loop_.onClick = [this] { toggleLoop(); };
  metronome_.onClick = [this] { toggleMetronome(); };

  position_.setFont(theme::font(22.0f, true));
  position_.setJustificationType(juce::Justification::centredRight);
  position_.setColour(juce::Label::backgroundColourId, theme::background);
  position_.setColour(juce::Label::outlineColourId, theme::gridBeat);
  position_.setBorderSize(juce::BorderSize<int>(1, 6, 1, 8));
  position_.setTooltip("Position: bar.beat.hundredths");
  addAndMakeVisible(position_);

  time_.setFont(theme::font(14.0f));
  time_.setColour(juce::Label::textColourId, theme::textDim);
  time_.setJustificationType(juce::Justification::centredLeft);
  addAndMakeVisible(time_);

  styleCaption(tempoCaption_, "BPM");
  styleCaption(sigCaption_, "SIG");
  styleCaption(keyCaption_, "KEY");
  for (auto* caption : {&tempoCaption_, &sigCaption_, &keyCaption_}) addAndMakeVisible(caption);

  styleField(tempo_, true);
  tempo_.setTooltip("Tempo at the playhead - click to edit");
  tempo_.onTextChange = [this] { commitTempo(); };
  addAndMakeVisible(tempo_);

  styleField(timeSig_, true);
  timeSig_.setTooltip("Time signature at the playhead - click to edit (e.g. 3/4)");
  timeSig_.onTextChange = [this] { commitTimeSig(); };
  addAndMakeVisible(timeSig_);

  styleField(key_, false);
  key_.setTooltip("Project key (a hint agents compose with)");
  addAndMakeVisible(key_);

  projectName_.setFont(theme::font(13.0f));
  projectName_.setColour(juce::Label::textColourId, theme::textDim);
  projectName_.setJustificationType(juce::Justification::centredRight);
  projectName_.setMinimumHorizontalScale(1.0f);
  addAndMakeVisible(projectName_);

  shell_.session().addListener(this);
  shell_.monitor.addListener(this);
  refreshProjectFields();
  refreshPosition();
  transportStateChanged();
}

TransportBar::~TransportBar() {
  shell_.monitor.removeListener(this);
  shell_.session().removeListener(this);
}

void TransportBar::paint(juce::Graphics& g) {
  g.fillAll(theme::panel);
  g.setColour(theme::background);
  g.fillRect(0, getHeight() - 1, getWidth(), 1);
}

void TransportBar::resized() {
  auto area = getLocalBounds().reduced(8, 6);
  for (auto* button : {&home_, &play_, &stop_, &record_, &loop_, &metronome_}) {
    button->setBounds(area.removeFromLeft(34));
    area.removeFromLeft(4);
  }
  area.removeFromLeft(12);
  position_.setBounds(area.removeFromLeft(128));
  area.removeFromLeft(8);
  time_.setBounds(area.removeFromLeft(84));
  area.removeFromLeft(10);

  const auto field = [&](juce::Label& caption, juce::Label& value, int captionWidth, int valueWidth) {
    caption.setBounds(area.removeFromLeft(captionWidth));
    value.setBounds(area.removeFromLeft(valueWidth).reduced(0, 2));
    area.removeFromLeft(12);
  };
  field(tempoCaption_, tempo_, 28, 74);
  field(sigCaption_, timeSig_, 24, 56);
  field(keyCaption_, key_, 26, 96);
  projectName_.setBounds(area);
}

void TransportBar::togglePlay() {
  if (shell_.monitor.isPlaying())
    stop();
  else
    shell_.runner.run("transport.play");
  shell_.monitor.refreshNow();
}

void TransportBar::stop() {
  shell_.runner.run("transport.stop");
  shell_.monitor.refreshNow();
}

void TransportBar::record() {
  if (shell_.monitor.isRecording())
    shell_.runner.run("transport.stop");
  else
    shell_.runner.run("transport.record");
  shell_.monitor.refreshNow();
}

void TransportBar::goHome() { actions::seek(shell_, 0.0); }

void TransportBar::toggleLoop() {
  shell_.runner.run("loop.set", json{{"enabled", !shell_.project().loop.enabled}});
}

void TransportBar::toggleMetronome() {
  const bool wanted = !metronomeOn_;
  if (const auto result = shell_.runner.run("metronome.set", json{{"enabled", wanted}})) {
    metronomeOn_ = boolOf(*result, "enabled", wanted);
    metronome_.setActive(metronomeOn_);
  }
}

void TransportBar::projectChanged(const ChangeSet& changes, const Project&) {
  if (changes.reset || changes.tempo || changes.settings || changes.transport) {
    refreshProjectFields();
    refreshPosition();
  }
}

void TransportBar::positionChanged(double) { refreshPosition(); }

void TransportBar::transportStateChanged() {
  play_.setActive(shell_.monitor.isPlaying());
  record_.setActive(shell_.monitor.isRecording());
  refreshMetronome();
}

void TransportBar::refreshMetronome() {
  // The metronome is an engine setting, not project state: transport.status is the
  // only place to read it from.
  const auto status = shell_.runner.query("transport.status");
  if (!status || !status->is_object()) return;
  const auto it = status->find("metronome");
  if (it == status->end()) return;
  if (it->is_boolean())
    metronomeOn_ = it->get<bool>();
  else if (it->is_object())
    metronomeOn_ = boolOf(*it, "enabled", metronomeOn_);
  metronome_.setActive(metronomeOn_);
}

void TransportBar::refreshProjectFields() {
  const Project& project = shell_.project();
  loop_.setActive(project.loop.enabled);
  key_.setText(project.key.empty() ? juce::String("-") : toJuce(project.key), juce::dontSendNotification);
  refreshProjectName();
  shownTempo_ = -1;
}

void TransportBar::refreshProjectName() {
  juce::String name = toJuce(shell_.project().name);
  if (shell_.session().isDirty()) name += " *";
  projectName_.setText(name, juce::dontSendNotification);
}

void TransportBar::refreshPosition() {
  const Project& project = shell_.project();
  const double beat = shell_.monitor.positionBeats();
  position_.setText(formatBarBeat(project, beat), juce::dontSendNotification);
  time_.setText(formatTime(beatsToSeconds(project, beat)), juce::dontSendNotification);

  if (!tempo_.isBeingEdited()) {
    const double bpm = bpmAt(project, beat);
    if (bpm != shownTempo_) {
      shownTempo_ = bpm;
      tempo_.setText(juce::String(bpm, 2), juce::dontSendNotification);
    }
  }
  if (!timeSig_.isBeingEdited()) {
    const TimeSig sig = timeSigAt(project, beat);
    const juce::String text = juce::String(sig.num) + "/" + juce::String(sig.den);
    if (timeSig_.getText() != text) timeSig_.setText(text, juce::dontSendNotification);
  }
}

void TransportBar::commitTempo() {
  const Project& project = shell_.project();
  const double beat = shell_.monitor.positionBeats();
  const double bpm = tempo_.getText().replaceCharacter(',', '.').getDoubleValue();
  shownTempo_ = -1;
  if (bpm > 0.0 && bpm != bpmAt(project, beat)) {
    // Edit the tempo point in force at the playhead, not a new one in mid-bar.
    double pointBeat = 0.0;
    for (const auto& point : project.tempo)
      if (point.beat <= beat + 1e-9) pointBeat = point.beat;
    json params = {{"bpm", bpm}};
    if (pointBeat > 0.0) params["beat"] = pointBeat;
    shell_.runner.run("tempo.set", params);
  }
  refreshPosition();
}

void TransportBar::commitTimeSig() {
  const Project& project = shell_.project();
  const double beat = shell_.monitor.positionBeats();
  const juce::String text = timeSig_.getText().trim();
  const int num = text.upToFirstOccurrenceOf("/", false, false).getIntValue();
  const int den = text.fromFirstOccurrenceOf("/", false, false).getIntValue();
  timeSig_.setText({}, juce::dontSendNotification);
  const TimeSig current = timeSigAt(project, beat);
  if (num > 0 && den > 0 && (num != current.num || den != current.den)) {
    double pointBeat = 0.0;
    for (const auto& point : project.timeSig)
      if (point.beat <= beat + 1e-9) pointBeat = point.beat;
    json params = {{"num", num}, {"den", den}};
    if (pointBeat > 0.0) params["bar"] = beatToBarPosition(project, pointBeat).bar;
    shell_.runner.run("timesig.set", params);
  }
  refreshPosition();
}

}  // namespace maxdaw::ui
