#include "engine/plugins/PluginPlayHead.h"

namespace maxdaw {

namespace {

juce::AudioPlayHead::PositionInfo stoppedAtStart() {
  juce::AudioPlayHead::PositionInfo position;
  position.setTimeInSamples(0);
  position.setTimeInSeconds(0.0);
  position.setPpqPosition(0.0);
  position.setPpqPositionOfLastBarStart(0.0);
  position.setBpm(120.0);
  position.setTimeSignature(juce::AudioPlayHead::TimeSignature{4, 4});
  position.setIsPlaying(false);
  return position;
}

thread_local juce::AudioPlayHead::PositionInfo threadPosition = stoppedAtStart();

}  // namespace

PluginPlayHead& PluginPlayHead::instance() {
  static PluginPlayHead playHead;
  return playHead;
}

void PluginPlayHead::setPosition(const PositionInfo& position) { threadPosition = position; }

juce::Optional<juce::AudioPlayHead::PositionInfo> PluginPlayHead::getPosition() const { return threadPosition; }

}  // namespace maxdaw
