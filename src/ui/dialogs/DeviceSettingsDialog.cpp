#include "ui/dialogs/DeviceSettingsDialog.h"

#include <algorithm>

#include "ui/Theme.h"
#include "ui/dialogs/ToolWindow.h"
#include "ui/util/UiText.h"

namespace maxdaw::ui {

namespace {

constexpr int kRowHeight = 26;

void styleTitle(juce::Label& label, const juce::String& text) {
  label.setText(text, juce::dontSendNotification);
  label.setFont(theme::font(14.0f, true));
  label.setColour(juce::Label::textColourId, theme::text);
}

void fillNumbers(juce::ComboBox& box, const json& values, std::initializer_list<int> fallback, double current) {
  box.clear(juce::dontSendNotification);
  std::vector<int> numbers;
  if (values.is_array())
    for (const auto& value : values)
      if (value.is_number()) numbers.push_back(juce::roundToInt(value.get<double>()));
  if (numbers.empty()) numbers.assign(fallback.begin(), fallback.end());
  const int wanted = juce::roundToInt(current);
  if (wanted > 0 && std::find(numbers.begin(), numbers.end(), wanted) == numbers.end()) numbers.push_back(wanted);
  std::sort(numbers.begin(), numbers.end());
  for (const int number : numbers) box.addItem(juce::String(number), number);
  if (wanted > 0) box.setSelectedId(wanted, juce::dontSendNotification);
}

}  // namespace

// One MIDI input: an enable checkbox and an LED that lights while messages arrive.
class DeviceSettingsDialog::MidiRow final : public juce::Component {
 public:
  MidiRow(Shell& shell, std::string name) : shell_(shell), name_(std::move(name)) {
    toggle_.setButtonText(toJuce(name_));
    toggle_.setWantsKeyboardFocus(false);
    toggle_.onClick = [this] {
      shell_.runner.run("device.midi.set", json{{"input", name_}, {"enabled", toggle_.getToggleState()}});
    };
    addAndMakeVisible(toggle_);
  }

  const std::string& name() const { return name_; }

  void update(bool enabled, bool connected, bool active) {
    toggle_.setToggleState(enabled, juce::dontSendNotification);
    if (active) glow_ = 1.0f;
    const float shown = glow_;
    glow_ = std::max(0.0f, glow_ - 0.34f);
    if (connected != connected_ || shown != shownGlow_) {
      connected_ = connected;
      shownGlow_ = shown;
      repaint();
    }
  }

  void resized() override { toggle_.setBounds(getLocalBounds().withTrimmedRight(110)); }

  void paint(juce::Graphics& g) override {
    auto area = getLocalBounds();
    const auto led = area.removeFromRight(22).toFloat().withSizeKeepingCentre(10.0f, 10.0f);
    g.setColour(theme::background);
    g.fillEllipse(led.expanded(1.5f));
    g.setColour(theme::meterLow.withMultipliedBrightness(0.35f + 0.65f * shownGlow_));
    g.fillEllipse(led);
    g.setColour(theme::textDim);
    g.setFont(theme::font(11.0f));
    g.drawText(connected_ ? "connected" : "not connected", area.removeFromRight(86), juce::Justification::centredRight, false);
  }

 private:
  Shell& shell_;
  std::string name_;
  juce::ToggleButton toggle_;
  bool connected_ = true;
  float glow_ = 0.0f;
  float shownGlow_ = -1.0f;
};

DeviceSettingsDialog::DeviceSettingsDialog(Shell& shell) : shell_(shell) {
  styleTitle(audioTitle_, "Audio device");
  styleDialogCaption(typeCaption_, "Driver");
  styleDialogCaption(outputCaption_, "Output");
  styleDialogCaption(rateCaption_, "Sample rate");
  styleDialogCaption(bufferCaption_, "Buffer size");
  styleDialogStatus(status_);
  styleTitle(midiTitle_, "MIDI inputs");
  styleDialogStatus(midiHint_);
  midiHint_.setText("Enabled inputs play and record into armed tracks. The light shows incoming notes.", juce::dontSendNotification);

  for (juce::Component* c : {static_cast<juce::Component*>(&audioTitle_), static_cast<juce::Component*>(&typeCaption_),
                             static_cast<juce::Component*>(&outputCaption_), static_cast<juce::Component*>(&rateCaption_),
                             static_cast<juce::Component*>(&bufferCaption_), static_cast<juce::Component*>(&status_),
                             static_cast<juce::Component*>(&type_), static_cast<juce::Component*>(&output_),
                             static_cast<juce::Component*>(&rate_), static_cast<juce::Component*>(&buffer_),
                             static_cast<juce::Component*>(&apply_), static_cast<juce::Component*>(&midiTitle_),
                             static_cast<juce::Component*>(&midiHint_), static_cast<juce::Component*>(&midiViewport_)})
    addAndMakeVisible(c);

  type_.onChange = [this] { fillOutputs(); };
  apply_.onClick = [this] { applyAudio(); };
  midiViewport_.setViewedComponent(&midiHolder_, false);
  midiViewport_.setScrollBarsShown(true, false);

  setSize(520, 470);
  reloadAudio();
  refreshMidi();
  startTimerHz(8);
}

DeviceSettingsDialog::~DeviceSettingsDialog() { stopTimer(); }

void DeviceSettingsDialog::paint(juce::Graphics& g) {
  g.fillAll(theme::panel);
  g.setColour(theme::gridBeat);
  g.fillRect(16, midiTitle_.getY() - 8, getWidth() - 32, 1);
  if (midiRows_.empty()) {
    g.setColour(theme::textDim);
    g.setFont(theme::font(12.0f));
    g.drawText("No MIDI inputs found. Plug in a keyboard: it appears here by itself.", midiViewport_.getBounds().reduced(4),
               juce::Justification::topLeft, true);
  }
}

void DeviceSettingsDialog::resized() {
  auto area = getLocalBounds().reduced(16, 12);
  audioTitle_.setBounds(area.removeFromTop(24));
  area.removeFromTop(4);
  const auto row = [&](juce::Label& caption, juce::Component& field) {
    auto line = area.removeFromTop(kRowHeight);
    caption.setBounds(line.removeFromLeft(110));
    field.setBounds(line.reduced(0, 1));
    area.removeFromTop(5);
  };
  row(typeCaption_, type_);
  row(outputCaption_, output_);
  row(rateCaption_, rate_);
  row(bufferCaption_, buffer_);
  auto applyRow = area.removeFromTop(kRowHeight);
  apply_.setBounds(applyRow.removeFromRight(90));
  applyRow.removeFromRight(10);
  status_.setBounds(applyRow);
  area.removeFromTop(18);
  midiTitle_.setBounds(area.removeFromTop(24));
  midiHint_.setBounds(area.removeFromTop(18));
  area.removeFromTop(6);
  midiViewport_.setBounds(area);
  midiHolder_.setSize(std::max(1, area.getWidth() - 12), std::max(1, static_cast<int>(midiRows_.size()) * kRowHeight));
  int y = 0;
  for (auto& midiRow : midiRows_) {
    midiRow->setBounds(0, y, midiHolder_.getWidth(), kRowHeight);
    y += kRowHeight;
  }
}

void DeviceSettingsDialog::timerCallback() {
  refreshStatus();
  refreshMidi();
}

void DeviceSettingsDialog::reloadAudio() {
  const auto list = shell_.runner.query("device.audio.list");
  audioAvailable_ = list.has_value() && list->is_object();
  audioList_ = audioAvailable_ ? *list : json::object();
  for (juce::Component* c : {static_cast<juce::Component*>(&type_), static_cast<juce::Component*>(&output_),
                             static_cast<juce::Component*>(&rate_), static_cast<juce::Component*>(&buffer_),
                             static_cast<juce::Component*>(&apply_)})
    c->setEnabled(audioAvailable_);

  const json current = audioList_.value("current", json::object());
  type_.clear(juce::dontSendNotification);
  int id = 1;
  int selected = 0;
  const juce::String currentType = textOf(current, "type");
  for (const auto& entry : arrayIn(audioList_, {"types"})) {
    const juce::String name = textOf(entry, "type", textOf(entry, "name"));
    if (name.isEmpty()) continue;
    type_.addItem(name, id);
    if (name == currentType) selected = id;
    ++id;
  }
  if (selected == 0 && type_.getNumItems() > 0) selected = 1;
  type_.setSelectedId(selected, juce::dontSendNotification);
  fillOutputs();
  refreshStatus();
}

void DeviceSettingsDialog::fillOutputs() {
  const json current = audioList_.value("current", json::object());
  const juce::String typeName = type_.getText();
  json entry = json::object();
  for (const auto& candidate : arrayIn(audioList_, {"types"}))
    if (textOf(candidate, "type", textOf(candidate, "name")) == typeName) entry = candidate;

  output_.clear(juce::dontSendNotification);
  const juce::String currentOutput = textOf(current, "output", textOf(current, "name"));
  const juce::String fallback = textOf(entry, "defaultOutput");
  int id = 1;
  int selected = 0;
  int fallbackId = 0;
  for (const auto& name : arrayIn(entry, {"outputs"})) {
    if (!name.is_string()) continue;
    const juce::String text = toJuce(name.get<std::string>());
    output_.addItem(text, id);
    if (text == currentOutput) selected = id;
    if (text == fallback) fallbackId = id;
    ++id;
  }
  // "none" closes the device: the engine then runs on its internal clock, silently.
  output_.addItem("none (no sound)", id);
  if (selected == 0 && boolOf(current, "open", true) == false && currentOutput.isEmpty()) selected = fallbackId;
  output_.setSelectedId(selected != 0 ? selected : (fallbackId != 0 ? fallbackId : 1), juce::dontSendNotification);

  fillNumbers(rate_, entry.value("sampleRates", current.value("sampleRates", json())), {44100, 48000, 88200, 96000},
              numberOf(current, "sampleRate", 48000));
  fillNumbers(buffer_, entry.value("bufferSizes", current.value("bufferSizes", json())), {64, 128, 256, 512, 1024, 2048},
              numberOf(current, "bufferSize", 512));
}

void DeviceSettingsDialog::applyAudio() {
  json params = json::object();
  if (type_.getText().isNotEmpty()) params["type"] = toStd(type_.getText());
  if (output_.getSelectedId() == output_.getNumItems())
    params["output"] = "none";
  else if (output_.getText().isNotEmpty())
    params["output"] = toStd(output_.getText());
  if (rate_.getSelectedId() > 0) params["sampleRate"] = rate_.getSelectedId();
  if (buffer_.getSelectedId() > 0) params["bufferSize"] = buffer_.getSelectedId();
  shell_.runner.run("device.audio.set", params);
  reloadAudio();
}

void DeviceSettingsDialog::refreshStatus() {
  json status;
  if (const auto result = shell_.runner.query("device.audio.status")) {
    status = *result;
  } else if (DeviceService* devices = shell_.context.engine.devices()) {
    try {
      status = devices->audioDeviceStatus();
    } catch (const std::exception&) {
      status = json();
    }
  }
  juce::String text;
  if (!status.is_object()) {
    text = "The audio device module is not available in this build.";
  } else if (boolOf(status, "open")) {
    text = "Open: " + textOf(status, "name", textOf(status, "output", "device"));
    const double rate = numberOf(status, "sampleRate");
    const double buffer = numberOf(status, "bufferSize");
    if (rate > 0) text += "  -  " + juce::String(juce::roundToInt(rate)) + " Hz";
    if (buffer > 0) text += ", " + juce::String(juce::roundToInt(buffer)) + " samples";
    if (rate > 0 && buffer > 0) text += " (" + juce::String(buffer * 1000.0 / rate, 1) + " ms)";
  } else {
    text = "No audio device open";
    const juce::String error = textOf(status, "error");
    if (error.isNotEmpty()) text += ": " + error;
  }
  if (status_.getText() != text) status_.setText(text, juce::dontSendNotification);
}

void DeviceSettingsDialog::refreshMidi() {
  json inputs = json::array();
  if (const auto result = shell_.runner.query("device.midi.list")) {
    inputs = arrayIn(*result, {"inputs", "devices"});
  } else if (DeviceService* devices = shell_.context.engine.devices()) {
    try {
      for (const auto& name : devices->midiInputNames()) inputs.push_back({{"name", name}, {"enabled", true}, {"connected", true}});
    } catch (const std::exception&) {
      inputs = json::array();
    }
  }

  std::vector<std::string> names;
  for (const auto& input : inputs) {
    const std::string name = input.is_string() ? input.get<std::string>() : toStd(textOf(input, "name"));
    if (!name.empty()) names.push_back(name);
  }
  bool same = names.size() == midiRows_.size();
  for (std::size_t i = 0; same && i < names.size(); ++i) same = midiRows_[i]->name() == names[i];
  if (!same) {
    midiRows_.clear();
    for (const auto& name : names) {
      midiRows_.push_back(std::make_unique<MidiRow>(shell_, name));
      midiHolder_.addAndMakeVisible(*midiRows_.back());
    }
    resized();
    repaint();
  }

  std::size_t index = 0;
  for (const auto& input : inputs) {
    const std::string name = input.is_string() ? input.get<std::string>() : toStd(textOf(input, "name"));
    if (name.empty() || index >= midiRows_.size()) continue;
    // Activity is whatever the engine offers: a flag, a time since the last message,
    // or a running message count that moved since the previous poll.
    bool active = boolOf(input, "active") || boolOf(input, "activity");
    for (const char* key : {"lastMessageMsAgo", "idleMs", "msSinceLastMessage"})
      if (input.is_object() && input.contains(key) && input[key].is_number() && input[key].get<double>() < 300.0) active = true;
    for (const char* key : {"messages", "messageCount", "eventCount", "received"}) {
      if (!input.is_object() || !input.contains(key) || !input[key].is_number()) continue;
      const double count = input[key].get<double>();
      const auto previous = lastActivity_.find(name);
      if (previous != lastActivity_.end() && count != previous->second) active = true;
      lastActivity_[name] = count;
    }
    midiRows_[index]->update(boolOf(input, "enabled", true), boolOf(input, "connected", true), active);
    ++index;
  }
}

}  // namespace maxdaw::ui
