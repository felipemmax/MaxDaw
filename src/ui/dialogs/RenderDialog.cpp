#include "ui/dialogs/RenderDialog.h"

#include "core/model/TempoMap.h"
#include "core/util/Files.h"
#include "ui/Theme.h"
#include "ui/dialogs/ToolWindow.h"
#include "ui/util/UiText.h"

namespace maxdaw::ui {

namespace {

juce::String number(const json& object, const char* key, int decimals, const char* unit) {
  if (!object.is_object()) return "-";
  const auto it = object.find(key);
  if (it == object.end() || !it->is_number()) return "-";
  const double value = it->get<double>();
  if (value <= -149.0) return juce::String::fromUTF8("-\xe2\x88\x9e ") + unit;
  return juce::String(value, decimals) + " " + unit;
}

juce::String yesNo(const json& object, const char* key) {
  if (!object.is_object()) return "-";
  const auto it = object.find(key);
  if (it == object.end()) return "-";
  if (it->is_boolean()) return it->get<bool>() ? "YES" : "no";
  return toJuce(it->dump());
}

}  // namespace

RenderDialog::RenderDialog(Shell& shell) : shell_(shell) {
  styleDialogCaption(rangeCaption_, "Range");
  styleDialogCaption(startCaption_, "From beat");
  styleDialogCaption(endCaption_, "to beat");
  styleDialogCaption(formatCaption_, "Format");
  styleDialogCaption(depthCaption_, "Bit depth");
  styleDialogCaption(tailCaption_, "Tail (s)");
  styleDialogCaption(fileCaption_, "File");

  range_.addItem("Entire project", 1);
  range_.addItem("Loop region", 2);
  range_.addItem("Custom", 3);
  range_.setSelectedId(1, juce::dontSendNotification);
  range_.onChange = [this] { rangeChanged(); };
  format_.addItem("wav", 1);
  format_.addItem("flac", 2);
  format_.setSelectedId(1, juce::dontSendNotification);
  depth_.addItem("16", 16);
  depth_.addItem("24", 24);
  depth_.addItem("32", 32);
  depth_.setSelectedId(24, juce::dontSendNotification);
  tail_.setText("2", juce::dontSendNotification);
  file_.setTextToShowWhenEmpty("default: <project>/renders/", theme::textDim);
  file_.setTooltip("Output file (for stems: the name each track's file is derived from)");
  browse_.onClick = [this] { browse(); };
  render_.onClick = [this] { render(); };

  results_.setMultiLine(true);
  results_.setReadOnly(true);
  results_.setScrollbarsShown(true);
  results_.setFont(juce::Font(juce::FontOptions(juce::Font::getDefaultMonospacedFontName(), 13.0f, juce::Font::plain)));
  results_.setText("Measurements appear here after the render: peak, RMS, loudness, clipping, silence, per-track levels.",
                   juce::dontSendNotification);
  progress_.setPercentageDisplay(false);

  for (juce::Component* c :
       {static_cast<juce::Component*>(&rangeCaption_), static_cast<juce::Component*>(&startCaption_),
        static_cast<juce::Component*>(&endCaption_), static_cast<juce::Component*>(&formatCaption_),
        static_cast<juce::Component*>(&depthCaption_), static_cast<juce::Component*>(&tailCaption_),
        static_cast<juce::Component*>(&fileCaption_), static_cast<juce::Component*>(&range_),
        static_cast<juce::Component*>(&format_), static_cast<juce::Component*>(&depth_),
        static_cast<juce::Component*>(&start_), static_cast<juce::Component*>(&end_),
        static_cast<juce::Component*>(&tail_), static_cast<juce::Component*>(&file_),
        static_cast<juce::Component*>(&stems_), static_cast<juce::Component*>(&normalize_),
        static_cast<juce::Component*>(&browse_), static_cast<juce::Component*>(&render_),
        static_cast<juce::Component*>(&results_)})
    addAndMakeVisible(c);
  addChildComponent(progress_);

  setSize(600, 520);
  rangeChanged();
}

void RenderDialog::paint(juce::Graphics& g) { g.fillAll(theme::panel); }

void RenderDialog::resized() {
  auto area = getLocalBounds().reduced(14, 12);
  auto row = area.removeFromTop(26);
  rangeCaption_.setBounds(row.removeFromLeft(70));
  range_.setBounds(row.removeFromLeft(150));
  row.removeFromLeft(14);
  startCaption_.setBounds(row.removeFromLeft(72));
  start_.setBounds(row.removeFromLeft(70));
  row.removeFromLeft(8);
  endCaption_.setBounds(row.removeFromLeft(54));
  end_.setBounds(row.removeFromLeft(70));
  area.removeFromTop(8);

  row = area.removeFromTop(26);
  formatCaption_.setBounds(row.removeFromLeft(70));
  format_.setBounds(row.removeFromLeft(80));
  row.removeFromLeft(14);
  depthCaption_.setBounds(row.removeFromLeft(66));
  depth_.setBounds(row.removeFromLeft(64));
  row.removeFromLeft(14);
  tailCaption_.setBounds(row.removeFromLeft(56));
  tail_.setBounds(row.removeFromLeft(50));
  area.removeFromTop(8);

  row = area.removeFromTop(24);
  row.removeFromLeft(70);
  stems_.setBounds(row.removeFromLeft(220));
  normalize_.setBounds(row.removeFromLeft(120));
  area.removeFromTop(8);

  row = area.removeFromTop(26);
  fileCaption_.setBounds(row.removeFromLeft(70));
  browse_.setBounds(row.removeFromRight(34));
  row.removeFromRight(6);
  file_.setBounds(row);
  area.removeFromTop(10);

  row = area.removeFromBottom(28);
  render_.setBounds(row.removeFromRight(110));
  row.removeFromRight(12);
  progress_.setBounds(row.removeFromRight(200).reduced(0, 5));
  area.removeFromBottom(10);
  results_.setBounds(area);
}

void RenderDialog::rangeChanged() {
  const Project& project = shell_.project();
  const int choice = range_.getSelectedId();
  double from = 0.0;
  double to = project.lengthBeats();
  if (choice == 2) {
    from = project.loop.start;
    to = project.loop.end;
  }
  if (choice != 3) {
    start_.setText(juce::String(from, 2), juce::dontSendNotification);
    end_.setText(juce::String(to, 2), juce::dontSendNotification);
  }
  start_.setEnabled(choice == 3);
  end_.setEnabled(choice == 3);
}

void RenderDialog::browse() {
  const juce::String extension = format_.getSelectedId() == 2 ? "*.flac" : "*.wav";
  juce::File start = juce::File::getSpecialLocation(juce::File::userMusicDirectory);
  if (shell_.session().hasDirectory()) start = juce::File(toJuce(files::toUtf8(shell_.session().directory()))).getChildFile("renders");
  chooser_ = std::make_unique<juce::FileChooser>("Render to", start, extension);
  juce::Component::SafePointer<RenderDialog> self(this);
  chooser_->launchAsync(juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles |
                            juce::FileBrowserComponent::warnAboutOverwriting,
                        [self](const juce::FileChooser& chooser) {
                          if (self == nullptr) return;
                          const juce::File file = chooser.getResult();
                          if (file != juce::File()) self->file_.setText(file.getFullPathName(), juce::dontSendNotification);
                        });
}

void RenderDialog::render() {
  if (rendering_) return;
  const Project& project = shell_.project();
  json params = {{"format", format_.getSelectedId() == 2 ? "flac" : "wav"}, {"bitDepth", depth_.getSelectedId()}};
  if (range_.getSelectedId() != 1) {
    const double from = start_.getText().replaceCharacter(',', '.').getDoubleValue();
    const double to = end_.getText().replaceCharacter(',', '.').getDoubleValue();
    if (to <= from) {
      results_.setText("The range is empty: 'to beat' must be after 'from beat'.", juce::dontSendNotification);
      return;
    }
    params["start"] = from;
    params["end"] = to;
  }
  const double tail = tail_.getText().replaceCharacter(',', '.').getDoubleValue();
  if (tail >= 0.0 && tail_.getText().trim().isNotEmpty()) params["tailSec"] = tail;
  if (normalize_.getToggleState()) params["normalize"] = true;
  if (stems_.getToggleState()) params["tracks"] = project.trackIds();
  if (file_.getText().trim().isNotEmpty()) params["file"] = toStd(juce::File(file_.getText().trim()).getFullPathName());

  rendering_ = true;
  render_.setEnabled(false);
  progressValue_ = -1.0;  // indeterminate until the first report
  progress_.setTextToDisplay({});
  progress_.setVisible(true);
  results_.setText("Rendering...", juce::dontSendNotification);
  juce::Component::SafePointer<RenderDialog> self(this);
  shell_.runner.runAsync(
      "render", params,
      [self](std::optional<json> result, juce::String error) {
        if (self == nullptr) return;
        self->rendering_ = false;
        self->render_.setEnabled(true);
        self->progress_.setVisible(false);
        self->results_.setText(result ? describe(*result) : "Render failed.\n\n" + error, juce::dontSendNotification);
      },
      [self](double fraction, const juce::String& message) {
        if (self == nullptr || !self->rendering_) return;
        self->progressValue_ = fraction;
        self->progress_.setTextToDisplay(message);
        self->results_.setText("Rendering... " + message, juce::dontSendNotification);
      });
}

juce::String RenderDialog::describe(const json& result) {
  if (!result.is_object()) return toJuce(result.dump(2));
  juce::String text;
  if (result.contains("file") && result["file"].is_string()) text << "File      " << toJuce(result["file"].get<std::string>()) << "\n";
  if (result.contains("files") && result["files"].is_array()) {
    text << "Files\n";
    for (const auto& file : result["files"])
      text << "  " << (file.is_string() ? toJuce(file.get<std::string>()) : toJuce(file.dump())) << "\n";
  }
  text << "Duration  " << number(result, "durationSec", 2, "s") << "\n";
  text << "Peak      " << number(result, "peakDb", 1, "dBFS") << "    True peak  " << number(result, "truePeakDb", 1, "dBTP") << "\n";
  text << "RMS       " << number(result, "rmsDb", 1, "dB") << "    Loudness   " << number(result, "lufs", 1, "LUFS") << "\n";
  text << "Clipping  " << yesNo(result, "clipping") << "    Silent  " << yesNo(result, "silent") << "\n";

  const auto perTrack = result.find("perTrack");
  if (perTrack != result.end() && perTrack->is_object() && !perTrack->empty()) {
    text << "\nPer track          peak        RMS      silent\n";
    for (auto it = perTrack->begin(); it != perTrack->end(); ++it) {
      text << "  " << toJuce(it.key()).paddedRight(' ', 14) << number(it.value(), "peakDb", 1, "dB").paddedLeft(' ', 10)
           << number(it.value(), "rmsDb", 1, "dB").paddedLeft(' ', 12) << "     " << yesNo(it.value(), "silent") << "\n";
    }
  }
  // Anything else the renderer reported (warnings, spectrogram path...) is shown as it came.
  json rest = json::object();
  for (auto it = result.begin(); it != result.end(); ++it) {
    const std::string& key = it.key();
    if (key == "file" || key == "files" || key == "durationSec" || key == "peakDb" || key == "truePeakDb" || key == "rmsDb" ||
        key == "lufs" || key == "clipping" || key == "silent" || key == "perTrack")
      continue;
    rest[key] = it.value();
  }
  if (!rest.empty()) text << "\n" << toJuce(rest.dump(2)) << "\n";
  return text;
}

}  // namespace maxdaw::ui
