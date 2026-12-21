#include "engine/plugins/PluginCatalog.h"

#include <algorithm>
#include <atomic>
#include <map>
#include <thread>

#include "core/commands/CommandError.h"
#include "core/util/Files.h"

namespace maxdaw {

namespace {

constexpr int kCacheVersion = 1;

json pluginToJson(const ScannedPlugin& plugin) {
  return json{{"name", plugin.name},         {"vendor", plugin.vendor},         {"category", plugin.category},
              {"version", plugin.version},   {"instrument", plugin.instrument}, {"uid", plugin.uid},
              {"description", plugin.descriptionXml}};
}

ScannedPlugin pluginFromJson(const json& j) {
  ScannedPlugin plugin;
  plugin.name = j.value("name", std::string());
  plugin.vendor = j.value("vendor", std::string());
  plugin.category = j.value("category", std::string());
  plugin.version = j.value("version", std::string());
  plugin.instrument = j.value("instrument", false);
  plugin.uid = j.value("uid", std::string());
  plugin.descriptionXml = j.value("description", std::string());
  return plugin;
}

}  // namespace

std::string comparablePluginName(std::string_view name) {
  std::string out;
  for (const char c : name) {
    const char lowered = c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    if ((lowered >= 'a' && lowered <= 'z') || (lowered >= '0' && lowered <= '9')) out += lowered;
  }
  for (const std::string_view suffix : {std::string_view("x64"), std::string_view("64")})
    if (out.size() > suffix.size() && out.compare(out.size() - suffix.size(), std::string::npos, suffix) == 0) {
      out.resize(out.size() - suffix.size());
      break;
    }
  return out;
}

json scanResultToJson(const ScanResult& result) {
  json plugins = json::array();
  for (const auto& plugin : result.plugins) plugins.push_back(pluginToJson(plugin));
  json j = {{"ok", result.ok}, {"plugins", plugins}};
  if (!result.error.empty()) j["error"] = result.error;
  return j;
}

ScanResult scanResultFromJson(const json& j) {
  ScanResult result;
  if (!j.is_object()) {
    result.error = "the scanner wrote no readable result";
    return result;
  }
  result.ok = j.value("ok", false);
  result.error = j.value("error", std::string());
  if (const auto plugins = j.find("plugins"); plugins != j.end() && plugins->is_array())
    for (const auto& plugin : *plugins)
      if (plugin.is_object()) result.plugins.push_back(pluginFromJson(plugin));
  return result;
}

PluginCatalog::PluginCatalog(std::filesystem::path cacheFile) : cacheFile_(std::move(cacheFile)) {}

void PluginCatalog::load() {
  const std::lock_guard lock(mutex_);
  entries_.clear();
  extraPaths_.clear();
  skipped_.clear();
  if (cacheFile_.empty()) return;
  json cache;
  try {
    cache = json::parse(files::readText(cacheFile_), nullptr, false);
  } catch (const CommandError&) {
    return;  // no cache yet
  }
  if (!cache.is_object() || cache.value("version", 0) != kCacheVersion) return;
  if (const auto paths = cache.find("paths"); paths != cache.end() && paths->is_array())
    for (const auto& path : *paths)
      if (path.is_string()) extraPaths_.push_back(path.get<std::string>());
  if (const auto skipped = cache.find("skipped"); skipped != cache.end() && skipped->is_array())
    for (const auto& item : *skipped)
      if (item.is_object() && item.contains("file") && item["file"].is_string()) skipped_.push_back(item);
  const auto files = cache.find("files");
  if (files == cache.end() || !files->is_array()) return;
  for (const auto& file : *files) {
    if (!file.is_object()) continue;
    Entry entry;
    entry.format = file.value("format", std::string());
    entry.file = file.value("file", std::string());
    entry.stamp.mtime = file.value("mtime", 0LL);
    entry.stamp.size = file.value("size", 0LL);
    entry.ok = file.value("ok", false);
    entry.error = file.value("error", std::string());
    if (const auto plugins = file.find("plugins"); plugins != file.end() && plugins->is_array())
      for (const auto& plugin : *plugins)
        if (plugin.is_object()) entry.plugins.push_back(pluginFromJson(plugin));
    if (!entry.format.empty() && !entry.file.empty()) entries_.push_back(std::move(entry));
  }
}

json PluginCatalog::toJson() const {
  json files = json::array();
  for (const auto& entry : entries_) {
    json j = {{"format", entry.format}, {"file", entry.file}, {"mtime", entry.stamp.mtime},
              {"size", entry.stamp.size}, {"ok", entry.ok}};
    if (!entry.error.empty()) j["error"] = entry.error;
    json plugins = json::array();
    for (const auto& plugin : entry.plugins) plugins.push_back(pluginToJson(plugin));
    j["plugins"] = std::move(plugins);
    files.push_back(std::move(j));
  }
  json cache = {{"format", "maxdaw-plugin-cache"}, {"version", kCacheVersion}, {"paths", extraPaths_}, {"files", files}};
  if (!skipped_.empty()) cache["skipped"] = skipped_;
  return cache;
}

void PluginCatalog::saveLocked() const {
  if (cacheFile_.empty()) return;
  files::createDirectories(cacheFile_.parent_path());
  files::writeTextAtomic(cacheFile_, toJson().dump(1));
}

void PluginCatalog::save() const {
  const std::lock_guard lock(mutex_);
  saveLocked();
}

PluginCatalog::Entry* PluginCatalog::findLocked(const PluginCandidate& candidate) {
  for (auto& entry : entries_)
    if (entry.format == candidate.format && entry.file == candidate.file) return &entry;
  return nullptr;
}

PluginCatalog::Summary PluginCatalog::update(const std::vector<PluginCandidate>& found, const Scanner& scanner,
                                             const Stamper& stamper, const UpdateOptions& options,
                                             const Progress& progress) {
  Summary summary;
  summary.files = static_cast<int>(found.size());
  bool changed = false;

  // Decide what to scan under the lock, scan without it, then merge.
  struct Job {
    PluginCandidate candidate;
    FileStamp stamp;
    ScanResult result;
  };
  std::vector<Job> jobs;
  {
    const std::lock_guard lock(mutex_);
    const auto before = entries_.size();
    entries_.erase(std::remove_if(entries_.begin(), entries_.end(),
                                  [&](const Entry& entry) { return !stamper(entry.file).has_value(); }),
                   entries_.end());
    summary.removed = static_cast<int>(before - entries_.size());
    changed = summary.removed > 0;

    for (const auto& candidate : found) {
      const auto stamp = stamper(candidate.file);
      if (!stamp) continue;  // vanished between the directory listing and now
      const Entry* cached = findLocked(candidate);
      const bool upToDate = cached != nullptr && cached->stamp == *stamp && !options.rescan &&
                            (cached->ok || !options.retryFailed);
      if (upToDate) {
        ++summary.cached;
        continue;
      }
      jobs.push_back({candidate, *stamp, {}});
    }
  }

  if (!jobs.empty()) {
    std::atomic<std::size_t> next{0};
    std::mutex progressMutex;
    std::size_t finished = 0;  // under progressMutex
    const auto work = [&] {
      for (;;) {
        const std::size_t index = next.fetch_add(1);
        if (index >= jobs.size()) return;
        Job& job = jobs[index];
        try {
          job.result = scanner(job.candidate);
        } catch (const std::exception& e) {
          job.result = ScanResult{false, e.what(), {}};
        }
        if (progress) {
          const std::lock_guard lock(progressMutex);
          progress(job.candidate, job.result, static_cast<int>(++finished), static_cast<int>(jobs.size()));
        }
      }
    };
    const int threads = std::clamp(options.parallelism, 1, static_cast<int>(jobs.size()));
    std::vector<std::thread> pool;
    for (int i = 1; i < threads; ++i) pool.emplace_back(work);
    work();
    for (auto& thread : pool) thread.join();
  }

  const std::lock_guard lock(mutex_);
  for (auto& job : jobs) {
    ++summary.scanned;
    Entry* entry = findLocked(job.candidate);
    if (entry == nullptr) {
      entries_.push_back(Entry{job.candidate.format, job.candidate.file, {}, false, {}, {}});
      entry = &entries_.back();
    }
    entry->stamp = job.stamp;
    entry->ok = job.result.ok;
    entry->error = job.result.ok ? std::string() : (job.result.error.empty() ? "scan failed" : job.result.error);
    entry->plugins = job.result.ok ? std::move(job.result.plugins) : std::vector<ScannedPlugin>{};
    changed = true;
  }
  std::sort(entries_.begin(), entries_.end(), [](const Entry& a, const Entry& b) {
    return a.format != b.format ? a.format < b.format : a.file < b.file;
  });
  for (const auto& entry : entries_) {
    if (entry.ok) {
      summary.plugins += static_cast<int>(entry.plugins.size());
    } else {
      ++summary.failed;
      summary.failures.push_back(json{{"file", entry.file}, {"format", entry.format}, {"error", entry.error}});
    }
  }
  if (changed) saveLocked();
  return summary;
}

std::vector<PluginInfo> PluginCatalog::plugins() const {
  const std::lock_guard lock(mutex_);
  std::vector<PluginInfo> result;
  std::map<std::string, int> nameCount;  // "<format>:<name>" -> uses
  std::vector<std::string> uids;
  for (const auto& entry : entries_) {
    if (!entry.ok) continue;
    for (const auto& plugin : entry.plugins) {
      const std::string base = entry.format + ":" + plugin.name;
      // The same plugin installed in two folders is one plugin.
      const std::string identity = base + "#" + plugin.uid;
      if (std::find(uids.begin(), uids.end(), identity) != uids.end()) continue;
      uids.push_back(identity);
      ++nameCount[base];
      PluginInfo info;
      info.id = identity;  // shortened below when the name is unique
      info.name = plugin.name;
      info.vendor = plugin.vendor;
      info.format = entry.format;
      info.category = plugin.category;
      info.version = plugin.version;
      info.file = entry.file;
      info.instrument = plugin.instrument;
      info.descriptionXml = plugin.descriptionXml;
      result.push_back(std::move(info));
    }
  }
  for (auto& info : result) {
    const std::string base = info.format + ":" + info.name;
    if (nameCount[base] == 1) info.id = base;
  }
  for (auto& info : result) {
    if (info.format != "vst2") continue;
    const std::string name = comparablePluginName(info.name);
    if (name.empty()) continue;
    for (const auto& other : result)
      if (other.format == "vst3" && comparablePluginName(other.name) == name) {
        info.vst3 = other.id;
        break;
      }
  }
  std::sort(result.begin(), result.end(), [](const PluginInfo& a, const PluginInfo& b) {
    // "vst3" before "vst2": where both exist the VST3 is the one to prefer.
    return a.format != b.format ? a.format > b.format : a.id < b.id;
  });
  return result;
}

std::vector<json> PluginCatalog::failures() const {
  const std::lock_guard lock(mutex_);
  std::vector<json> result;
  for (const auto& entry : entries_)
    if (!entry.ok) result.push_back(json{{"file", entry.file}, {"format", entry.format}, {"error", entry.error}});
  return result;
}

std::vector<std::string> PluginCatalog::extraPaths() const {
  const std::lock_guard lock(mutex_);
  return extraPaths_;
}

void PluginCatalog::addExtraPaths(const std::vector<std::string>& paths) {
  const std::lock_guard lock(mutex_);
  bool changed = false;
  for (const auto& path : paths) {
    if (std::find(extraPaths_.begin(), extraPaths_.end(), path) != extraPaths_.end()) continue;
    extraPaths_.push_back(path);
    changed = true;
  }
  if (changed) saveLocked();
}

std::vector<json> PluginCatalog::skipped() const {
  const std::lock_guard lock(mutex_);
  return skipped_;
}

void PluginCatalog::setSkipped(std::vector<json> skipped) {
  const std::lock_guard lock(mutex_);
  if (skipped == skipped_) return;
  skipped_ = std::move(skipped);
  saveLocked();
}

}  // namespace maxdaw
