#include <algorithm>
#include <chrono>
#include <iterator>
#include <thread>
#include <utility>

#include <juce_core/juce_core.h>

#include "core/Version.h"
#include "core/commands/CoreCommands.h"
#include "core/commands/Schema.h"
#include "core/live/LiveFolder.h"
#include "core/live/LiveShortcut.h"
#include "core/live/LiveView.h"
#include "core/live/Messages.h"
#include "core/live/Said.h"
#include "core/util/Files.h"
#include "core/util/Text.h"

// live.*: MaxDaw Live, the window in which the human follows the agents at work, listens and
// talks to them (docs/ARCHITECTURE.md section 12). None of them touches the project: they work
// in the live folder, so the CLI runs them itself, without a host (src/cli/Main.cpp), and a
// host runs them while its message thread is busy.

namespace maxdaw {

namespace {

constexpr std::size_t kMaxTextBytes = 4000;
constexpr std::size_t kShownMessages = 20;
constexpr std::int64_t kJustReleasedMs = 60 * 1000;
constexpr auto kPoll = std::chrono::milliseconds(200);

std::string trimmed(const json& params, const char* key) {
  const auto it = params.find(key);
  return it == params.end() ? std::string() : juce::String::fromUTF8(it->get<std::string>().c_str()).trim().toStdString();
}

std::string requireText(const json& params, const char* command) {
  std::string value = trimmed(params, "message");
  if (value.empty()) throw CommandError(errc::invalid, std::string(command) + ": 'message' is empty", "Say it in one or two sentences.");
  if (value.size() > kMaxTextBytes)
    throw CommandError(errc::invalid, std::string(command) + ": 'message' is longer than " + std::to_string(kMaxTextBytes) + " bytes", "Keep it to what matters now.");
  return value;
}

void requireLive() {
  if (!live::enabled()) throw CommandError(errc::state, "MaxDaw Live is off here (MAXDAW_LIVE=off)", "Remove that variable to use the live.* commands.");
}

// The song that is meant. A name can be one that somebody has given it, or the title under which
// the human sees a project that was never given one. `beside`: takes the names of the project that
// is open here when it is not certain that this is the song (live::Said::beside).
live::Identity songOf(const CommandContext& context, const json& params, std::vector<std::string>* beside = nullptr) {
  const std::string name = trimmed(params, "song");
  const live::Identity own = live::identity();
  if (name.empty()) return own;
  const std::string title = files::lowerCase(name);
  live::Identity song = live::identityFromNames(own.instance, name);
  const live::View view = live::LiveReader().read();
  const live::Song* found = view.find(song.keys);
  const bool byName = found != nullptr && !found->hosts.empty();
  if (!byName) {
    found = nullptr;
    for (const live::Song& one : view.songs)
      if (files::lowerCase(one.title) == title && !one.hosts.empty() && (found == nullptr || (one.running() && !found->running()))) found = &one;
  }
  // An agent speaks of what it works on. At a terminal the human may mean any song, and what
  // happens to be open there is not it.
  if (!context.caller().isHuman() || files::lowerCase(own.title) == title) song = live::withSong(own, name);
  if (beside != nullptr && files::lowerCase(own.title) != title) {
    std::copy_if(song.keys.begin(), song.keys.end(), std::back_inserter(*beside), live::isProjectKey);
    std::erase_if(song.keys, live::isProjectKey);
  }
  // A sentence finds the song by its name; what else is known of it need not be said again.
  if (found == nullptr || (beside != nullptr && byName)) return song;
  const bool projects = std::any_of(found->keys.begin(), found->keys.end(), live::isProjectKey);
  for (const std::string& key : found->keys)
    if ((!projects || live::isProjectKey(key)) && std::find(song.keys.begin(), song.keys.end(), key) == song.keys.end()) song.keys.push_back(key);
  return song;
}

schema::Param songParam() {
  return schema::str("song", "Name of the song, when the instance's name does not say it (or set MAXDAW_SONG once)");
}

json unreadIds(const std::vector<std::string>& keys, const CallerInfo& caller) {
  json ids = json::array();
  for (const live::Message& message : live::unread(live::messages(keys), caller.name, live::nowMs() - live::kToldForMs)) ids.push_back(message.id);
  return ids;
}

json liveSay(CommandContext& context, const json& params) {
  requireLive();
  live::Said said;
  const live::Identity song = songOf(context, params, &said.beside);
  said.by = context.caller().name;
  said.keys = song.keys;
  said.instance = song.instance;
  said.title = song.title;
  said.text = trimmed(params, "message");
  said.next = trimmed(params, "next");
  said.step = params.value("step", 0);
  said.of = params.value("of", 0);
  said.part = trimmed(params, "part");
  said.mix = params.value("mix", false);
  const std::string file = trimmed(params, "file");
  if (said.text.size() > kMaxTextBytes || said.next.size() > kMaxTextBytes) throw CommandError(errc::invalid, "live.say: 'message' is too long", "Keep it to one or two sentences.");
  if (said.mix && !said.part.empty()) throw CommandError(errc::invalid, "live.say: a file is either a part or the mix", "Pass --part <name> or --mix.");
  if (!file.empty() && !said.mix && said.part.empty())
    throw CommandError(errc::invalid, "live.say: what is in the file?", "Pass --part \"Violas\" for one finished track, or --mix for the whole song.");
  if (file.empty() && (said.mix || !said.part.empty()))
    throw CommandError(errc::invalid, "live.say: --part and --mix need the audio", "Pass --file <finished audio file>; the human then listens to it.");
  if (said.text.empty() && said.next.empty() && file.empty() && said.step == 0)
    throw CommandError(errc::invalid, "live.say: nothing to say", "Pass --message, --step 3 --of 8, or a --file.");
  said = live::tell(std::move(said), files::fromUtf8(file));
  if (!file.empty()) live::cleanDaily();  // no window and no host may be there to do it
  json result = {{"song", said.title}, {"window", live::viewerRuns()}};
  if (!said.part.empty()) result["part"] = said.part;
  if (said.mix) result["mix"] = true;
  // Nothing else tells an agent that works without a MaxDaw just now.
  if (!context.caller().isHuman())
    if (json waiting = unreadIds(songOf(context, params).heardAs(), context.caller()); !waiting.empty()) result["unread"] = std::move(waiting);
  return result;
}

json liveTell(CommandContext& context, const json& params) {
  requireLive();
  const live::Identity song = songOf(context, params);
  live::Message message;
  message.by = context.caller().name;
  message.byKind = context.caller().kind;
  message.keys = song.keys;
  message.title = song.title;
  message.about = trimmed(params, "about");
  message.text = requireText(params, "live.tell");
  message.hold = params.value("hold", false);
  message.stop = message.hold || params.value("stop", false);
  message = live::send(std::move(message));
  json result = {{"id", message.id}, {"song", message.title}};
  const live::View view = live::LiveReader().read();
  const live::Song* heard = view.find(message.keys);
  if (heard == nullptr || !heard->running()) result["hint"] = "No MaxDaw works on it just now: whoever begins to will hear it. live.status names the songs there are.";
  return result;
}

std::string placeOf(const live::Message& message) {
  std::string place = message.about;
  if (!message.comment.empty()) place += (place.empty() ? "comment " : ", comment ") + message.comment + (message.instance.empty() ? "" : " in the MaxDaw " + message.instance);
  return place;
}

json messageJson(const live::Message& message) {
  json row = {{"id", message.id}, {"text", message.text}};
  if (message.byKind != "human") row["by"] = message.by;  // as in the notice
  if (!message.about.empty()) row["about"] = message.about;
  if (message.stop) row["stop"] = true;
  if (message.holds()) row["hold"] = true;
  if (!message.comment.empty()) row["comment"] = message.comment;
  if (!message.instance.empty()) row["instance"] = message.instance;
  for (const auto& reply : message.replies) row["replies"].push_back({{"by", reply.by}, {"text", reply.text}});
  return row;
}

json liveMessages(CommandContext& context, const json& params) {
  requireLive();
  const std::vector<std::string> keys = songOf(context, params).heardAs();
  const std::string& name = context.caller().name;
  const auto held = [](const std::vector<live::Message>& all) { return std::any_of(all.begin(), all.end(), [](const live::Message& message) { return message.holds(); }); };
  // Until there is something new, or the work may go on again.
  const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(static_cast<long long>(params.at("wait").get<double>() * 1000));
  std::vector<live::Message> all = live::messages(keys);
  const bool wasHeld = held(all);
  // Whoever has been told to wait may come here only after the wait was over.
  const auto justReleased = [&] {
    return !held(all) && std::any_of(all.begin(), all.end(), [](const live::Message& message) { return message.released > live::nowMs() - kJustReleasedMs; });
  };
  std::vector<live::Message> found = live::unread(all, name, live::nowMs() - live::kToldForMs);
  for (std::int64_t version = 0; found.empty() && held(all) == wasHeld && !justReleased() && std::chrono::steady_clock::now() < until && context.isWanted() &&
                                 !context.session().commentFeed().isShutdown();) {
    std::this_thread::sleep_for(kPoll);
    const std::int64_t now = live::messagesVersion();
    if (now == version) continue;
    version = now;
    all = live::messages(keys);
    found = live::unread(all, name, live::nowMs() - live::kToldForMs);
  }
  const bool nothingNew = found.empty();
  if (params.at("all").get<bool>()) {
    found = all;
    if (found.size() > kShownMessages) found.erase(found.begin(), found.end() - static_cast<std::ptrdiff_t>(kShownMessages));
  } else if (found.size() > kShownMessages) {
    found.resize(kShownMessages);  // the others the next time
  }
  json rows = json::array();
  std::string text;
  for (const live::Message& message : found) {
    rows.push_back(messageJson(message));
    const std::string place = placeOf(message);
    text += message.id + (message.stop ? " STOP" : "") + (message.byKind == "human" ? "" : " from " + message.by) + (place.empty() ? "" : " (" + place + ")") + ": " + message.text + "\n";
    for (const auto& reply : message.replies) text += "  " + reply.by + ": " + reply.text + "\n";
  }
  if (!context.caller().isHuman() && context.isWanted()) {
    std::vector<std::string> ids;
    for (const live::Message& message : found) ids.push_back(message.id);
    try {
      live::markRead(ids, name);
    } catch (const CommandError&) {
      // They come again: better twice than not at all.
    }
  }
  json result = {{"messages", rows}};
  if (held(all)) {
    result["hold"] = true;
    text += "The human says wait: no work until their next word (live.messages --wait 45).\n";
  } else if (nothingNew && justReleased()) {
    result["hold"] = false;
    text += "The human lets the work go on: nothing holds it any more.\n";
  }
  result["text"] = text.empty() ? "No message.\n" : text;
  return result;
}

json liveReply(CommandContext& context, const json& params) {
  requireLive();
  const std::string text = requireText(params, "live.reply");
  std::string id = trimmed(params, "id");
  const CallerInfo& caller = context.caller();
  if (id.empty()) {
    const std::vector<live::Message> all = live::messages(songOf(context, params).heardAs());
    // The last one of somebody else that this agent knows of: another may have come meanwhile.
    std::string newest;
    for (auto message = all.rbegin(); message != all.rend() && id.empty(); ++message) {
      if (message->isFrom(caller)) continue;
      if (newest.empty()) newest = message->id;
      if (caller.isHuman() || message->wasToldTo(caller.name)) id = message->id;
    }
    if (newest.empty()) throw CommandError(errc::notFound, "There is no message to reply to", "To tell the human something, use live.say --message \"...\".");
    if (id.empty()) throw CommandError(errc::notFound, "You have not been told a message yet", "live.messages shows what there is; then live.reply --id " + newest + ".");
  }
  const live::Message answered = live::answer(id, caller.name, text);
  if (params.value("goOn", false)) live::release(answered.keys);
  json result = {{"id", answered.id}};
  if (!caller.isHuman())
    if (json waiting = unreadIds(answered.keys, caller); !waiting.empty()) result["unread"] = std::move(waiting);
  return result;
}

json liveStatus(CommandContext&, const json&) {
  live::LiveReader reader;
  return live::viewJson(reader.read());
}

// The window of 0.4.0 can still be open, and knows nothing of single instruments: it would play all
// of them, and the caller believe that it does not.
void requireWindowWithLines(const char* param) {
  if (live::viewerVersion() == "0.4.0")
    throw CommandError(errc::state, std::string("The window that is open is that of MaxDaw 0.4.0, which has no ") + param,
                       std::string("Once the human has closed it, live.show opens the one of ") + kVersion + ".");
}

json liveShow(CommandContext& context, const json&) {
  requireLive();
  const std::string version = live::viewerVersion();
  const bool started = live::showWindow(context.caller().isHuman());
  json result = {{"started", started}};
  // It keeps its place until the human closes it.
  if (!started && version != kVersion)
    result["note"] = "The window that is open is that of MaxDaw " + version + ". To see the one of " + kVersion + ", close it and open MaxDaw Live again.";
  return result;
}

json liveShortcut(CommandContext&, const json& params) {
  requireLive();
  const std::filesystem::path file = live::shortcutFile();
  if (file.empty())
    throw CommandError(errc::state, "The icon opens the MaxDaw Live of the user, and MAXDAW_LIVE_DIR says to use another one",
                       "Try again without MAXDAW_LIVE_DIR, or open this one with live.show.");
  if (params.at("remove").get<bool>()) return {{"removed", live::removeShortcut(file)}};
  live::installOpener();
  live::writeShortcut(file, live::openerFile());
  return {{"file", files::toUtf8(file)}};
}

json liveSet(CommandContext&, const json& params) {
  requireLive();
  if (params.value("withSong", false)) requireWindowWithLines("--withSong");
  live::Settings known;  // of the opposite, so that what is said here is written in any case
  if (params.contains("withSong")) known.withSong = !params.at("withSong").get<bool>();
  live::changeSettings([&](live::Settings& settings) {
    settings.sound = params.value("sound", settings.sound);
    settings.withSong = params.value("withSong", settings.withSong);
    settings.volume = params.value("volume", settings.volume);
    settings.automatic = params.value("automatic", settings.automatic);
    settings.onTop = params.value("onTop", settings.onTop);
  }, known);
  const live::Settings now = live::settings();
  return {{"sound", now.sound}, {"withSong", now.withSong}, {"volume", now.volume}, {"automatic", now.automatic}, {"onTop", now.onTop}};
}

json liveListen(CommandContext& context, const json& params) {
  requireLive();
  if (params.at("stop").get<bool>()) {
    live::request({{"do", "stop"}});
    return {{"stopped", true}};
  }
  json request = {{"do", "listen"}, {"what", params.at("what")}, {"keys", songOf(context, params).keys}};
  for (const char* which : {"only", "without"})
    if (const auto names = params.find(which); names != params.end() && !names->empty()) request[which] = *names;
  if (request.contains("only") && request.contains("without"))
    throw CommandError(errc::invalid, "live.listen: either some instruments only, or all without some", "Pass --only or --without.");
  if ((request.contains("only") || request.contains("without")) && request.at("what") == "recording")
    throw CommandError(errc::invalid, "live.listen: a recording is heard as it is, without choosing instruments", "Leave out --what, or --only and --without.");
  for (const char* which : {"only", "without"})
    if (request.contains(which)) requireWindowWithLines(which == std::string("only") ? "--only" : "--without");
  live::request(request);
  live::startWindow(/*automatic=*/!context.caller().isHuman());
  return {{"asked", params.at("what")}};
}

CommandSpec worker(const char* name, const char* summary) {
  CommandSpec spec;
  spec.name = name;
  spec.summary = summary;
  spec.thread = CommandThread::Worker;
  return spec;
}

}  // namespace

void registerLiveCommands(CommandRegistry& registry) {
  {
    CommandSpec spec = worker("live.say", "Tell the human who follows you what you do, or hand over a part or mix");
    spec.details =
        "Shown at once in MaxDaw Live, the window in which the human follows the agents. MaxDaw tells them by itself of "
        "edits and recordings; say what it cannot know. The window has one place for your thought, for the whole song: "
        "message is what you do now and why (\"I record the violas softer, so that the oboe comes through\"), next what comes "
        "then, step and of how far you are. Say so too when you write or put recordings together outside MaxDaw. Hand over every finished part (part + file) and every mix (mix + file): the "
        "human's 'Hear the song' plays the newest mix, else all the parts together, each from the start of the song. The file "
        "is copied, so you may change or delete yours. Works without a host, and never starts one. `unread` in the result: "
        "messages of the human that you have not read (live.messages).";
    spec.params = schema::object({
        schema::str("message", "What you do now and why: one or two sentences, in the human's language"),
        schema::str("next", "What you will do after that, in a few words"),
        schema::integer("step", "Number of the step you begin").min(1),
        schema::integer("of", "How many steps there are").min(1),
        schema::str("part", "The file is this finished part, from the start of the song: name it like its track. Given again it replaces the one before"),
        schema::boolean("mix", "The file is a mix of the whole song").def(false),
        schema::path("file", "Finished audio file (wav, flac, mp3, ...)"),
        songParam(),
    });
    spec.examples = {"maxdaw live.say --message \"Vou gravar as cordas mais suaves, para o oboé aparecer\" --next \"os metais\" --step 3 --of 8",
                     "maxdaw live.say --song Samuel --part Violas --file D:/take/violas.wav",
                     "maxdaw live.say --song Samuel --mix --file D:/take/mix.wav"};
    registry.add(std::move(spec), liveSay);
  }
  {
    CommandSpec spec = worker("live.messages", "What the human told you while you work; reading marks it as read");
    spec.details =
        "The human can write to you at any moment. You get it with the result of your next command (CLI: a line "
        "{\"human\": ...} on stderr; MCP: a second text), again now and then until you have read it here or answered it with "
        "live.reply. One with stop=true ends the recording that runs, and every edit, render and analysis is E_STATE until "
        "then. One with hold=true wants you to wait: work stays E_STATE until the human writes again; wait for it here with "
        "wait=45, again and again (MCP clients often give up on a call after 60 s). Between commands, while you write or "
        "calculate, ask here: it works without a host. At most 20 at a time, the oldest first. One with a comment (n7) is "
        "that comment in the project of the MaxDaw it names as instance. With `by` it is from another agent, not the human.";
    spec.params = schema::object({
        schema::boolean("all", "Also those read already (the last 20)").def(false),
        schema::num("wait", "When there is none, wait up to so many seconds for one").min(0).max(600).def(0),
        songParam(),
    });
    spec.examples = {"maxdaw live.messages", "maxdaw live.messages --wait 45", "maxdaw live.messages --song Samuel --all --text"};
    registry.add(std::move(spec), liveMessages);
  }
  {
    CommandSpec spec = worker("live.reply", "Answer a message of the human: what you will do about it");
    spec.params = schema::object({
        schema::str("message", "One or two sentences, in the human's language").required(),
        schema::str("id", "Message id (m12); without it the last one you were told or have read"),
        schema::boolean("goOn", "The human had you wait (hold) and has told you elsewhere, in the chat, to go on").def(false),
        songParam(),
    });
    spec.examples = {"maxdaw live.reply --id m12 --message \"Certo: violinos mais suaves, regravo a partir do compasso 5\""};
    registry.add(std::move(spec), liveReply);
  }
  {
    CommandSpec spec = worker("live.tell", "Write to the agents at work, as the message box of MaxDaw Live does");
    spec.details =
        "They get it with their next command (live.messages). With stop they cannot go on before they have read it; with "
        "hold not before the human has written again, whatever that is (\"Pode continuar\").";
    spec.params = schema::object({
        schema::str("message", "What they should know or do").required(),
        schema::str("about", "What it points at: \"Violas, bars 5-8\""),
        schema::boolean("stop", "End the recording that runs, and refuse work until the message is read").def(false),
        schema::boolean("hold", "Stop, and refuse work until the human's next message").def(false),
        songParam(),
    });
    spec.examples = {"maxdaw --as human live.tell --song Samuel --message \"Os violinos estão agressivos demais\" --stop"};
    registry.add(std::move(spec), liveTell);
  }
  {
    CommandSpec spec = worker("live.status", "What the agents of this computer are doing, song by song");
    spec.params = schema::none();
    spec.examples = {"maxdaw live.status --text"};
    registry.add(std::move(spec), liveStatus);
  }
  {
    CommandSpec spec = worker("live.show", "Open MaxDaw Live, the window that shows the agents at work");
    spec.details =
        "It comes up by itself when an agent begins to work without a MaxDaw window on screen (live.set --automatic false: "
        "not any more). When the human has closed it, it stays closed for 12 hours or until this. `note`: the window that is "
        "open is that of another version of MaxDaw, and stays until the human closes it.";
    spec.params = schema::none();
    spec.examples = {"maxdaw live"};
    registry.add(std::move(spec), liveShow);
  }
  {
    CommandSpec spec = worker("live.shortcut", "Put an icon on the desktop with which the human opens MaxDaw Live");
    spec.details =
        "While agents work without a window there may be no MaxDaw on the screen to open MaxDaw Live from; a double-click "
        "on the icon does it at any time, and it can be pinned to the taskbar. It is the human's desktop: do it when they "
        "ask for it, or for a way to open the window. Windows only.";
    spec.params = schema::object({
        schema::boolean("remove", "Take the icon away again").def(false),
    });
    spec.examples = {"maxdaw live.shortcut"};
    registry.add(std::move(spec), liveShortcut);
  }
  {
    CommandSpec spec = worker("live.listen", "Play the song as it is now in MaxDaw Live, without touching any host");
    spec.details =
        "what=song: the newest mix, else all finished parts together, else the audio tracks of the song, else the last "
        "recording; but when a running host has "
        "the whole song open with built-in sounds only, and there is no mix or the song has changed since, what is there "
        "now. recording: the last recording. now: a copy of the open project is rendered by a MaxDaw of its own, then "
        "played. only and without name instruments as the window's lines do, and what is heard then are the parts, not the "
        "mix; without either all are heard. For the human: do it when they ask for it. While they write to the agents of "
        "another song it is offered.";
    spec.params = schema::object({
        schema::str("what", "What to play").oneOf({"song", "recording", "now"}).def("song"),
        schema::array("only", "Only these instruments of it (solo)").items({{"type", "string"}}),
        schema::array("without", "All but these instruments (mute)").items({{"type", "string"}}),
        schema::boolean("stop", "Stop playing").def(false),
        songParam(),
    });
    spec.examples = {"maxdaw live.listen", "maxdaw live.listen --only Violas --only \"Oboé\"", "maxdaw live.listen --stop"};
    registry.add(std::move(spec), liveListen);
  }
  {
    CommandSpec spec = worker("live.set", "Settings of MaxDaw Live: hearing the recordings, volume, automatic");
    spec.params = schema::object({
        schema::boolean("sound", "Live: play every recording of the agents while it is made"),
        schema::boolean("withSong", "And with it the parts of the song that there are already"),
        schema::num("volume", "0 to 1").min(0).max(1),
        schema::boolean("automatic", "The window comes up when an agent begins to work"),
        schema::boolean("onTop", "Keep the window above the others"),
    });
    spec.examples = {"maxdaw live.set --sound false", "maxdaw live.set --automatic false"};
    registry.add(std::move(spec), liveSet);
  }
}

}  // namespace maxdaw
