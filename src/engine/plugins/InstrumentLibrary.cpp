#include "engine/plugins/InstrumentLibrary.h"

#include <algorithm>
#include <system_error>

#include "core/commands/CommandError.h"
#include "core/util/Files.h"

namespace maxdaw {

namespace {

constexpr const char* kFormat = "maxdaw-instrument";

std::string lower(std::string_view text) {
  std::string result(text);
  for (auto& c : result)
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  return result;
}

// File name for an instrument name: letters and digits kept, the rest becomes '-'.
std::string slug(std::string_view name) {
  std::string result;
  for (const char c : lower(name)) {
    const bool keep = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
    if (keep)
      result += c;
    else if (!result.empty() && result.back() != '-')
      result += '-';
  }
  while (!result.empty() && result.back() == '-') result.pop_back();
  return result.empty() ? "instrument" : result;
}

std::string text(const json& meta, const char* key) {
  const auto it = meta.find(key);
  return it != meta.end() && it->is_string() ? it->get<std::string>() : std::string();
}

std::vector<std::string> tagsOf(const json& meta) {
  std::vector<std::string> tags;
  if (const auto it = meta.find("tags"); it != meta.end() && it->is_array())
    for (const auto& tag : *it)
      if (tag.is_string()) tags.push_back(tag.get<std::string>());
  return tags;
}

bool matchesQuery(const json& meta, std::string_view query) {
  std::string haystack = lower(text(meta, "name") + " " + text(meta, "plugin") + " " + text(meta, "category") + " " +
                               text(meta, "description"));
  for (const auto& tag : tagsOf(meta)) haystack += " " + lower(tag);
  // Every word of the query must appear somewhere.
  const std::string needle = lower(query);
  std::size_t start = 0;
  while (start < needle.size()) {
    std::size_t end = needle.find(' ', start);
    if (end == std::string::npos) end = needle.size();
    if (end > start && haystack.find(needle.substr(start, end - start)) == std::string::npos) return false;
    start = end + 1;
  }
  return true;
}

bool hasTag(const json& meta, std::string_view tag) {
  const std::string wanted = lower(tag);
  if (lower(text(meta, "category")) == wanted) return true;
  const auto tags = tagsOf(meta);
  return std::any_of(tags.begin(), tags.end(), [&](const std::string& t) { return lower(t) == wanted; });
}

json summary(const json& meta, bool builtIn) {
  json j = {{"name", text(meta, "name")}, {"plugin", text(meta, "plugin")}};
  for (const char* key : {"category", "tags", "description", "range"})
    if (const auto it = meta.find(key); it != meta.end() && !it->is_null() && !(it->is_string() && it->get<std::string>().empty()))
      j[key] = *it;
  if (const auto it = meta.find("articulations"); it != meta.end() && it->is_array() && !it->empty()) {
    json names = json::array();
    for (const auto& articulation : *it)
      if (articulation.is_object() && articulation.contains("name")) names.push_back(articulation["name"]);
    j["articulations"] = std::move(names);
  }
  if (const auto it = meta.find("drumMap"); it != meta.end() && it->is_object() && !it->empty()) j["drumMap"] = true;
  if (builtIn) j["builtIn"] = true;
  return j;
}

}  // namespace

InstrumentLibrary::InstrumentLibrary(std::filesystem::path directory, std::vector<InstrumentPreset> builtIn)
    : directory_(std::move(directory)), builtIn_(std::move(builtIn)) {}

std::vector<InstrumentLibrary::Found> InstrumentLibrary::all() const {
  std::vector<Found> found;
  std::error_code ec;
  if (!directory_.empty() && std::filesystem::is_directory(directory_, ec)) {
    for (const auto& item : std::filesystem::directory_iterator(directory_, ec)) {
      if (!item.is_regular_file(ec) || item.path().extension() != ".json") continue;
      try {
        json meta = json::parse(files::readText(item.path()), nullptr, false);
        // A file someone damaged by hand hides one instrument, not the library.
        if (!meta.is_object() || text(meta, "name").empty() || text(meta, "plugin").empty()) continue;
        found.push_back({std::move(meta), item.path(), nullptr});
      } catch (const CommandError&) {
        continue;
      }
    }
  }
  for (const auto& preset : builtIn_) {
    const std::string name = lower(text(preset.meta, "name"));
    const bool shadowed = std::any_of(found.begin(), found.end(), [&](const Found& f) { return lower(text(f.meta, "name")) == name; });
    if (!shadowed) found.push_back({preset.meta, {}, &preset});
  }
  std::sort(found.begin(), found.end(),
            [](const Found& a, const Found& b) { return lower(text(a.meta, "name")) < lower(text(b.meta, "name")); });
  return found;
}

InstrumentLibrary::Found InstrumentLibrary::find(std::string_view name) const {
  const std::string wanted = lower(name);
  const auto entries = all();
  for (const auto& entry : entries)
    if (lower(text(entry.meta, "name")) == wanted) return entry;

  std::string close;
  int shown = 0;
  for (const auto& entry : entries) {
    if (!matchesQuery(entry.meta, name) || shown >= 8) continue;
    close += (shown++ > 0 ? ", " : "") + text(entry.meta, "name");
  }
  throw CommandError(errc::notFound, "No instrument named '" + std::string(name) + "' in the library",
                     close.empty() ? "List them with instrument.list." : "Did you mean: " + close + "? (instrument.list shows all)");
}

std::vector<json> InstrumentLibrary::list(std::string_view query, std::string_view tag) const {
  std::vector<json> result;
  for (const auto& entry : all()) {
    if (!query.empty() && !matchesQuery(entry.meta, query)) continue;
    if (!tag.empty() && !hasTag(entry.meta, tag)) continue;
    result.push_back(summary(entry.meta, entry.builtIn != nullptr));
  }
  return result;
}

std::vector<std::string> InstrumentLibrary::names() const {
  std::vector<std::string> result;
  for (const auto& entry : all()) result.push_back(text(entry.meta, "name"));
  return result;
}

json InstrumentLibrary::get(std::string_view name) const {
  const Found entry = find(name);
  json meta = entry.meta;
  meta.erase("state");
  meta.erase("format");
  meta.erase("version");
  if (entry.builtIn != nullptr) meta["builtIn"] = true;
  return meta;
}

InstrumentPreset InstrumentLibrary::load(std::string_view name) const {
  const Found entry = find(name);
  if (entry.builtIn != nullptr) return *entry.builtIn;
  InstrumentPreset preset;
  preset.meta = entry.meta;
  const std::string stateFile = text(entry.meta, "state");
  if (!stateFile.empty()) preset.state = files::readBytes(entry.file.parent_path() / files::fromUtf8(stateFile));
  return preset;
}

json InstrumentLibrary::save(json meta, const std::vector<std::uint8_t>& state, bool overwrite) {
  const std::string name = text(meta, "name");
  if (name.empty() || text(meta, "plugin").empty())
    throw CommandError(errc::invalid, "An instrument needs a name and a plugin");
  if (directory_.empty()) throw CommandError(errc::unsupported, "This host keeps no instrument library on disk");

  // Reuse the file of an entry with this name; otherwise pick a free slug.
  std::filesystem::path file;
  for (const auto& entry : all()) {
    if (entry.builtIn != nullptr || lower(text(entry.meta, "name")) != lower(name)) continue;
    if (!overwrite)
      throw CommandError(errc::state, "The library already has an instrument named '" + name + "'",
                         "Pass overwrite=true to replace it, or choose another name.");
    file = entry.file;
  }
  files::createDirectories(directory_);
  if (file.empty()) {
    const std::string base = slug(name);
    std::error_code ec;
    for (int n = 1;; ++n) {
      file = directory_ / files::fromUtf8((n == 1 ? base : base + "-" + std::to_string(n)) + ".json");
      if (!std::filesystem::exists(file, ec)) break;
    }
  }
  std::filesystem::path stateFile = file;
  stateFile.replace_extension(".bin");
  meta["format"] = kFormat;
  meta["version"] = 1;
  meta["state"] = files::toUtf8(stateFile.filename());
  files::writeBytesAtomic(stateFile, state);
  files::writeTextAtomic(file, meta.dump(2) + "\n");
  meta.erase("state");
  meta.erase("format");
  meta.erase("version");
  return meta;
}

std::optional<double> InstrumentLibrary::settleSec(std::string_view name, std::string_view pluginId) const {
  const auto settleOf = [](const json& meta) -> std::optional<double> {
    const auto it = meta.find("settleSec");
    if (it == meta.end() || !it->is_number() || !(it->get<double>() >= 0.0)) return std::nullopt;
    return it->get<double>();
  };
  const std::string wantedName = lower(name);
  const std::string wantedPlugin = lower(pluginId);
  std::optional<double> forPlugin;
  for (const auto& entry : all()) {
    const auto settle = settleOf(entry.meta);
    if (!settle) continue;
    if (!wantedName.empty() && lower(text(entry.meta, "name")) == wantedName) return settle;
    if (!wantedPlugin.empty() && lower(text(entry.meta, "plugin")) == wantedPlugin)
      forPlugin = std::max(forPlugin.value_or(0.0), *settle);
  }
  return forPlugin;
}

void InstrumentLibrary::remove(std::string_view name) {
  const Found entry = find(name);
  if (entry.builtIn != nullptr)
    throw CommandError(errc::state, "'" + text(entry.meta, "name") + "' ships with MaxDaw and cannot be removed",
                       "Save an instrument of the same name to replace it instead.");
  std::error_code ec;
  std::filesystem::path stateFile = entry.file;
  stateFile.replace_extension(".bin");
  std::filesystem::remove(stateFile, ec);
  std::filesystem::remove(entry.file, ec);
  if (ec) throw CommandError(errc::io, "Cannot delete " + files::toUtf8(entry.file));
}

}  // namespace maxdaw
