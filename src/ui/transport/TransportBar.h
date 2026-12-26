#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#include "ui/transport/TransportButton.h"
#include "ui/util/Shell.h"

namespace maxdaw::ui {

// Play / stop / record / loop / metronome, the position as bar.beat and time, and
// the editable tempo and time signature. Shows the tempo and signature in force at
// the playhead; an edit changes that tempo / signature point.
class TransportBar final : public juce::Component,
                           private Session::Listener,
                           private EngineMonitor::Listener {
 public:
  explicit TransportBar(Shell& shell);
  ~TransportBar() override;

  void paint(juce::Graphics&) override;
  void resized() override;

  // Shared with the keyboard shortcuts and the menu.
  void togglePlay();
  void stop();
  void record();
  void goHome();
  void toggleLoop();
  void toggleMetronome();
  // The project's name, with a star while it has changes that are not saved.
  void refreshProjectName();

 private:
  void projectChanged(const ChangeSet& changes, const Project& before) override;
  void positionChanged(double beat) override;
  void transportStateChanged() override;

  void refreshProjectFields();
  void refreshPosition();
  void refreshMetronome();
  void commitTempo();
  void commitTimeSig();

  Shell& shell_;
  TransportButton home_{TransportButton::Icon::Home, "Go to start (Home)", juce::Colours::white};
  TransportButton play_{TransportButton::Icon::Play, "Play / stop (Space)", juce::Colour(0xff46a758)};
  TransportButton stop_{TransportButton::Icon::Stop, "Stop", juce::Colours::white};
  TransportButton record_{TransportButton::Icon::Record, "Record into armed tracks (Ctrl+R)", juce::Colour(0xffe5484d)};
  TransportButton loop_{TransportButton::Icon::Loop, "Loop (L)", juce::Colour(0xff4f9dde)};
  TransportButton metronome_{TransportButton::Icon::Metronome, "Metronome (C)", juce::Colour(0xffe9b949)};
  juce::Label position_;
  juce::Label time_;
  juce::Label tempoCaption_;
  juce::Label tempo_;
  juce::Label sigCaption_;
  juce::Label timeSig_;
  juce::Label keyCaption_;
  juce::Label key_;
  juce::Label projectName_;
  bool metronomeOn_ = false;
  double shownTempo_ = -1;
};

}  // namespace maxdaw::ui
