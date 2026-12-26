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
  format_.onChange = [this] {
    const bool flac = format_.getSelectedId() == 2;  // it has no 32 bit float
    depth_.setItemEnabled(32, !flac);
    if (flac && depth_.getSelectedId() == 32) depth_.setSelectedId(24, juce::dontSendNotification);
  };
  tail_.setText("2", juce::dontSendNotification);
  file_.setTooltip("Output file (for stems: the name each track's file is derived from)");
  keepPrevious_.setToggleState(shell_.settings.keepsPreviousExport(), juce::dontSendNotification);
  keepPrevious_.onClick = [this] { shell_.settings.setKeepsPreviousExport(keepPrevious_.getToggleState()); };
  keepPrevious_.setTooltip("Move the file this export replaces to the history folder, named after the time it was written");
  browse_.onClick = [this] { browse(); };
  render_.onClick = [this] { render(); };

  results_.setMultiLine(true);
  results_.setReadOnly(true);
  results_.setScrollbarsShown(true);
  results_.setFont(juce::Font(juce::FontOptions(juce::Font::getDefaultMonospacedFontName(), 13.0f, juce::Font::plain)));
  results_.setText("Measurements appear here after the export: peak, RMS, loudness, clipping, silence, per-track levels.",
                   juce::dontSendNotification);

  for (juce::Component* c :
       {static_cast<juce::Component*>(&rangeCaption_), static_cast<juce::Component*>(&startCaption_),
        static_cast<juce::Component*>(&endCaption_), static_cast<juce::Component*>(&formatCaption_),
        static_cast<juce::Component*>(&depthCaption_), static_cast<juce::Component*>(&tailCaption_),
        static_cast<juce::Component*>(&fileCaption_), static_cast<juce::Component*>(&range_),
        static_cast<juce::Component*>(&format_), static_cast<juce::Component*>(&depth_),
        static_cast<juce::Component*>(&start_), static_cast<juce::Component*>(&end_),
        static_cast<juce::Component*>(&tail_), static_cast<juce::Component*>(&file_),
        static_cast<juce::Component*>(&stems_), static_cast<juce::Component*>(&normalize_),
        static_cast<juce::Component*>(&keepPrevious_),
        static_cast<juce::Component*>(&browse_), static_cast<juce::Component*>(&render_),
        static_cast<juce::Component*>(&results_)})
    addAndMakeVisible(c);

  setSize(600, 540);
  rangeChanged();
  showDefaultFolder();
  startTimer(1000);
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
  area.removeFromTop(4);
  row = area.removeFromTop(24);
  row.removeFromLeft(70);
  keepPrevious_.setBounds(row.removeFromLeft(260));
  area.removeFromTop(8);

  row = area.removeFromTop(26);
  fileCaption_.setBounds(row.removeFromLeft(70));
  browse_.setBounds(row.removeFromRight(34));
  row.removeFromRight(6);
  file_.setBounds(row);
  area.removeFromTop(10);

  row = area.removeFromBottom(28);
  render_.setBounds(row.removeFromRight(110));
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

juce::File RenderDialog::defaultFolder() const {
  const std::filesystem::path media = shell_.session().mediaDirectory();
  return media.empty() ? juce::File() : juce::File(toJuce(files::toUtf8(media / Session::kRendersDir)));
}

void RenderDialog::showDefaultFolder() {
  const juce::File folder = defaultFolder();
  const juce::String label = "default: ";
  const juce::Font font = file_.getFont();
  const int room = file_.getWidth() - 16 - juce::GlyphArrangement::getStringWidthInt(font, label);
  const juce::String text = label + (folder == juce::File() ? juce::String("a temporary folder, until the project is saved")
                                                            : shortenPath(folder.getFullPathName(), font, room));
  if (text == shownFolder_) return;
  shownFolder_ = text;
  file_.setTextToShowWhenEmpty(text, theme::textDim);
  file_.repaint();
}

void RenderDialog::browse() {
  const juce::String extension = format_.getSelectedId() == 2 ? ".flac" : ".wav";
  juce::File start = defaultFolder();
  // The folder is made by the first export; until then the chooser starts above it.
  while (start != juce::File() && !start.isDirectory() && start != start.getParentDirectory()) start = start.getParentDirectory();
  if (!start.isDirectory()) start = juce::File::getSpecialLocation(juce::File::userMusicDirectory);
  const juce::String name = juce::File::createLegalFileName(toJuce(shell_.project().name)).trim();
  chooser_ = std::make_unique<juce::FileChooser>("Export audio to", start.getChildFile((name.isEmpty() ? "export" : name) + extension),
                                                 "*" + extension);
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
  if (keepPrevious_.getToggleState()) params["keepPrevious"] = true;
  if (stems_.getToggleState()) params["tracks"] = project.trackIds();
  if (file_.getText().trim().isNotEmpty()) params["file"] = toStd(juce::File(file_.getText().trim()).getFullPathName());

  rendering_ = true;
  render_.setEnabled(false);
  results_.setText("Exporting...", juce::dontSendNotification);
  juce::Component::SafePointer<RenderDialog> self(this);
  shell_.runner.runAsync("render", params, [self](std::optional<json> result, juce::String error) {
    if (self == nullptr) return;
    self->rendering_ = false;
    self->render_.setEnabled(true);
    self->results_.setText(result                              ? describe(*result, self->shell_.project())
                           : CommandRunner::isCancelled(error) ? juce::String("The export was cancelled. Nothing was written.")
                                                               : "Nothing was exported.\n\n" + CommandRunner::plainFailure(error),
                           juce::dontSendNotification);
  });
}

juce::String RenderDialog::describe(const json& result, const Project& project) {
  const auto list = [&result](const char* key) {
    const auto it = result.find(key);
    return it != result.end() && it->is_structured() ? *it : json::array();
  };
  juce::String text;
  text << "File      " << toJuce(result.value("file", "")) << "\n";
  if (result.contains("previous")) text << "Previous  " << toJuce(result.value("previous", "")) << "\n";
  text << "Duration  " << number(result, "durationSec", 2, "s") << "\n";
  text << "Peak      " << number(result, "peakDb", 1, "dBFS") << "    True peak  " << number(result, "truePeakDb", 1, "dBTP") << "\n";
  text << "RMS       " << number(result, "rmsDb", 1, "dB") << "    Loudness   " << number(result, "lufs", 1, "LUFS") << "\n";
  text << "Clipping  " << yesNo(result, "clipping") << "    Silent  " << yesNo(result, "silent") << "\n";
  if (const json warnings = list("warnings"); !warnings.empty()) {
    text << "\nWarnings\n";
    for (const auto& warning : warnings) text << "  " << toJuce(warning.get<std::string>()) << "\n";
  }

  // In the order of the song, as the mixer shows them.
  const json perTrack = list("perTrack");
  const json stems = list("stems");
  if (!perTrack.empty()) text << "\nPer track                    peak        RMS      silent\n";
  for (const Track& track : project.tracks) {
    const auto level = perTrack.find(track.id);
    if (level == perTrack.end()) continue;
    text << "  " << toJuce(track.name).substring(0, 22).paddedRight(' ', 24) << number(*level, "peakDb", 1, "dB").paddedLeft(' ', 10)
         << number(*level, "rmsDb", 1, "dB").paddedLeft(' ', 12) << "     " << yesNo(*level, "silent") << "\n";
  }
  if (!stems.empty()) text << "\nStems\n";
  for (const Track& track : project.tracks)
    if (const auto stem = stems.find(track.id); stem != stems.end()) text << "  " << toJuce(stem->get<std::string>()) << "\n";
  return text;
}

}  // namespace maxdaw::ui
