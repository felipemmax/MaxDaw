#include "ui/comments/CommentModel.h"

#include <algorithm>
#include <cmath>

#include "core/model/Comments.h"
#include "ui/Theme.h"
#include "ui/util/Shell.h"
#include "ui/util/UiText.h"

namespace maxdaw::ui {

namespace {

constexpr double kEpsilon = 1e-6;

juce::String cut(const juce::String& text, int maxChars) {
  if (text.length() <= maxChars) return text;
  return text.substring(0, std::max(1, maxChars - 1)).trimEnd() + juce::String::fromUTF8("\xe2\x80\xa6");
}

}  // namespace

CommentPlace placeOf(const Project& project, const Comment& comment) {
  CommentPlace place;
  const CommentAnchor& anchor = comment.anchor;
  double offset = 0;
  bool positionKnown = true;
  if (!anchor.clip.empty()) {
    const auto ref = project.findClip(anchor.clip);
    if (ref) {
      place.clipId = anchor.clip;
      place.trackId = ref.track->id;
      offset = ref.clip->start;
    } else {
      place.orphaned = true;
      positionKnown = false;
    }
  }
  if (!anchor.slot.empty()) {
    const auto ref = project.findSlot(anchor.slot);
    if (ref) {
      place.slotId = anchor.slot;
      place.slotIsInstrument = ref.isInstrument;
      if (ref.track == nullptr)
        place.master = true;
      else if (place.trackId.empty())
        place.trackId = ref.track->id;
    } else {
      place.orphaned = true;
    }
  }
  if (place.trackId.empty() && !place.master && !anchor.track.empty()) {
    if (anchor.track == kMasterId)
      place.master = true;
    else if (project.findTrack(anchor.track) != nullptr)
      place.trackId = anchor.track;
    else
      place.orphaned = true;
  }
  if (anchor.start && positionKnown) {
    place.timed = true;
    place.start = offset + *anchor.start;
    place.end = offset + anchor.end.value_or(*anchor.start);
  }
  place.trackIndex = place.trackId.empty() ? -1 : project.trackIndex(place.trackId);
  return place;
}

juce::Colour commentColour(const Comment& comment) {
  if (!comment.isOpen()) return theme::commentDone;
  if (comment.assignee == "human") return theme::commentHuman;
  if (comment.assignee == "any") return theme::commentAny;
  return theme::commentAgent;
}

bool commentVisible(const Comment& comment, bool showResolved) { return comment.isOpen() || showResolved; }

juce::String rangeLabel(const Project& project, double start, std::optional<double> end) {
  return toJuce(comments::positionText(project, std::max(0.0, start), end));
}

juce::String anchorLabel(const Project& project, const CommentAnchor& anchor) {
  // The same words the agents read in comment.list / project.overview.
  Comment probe;
  probe.anchor = anchor;
  if (!anchor.clip.empty() && anchor.track.empty())
    if (const auto ref = project.findClip(anchor.clip)) probe.anchor.track = ref.track->id;
  if (!anchor.slot.empty() && probe.anchor.track.empty())
    if (const auto ref = project.findSlot(anchor.slot))
      probe.anchor.track = ref.track != nullptr ? ref.track->id : std::string(kMasterId);
  const std::string label = comments::makeLabel(project, probe);
  return label == "project" ? juce::String("Whole project") : toJuce(label);
}

juce::String commentWhere(const Project& project, const Comment& comment) {
  const CommentPlace place = placeOf(project, comment);
  if (!place.orphaned) return anchorLabel(project, comment.anchor);
  const juce::String last = comment.label.empty() ? anchorLabel(project, comment.anchor) : toJuce(comment.label);
  return last + juce::String::fromUTF8(" \xc2\xb7 orphaned");
}

juce::String authorText(const std::string& author, const std::string& kind) {
  juce::String name = author.empty() ? juce::String("someone") : toJuce(author);
  if (kind == "agent") name += " (agent)";
  return name;
}

juce::String statusText(const Comment& comment) {
  if (comment.status == "done") return "done";
  if (comment.status == "wontdo") return "won't do";
  if (comment.assignee == "human") return "open, for human";
  if (comment.assignee == "any") return "open, for anyone";
  return "open, for agent";
}

juce::String ageText(const std::string& isoTime) {
  if (isoTime.empty()) return {};
  const juce::Time time = juce::Time::fromISO8601(toJuce(isoTime));
  if (time.toMilliseconds() == 0) return {};
  const auto seconds = static_cast<long long>((juce::Time::getCurrentTime() - time).inSeconds());
  if (seconds < 60) return "now";
  if (seconds < 3600) return juce::String(seconds / 60) + "m";
  if (seconds < 86400) return juce::String(seconds / 3600) + "h";
  if (seconds < 86400LL * 30) return juce::String(seconds / 86400) + "d";
  return time.formatted("%d %b %Y");
}

juce::String firstLine(const std::string& text, int maxChars) {
  juce::String line = toJuce(text).trim();
  const int newline = line.indexOfAnyOf("\r\n");
  const bool more = newline >= 0;
  if (more) line = line.substring(0, newline).trimEnd();
  if (more && line.length() < maxChars) return line + juce::String::fromUTF8(" \xe2\x80\xa6");
  return cut(line, maxChars);
}

juce::String commentTooltip(const Project& project, const Comment& comment) {
  juce::String tip = toJuce(comment.id) + "  " + statusText(comment) + "\n";
  tip += commentWhere(project, comment) + "\n";
  tip += authorText(comment.author, comment.authorKind);
  const juce::String age = ageText(comment.createdAt);
  if (age.isNotEmpty()) tip += ", " + age;
  if (!comment.replies.empty())
    tip += "  -  " + juce::String(static_cast<int>(comment.replies.size())) + (comment.replies.size() == 1 ? " reply" : " replies");
  tip += "\n\n" + cut(toJuce(comment.text).trim(), 400);
  if (!comment.isOpen() && !comment.resolution.empty())
    tip += "\n\n" + juce::String(comment.status == "wontdo" ? "Won't do" : "Resolved") +
           (comment.resolvedBy.empty() ? juce::String() : " by " + toJuce(comment.resolvedBy)) + ": " +
           cut(toJuce(comment.resolution), 200);
  return tip;
}

std::vector<const Comment*> openCommentsOnTrack(const Project& project, const std::string& trackId) {
  std::vector<const Comment*> found;
  for (const auto& comment : project.comments) {
    if (!comment.isOpen()) continue;
    const CommentPlace place = placeOf(project, comment);
    if (!place.orphaned && place.trackId == trackId) found.push_back(&comment);
  }
  return found;
}

std::vector<const Comment*> openCommentsOnSlot(const Project& project, const std::string& slotId) {
  std::vector<const Comment*> found;
  for (const auto& comment : project.comments)
    if (comment.isOpen() && comment.anchor.slot == slotId && project.findSlot(slotId)) found.push_back(&comment);
  return found;
}

std::vector<juce::String> describeCommentActivity(const Project& before, const Project& after, int& relevant) {
  std::vector<juce::String> lines;
  relevant = 0;
  const auto concernsHuman = [](const Comment& c) { return c.authorKind == "human" || c.assignee != "agent"; };
  const auto quote = [](const std::string& text) { return firstLine(text, 90); };
  // The status bar already marks these lines as an agent's.
  const auto who = [](const std::string& name) { return name.empty() ? juce::String("someone") : toJuce(name); };
  for (const auto& now : after.comments) {
    const Comment* was = before.findComment(now.id);
    const juce::String id = toJuce(now.id);
    if (was == nullptr) {
      juce::String line = who(now.author) + " commented " + id;
      if (now.assignee != "agent") line += " for you";
      lines.push_back(line + ": " + quote(now.text));
      if (now.assignee != "agent") ++relevant;
      continue;
    }
    if (was->isOpen() && !now.isOpen()) {
      lines.push_back(who(now.resolvedBy) + (now.status == "wontdo" ? " won't do " : " resolved ") + id + ": " +
                      quote(now.resolution.empty() ? now.text : now.resolution));
      if (concernsHuman(now)) ++relevant;
    } else if (!was->isOpen() && now.isOpen()) {
      lines.push_back(id + " was reopened: " + quote(now.text));
      if (concernsHuman(now)) ++relevant;
    }
    for (std::size_t i = was->replies.size(); i < now.replies.size(); ++i) {
      const CommentMessage& reply = now.replies[i];
      lines.push_back(who(reply.author) + " replied on " + id + ": " + quote(reply.text));
      if (concernsHuman(now)) ++relevant;
    }
    if (was->assignee != now.assignee && now.isOpen() && now.assignee != "agent") {
      lines.push_back(id + " is now assigned to " + toJuce(now.assignee) + ": " + quote(now.text));
      ++relevant;
    }
  }
  for (const auto& old : before.comments)
    if (after.findComment(old.id) == nullptr) lines.push_back(toJuce(old.id) + " was removed: " + quote(old.text));
  return lines;
}

json draftParams(const Project& project, const CommentDraft& draft) {
  const CommentAnchor& anchor = draft.anchor;
  json params = json::object();
  // The draft is clip-relative like the model; comment.add takes project beats.
  double offset = 0;
  if (!anchor.clip.empty()) {
    params["clip"] = anchor.clip;
    if (const auto ref = project.findClip(anchor.clip)) offset = ref.clip->start;
  } else if (!anchor.track.empty()) {
    params["track"] = anchor.track;
  }
  if (!anchor.slot.empty()) params["slot"] = anchor.slot;
  if (!anchor.param.empty()) params["param"] = anchor.param;
  if (anchor.start) params["start"] = offset + *anchor.start;
  if (anchor.end) params["end"] = offset + *anchor.end;
  if (anchor.pitchLow) params["pitchLow"] = *anchor.pitchLow;
  if (anchor.pitchHigh) params["pitchHigh"] = *anchor.pitchHigh;
  params["assignee"] = draft.assignee;
  if (!draft.tags.empty()) params["tags"] = draft.tags;
  return params;
}

CommentDraft draftForClip(Shell& shell, const std::string& clipId) {
  CommentDraft draft;
  const auto ref = shell.project().findClip(clipId);
  if (!ref) return draft;
  draft.anchor.clip = clipId;
  draft.anchor.track = ref.track->id;
  const TimeSelection& selection = shell.state.timeSelection();
  const bool onThisTrack = selection.tracks.empty() ||
                           std::find(selection.tracks.begin(), selection.tracks.end(), ref.track->id) != selection.tracks.end();
  if (!selection.empty() && onThisTrack) {
    const double start = std::max(selection.start, ref.clip->start);
    const double end = std::min(selection.end, ref.clip->end());
    if (end > start + kEpsilon) {
      draft.anchor.start = start - ref.clip->start;
      draft.anchor.end = end - ref.clip->start;
    }
  }
  return draft;
}

CommentDraft draftFromSelection(Shell& shell) {
  CommentDraft draft;
  const Project& project = shell.project();
  const TimeSelection& selection = shell.state.timeSelection();
  if (!selection.empty()) {
    draft.anchor.start = selection.start;
    draft.anchor.end = selection.end;
    if (!selection.tracks.empty()) draft.anchor.track = selection.tracks.front();
    if (selection.tracks.size() > 1) draft.trackChoices = selection.tracks;
    return draft;
  }
  if (shell.state.focus() == UiState::Focus::Clips && shell.state.selectedClips().size() == 1)
    return draftForClip(shell, *shell.state.selectedClips().begin());
  draft.anchor.track = shell.state.primaryTrack(project);
  draft.anchor.start = std::max(0.0, shell.monitor.positionBeats());
  return draft;
}

void paintBubbleGlyph(juce::Graphics& g, juce::Rectangle<float> area, juce::Colour colour) {
  const juce::Graphics::ScopedSaveState saved(g);
  const float width = area.getWidth();
  const auto body = area.withHeight(area.getHeight() * 0.76f);
  juce::Path bubble;
  bubble.addRoundedRectangle(body, std::min(body.getWidth(), body.getHeight()) * 0.32f);
  bubble.addTriangle(body.getX() + width * 0.2f, body.getBottom() - 0.5f, body.getX() + width * 0.52f, body.getBottom() - 0.5f,
                     body.getX() + width * 0.16f, area.getBottom());
  g.setColour(colour);
  g.fillPath(bubble);
}

void paintCommentBadge(juce::Graphics& g, juce::Rectangle<float> area, int count, juce::Colour colour) {
  // Callers go on drawing text with their own font and colour.
  const juce::Graphics::ScopedSaveState saved(g);
  g.setColour(colour);
  g.fillRoundedRectangle(area, area.getHeight() * 0.5f);
  const juce::Colour ink(0xff1b1d21);
  const float glyph = area.getHeight() - 5.0f;
  paintBubbleGlyph(g, juce::Rectangle<float>(area.getX() + 3.5f, area.getY() + 2.5f, glyph * 1.15f, glyph), ink);
  if (count > 1 || area.getWidth() > area.getHeight() + 6.0f) {
    g.setColour(ink);
    g.setFont(theme::font(std::max(8.5f, area.getHeight() - 4.0f), true));
    g.drawText(juce::String(count), area.withTrimmedLeft(glyph * 1.15f + 4.0f).withTrimmedRight(3.0f),
               juce::Justification::centred, false);
  }
}

juce::Colour badgeColour(const std::vector<const Comment*>& comments) {
  if (comments.empty()) return theme::commentDone;
  for (const Comment* c : comments)
    if (c->isOpen() && c->assignee == "human") return theme::commentHuman;
  for (const Comment* c : comments)
    if (c->isOpen() && c->assignee == "agent") return theme::commentAgent;
  return commentColour(*comments.front());
}

namespace actions {

void newComment(Shell& shell, CommentDraft draft) {
  if (shell.newComment) shell.newComment(draft);
}

bool revealComment(Shell& shell, const std::string& commentId) {
  const Project& project = shell.project();
  const Comment* comment = project.findComment(commentId);
  if (comment == nullptr) return false;
  const CommentPlace place = placeOf(project, *comment);
  if (!place.trackId.empty()) shell.state.selectTrack(place.trackId);
  if (!place.clipId.empty())
    shell.state.selectClip(place.clipId);
  else
    shell.state.clearClipSelection();
  // Delete right after looking at a comment must not remove its track.
  shell.state.setFocus(UiState::Focus::Clips);
  double beat = place.timed ? place.start : -1.0;
  if (!place.timed && !place.clipId.empty())
    if (const auto ref = project.findClip(place.clipId)) beat = ref.clip->start;
  if (beat >= 0.0) seek(shell, beat);
  if (shell.revealInArrange) shell.revealInArrange(beat, place.trackIndex);
  return true;
}

void openComment(Shell& shell, const std::string& commentId, juce::Component* target, juce::Rectangle<int> area) {
  if (!revealComment(shell, commentId)) return;
  if (shell.openComment) shell.openComment(commentId, target, area);
}

void addCommentItems(Shell& shell, juce::PopupMenu& menu, const std::vector<const Comment*>& comments, juce::Component* target) {
  Shell* s = &shell;
  juce::Component::SafePointer<juce::Component> safeTarget(target);
  for (const Comment* comment : comments) {
    const std::string id = comment->id;
    juce::PopupMenu::Item item;
    item.text = toJuce(id) + "  " + firstLine(comment->text, 60);
    item.colour = commentColour(*comment);
    item.action = [s, id, safeTarget] {
      juce::Component* where = safeTarget.getComponent();
      openComment(*s, id, where, where != nullptr ? where->getLocalBounds() : juce::Rectangle<int>());
    };
    menu.addItem(item);
  }
}

}  // namespace actions

}  // namespace maxdaw::ui
