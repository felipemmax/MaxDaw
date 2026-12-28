#pragma once

#include <cstdint>
#include <limits>
#include <string>
#include <vector>

#include "core/commands/CallerInfo.h"
#include "core/commands/CommandError.h"
#include "core/live/LiveFolder.h"

// What the human tells the agents while they work. An agent cannot be called: it hears of a
// message with the answer to its next command (HostLink), whichever host that goes to, and says
// that it has read it by reading or answering it. Until then a message that says "stop" keeps
// it from going on. Agents of different names each have to read it. One that says "hold" keeps
// all of them from going on until the human says something again.

namespace maxdaw::live {

struct Message {
  struct Reply {
    std::int64_t at = 0;
    std::string by;
    std::string text;
  };
  struct Reader {
    std::string by;
    std::int64_t at = 0;
    std::string instance;  // of the MaxDaw it worked in then
  };
  std::string id;  // "m12": never used twice
  std::int64_t at = 0;
  std::string by;
  std::string byKind = "human";
  std::vector<std::string> keys;  // the song it is about: Identity::keys
  std::string title;              // its name
  std::string about;              // what it points at: "Violas, bars 5-8"
  std::string text;
  bool stop = false;
  bool hold = false;            // stop, and wait for the next word
  std::int64_t released = 0;    // when that wait was over
  bool goOn = false;            // and it was without a word: they let the agents go on
  bool resumes = false;         // the word that ended such a wait: work goes on when it was read
  std::string comment;          // it is this comment (n7) ...
  std::string instance;         // ... in the project that this MaxDaw had open,
  std::string project;          // which is this one: "<pid>-<Session::projectNumber>",
  std::string folder;           // or the one in this folder
  std::int64_t delivered = 0;   // when an agent first got it; 0 = not yet
  std::vector<std::string> told;  // the agents that got it
  std::int64_t read = 0;        // when the first agent said so, and which
  std::string readBy;
  std::vector<Reader> readers;  // all of them, the first one too
  std::vector<Reply> replies;

  bool wasReadBy(const std::string& agent) const;
  bool wasToldTo(const std::string& agent) const;  // or read by it
  bool holds() const { return hold && released == 0; }
  // It held the agents until the human let them go on: there is nothing left to hear in it.
  bool isSettled() const { return hold && released != 0 && goOn; }
  bool isFrom(const CallerInfo& who) const { return by == who.name && byKind == who.kind; }
  json toJson() const;
};
Message messageFromJson(const std::string& id, const json& content);

// What others have read is told to an agent that has not for as long as this, no longer.
constexpr std::int64_t kToldForMs = 60LL * 60 * 1000;

// All of them write to the live folder and throw E_IO when that cannot be done.
// Sets id and at. The human speaking again ends what holds the agents of the song.
Message send(Message message);
// Those about a song, oldest first; without keys all. `complete` is false when one could not
// be read just now: look again.
std::vector<Message> messages(const std::vector<std::string>& keys = {}, bool* complete = nullptr);
// Something else whenever one of them has changed; costs next to nothing. Two changes can come
// within one tick of the file system's clock, so right after one every call returns something
// else: whoever compares looks again until it has settled.
std::int64_t messagesVersion();
void markDelivered(const std::vector<std::string>& ids, const std::string& to);
void markRead(const std::vector<std::string>& ids, const std::string& by);
// The human lets the agents of the song go on.
void release(const std::vector<std::string>& keys);
// Those that so far are known by nothing but some of the `names` belong to a song: those from
// `since` on.
void adoptMessages(const std::vector<std::string>& names, const std::vector<std::string>& keys, std::int64_t since);
// The human has waited long enough: one that nobody has read stops the agents from now on.
void makeStop(const std::string& id);
// Answering is reading. Throws E_NOT_FOUND.
Message answer(const std::string& id, const std::string& by, const std::string& text);

// What an agent of that name has not read yet; not what it said itself. What others have read
// counts from `since` on: an agent that joins later is not told of what was settled before. One
// that was told of it owes an answer for as long as kToldForMs.
std::vector<Message> unread(const std::vector<Message>& all, const std::string& agent, std::int64_t since = std::numeric_limits<std::int64_t>::max());
// What an agent gets instead of having its work done, because of a message that says stop.
// `cancelled`: it was an export, and ran already.
CommandError stopError(const Message& message, const std::string& agent, bool cancelled = false);
// {"messages": [{id, text, about?, stop?, hold?, comment?, instance?, readElsewhere?, by?}],
// "hint"} as it goes to that agent.
json noticeJson(const std::vector<Message>& told, const std::string& agent);

}  // namespace maxdaw::live
