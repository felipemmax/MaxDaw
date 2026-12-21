#pragma once

#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/Json.h"

// The catalogue of third-party plugins found on this machine, and its cache file
// (<data>/plugin-cache.json). Scanning a plugin means loading foreign code that may
// crash or hang, so this class never does it itself: it is given a scanner function
// (the real one runs a child process, see PluginScanner.h; tests pass a fake) and
// only decides WHAT needs scanning — files that are new or whose size/mtime changed.
//
// Thread-safe: plugin.scan runs on a worker thread while the main thread reads.

namespace maxdaw {

// One plugin inside a scanned file (a shell file such as Reaktor holds several).
struct ScannedPlugin {
  std::string name;
  std::string vendor;
  std::string category;
  std::string version;
  bool instrument = false;
  std::string uid;             // hex, unique within the format
  std::string descriptionXml;  // juce::PluginDescription, enough to instantiate it later
  bool operator==(const ScannedPlugin&) const = default;
};

struct ScanResult {
  bool ok = false;
  std::string error;  // "timed out after 90 s", "crashed (exit code ...)", ...
  std::vector<ScannedPlugin> plugins;
};

// Identity of a file's contents as far as the cache is concerned.
struct FileStamp {
  long long mtime = 0;
  long long size = 0;
  bool operator==(const FileStamp&) const = default;
};

struct PluginCandidate {
  std::string format;  // "vst3" | "vst2"
  std::string file;    // UTF-8 path of the plugin file or bundle
};

// A plugin as the rest of MaxDaw sees it.
struct PluginInfo {
  std::string id;      // "vst3:Kontakt 8" (ARCHITECTURE.md section 6)
  std::string name;
  std::string vendor;
  std::string format;  // "builtin" | "vst3" | "vst2"
  std::string category;
  std::string version;
  std::string file;
  std::string description;  // built-in devices only
  bool instrument = false;
  std::string descriptionXml;
  // VST2 only: the id of the VST3 build of the same plugin, when one is installed.
  // Listings show the VST3 one by default; this one stays addressable by its id.
  std::string vst3;
};

// Letters and digits only, lower case, without a trailing "x64" / "64": the names of
// a plugin's VST2 and VST3 builds compare equal ("Hype_x64", "Hype").
std::string comparablePluginName(std::string_view name);

// The scanner child process hands its result to the parent as JSON.
json scanResultToJson(const ScanResult& result);
ScanResult scanResultFromJson(const json& j);

class PluginCatalog {
 public:
  using Scanner = std::function<ScanResult(const PluginCandidate&)>;
  using Stamper = std::function<std::optional<FileStamp>(const std::string& file)>;  // nullopt: file is gone
  // After each scanned file: `done` of `total` files to scan are finished.
  using Progress = std::function<void(const PluginCandidate&, const ScanResult&, int done, int total)>;

  struct Summary {
    int files = 0;    // candidates looked at
    int scanned = 0;  // scanned now (new or changed)
    int cached = 0;   // taken from the cache
    int failed = 0;   // blacklisted (now or before)
    int removed = 0;  // cache entries dropped because their file is gone
    int plugins = 0;  // plugins in the catalogue afterwards
    std::vector<json> failures;  // [{file, format, error}]
  };

  // An empty path keeps the catalogue in memory only (tests).
  explicit PluginCatalog(std::filesystem::path cacheFile = {});

  // Reads the cache file; a missing or damaged file is an empty catalogue.
  void load();
  void save() const;

  struct UpdateOptions {
    bool rescan = false;       // scan every file again, whatever the cache says
    bool retryFailed = false;  // scan blacklisted files again
    int parallelism = 1;       // scanner calls running at the same time
  };

  // Brings the catalogue up to date with `found`. A file whose stamp matches the
  // cache is not scanned again, and a blacklisted one stays blacklisted, unless the
  // options say otherwise. Cached files that no longer exist are dropped; files
  // outside `found` that still exist are kept. Saves the cache when it changed.
  Summary update(const std::vector<PluginCandidate>& found, const Scanner& scanner, const Stamper& stamper,
                 const UpdateOptions& options, const Progress& progress = {});

  // Plugins with their ids, VST3 before VST2, then by id. The id is "<format>:<name>",
  // with "#<uid>" appended only for names used more than once. A VST2 plugin whose
  // VST3 build is also installed names it in `vst3`.
  std::vector<PluginInfo> plugins() const;
  std::vector<json> failures() const;

  // Extra directories the user asked to scan; remembered in the cache.
  std::vector<std::string> extraPaths() const;
  void addExtraPaths(const std::vector<std::string>& paths);

  // Plugin files the last scan saw but could not scan because this build cannot
  // host their format: [{file, format, reason, vst3?}] (findUnhostedPluginFiles).
  // Kept in the cache, so plugin.list can still tell after a restart.
  std::vector<json> skipped() const;
  void setSkipped(std::vector<json> skipped);

 private:
  struct Entry {
    std::string format;
    std::string file;
    FileStamp stamp;
    bool ok = false;
    std::string error;
    std::vector<ScannedPlugin> plugins;
  };

  json toJson() const;
  void saveLocked() const;
  Entry* findLocked(const PluginCandidate& candidate);

  std::filesystem::path cacheFile_;
  mutable std::mutex mutex_;
  std::vector<Entry> entries_;
  std::vector<std::string> extraPaths_;
  std::vector<json> skipped_;
};

}  // namespace maxdaw
