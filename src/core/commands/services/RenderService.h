#pragma once

#include "core/Json.h"

namespace maxdaw {

// Offline rendering and measurement.
class RenderService {
 public:
  virtual ~RenderService() = default;
  // Renders according to `options` (range, tracks, output file, ...) and returns the
  // measurements (peak, RMS, LUFS, clipping, per-track levels). Blocking; call it
  // from a Worker command.
  virtual json render(const json& options) = 0;
};

}  // namespace maxdaw
