#include "cli/LiveClient.h"

#include <filesystem>
#include <system_error>
#include <utility>

#include "core/commands/CommandRegistry.h"
#include "core/commands/Schema.h"
#include "core/live/LiveFolder.h"
#include "core/rpc/RpcServer.h"
#include "core/session/Session.h"
#include "core/util/AppPaths.h"

namespace maxdaw {

void registerLiveCommands(CommandRegistry& registry);  // src/core/commands/LiveCommands.cpp

namespace {

const CommandRegistry& liveCommands() {
  static const CommandRegistry registry = [] {
    CommandRegistry all;
    registerLiveCommands(all);
    return all;
  }();
  return registry;
}

}  // namespace

bool isLiveCommand(const std::string& command) { return liveCommands().find(command) != nullptr; }

json liveCommandSchema(const std::string& command) {
  const CommandSpec* spec = liveCommands().find(command);
  return spec != nullptr ? spec->params : json::object();
}

json runLiveCommand(const std::string& command, const json& params, const HostOptions& options, std::function<bool()> wanted) {
  live::setIdentity(live::identityOf(options.instance, instancesDirectory(), environmentVariable("MAXDAW_SONG")));
  Session session;  // none of them looks at a project
  CommandContext context(session, liveCommands());
  // As a host sees it: what this agent has read is asked there by its name.
  context.setCaller(callerFromJson({{"kind", options.clientKind}, {"name", options.clientName.empty() ? "cli" : options.clientName}}));
  context.setWanted(std::move(wanted));
  std::error_code ec;
  const std::filesystem::path here = std::filesystem::current_path(ec);
  return liveCommands().run(context, command, ec ? params : schema::absolutizePaths(liveCommandSchema(command), params, here));
}

std::string humanMessageText(const json& notice) {
  std::string text;
  for (const json& message : notice.value("messages", json::array())) {
    const std::string who = message.value("by", std::string("The human"));
    text += who + (message.value("stop", false) ? " says STOP" : " says") + " (" + message.value("id", std::string());
    if (const std::string about = message.value("about", std::string()); !about.empty()) text += ", about " + about;
    if (const std::string comment = message.value("comment", std::string()); !comment.empty()) text += ", comment " + comment;
    if (const std::string instance = message.value("instance", std::string()); !instance.empty()) text += " in the MaxDaw " + instance;
    text += "): " + message.value("text", std::string()) + "\n";
  }
  return text + notice.value("hint", std::string());
}

}  // namespace maxdaw
