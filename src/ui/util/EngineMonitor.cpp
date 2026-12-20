#include "ui/util/EngineMonitor.h"

namespace maxdaw::ui {

namespace {

EngineMonitor::Levels readLevels(const json& entry) {
  EngineMonitor::Levels levels;
  if (!entry.is_object()) return levels;
  const auto peak = entry.find("peakDb");
  if (peak == entry.end()) return levels;
  if (peak->is_array() && !peak->empty()) {
    if ((*peak)[0].is_number()) levels.left = (*peak)[0].get<float>();
    levels.right = peak->size() > 1 && (*peak)[1].is_number() ? (*peak)[1].get<float>() : levels.left;
  } else if (peak->is_number()) {
    levels.left = levels.right = peak->get<float>();
  }
  return levels;
}

}  // namespace

EngineMonitor::EngineMonitor(const UiContext& context, UiState& state) : context_(context), state_(state) {
  pollTransport();
  startTimerHz(30);
}

EngineMonitor::~EngineMonitor() {
  stopTimer();
  // Only detach from the transport we attached to if the engine still has it.
  if (attached_ != nullptr && context_.engine.transport() == attached_) attached_->removeListener(this);
}

EngineMonitor::Levels EngineMonitor::levels(const std::string& id) const {
  const auto it = levels_.find(id);
  return it == levels_.end() ? Levels{} : it->second;
}

void EngineMonitor::refreshNow() { pollTransport(); }

void EngineMonitor::timerCallback() {
  pollTransport();
  pollMeters();
}

void EngineMonitor::transportChanged() { pollTransport(); }

void EngineMonitor::pollTransport() {
  TransportService* transport = context_.engine.transport();
  if (transport != attached_) {
    if (transport != nullptr) transport->addListener(this);
    attached_ = transport;
  }
  bool playing = false;
  bool recording = false;
  double position = state_.fallbackCursor;
  if (transport != nullptr) {
    try {
      playing = transport->isPlaying();
      recording = transport->isRecording();
      position = transport->positionBeats();
    } catch (const std::exception&) {
      // A transport that cannot answer is treated as stopped.
    }
  }
  if (playing != playing_ || recording != recording_) {
    playing_ = playing;
    recording_ = recording;
    listeners_.call([](Listener& l) { l.transportStateChanged(); });
  }
  if (position != position_) {
    position_ = position;
    listeners_.call([&](Listener& l) { l.positionChanged(position_); });
  }
}

void EngineMonitor::pollMeters() {
  TransportService* transport = context_.engine.transport();
  json raw;
  if (transport != nullptr) {
    try {
      raw = transport->meterLevels();
    } catch (const std::exception&) {
      raw = json();
    }
  }
  const bool live = raw.is_object() && !raw.empty();
  // Nothing running and nothing left to decay: do not wake every meter up 30x a second.
  // (Listeners keep being told for a few seconds after the last live reading so
  // meters can fall back and drop their peak-hold marks.)
  if (!live && idleTicks_ > kIdleTicksBeforeSleep) return;
  idleTicks_ = live ? 0 : idleTicks_ + 1;
  levels_.clear();
  if (live) {
    if (const auto master = raw.find("master"); master != raw.end()) levels_["master"] = readLevels(*master);
    if (const auto tracks = raw.find("tracks"); tracks != raw.end() && tracks->is_object())
      for (auto it = tracks->begin(); it != tracks->end(); ++it) levels_[it.key()] = readLevels(it.value());
  }
  listeners_.call([](Listener& l) { l.metersUpdated(); });
}

}  // namespace maxdaw::ui
