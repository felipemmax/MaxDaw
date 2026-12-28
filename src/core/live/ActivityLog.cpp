#include "core/live/ActivityLog.h"

#include <algorithm>
#include <chrono>
#include <utility>

namespace maxdaw {

json ActivityEvent::toJson() const {
  json out = {{"id", id}, {"seq", seq}, {"at", at}, {"by", by}, {"byKind", byKind}, {"kind", kind}, {"text", text}};
  if (count > 1) out["count"] = count;
  if (!tracks.empty()) out["tracks"] = tracks;
  if (!clips.empty()) out["clips"] = clips;
  if (start) out["start"] = *start;
  if (end) out["end"] = *end;
  if (!file.empty()) out["file"] = file;
  if (!what.empty()) out["what"] = what;
  if (mix) out["mix"] = true;
  if (alone) out["alone"] = true;
  if (silent) out["silent"] = true;
  return out;
}

std::int64_t ActivityLog::now() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

void ActivityLog::add(ActivityEvent event) {
  const std::lock_guard<std::mutex> lock(mutex_);
  if (event.at == 0) event.at = now();
  if (event.byKind != "human") lastAgentWork_ = std::max(lastAgentWork_, event.at);
  if (event.byKind != "human" && (event.kind == "edit" || event.kind == "sound" || event.kind == "recording")) {
    if (music_.from == 0) music_.from = event.at;
    music_.to = std::max(music_.to, event.at);
  }
  event.seq = ++seq_;
  if (!events_.empty() && !event.key.empty() && events_.back().seq > turnedAt_) {
    const ActivityEvent& last = events_.back();
    if (last.key == event.key && last.by == event.by && event.at - last.at < kRepeatWindowMs) {
      event.id = last.id;
      event.count = last.count + event.count;
      if (!event.repeatedText.empty()) event.text = event.repeatedText;
      events_.pop_back();
    }
  }
  if (event.id == 0) event.id = ++lastEventId_;
  events_.push_back(std::move(event));
  if (events_.size() > kMaxEvents) events_.pop_front();
}

std::uint64_t ActivityLog::begin(std::string command, std::string text, const CallerInfo& caller) {
  const std::lock_guard<std::mutex> lock(mutex_);
  Work work;
  work.id = ++lastWorkId_;
  work.command = std::move(command);
  work.text = std::move(text);
  work.by = caller.name;
  work.byKind = caller.kind;
  work.since = now();
  if (!caller.isHuman()) lastAgentWork_ = work.since;
  running_.push_back(std::move(work));
  return lastWorkId_;
}

void ActivityLog::progress(std::uint64_t work, double fraction, const std::string& message) {
  const std::lock_guard<std::mutex> lock(mutex_);
  for (Work& one : running_) {
    if (one.id != work) continue;
    one.fraction = fraction;
    one.message = message;
  }
}

void ActivityLog::end(std::uint64_t work) {
  const std::lock_guard<std::mutex> lock(mutex_);
  const auto found = std::find_if(running_.begin(), running_.end(), [&](const Work& one) { return one.id == work; });
  if (found == running_.end()) return;
  if (found->byKind != "human") lastAgentWork_ = now();
  running_.erase(found);
}

void ActivityLog::projectTouched() {
  const std::lock_guard<std::mutex> lock(mutex_);
  ++revision_;
}

std::uint64_t ActivityLog::revision() const {
  const std::lock_guard<std::mutex> lock(mutex_);
  return revision_;
}

std::int64_t ActivityLog::lastAgentWork() const {
  const std::lock_guard<std::mutex> lock(mutex_);
  return lastAgentWork_;
}

ActivityLog::Span ActivityLog::music() const {
  const std::lock_guard<std::mutex> lock(mutex_);
  return music_;
}

ActivityLog::Span ActivityLog::turn() {
  const std::lock_guard<std::mutex> lock(mutex_);
  turnedAt_ = seq_;
  return std::exchange(music_, {});
}

json ActivityLog::since(std::uint64_t after, std::size_t limit) const {
  const std::lock_guard<std::mutex> lock(mutex_);
  json running = json::array();
  for (const Work& one : running_) {
    json row = {{"command", one.command}, {"text", one.text}, {"by", one.by}, {"byKind", one.byKind}, {"since", one.since}};
    if (one.fraction >= 0) row["fraction"] = one.fraction;
    if (!one.message.empty()) row["message"] = one.message;
    running.push_back(std::move(row));
  }
  auto from = std::find_if(events_.begin(), events_.end(), [&](const ActivityEvent& event) { return event.seq > std::max(after, turnedAt_); });
  if (static_cast<std::size_t>(events_.end() - from) > limit) from = events_.end() - static_cast<std::ptrdiff_t>(limit);
  json events = json::array();
  for (; from != events_.end(); ++from) events.push_back(from->toJson());
  return {{"seq", seq_}, {"revision", revision_}, {"lastAgentWork", lastAgentWork_}, {"running", running}, {"events", events}};
}

}  // namespace maxdaw
