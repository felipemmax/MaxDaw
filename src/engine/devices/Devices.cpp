#include "engine/devices/Devices.h"

namespace maxdaw::devices {

namespace {

struct Entry {
  DeviceInfo info;
  std::unique_ptr<BuiltinDevice> (*create)();
};

const std::vector<Entry>& entries() {
  static const std::vector<Entry> all = {
      {{"synth", "MaxDaw Synth", true,
        "Polyphonic subtractive synth: 2 oscillators + noise, filter with envelope, amp ADSR, LFO; factory programs "
        "(Keys, Warm Pad, Sub Bass, Saw Bass, Lead, Pluck, Strings, Organ, Brass)"},
       createSynthDevice},
      {{"drums", "MaxDaw Drums", true,
        "Synthesised drum kit on the GM drum notes (kick 36, snare 38, hats 42/44/46, toms, clap, crash, ride, rim); "
        "separate outputs per group of pieces (plugin.setOutput)"},
       createDrumsDevice},
      {{"sampler", "MaxDaw Sampler", true,
        "Plays one audio file across the keyboard, or a folder of files named by note; set 'file' or 'folder' with "
        "plugin.setParam --valueText"},
       createSamplerDevice},
      {{"gain", "MaxDaw Gain", false, "Gain, pan, stereo width, polarity"}, createGainDevice},
      {{"eq", "MaxDaw EQ", false, "4-band EQ: low shelf, two peaks, high shelf, plus a low cut"}, createEqDevice},
      {{"compressor", "MaxDaw Compressor", false,
        "Stereo compressor with soft knee, makeup and dry/wet mix; a sidechain input for ducking (fx.setSidechain)"},
       createCompressorDevice},
      {{"limiter", "MaxDaw Limiter", false,
        "Look-ahead brickwall limiter (1.5 ms latency). The ceiling limits sample peaks: true (inter-sample) peaks "
        "can pass it by up to about 1 dB, so for a -1 dBTP target set the ceiling near -2 dB and check render's "
        "truePeakDb"},
       createLimiterDevice},
      {{"reverb", "MaxDaw Reverb", false, "Algorithmic reverb with pre-delay and wet low cut"}, createReverbDevice},
      {{"delay", "MaxDaw Delay", false, "Stereo / ping-pong delay with filtered feedback"}, createDelayDevice},
      {{"chorus", "MaxDaw Chorus", false, "Stereo chorus"}, createChorusDevice},
  };
  return all;
}

}  // namespace

const std::vector<DeviceInfo>& builtinDevices() {
  static const std::vector<DeviceInfo> infos = [] {
    std::vector<DeviceInfo> result;
    for (const auto& entry : entries()) result.push_back(entry.info);
    return result;
  }();
  return infos;
}

std::unique_ptr<BuiltinDevice> createBuiltinDevice(std::string_view name) {
  for (const auto& entry : entries())
    if (entry.info.name == name) return entry.create();
  return nullptr;
}

}  // namespace maxdaw::devices
