#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/Json.h"

// The instrument library (<data>/instruments/): named, ready-to-play sounds.
//
// A sample player such as Kontakt or BBC Symphony Orchestra cannot be told "load
// the violins" through the plugin API; what is loaded lives in its opaque state. So
// a sound is set up once (in the plugin's editor) and saved here with a description
// written for whoever picks it later, usually a language model:
//
//   <slug>.json   {"format": "maxdaw-instrument", "version": 1,
//                  "name": "BBC Violins 1 Legato", "plugin": "vst3:BBC Symphony Orchestra",
//                  "category": "strings", "tags": ["violin", "legato", "orchestral"],
//                  "description": "First violins section, slurred legato ...",
//                  "range": {"low": "G3", "high": "C7"},
//                  "articulations": [{"name": "Legato", "keyswitch": "C-1"}, ...],
//                  "drumMap": {"36": "Kick", "38": "Snare"},
//                  "notes": "CC1 = dynamics, CC11 = expression",
//                  "settleSec": 15,
//                  "state": "<slug>.bin"}
//   <slug>.bin    the plugin state, exactly as the plugin wrote it
//
// "settleSec" (optional): seconds a freshly loaded instance needs before it plays
// every note; an offline render waits that long (see Renderer.h).
//
// Entries shipped with MaxDaw (the built-in synth programs and drum kits) are not
// files; they are passed to the constructor and can be shadowed by a saved entry
// of the same name, but not removed.

namespace maxdaw {

struct InstrumentPreset {
  json meta;                        // the document above, without "state"
  std::vector<std::uint8_t> state;  // plugin state
};

class InstrumentLibrary {
 public:
  InstrumentLibrary(std::filesystem::path directory, std::vector<InstrumentPreset> builtIn);

  // Summaries sorted by name: {name, plugin, category?, tags, description, range?,
  // articulations? (names), drumMap? (true), builtIn?}. `query` matches words in the
  // name, plugin, category, tags and description; `tag` must equal a tag or the category.
  std::vector<json> list(std::string_view query = {}, std::string_view tag = {}) const;
  std::vector<std::string> names() const;

  // Full metadata. Throws CommandError E_NOT_FOUND with close names in the hint.
  json get(std::string_view name) const;
  InstrumentPreset load(std::string_view name) const;

  // Writes the entry (meta must hold "name" and "plugin"). Throws E_STATE when the
  // name is taken by a saved entry and `overwrite` is false. Returns the stored meta.
  json save(json meta, const std::vector<std::uint8_t>& state, bool overwrite);
  // Throws E_NOT_FOUND, or E_STATE for an entry shipped with MaxDaw.
  void remove(std::string_view name);

  // "settleSec" of the entry called `name` when it sets one; otherwise the largest
  // "settleSec" among the entries that use `pluginId`; nullopt when none sets it.
  std::optional<double> settleSec(std::string_view name, std::string_view pluginId) const;

  const std::filesystem::path& directory() const { return directory_; }

 private:
  struct Found {
    json meta;
    std::filesystem::path file;  // empty for built-in entries
    const InstrumentPreset* builtIn = nullptr;
  };
  std::vector<Found> all() const;
  Found find(std::string_view name) const;

  std::filesystem::path directory_;
  std::vector<InstrumentPreset> builtIn_;
};

}  // namespace maxdaw
