#pragma once

#include <optional>
#include <string>
#include <vector>

#include <juce_gui_basics/juce_gui_basics.h>

#include "core/model/Project.h"

// What the window needs to show comments: where an anchor sits in the current project,
// how to name it, which colour it gets, and what a new comment would be anchored to.
// Everything is computed from the session on demand (comments are few); the window
// keeps no comment state of its own.

namespace maxdaw::ui {

struct Shell;

// A comment's anchor resolved against the current project.
struct CommentPlace {
  std::string trackId;  // owning track ("" = project level or master)
  int trackIndex = -1;  // arrange row, -1 = none
  bool master = false;  // about the master bus
  std::string clipId;   // the clip it is attached to, when that clip exists
  std::string slotId;   // the plugin slot it is about, when that slot exists
  bool slotIsInstrument = false;
  bool timed = false;   // has a position; otherwise it is about its whole scope
  double start = 0;     // absolute beats (timed only)
  double end = 0;       // absolute beats; == start for a point comment
  bool orphaned = false;  // its track, clip or slot no longer exists

  bool isPoint() const { return timed && end <= start; }
  // On a track lane of the arrange view (timed, or a whole clip).
  bool onLane() const { return !orphaned && trackIndex >= 0 && (timed || !clipId.empty()); }
  // On the project strip under the ruler.
  bool onStrip() const { return !orphaned && trackIndex < 0 && timed; }
};

CommentPlace placeOf(const Project& project, const Comment& comment);

// Amber for the agent, violet for the human, teal for either, grey once resolved.
juce::Colour commentColour(const Comment& comment);
// Drawn in the arrange view: open ones always, resolved ones when the view asks.
bool commentVisible(const Comment& comment, bool showResolved);

// "bars 5-6", "bar 5", "5.3", "5.3-6.1": a beat range as a musician counts it.
juce::String rangeLabel(const Project& project, double start, std::optional<double> end);
// "Bateria (t3) · bars 5-6", computed from the anchor as the project is now.
juce::String anchorLabel(const Project& project, const CommentAnchor& anchor);
// Where a comment is, for lists and headers: computed live, or the stored label
// (the last known place) with "orphaned" when the target is gone.
juce::String commentWhere(const Project& project, const Comment& comment);

juce::String authorText(const std::string& author, const std::string& kind);
juce::String statusText(const Comment& comment);  // "open, for agent" / "done" / "won't do"
// "now", "5m", "3h", "2d", or a date.
juce::String ageText(const std::string& isoTime);
// The first line of `text`, cut to `maxChars` characters with an ellipsis.
juce::String firstLine(const std::string& text, int maxChars);
// Hover text: who, status, replies, the text.
juce::String commentTooltip(const Project& project, const Comment& comment);

// Open comments about one track (any anchor on it), one plugin slot, or the
// project as a whole (no track, master included).
std::vector<const Comment*> openCommentsOnTrack(const Project& project, const std::string& trackId);
std::vector<const Comment*> openCommentsOnSlot(const Project& project, const std::string& slotId);

// Status-bar lines for comment activity between `before` and `after` ("claude-code
// resolved n12: ..."). `relevant` counts the lines that concern the human: their own
// comments, and requests or questions addressed to them.
std::vector<juce::String> describeCommentActivity(const Project& before, const Project& after, int& relevant);

// A comment about to be written: its anchor and what the dialog starts with.
struct CommentDraft {
  CommentAnchor anchor;
  // The time selection covered several tracks: the dialog lets the user pick one of
  // them, or none (the whole project).
  std::vector<std::string> trackChoices;
  std::string assignee = "agent";
  std::vector<std::string> tags;
};

// comment.add params for a draft (without the message): positions in project beats.
json draftParams(const Project& project, const CommentDraft& draft);
// What "comment on the selection" means right now: the time selection (one track,
// several to choose from, or none), else the one selected clip, else the selected
// track, else the project at the cursor.
CommentDraft draftFromSelection(Shell& shell);
// A draft for a clip: the part of the time selection inside it, else the whole clip.
CommentDraft draftForClip(Shell& shell, const std::string& clipId);

// Painting helpers shared by the arrange view, the headers, the mixer and the panel.
void paintBubbleGlyph(juce::Graphics& g, juce::Rectangle<float> area, juce::Colour colour);
void paintCommentBadge(juce::Graphics& g, juce::Rectangle<float> area, int count, juce::Colour colour);
// The colour a badge for several comments gets: the human's when any is for the
// human, else the agent's / anyone's.
juce::Colour badgeColour(const std::vector<const Comment*>& comments);

namespace actions {

// Opens the dialog for a new comment (Shell::newComment).
void newComment(Shell& shell, CommentDraft draft);
// Shows a comment: moves the cursor to its start, scrolls it into view, selects its
// clip or track. Returns false when the comment does not exist.
bool revealComment(Shell& shell, const std::string& commentId);
// Reveals the comment and opens its thread next to `area` (in `target`'s coordinates).
void openComment(Shell& shell, const std::string& commentId, juce::Component* target, juce::Rectangle<int> area);
// A menu listing `comments`; choosing one opens it next to `target`.
void addCommentItems(Shell& shell, juce::PopupMenu& menu, const std::vector<const Comment*>& comments, juce::Component* target);

}  // namespace actions

}  // namespace maxdaw::ui
