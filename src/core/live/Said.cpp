#include "core/live/Said.h"

#include <system_error>

#include "core/commands/CommandError.h"
#include "core/rpc/InstanceDiscovery.h"
#include "core/util/Files.h"

namespace maxdaw::live {

namespace {

std::filesystem::path saidDirectory() { return directory() / "said"; }
std::filesystem::path audioDirectory() { return directory() / "audio"; }

// The part's earlier audio is not needed any more. One that is being played cannot be deleted
// just now: clean() removes it later.
void forgetOlder(const Said& now) {
  std::error_code ec;
  for (const auto& file : jsonFiles(saidDirectory())) {
    const std::string id = files::toUtf8(file.stem());
    if (id == now.id) continue;
    json content = readObject(file);
    const Said old = saidFromJson(id, content);
    if (old.audio.empty() || old.mix || old.part != now.part || !Identity{{}, {}, old.keys, {}, {}}.shares(now.keys)) continue;
    std::filesystem::remove(old.audio, ec);
    content.erase("audio");
    try {
      writeObject(file, content);
    } catch (const CommandError&) {
      // It names a file that is gone: nothing to play there.
    }
  }
}

}  // namespace

Said saidFromJson(const std::string& id, const json& content) {
  Said out;
  out.id = id;
  out.at = valueOr(content, "at", std::int64_t{0});
  out.by = valueOr(content, "by", std::string());
  out.keys = valueOr(content, "keys", std::vector<std::string>());
  out.beside = valueOr(content, "beside", std::vector<std::string>());
  out.instance = valueOr(content, "instance", std::string());
  out.instances = valueOr(content, "instances", std::string());
  out.title = valueOr(content, "title", std::string());
  out.text = valueOr(content, "text", std::string());
  out.next = valueOr(content, "next", std::string());
  out.step = valueOr(content, "step", 0);
  out.of = valueOr(content, "of", 0);
  out.part = valueOr(content, "part", std::string());
  out.mix = valueOr(content, "mix", false);
  if (const std::string name = valueOr(content, "audio", std::string()); !name.empty()) out.audio = audioDirectory() / files::fromUtf8(name).filename();
  out.source = valueOr(content, "source", std::string());
  return out;
}

void adoptSaid(const std::vector<std::string>& names, const std::vector<std::string>& keys, std::int64_t since) {
  for (const auto& file : jsonFiles(saidDirectory())) {
    if (modifiedMs(file) < since) continue;
    json content = readObject(file);
    if (valueOr(content, "at", std::int64_t{0}) < since || !onlyKnownBy(valueOr(content, "keys", std::vector<std::string>()), names)) continue;
    content["keys"] = keys;
    writeObject(file, content);
  }
}

Said tell(Said what, const std::filesystem::path& audio) {
  what.id = newId();
  what.at = nowMs();
  what.instances = files::toUtf8(instancesDirectory());
  json content = {{"at", what.at}, {"by", what.by}, {"keys", what.keys}, {"instance", what.instance}, {"instances", what.instances}, {"title", what.title}};
  if (!what.beside.empty()) content["beside"] = what.beside;
  if (!what.text.empty()) content["text"] = what.text;
  if (!what.next.empty()) content["next"] = what.next;
  if (what.step > 0) content["step"] = what.step;
  if (what.of > 0) content["of"] = what.of;
  if (!what.part.empty()) content["part"] = what.part;
  if (what.mix) content["mix"] = true;
  if (!audio.empty()) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(audio, ec))
      throw CommandError(errc::notFound, "No file " + files::toUtf8(audio), "Pass the audio file you have written, once it is finished.");
    files::createDirectories(audioDirectory());
    what.source = files::toUtf8(audio);
    what.audio = audioDirectory() / files::fromUtf8(what.id + files::toUtf8(audio.extension()));
    files::copyFile(audio, what.audio);
    content["audio"] = files::toUtf8(what.audio.filename());
    content["source"] = what.source;
  }
  writeObject(saidDirectory() / (what.id + ".json"), content);
  if (!what.audio.empty() && !what.mix && !what.part.empty()) forgetOlder(what);
  return what;
}

}  // namespace maxdaw::live
