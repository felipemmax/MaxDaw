#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "core/Json.h"

namespace maxdaw {

// Plugin catalogue and live instances.
class PluginService {
 public:
  virtual ~PluginService() = default;
  // True when `pluginId` ("builtin:synth", "vst3:Name") can be instantiated here.
  virtual bool isKnownPlugin(std::string_view pluginId) const = 0;
  // Known plugin ids, for "did you mean" hints.
  virtual std::vector<std::string> knownPluginIds() const = 0;
  // {"id", "name", "kind": "instrument"|"effect", "vendor", ...} for one plugin.
  // Throws CommandError E_NOT_FOUND for an unknown id.
  virtual json describePlugin(std::string_view pluginId) const = 0;
  // The factory program the plugin in a slot is on ("Lead Soft - Lonely Lead"), or ""
  // when it has at most one program, or the slot has no live instance.
  virtual std::string programName(std::string_view slotId) const = 0;
  // Seconds until every sample player loaded a moment ago has probably read its samples; 0 =
  // nothing is loading. Until then a state read from one can be that of an empty instrument.
  virtual double settlingSec() const { return 0; }
};

}  // namespace maxdaw
