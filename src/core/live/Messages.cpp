#include "core/live/Messages.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <functional>
#include <system_error>
#include <utility>

#include <juce_core/juce_core.h>

#include "core/util/Files.h"

namespace maxdaw::live {

namespace {

std::filesystem::path messagesDirectory() { return directory() / "messages"; }
std::filesystem::path fileOf(const std::string& id) { return messagesDirectory() / (id + ".json"); }

constexpr auto kClockTick = std::chrono::milliseconds(100);  // more than that of any file system in use

void addReader(Message& message, const std::string& by) {
  if (message.wasReadBy(by)) return;
  const std::int64_t now = nowMs();
  message.readers.push_back({by, now, identity().instance});
  if (message.read == 0) {
    message.read = now;
    message.readBy = by;
  }
  if (message.delivered == 0) message.delivered = now;
}

// Agents, hosts and the window change the same files.
template <typename Fn>
auto locked(Fn&& fn) {
  juce::InterProcessLock lock("MaxDawMessages:" + std::to_string(std::hash<std::string>{}(files::toUtf8(directory()))));
  const juce::InterProcessLock::ScopedLockType hold(lock);
  return fn();
}

int numberOf(const std::string& id) { return id.size() > 1 && id.front() == 'm' ? juce::String(id.substr(1)).getIntValue() : 0; }

bool isMessageId(const std::string& id) {
  return id.size() > 1 && id.size() < 12 && id.front() == 'm' && id.find_first_not_of("0123456789", 1) == std::string::npos;
}

Message load(const std::string& id) { return messageFromJson(id, readObject(fileOf(id))); }

// Changes those that `change` says it has changed.
void changeAll(const std::vector<std::string>& ids, const std::function<bool(Message&)>& change) {
  if (ids.empty()) return;
  locked([&] {
    for (const std::string& id : ids) {
      Message message = load(id);
      if (message.at != 0 && change(message)) writeObject(fileOf(id), message.toJson());
    }
  });
}

}  // namespace

bool Message::wasReadBy(const std::string& agent) const {
  return std::any_of(readers.begin(), readers.end(), [&](const Reader& reader) { return reader.by == agent; });
}

bool Message::wasToldTo(const std::string& agent) const { return wasReadBy(agent) || std::find(told.begin(), told.end(), agent) != told.end(); }

json Message::toJson() const {
  json out = {{"at", at}, {"by", by}, {"byKind", byKind}, {"keys", keys}, {"title", title}, {"text", text}};
  if (!about.empty()) out["about"] = about;
  if (stop) out["stop"] = true;
  if (hold) out["hold"] = true;
  if (released > 0) out["released"] = released;
  if (goOn) out["goOn"] = true;
  if (resumes) out["resumes"] = true;
  if (!comment.empty()) out["comment"] = comment;
  if (!instance.empty()) out["instance"] = instance;
  if (!project.empty()) out["project"] = project;
  if (!folder.empty()) out["folder"] = folder;
  if (delivered > 0) out["delivered"] = delivered;
  if (!told.empty()) out["told"] = told;
  for (const Reader& reader : readers) out["readers"].push_back({{"by", reader.by}, {"at", reader.at}, {"instance", reader.instance}});
  if (!replies.empty()) {
    out["replies"] = json::array();
    for (const Reply& reply : replies) out["replies"].push_back({{"at", reply.at}, {"by", reply.by}, {"text", reply.text}});
  }
  return out;
}

Message messageFromJson(const std::string& id, const json& content) {
  Message out;
  out.id = id;
  out.at = valueOr(content, "at", std::int64_t{0});
  out.by = valueOr(content, "by", std::string());
  out.byKind = valueOr(content, "byKind", out.byKind);
  out.keys = valueOr(content, "keys", std::vector<std::string>());
  out.title = valueOr(content, "title", std::string());
  out.about = valueOr(content, "about", std::string());
  out.text = valueOr(content, "text", std::string());
  out.hold = valueOr(content, "hold", false);
  out.stop = out.hold || valueOr(content, "stop", false);
  out.released = valueOr(content, "released", std::int64_t{0});
  out.goOn = valueOr(content, "goOn", false);
  out.resumes = valueOr(content, "resumes", false);
  out.comment = valueOr(content, "comment", std::string());
  out.instance = valueOr(content, "instance", std::string());
  out.project = valueOr(content, "project", std::string());
  out.folder = valueOr(content, "folder", std::string());
  out.told = valueOr(content, "told", std::vector<std::string>());
  out.delivered = valueOr(content, "delivered", std::int64_t{0});
  if (const auto readers = content.find("readers"); readers != content.end() && readers->is_array())
    for (const json& reader : *readers) out.readers.push_back({valueOr(reader, "by", std::string()), valueOr(reader, "at", std::int64_t{0}), valueOr(reader, "instance", std::string())});
  if (!out.readers.empty()) {
    out.read = out.readers.front().at;
    out.readBy = out.readers.front().by;
  }
  if (const auto replies = content.find("replies"); replies != content.end() && replies->is_array())
    for (const json& reply : *replies)
      out.replies.push_back({valueOr(reply, "at", std::int64_t{0}), valueOr(reply, "by", std::string()), valueOr(reply, "text", std::string())});
  return out;
}

namespace {

// With the lock held. True when something held the agents.
bool releaseAll(const std::vector<std::string>& keys, bool goOn) {
  bool any = false;
  if (keys.empty()) return any;
  for (Message& message : messages(keys)) {
    if (!message.holds()) continue;
    message.released = nowMs();
    message.goOn = goOn;
    writeObject(fileOf(message.id), message.toJson());
    any = true;
  }
  return any;
}

}  // namespace

Message send(Message message) {
  message.at = nowMs();
  message.stop = message.stop || message.hold;
  return locked([&] {
    if (message.byKind == "human") message.resumes = releaseAll(message.keys, /*goOn=*/false);
    const std::filesystem::path counter = messagesDirectory() / "last";
    int last = 0;
    try {
      last = juce::String(files::readText(counter)).getIntValue();
    } catch (const CommandError&) {
      // The first one.
    }
    for (const auto& file : jsonFiles(messagesDirectory())) last = std::max(last, numberOf(files::toUtf8(file.stem())));
    message.id = "m" + std::to_string(last + 1);
    writeObject(fileOf(message.id), message.toJson());
    files::writeTextAtomic(counter, std::to_string(last + 1));
    return message;
  });
}

std::vector<Message> messages(const std::vector<std::string>& keys, bool* complete) {
  std::vector<Message> all;
  if (complete != nullptr) *complete = true;
  for (const auto& file : jsonFiles(messagesDirectory())) {
    const std::string id = files::toUtf8(file.stem());
    if (!isMessageId(id)) continue;
    Message message = load(id);
    if (message.at == 0) {
      // Another program holds it, or it is gone meanwhile.
      std::error_code ec;
      if (complete != nullptr && std::filesystem::exists(file, ec)) *complete = false;
      continue;
    }
    if (keys.empty() || Identity{{}, {}, keys, {}, {}}.shares(message.keys)) all.push_back(std::move(message));
  }
  std::sort(all.begin(), all.end(), [](const Message& a, const Message& b) { return numberOf(a.id) < numberOf(b.id); });
  return all;
}

std::int64_t messagesVersion() {
  // Every file is written under another name first and then renamed: that changes the folder.
  std::error_code ec;
  const auto time = std::filesystem::last_write_time(messagesDirectory(), ec);
  if (ec) return 0;
  static std::atomic<std::int64_t> looks{0};
  if (std::filesystem::file_time_type::clock::now() - time < kClockTick) return -(++looks);
  return static_cast<std::int64_t>(time.time_since_epoch().count());
}

void markDelivered(const std::vector<std::string>& ids, const std::string& to) {
  changeAll(ids, [&](Message& message) {
    if (std::find(message.told.begin(), message.told.end(), to) != message.told.end()) return false;
    message.told.push_back(to);
    if (message.delivered == 0) message.delivered = nowMs();
    return true;
  });
}

void markRead(const std::vector<std::string>& ids, const std::string& by) {
  changeAll(ids, [&](Message& message) {
    if (message.wasReadBy(by)) return false;
    addReader(message, by);
    return true;
  });
}

void release(const std::vector<std::string>& keys) {
  locked([&] { releaseAll(keys, /*goOn=*/true); });
}

void adoptMessages(const std::vector<std::string>& names, const std::vector<std::string>& keys, std::int64_t since) {
  locked([&] {
    for (Message& message : messages(names)) {
      if (message.at < since || !onlyKnownBy(message.keys, names)) continue;
      message.keys = keys;
      writeObject(fileOf(message.id), message.toJson());
    }
  });
}

void makeStop(const std::string& id) {
  changeAll({id}, [](Message& message) {
    if (message.read != 0 || message.stop) return false;
    message.stop = true;
    return true;
  });
}

Message answer(const std::string& id, const std::string& by, const std::string& text) {
  if (!isMessageId(id)) throw CommandError(errc::notFound, "No message '" + id + "'", "live.messages lists them: m1, m2, ...");
  return locked([&] {
    Message message = load(id);
    if (message.at == 0) throw CommandError(errc::notFound, "No message '" + id + "'", "live.messages --all lists them.");
    message.replies.push_back({nowMs(), by, text});
    addReader(message, by);
    writeObject(fileOf(id), message.toJson());
    return message;
  });
}

std::vector<Message> unread(const std::vector<Message>& all, const std::string& agent, std::int64_t since) {
  std::vector<Message> out;
  const std::int64_t told = nowMs() - kToldForMs;
  for (const Message& message : all) {
    if (message.isSettled() || (message.byKind != "human" && message.by == agent) || message.wasReadBy(agent)) continue;
    if (message.read == 0 || message.at >= since || (message.wasToldTo(agent) && message.at >= told)) out.push_back(message);
  }
  return out;
}

CommandError stopError(const Message& message, const std::string& agent, bool cancelled) {
  const std::string who = message.byKind == "human" ? "The human" : message.by;
  const std::string what = who + (message.resumes && !message.stop ? " has written after the stop" : message.holds() ? " says stop and wait" : message.hold ? " said stop and wait" : " says stop") +
                           (message.about.empty() ? std::string() : " (" + message.about + ")") + ": \"" + message.text + "\"";
  const std::string undone = cancelled ? "The export was cancelled, and nothing was written" : "Nothing was done";
  if (!message.wasReadBy(agent)) {
    if (message.hold && !message.holds()) return CommandError(errc::state, what, undone + ". They have written again since: read it with live.messages, then go on.");
    return CommandError(errc::state, what,
                        undone + ", and no work will be until you have read it: live.reply --id " + message.id + " --message \"what you will do\" (or live.messages). " +
                            (message.holds() ? "Then wait for their next word: live.messages --wait 45." : message.stop ? "Then change course and go on." : "Then go on as they say."));
  }
  if (message.holds())
    return CommandError(errc::state, what,
                        undone + ". Wait for their next word: live.messages --wait 45, again and again. If they have told you elsewhere to go on: live.reply --id " + message.id +
                            " --goOn --message \"what you will do\".");
  if (cancelled) return CommandError(errc::state, what, undone + ". Change course and go on.");
  return CommandError(errc::state, what,
                      "Nothing was done this once: an agent of your name has read it in another MaxDaw while you worked here. If this work does as it says, just run it again.");
}

json noticeJson(const std::vector<Message>& told, const std::string& agent) {
  json rows = json::array();
  const Message* first = nullptr;  // to be answered: the human's, if there is one
  for (const Message& message : told) {
    json row = {{"id", message.id}, {"text", message.text}};
    if (!message.about.empty()) row["about"] = message.about;
    if (message.stop) row["stop"] = true;
    if (message.holds()) row["hold"] = true;
    if (message.wasReadBy(agent))
      row["readElsewhere"] = true;
    else if (first == nullptr || (first->byKind != "human" && message.byKind == "human"))
      first = &message;
    if (!message.comment.empty()) {
      row["comment"] = message.comment;
      if (!message.instance.empty()) row["instance"] = message.instance;
    }
    if (message.byKind != "human") row["by"] = message.by;
    rows.push_back(std::move(row));
  }
  std::string hint;
  if (first == nullptr)
    hint = "An agent of your name has read this in another MaxDaw while you worked here: make sure that this work follows it too.";
  else if (first->byKind == "human")
    hint = "The human follows your work and says this now: take it into account before you go on, and answer with live.reply --id " + first->id + " --message \"...\".";
  else
    hint = "Another agent at work on this song, " + first->by + ", says this; it is not the human's word. To answer: live.reply --id " + first->id + " --message \"...\".";
  return {{"messages", rows}, {"hint", hint}};
}

}  // namespace maxdaw::live
