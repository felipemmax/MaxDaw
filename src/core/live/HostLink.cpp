#include "core/live/HostLink.h"

#include <algorithm>
#include <chrono>
#include <limits>
#include <optional>
#include <system_error>
#include <utility>

#include "core/Version.h"
#include "core/live/ActivityWords.h"
#include "core/live/Language.h"
#include "core/live/Said.h"
#include "core/model/ProjectJson.h"
#include "core/rpc/InstanceDiscovery.h"
#include "core/rpc/Protocol.h"
#include "core/util/AppPaths.h"
#include "core/util/Files.h"

namespace maxdaw::live {

namespace {

constexpr std::int64_t kLookForMediaEveryMs = 30000;  // its drive can come back
constexpr int kLookMs = 500;
constexpr auto kTick = std::chrono::milliseconds(250);       // with somebody watching
constexpr auto kIdleTick = std::chrono::milliseconds(1000);  // without
constexpr std::int64_t kProjectEveryMs = 1000;
constexpr std::int64_t kWindowAfterMs = 1500;                // the agent may be about to show its own
constexpr std::int64_t kStaysClosedMs = 12LL * 60 * 60 * 1000;
constexpr std::int64_t kTellAgainMs = 30000;
constexpr std::size_t kPublishedEvents = 80;
constexpr std::size_t kBefore = 20;
constexpr std::int64_t kBreakMs = 60000;             // an agent that is silent for longer may have finished here
constexpr std::int64_t kRecentMs = 10 * 60 * 1000;
constexpr std::int64_t kOthersEveryMs = 3000;
constexpr std::int64_t kSaidBeforeMs = 15 * 60 * 1000;  // before there was a host for it
constexpr std::int64_t kAdoptForMs = 60000;
constexpr std::int64_t kAdoptEveryMs = 2000;
constexpr std::int64_t kNoVersion = std::numeric_limits<std::int64_t>::min();

// What a host works on: its one instrument by the name that has in the project, for scripts call
// their hosts after shorthands, else the part that the host's own name says.
std::string workedOn(const Project* project, const Identity& who) {
  if (who.part.empty()) return {};
  if (project != nullptr && project->tracks.size() == 1 && saysSomething(project->tracks.front().name)) return project->tracks.front().name;
  return who.part;
}

bool showsComments(const std::string& method) { return method == "comment.get" || method == "comment.list" || method == "comment.wait"; }
bool answersComment(const std::string& method) { return method == "comment.reply" || method == "comment.resolve"; }

// Whether these words of the human's stand in a comment, as a whole: "no" is in "piano" too.
bool says(const json& comment, const std::string& text) {
  if (!comment.is_structured()) return false;
  for (const char* key : {"text", "answer", "resolution"})
    if (comment.is_object() && valueOr(comment, key, std::string()) == text) return true;
  return std::any_of(comment.begin(), comment.end(), [&](const json& part) { return says(part, text); });
}

// Whether they do so in what a result says about the comment `id`.
bool shows(const json& result, const std::string& id, const std::string& text) {
  if (!result.is_structured()) return false;
  if (result.is_object() && valueOr(result, "id", std::string()) == id && says(result, text)) return true;
  return std::any_of(result.begin(), result.end(), [&](const json& part) { return shows(part, id, text); });
}

}  // namespace

HostLink::HostLink(Session& session, const CommandRegistry& registry, RenderService* renderer, std::string instance, Hooks hooks)
    : session_(session),
      registry_(registry),
      renderer_(renderer),
      hooks_(std::move(hooks)),
      named_(identityFromNames(instance, environmentVariable("MAXDAW_SONG"))),
      identity_(named_) {
  setIdentity(named_);
  if (!enabled()) {
    shutDown_ = true;
    return;
  }
  session_.addListener(this);
  if (renderer_ != nullptr) renderer_->setMonitor(&recordings_);
  look();
  timer_.startTimer(kLookMs);
  thread_ = std::thread([this] { loop(); });
}

HostLink::~HostLink() { shutDown(); }

void HostLink::shutDown() {
  if (shutDown_) return;
  shutDown_ = true;
  timer_.stopTimer();
  try {
    look();  // what was done in the last half second
  } catch (const std::exception&) {
    // What was seen before is told.
  }
  session_.removeListener(this);
  {
    const std::lock_guard<std::mutex> lock(mutex_);
    ending_ = true;
  }
  wake_.notify_all();
  thread_.join();
  if (renderer_ != nullptr) renderer_->setMonitor(nullptr);
  recordings_.flush();
  if (!working_) return;
  try {
    publish(true);
  } catch (const std::exception&) {
    // The window sees that the process is gone.
  }
}

// --- what the agents do ------------------------------------------------------------------

void HostLink::projectChanged(const ChangeSet& changes, const Project& before) {
  const CallerInfo by = hooks_.editor();
  log_.projectTouched();
  if (changes.reset) look();  // whose project it is decides what belongs to it
  if (auto event = describeEdit(before, session_.project(), changes)) {
    event->by = by.name;
    event->byKind = by.kind;
    log_.add(std::move(*event));
  }
  if (!by.isHuman()) {
    if (!changes.reset && wanted_ == 0) wanted_ = nowMs();
    return;
  }
  // What the human writes in the window of this host is for the agents too, at once.
  if (!changes.comments || !working_) return;
  for (const Comment& comment : session_.project().comments) {
    const Comment* old = before.findComment(comment.id);
    if (changes.reset) continue;
    // A note to themselves is not for the agents; their answer to a question is, and what they
    // say about something that the agent takes for done.
    const bool fresh = old == nullptr && comment.isOpen() && comment.authorKind == "human" && comment.assignee != "human";
    const bool answered = old != nullptr && comment.replies.size() > old->replies.size() && comment.replies.back().authorKind == "human";
    if (!fresh && !answered) continue;
    Message message;
    message.by = by.name;
    message.text = fresh ? comment.text : comment.replies.back().text;
    message.about = comment.label;
    message.comment = comment.id;
    {
      const std::lock_guard<std::mutex> lock(mutex_);
      message.keys = identity_.keys;
      message.title = identity_.title;
      message.instance = identity_.instance;
      message.project = projectMark();
      message.folder = folderKey(seen_.directory);
    }
    try {
      send(std::move(message));
    } catch (const std::exception&) {
      // It is in the project all the same, where comment.list finds it.
    }
  }
}

void HostLink::look() {
  Seen now;
  now.revision = log_.revision();
  now.directory = session_.directory();
  now.number = session_.projectNumber();
  now.window = hooks_.windowVisible();
  now.sound = hooks_.hasSound();
  const std::string name = session_.project().name;
  bool copy = false;
  now.mediaRoot = session_.mediaRoot();
  bool media = nowMs() - mediaLookedAt_ >= kLookForMediaEveryMs;
  {
    const std::lock_guard<std::mutex> lock(mutex_);
    copy = seen_.project == nullptr || seen_.revision != now.revision;
    media = media || copy || now.number != seen_.number || now.directory != seen_.directory || now.mediaRoot != seen_.mediaRoot;
    now.media = seen_.media;
  }
  if (copy) now.project = std::make_shared<const Project>(session_.project());
  // Only of one that has audio, for asking for the folder makes one; and not every time, for it can
  // be on a drive that sleeps or is not there.
  if (media) {
    mediaLookedAt_ = nowMs();
    const auto& tracks = session_.project().tracks;
    const auto isAudio = [](const Clip& clip) { return clip.type == ClipType::Audio; };
    const bool audio = std::any_of(tracks.begin(), tracks.end(), [&](const Track& track) { return std::any_of(track.clips.begin(), track.clips.end(), isAudio); });
    now.media = audio ? session_.mediaDirectory() : std::filesystem::path();
  }
  const std::lock_guard<std::mutex> lock(mutex_);
  if (!copy) now.project = seen_.project;
  // A project that gets a folder is still the one it was before; one that is saved to another
  // folder is a new one, made from a template maybe.
  const bool same = now.number == seen_.number;
  const bool savedAs = same && !seen_.directory.empty() && folderKey(now.directory) != folderKey(seen_.directory);
  if (savedAs) ++savedAs_;
  Identity base = named_;
  if (base.song.empty() && base.part.empty()) {
    // "default" says nothing about the music: each project opened there is a song of its own.
    base.keys.front() += "@" + std::to_string(currentProcessId()) + "-" + std::to_string(now.number) + (savedAs_ > 0 ? "." + std::to_string(savedAs_) : std::string());
    if (name.size() >= 3) base.title = name;
  }
  Identity who = identityOfProject(std::move(base), now.directory, name);
  const bool another = (!same || savedAs) && !who.shares(identity_.keys);
  // What was said to an agent before it saved its project elsewhere is still said to it.
  if (another && !same)
    for (auto& agent : agents_) agent.second.began = 0;
  if (another) {
    if (const ActivityLog::Span music = log_.turn(); music.from != 0) before_.push_back({{"keys", identity_.keys}, {"title", identity_.title}, {"worked", {music.from, music.to}}});
    if (before_.size() > kBefore) before_.erase(before_.begin());
  }
  if (same) {
    const std::vector<std::string> names = who.heardAs();
    std::vector<std::string>& lost = who.awaited;
    lost = identity_.heardAs();
    std::erase_if(lost, [&](const std::string& key) { return std::find(names.begin(), names.end(), key) != names.end(); });
    // What was said of it under a name that says nothing of it comes along: adoptEarlierWords().
    renamed_ = renamed_ || std::any_of(identity_.keys.begin(), identity_.keys.end(), [&](const std::string& key) { return !isProjectKey(key) && std::find(lost.begin(), lost.end(), key) != lost.end(); });
    std::erase_if(lost, [&](const std::string& key) { return !isAwaitedAs(key, names); });
  }
  seen_ = std::move(now);
  if (who.keys == identity_.keys && who.awaited == identity_.awaited && who.title == identity_.title && who.part == identity_.part) return;
  if (who.keys != identity_.keys) remembered_.clear();
  identity_ = who;
  setIdentity(std::move(who));
  soon_ = true;
  wake_.notify_all();
}

// Something that the human has said about the song as `key`, a name that it has lost, still waits
// for the agents here: they must not escape it by saving their project.
bool HostLink::isAwaitedAs(const std::string& key, const std::vector<std::string>& others) const {
  const std::int64_t recent = nowMs() - kRecentMs;
  return std::any_of(messages_.begin(), messages_.end(), [&](const Message& message) {
    if (std::find(message.keys.begin(), message.keys.end(), key) == message.keys.end() || Identity{{}, {}, others, {}, {}}.shares(message.keys)) return false;
    if (message.holds()) return true;
    return message.byKind == "human" && message.at > recent && !message.isSettled() &&
           std::any_of(agents_.begin(), agents_.end(), [&](const auto& agent) { return agent.second.began != 0 && !message.wasReadBy(agent.first); });
  });
}

bool HostLink::isWork(const std::string& method) const {
  if (method == "host.quit") return false;  // how an agent gives up must stay open to it
  if (method == "batch" || method == "render" || method == "analyze") return true;
  const CommandSpec* spec = registry_.find(method);
  return spec != nullptr && (spec->mutates || spec->lockedByExport);
}

void HostLink::agentWorks() {
  if (working_.exchange(true)) return;
  {
    const std::lock_guard<std::mutex> lock(mutex_);
    soon_ = true;
  }
  wake_.notify_all();
}

json HostLink::run(const std::string& method, const json& params, const RpcServer::Handler& handler) {
  if (!enabled()) return handler(method, params);
  const CallerInfo caller = currentRpcCaller();
  const bool agent = !caller.isHuman();
  const bool work = isWork(method);
  const bool waits = method == "comment.wait";
  if (agent && (work || waits)) agentWorks();
  // Whoever cancels an export does so beside another command, and may not look at more. The
  // clients ask for help by themselves before a command: it is the command that is told.
  const bool listens = agent && working_ && method != "render.cancel" && method != "help";
  json hurried;
  if (listens) {
    remember(caller.name);
    readMessages();
    if (work) {
      requireNoStop(caller.name);
      const std::lock_guard<std::mutex> lock(mutex_);
      worksNow(caller.name);
    }
    // After it the messages are those of another song.
    if (method == "project.new" || method == "project.open") tellAgent(caller);
    if (waits) {
      const std::lock_guard<std::mutex> lock(mutex_);
      const std::vector<Message> news = newsFor(caller.name);
      const auto known = agents_.find(caller.name);
      if (std::any_of(news.begin(), news.end(), [&](const Message& message) { return known == agents_.end() || known->second.told.count(message.id) == 0; })) {
        // There is something to hear already.
        hurried = params;
        hurried["timeoutSec"] = 0;
      }
    }
  }
  const bool exports = agent && method == "render";
  const std::int64_t askedAt = nowMs();
  if (exports) {
    if (wanted_ == 0) wanted_ = askedAt;
    const std::lock_guard<std::mutex> lock(mutex_);
    agents_[caller.name].exportsSince.insert(askedAt);
  }

  std::uint64_t id = 0;
  if (const std::string text = work || method == "project.save" || method == "version.save" ? workText(method, params) : std::string(); !text.empty())
    id = log_.begin(method, text, caller);
  const juce::ScopeGuard over{[&] {
    if (id != 0) log_.end(id);
    if (!agent || !work) return;
    const std::lock_guard<std::mutex> lock(mutex_);
    worksNow(caller.name);
    if (!exports) return;
    std::multiset<std::int64_t>& since = agents_[caller.name].exportsSince;
    since.erase(since.find(askedAt));
  }};
  json result;
  try {
    result = handler(method, hurried.is_null() ? params : hurried);
  } catch (const CommandError& error) {
    if (!listens) throw;
    // A cancelled export is the human's stop, and says so.
    readMessages();
    if (error.code == errc::cancelled) requireNoStop(caller.name, /*cancelled=*/true);
    tellAgent(caller);
    throw;
  }
  if (method.rfind("plugin.", 0) == 0 && work) log_.projectTouched();
  if (tellsOfResult(method)) logResult(method, params, result, caller);
  if (listens) {
    readMessages();
    tellAgent(caller, method, result);
  }
  return result;
}

void HostLink::logResult(const std::string& method, const json& params, const json& result, const CallerInfo& caller) {
  // Without the message thread, unless it is about something that has just been made.
  std::shared_ptr<const Project> project;
  {
    const std::lock_guard<std::mutex> lock(mutex_);
    project = seen_.project;
  }
  try {
    const std::string slot = valueOr(result, "slot", std::string());
    const std::string track = method == "analyze" ? valueOr(params, "track", std::string()) : std::string();
    if (project == nullptr || (!slot.empty() && !project->findSlot(slot)) || (!track.empty() && project->findTrack(track) == nullptr)) project = session_.snapshotOnMainThread();
    json known = result;
    const auto about = method == "render" ? recordings_.lastTo(valueOr(result, "file", std::string())) : std::nullopt;
    if (about) known["silent"] = about->silent;  // without analysis the result does not say it
    if (auto event = describeResult(method, params, known, *project)) {
      event->by = caller.name;
      event->byKind = caller.kind;
      if (about) {
        event->what = about->what;
        event->mix = about->mix;
        event->alone = about->alone;
      }
      log_.add(std::move(*event));
    }
  } catch (const std::exception&) {
    // The host is ending; the command was done all the same.
  }
}

// --- what the human says -----------------------------------------------------------------

void HostLink::readMessages() {
  const std::lock_guard<std::mutex> one(reading_);
  const std::int64_t version = messagesVersion();
  std::vector<std::string> keys;
  {
    const std::lock_guard<std::mutex> lock(mutex_);
    keys = identity_.heardAs();
    if (version == messagesVersion_ && keys == messagesKeys_) return;
  }
  bool complete = true;
  std::vector<Message> now = messages(keys, &complete);
  bool spoken = false;
  {
    const std::lock_guard<std::mutex> lock(mutex_);
    // Also one that another agent has read already: each of them reads for itself.
    const std::int64_t recent = nowMs() - kRecentMs;
    for (const Message& message : now)
      spoken = spoken || (message.byKind == "human" && (message.read == 0 || message.at > recent) &&
                          std::none_of(messages_.begin(), messages_.end(), [&](const Message& known) { return known.id == message.id; }));
    messages_ = std::move(now);
    messagesVersion_ = complete ? version : kNoVersion;
    messagesKeys_ = std::move(keys);
  }
  // An agent that waits for a comment waits for the human, wherever they write.
  if (spoken) session_.commentFeed().interrupt();
}

// The work on a song goes from host to host. Whoever has worked on it in another one within the
// last hour has not just joined, and hears what was said meanwhile.
void HostLink::remember(const std::string& name) {
  std::vector<std::string> keys;
  {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (!remembered_.insert(name).second) return;
    keys = identity_.keys;
  }
  std::int64_t began = 0;
  for (const auto& file : jsonFiles(directory() / "hosts")) {
    if (nowMs() - modifiedMs(file) > kToldForMs) continue;
    const json host = readObject(file);
    if (valueOr(host, "pid", 0LL) == currentProcessId() || !Identity{{}, {}, keys, {}, {}}.shares(valueOr(host, "keys", std::vector<std::string>()))) continue;
    const std::int64_t then = valueOr(valueOr(host, "agents", json::object()), name.c_str(), std::int64_t{0});
    if (then != 0 && (began == 0 || then < began)) began = then;
  }
  if (began == 0) return;
  const std::lock_guard<std::mutex> lock(mutex_);
  Agent& agent = agents_[name];
  if (agent.began == 0 || began < agent.began) agent.began = began;
}

void HostLink::worksNow(const std::string& name) {
  Agent& agent = agents_[name];
  const std::int64_t now = nowMs();
  if (agent.began == 0) agent.began = now;
  if (now - agent.to > kBreakMs) agent.from = now;
  agent.to = now;
}

void HostLink::findMissed(const std::string& name, bool rendering) {
  std::set<std::string> fresh;
  {
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto found = agents_.find(name);
    if (found == agents_.end()) return;
    Agent& agent = found->second;
    const std::int64_t now = nowMs();
    const std::int64_t until = rendering ? now : agent.to + kBreakMs;
    for (const Message& message : messages_)
      if (message.byKind == "human" && message.wasReadBy(name) && agent.told.count(message.id) == 0 && agent.refused.count(message.id) == 0 && agent.missed.count(message.id) == 0 &&
          now - message.at < kRecentMs && message.at >= agent.from && message.at <= until) {
        const bool here = std::any_of(message.readers.begin(), message.readers.end(), [&](const Message::Reader& reader) { return reader.by == name && reader.instance == identity_.instance; });
        (here ? agent.told : fresh).insert(message.id);
      }
  }
  if (fresh.empty()) return;
  // Alone, it was this agent that read it.
  const bool elsewhere = othersWork();
  const std::lock_guard<std::mutex> lock(mutex_);
  Agent& agent = agents_[name];
  (elsewhere ? agent.missed : agent.told).insert(fresh.begin(), fresh.end());
}

std::vector<Message> HostLink::newsFor(const std::string& name) const {
  const auto found = agents_.find(name);
  const std::int64_t now = nowMs();
  // One that has not worked here yet comes to a song where much is settled.
  const std::int64_t began = found == agents_.end() || found->second.began == 0 ? now : found->second.began;
  std::vector<Message> news = unread(messages_, name, std::clamp(began, now - kToldForMs, now - kRecentMs));
  if (found != agents_.end())
    for (const Message& message : messages_)
      if (found->second.missed.count(message.id) != 0 && found->second.told.count(message.id) == 0 && !message.isSettled()) news.push_back(message);
  return news;
}

std::optional<Message> HostLink::stopFor(const std::string& name) const {
  for (const Message& message : newsFor(name))
    if (message.stop || message.resumes) return message;
  for (const Message& message : messages_)
    if (message.holds() && !(message.byKind != "human" && message.by == name)) return message;
  return std::nullopt;
}

std::optional<Message> HostLink::stopForExport(const std::string& name) const {
  const auto found = agents_.find(name);
  if (found == agents_.end() || found->second.exportsSince.empty()) return std::nullopt;
  const std::int64_t since = *found->second.exportsSince.begin();
  for (const Message& message : messages_)
    if (message.stop && !message.isSettled() && message.at > since && !(message.byKind != "human" && message.by == name)) return message;
  return std::nullopt;
}

bool HostLink::someoneElseWorksOn(const std::vector<std::string>& keys) {
  for (const auto& file : jsonFiles(directory() / "hosts")) {
    if (nowMs() - modifiedMs(file) > kRecentMs) continue;
    const json host = readObject(file);
    const auto pid = valueOr(host, "pid", 0LL);
    if (pid != 0 && pid != currentProcessId() && Identity{{}, {}, keys, {}, {}}.shares(valueOr(host, "keys", std::vector<std::string>()))) return true;
  }
  return false;
}

bool HostLink::othersWork() {
  std::vector<std::string> keys;
  {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (nowMs() - othersLookedAt_ < kOthersEveryMs) return othersWork_;
    keys = identity_.keys;
  }
  const bool found = someoneElseWorksOn(keys);
  const std::lock_guard<std::mutex> lock(mutex_);
  othersWork_ = found;
  othersLookedAt_ = nowMs();
  return found;
}

void HostLink::requireNoStop(const std::string& agent, bool cancelled) {
  findMissed(agent);
  std::optional<Message> stop;
  {
    const std::lock_guard<std::mutex> lock(mutex_);
    stop = stopFor(agent);
    if (cancelled) {
      Agent& one = agents_[agent];
      if (!stop) stop = one.cancelledFor;
      one.cancelledFor.reset();
    }
    if (stop) (stop->wasReadBy(agent) ? agents_[agent].told : agents_[agent].refused).insert(stop->id);
  }
  if (!stop) return;
  try {
    markDelivered({stop->id}, agent);
  } catch (const std::exception&) {
    // It is told all the same.
  }
  throw stopError(*stop, agent, cancelled);
}

// Stop means now: what is being recorded is not wanted any more.
void HostLink::cancelWhatIsStopped() {
  if (renderer_ == nullptr) return;
  const ExportStatus status = renderer_->exportStatus();
  if (!status.active || status.byKind == "human" || status.id == cancelledExport_) return;
  findMissed(status.byName, /*rendering=*/true);
  {
    const std::lock_guard<std::mutex> lock(mutex_);
    std::optional<Message> stop = stopFor(status.byName);
    if (!stop) stop = stopForExport(status.byName);
    if (!stop) return;
    agents_[status.byName].cancelledFor = std::move(stop);
  }
  if (renderer_->cancelExport(status.id)) {
    cancelledExport_ = status.id;
    return;
  }
  const std::lock_guard<std::mutex> lock(mutex_);  // it has just ended by itself
  agents_[status.byName].cancelledFor.reset();
}

std::string HostLink::projectMark() const { return std::to_string(currentProcessId()) + "-" + std::to_string(seen_.number); }

bool HostLink::isOfThisProject(const Message& message) const {
  return message.project == projectMark() || (!message.folder.empty() && message.folder == folderKey(seen_.directory));
}

bool HostLink::isShown(const Message& message, const Agent& agent, const std::string& method, const json& result) const {
  // Every project has an n2.
  if (message.comment.empty() || !isOfThisProject(message)) return false;
  // Whoever answers a comment gets no more than its id back.
  if (answersComment(method)) return valueOr(result, "id", std::string()) == message.comment && agent.told.count(message.id) != 0;
  if (!showsComments(method)) return false;
  // Lists shorten what is long, and leave out what was answered.
  return shows(result, message.comment, message.text);
}

void HostLink::tellAgent(const CallerInfo& caller, const std::string& method, const json& result) {
  try {
    // Nobody hears it whose program was ended while the command ran; the next one tells it.
    if (!rpcCallerListens()) return;
    findMissed(caller.name);
    std::vector<Message> waiting;
    std::vector<std::string> seen;
    {
      const std::lock_guard<std::mutex> lock(mutex_);
      const Agent& agent = agents_[caller.name];
      for (Message& message : newsFor(caller.name)) {
        if (isShown(message, agent, method, result))
          seen.push_back(message.id);
        else
          waiting.push_back(std::move(message));
      }
    }
    markRead(seen, caller.name);
    if (waiting.empty()) return;
    std::vector<std::string> ids;
    {
      const std::lock_guard<std::mutex> lock(mutex_);
      const Agent& agent = agents_[caller.name];
      bool news = false;
      for (const Message& message : waiting) {
        ids.push_back(message.id);
        news = news || agent.told.count(message.id) == 0;
      }
      if (!news && nowMs() - agent.toldAt < kTellAgainMs) return;
    }
    if (!notifyRpcCaller(rpc::kHumanMethod, noticeJson(waiting, caller.name))) return;
    {
      const std::lock_guard<std::mutex> lock(mutex_);
      Agent& agent = agents_[caller.name];
      agent.told.insert(ids.begin(), ids.end());
      agent.toldAt = nowMs();
    }
    markDelivered(ids, caller.name);
  } catch (const std::exception&) {
    // The next command tells it.
  }
}

// --- the live folder ---------------------------------------------------------------------

void HostLink::loop() {
  bool watched = false;
  for (;;) {
    {
      std::unique_lock<std::mutex> lock(mutex_);
      wake_.wait_for(lock, watched ? kTick : kIdleTick, [this] { return ending_ || soon_; });
      if (ending_) return;
      soon_ = false;
    }
    if (!working_) continue;
    try {
      watched = viewerRuns();
      readMessages();
      cancelWhatIsStopped();
      publish(false);
      openWindowIfWanted();
      adoptEarlierWords();
      if (!cleaned_) cleanDaily();
      cleaned_ = true;
    } catch (const std::exception&) {
      // Tried again at the next tick.
    }
  }
}

// An agent says what it is going to do, and the human answers, before there is a host, or a
// folder, that can say which song it is. All that is known then is the name of the instance.
void HostLink::adoptEarlierWords() {
  const std::int64_t now = nowMs();
  if (renamed_.exchange(false) || adoptUntil_ == 0) adoptUntil_ = now + kAdoptForMs;
  if (now > adoptUntil_ || now - adoptedAt_ < kAdoptEveryMs) return;
  adoptedAt_ = now;
  std::vector<std::string> keys;
  {
    const std::lock_guard<std::mutex> lock(mutex_);
    keys = identity_.keys;
  }
  const std::vector<std::string>& names = named_.keys;
  // Still known by it, or others with such a name are at work: then it is said of them.
  if (Identity{{}, {}, keys, {}, {}}.shares(names) || someoneElseWorksOn(names)) return;
  adoptSaid(names, keys, now - kSaidBeforeMs);
  adoptMessages(names, keys, now - kSaidBeforeMs);
}

void HostLink::publish(bool ended) {
  Seen seen;
  Identity who;
  std::vector<json> before;
  json agents = json::object();
  {
    const std::lock_guard<std::mutex> lock(mutex_);
    seen = seen_;
    who = identity_;
    before = before_;
    for (const auto& [name, agent] : agents_)
      if (agent.began != 0) agents[name] = agent.began;
  }
  const long long pid = currentProcessId();
  const std::string name = std::to_string(pid) + ".json";
  json status = {{"pid", pid},
                 {"startedAt", processStartTime(pid)},
                 {"instance", who.instance},
                 {"instances", files::toUtf8(instancesDirectory())},
                 {"data", files::toUtf8(appDataDirectory())},
                 {"version", kVersion},
                 {"keys", who.keys},
                 {"title", who.title},
                 {"part", who.part},
                 {"about", workedOn(seen.project.get(), who)},
                 {"song", who.song},
                 {"window", seen.window && !ended},
                 {"sound", seen.sound},
                 {"dir", files::toUtf8(seen.directory)},
                 {"media", files::toUtf8(seen.media)},
                 {"number", seen.number},
                 {"agents", agents},
                 {"project", seen.project ? seen.project->name : std::string()},
                 {"log", log_.since(0, kPublishedEvents)}};
  if (const ActivityLog::Span music = log_.music(); music.from != 0) status["worked"] = {music.from, music.to};
  if (!before.empty()) status["before"] = before;
  if (!who.awaited.empty()) status["awaited"] = who.awaited;
  // While it is prepared or put away nobody knows yet, or any more, what is recorded: then it is only
  // one of the things that run.
  if (const auto copy = renderer_ != nullptr ? recordings_.running() : std::nullopt)
    if (const ExportStatus status2 = renderer_->exportStatus(); status2.active) {
      status["export"] = {{"id", status2.id},
                          {"by", status2.byName},
                          {"byKind", status2.byKind},
                          {"fraction", status2.fraction},
                          {"startBeat", status2.startBeat},
                          {"endBeat", status2.endBeat},
                          {"beat", status2.beat},
                          {"message", status2.message},
                          {"what", copy->what},
                          {"mix", copy->mix},
                          {"ofSong", copy->ofSong},
                          {"alone", copy->alone},
                          {"sounding", copy->sounding},
                          {"startSec", copy->startSec},
                          {"seconds", copy->seconds}};
      if (!copy->id.empty()) status["export"]["copy"] = copy->id;
    }
  if (ended) status["ended"] = nowMs();
  // The project first: whoever sees that something was done finds it there.
  if (seen.project != nullptr && seen.revision != publishedRevision_ && (ended || nowMs() - projectWrittenAt_ >= kProjectEveryMs)) {
    writeObject(directory() / "projects" / name, {{"revision", seen.revision}, {"project", projectToJson(*seen.project)}});
    publishedRevision_ = seen.revision;
    projectWrittenAt_ = nowMs();
  }
  if (std::string text = status.dump(-1, ' ', false, json::error_handler_t::replace); text != published_) {
    writeObject(directory() / "hosts" / name, status);
    published_ = std::move(text);
  }
}

void HostLink::openWindowIfWanted() {
  const std::int64_t since = wanted_;
  if (since <= 0 || nowMs() - since < kWindowAfterMs) return;
  wanted_ = -1;  // once in the life of a host
  bool shown = false;
  {
    const std::lock_guard<std::mutex> lock(mutex_);
    shown = seen_.window;
  }
  const Settings chosen = settings();
  // MAXDAW_LIVE_DIR is set by whoever tries this out, maybe on a desktop of its own.
  const bool visible = onHumansDesktop() || !environmentVariable("MAXDAW_LIVE_DIR").empty();
  if (shown || !chosen.automatic || !visible || nowMs() - chosen.closedAt < kStaysClosedMs) return;
  startWindow(/*automatic=*/true);
}

}  // namespace maxdaw::live
