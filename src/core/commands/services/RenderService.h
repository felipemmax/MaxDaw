#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "core/Json.h"
#include "core/commands/CallerInfo.h"

namespace maxdaw {

// An export: one `render` command writing files, whoever asked for it (the window, the
// CLI, an MCP client). It waits for its turn, runs, and ends; its id stays the same all
// along. (`analyze` measures without exporting and is not one, but it takes a turn too.)
struct ExportStatus {
  std::uint64_t id = 0;     // 1, 2, 3... in the order they were asked for: 0 = there has been none in this host
  bool active = false;      // running now. While it is, the project is locked (CommandSpec::lockedByExport)
  bool cancelling = false;  // cancelExport was called and it has not stopped yet
  double fraction = 0;      // 0..1 of the whole job
  std::string message;      // what it is doing: "rendering 12 of 90 s", "waiting for composer's analysis to end"
  std::string file;         // the file it writes, absolute; empty while it waits and the caller named none
  std::string byKind = "agent";  // who asked: CallerInfo
  std::string byName;
  std::string ref;          // the caller's own name for it (`render --ref`), empty without one
  // What it renders, in project beats, and how far into it it is; all 0 before the audio starts.
  double startBeat = 0;
  double endBeat = 0;
  double beat = 0;
  double elapsedSec = 0;    // since it started (waiting: since it was asked for); once it ended, how long it took
  // How it ended: "" before, then "done", "cancelled" or "failed" (`error` says why).
  std::string outcome;
  std::string error;
  // What `render` returned (the measurements, the files); null until the outcome is "done".
  std::shared_ptr<const json> result;
};

// Hears an export while it is made: the mix as it leaves the master, before `normalize`. All
// calls come from the thread that renders, one export at a time, and must be quick and not throw.
class RenderMonitor {
 public:
  struct Recording {
    std::uint64_t exportId = 0;  // ExportStatus::id
    CallerInfo by;
    double sampleRate = 48000;
    double startBeat = 0;
    double endBeat = 0;
    double startSec = 0;  // where the range begins, on the song's own clock
    double seconds = 0;  // of the range; a tail follows
    bool everything = false;  // nothing that would play in the range is silenced by the solo of another
    bool wholeSong = false;  // that, from the start to (nearly) the last clip's end
    std::string project;     // its name
    std::size_t tracks = 0;   // of it that have music (live::tracksWithMusic), wherever that is
    // Of those: silenced by a mute, though they have something to play in the range. Where all that
    // sounds is audio, muted notes are not counted: it was recorded from them.
    std::size_t leftOut = 0;
    std::vector<std::string> sounding;  // names of the tracks with something to play in the range
  };
  virtual ~RenderMonitor() = default;
  virtual void recordingBegins(const Recording& recording) = 0;
  virtual void recordingAudio(const float* left, const float* right, int numSamples) = 0;
  // `file`: what the export wrote; empty when it failed or was cancelled.
  virtual void recordingEnds(const std::string& file) = 0;
};

// Offline rendering and measurement.
class RenderService {
 public:
  virtual ~RenderService() = default;
  // Renders according to `options` (range, tracks, output file, ...) and returns the
  // measurements (peak, RMS, LUFS, clipping, per-track levels). Blocking; call it
  // from a Worker command.
  virtual json render(const json& options) = 0;

  // All of these can be called from any thread, at any rate (the window polls them).

  // The export that runs, else the one that ran last.
  virtual ExportStatus exportStatus() const { return {}; }
  // The exports that wait for their turn, in the order they were asked for: active=false,
  // outcome "". Waiting does not lock the project.
  virtual std::vector<ExportStatus> waitingExports() const { return {}; }
  // The last few that ended, in the order they ended, also those cancelled while they waited.
  // `afterId`: only what ended after that one did; 0 = all that are remembered. An
  // export can end and the next start between two looks at exportStatus: to miss none,
  // pass the id of the last one this function gave you.
  virtual std::vector<ExportStatus> endedExports(std::uint64_t afterId) const {
    (void)afterId;
    return {};
  }

  // Asks the running export to stop, or all that wait when none runs: `render` then fails
  // with E_CANCELLED and leaves no file behind. False when there is none to stop.
  virtual bool cancelExport() { return false; }
  // The same for one export, running or waiting. False when it is neither, or it is
  // just putting its files in place.
  virtual bool cancelExport(std::uint64_t id) {
    (void)id;
    return false;
  }
  // `monitor` (nullptr = none) hears the exports that start from now on. It must outlive them.
  virtual void setMonitor(RenderMonitor* monitor) { (void)monitor; }
  // An export or an analysis is using the plugins right now.
  virtual bool isBusy() const { return false; }
  // The host is ending: exports and analyses that run or wait stop within moments, with
  // E_CANCELLED, and none begins any more.
  virtual void shutDown() {}
};

}  // namespace maxdaw
