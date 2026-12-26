#pragma once

#include <functional>
#include <string>

#include "ui/MainWindow.h"
#include "ui/util/CommandRunner.h"
#include "ui/util/EngineMonitor.h"
#include "ui/util/PeakCache.h"
#include "ui/util/PluginCatalog.h"
#include "ui/util/UiSettings.h"
#include "ui/util/UiState.h"

namespace maxdaw::ui {

struct ClipClipboard;
struct CommentDraft;

// What every component of the shell is handed: the host's context plus the shell's
// own shared helpers. Owned by the main component; outlives all its children.
struct Shell {
  UiContext context;
  CommandRunner& runner;
  UiState& state;
  EngineMonitor& monitor;
  PluginCatalog& catalog;
  PeakCache& peaks;
  ClipClipboard& clipboard;
  UiSettings& settings;

  // Dialogs are opened by the main component, wherever the request comes from.
  std::function<void(const std::string& slotId)> saveInstrumentAs;
  std::function<void(const std::string& trackId)> browsePlugins;
  // The new-comment dialog, and a comment's thread in a popover next to `area`
  // (in `target`'s coordinates; target may be null).
  std::function<void(const CommentDraft& draft)> newComment;
  std::function<void(const std::string& commentId, juce::Component* target, juce::Rectangle<int> area)> openComment;
  // Scrolls the arrange view so `beat` (when >= 0) and track row `trackIndex` (when
  // >= 0) are visible.
  std::function<void(double beat, int trackIndex)> revealInArrange;
  // Says in a message why something the human did had no effect: `failure` is what
  // CommandRunner::run handed back.
  std::function<void(const juce::String& title, const juce::String& failure)> tellFailure;

  Session& session() const { return context.session; }
  const Project& project() const { return context.session.project(); }
};

// Operations several components offer (headers, mixer strips, menus). Each is one
// command, or one undo step.
namespace actions {

void seek(Shell& shell, double beat);
void openEditor(Shell& shell, const std::string& slotId);
void setInstrument(Shell& shell, const std::string& trackId, const std::string& pluginId);
void setInstrumentPreset(Shell& shell, const std::string& trackId, const std::string& presetName);
void clearInstrument(Shell& shell, const std::string& trackId);
void addFx(Shell& shell, const std::string& owner, const std::string& pluginId);
void showInstrumentMenu(Shell& shell, const std::string& trackId, juce::Component* target);
void showAddFxMenu(Shell& shell, const std::string& owner, juce::Component* target);
void showColourMenu(Shell& shell, const std::string& trackId, juce::Component* target);

}  // namespace actions

}  // namespace maxdaw::ui
