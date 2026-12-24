#include <array>
#include <cmath>

#include "engine/devices/BuiltinDevice.h"
#include "engine/devices/Devices.h"
#include "engine/devices/DspUtil.h"
#include "engine/plugins/PluginBuses.h"

// builtin:drums — a synthesised kit on the General MIDI percussion notes. Every
// piece is one voice that restarts when it is hit again; its noise generator is
// re-seeded on each hit, so a hit sounds the same wherever it falls in a render.
//
// Outputs 2..7 are the groups of pieces (kick, snare, ...). A group whose output is on
// plays there instead of on the main output; the drive saturates each output by itself.

namespace maxdaw::devices {

namespace {

enum Piece {
  kKick = 0, kSnare, kRim, kClap, kHat, kTomFloorLow, kTomFloorHigh, kTomLow, kTomMidLow, kTomMidHigh, kTomHigh,
  kCrash, kRide, kRideBell, kSplash, kChina, kCowbell, kTambourine, kPieceCount
};

enum Group { kGroupKick, kGroupSnare, kGroupHat, kGroupTom, kGroupCymbal, kGroupPerc, kGroupCount };

// Output names in the order of Group: group g plays on output g + 2.
const std::vector<std::string> kGroupOutputs = {"Kick", "Snare", "Hi-hat", "Toms", "Cymbals", "Percussion"};

struct PieceInfo {
  Group group;
  float pan;      // -1..1
  float baseHz;   // toms: pitch; cymbals: brightness reference
};

constexpr std::array<PieceInfo, kPieceCount> kPieces = {{
    {kGroupKick, 0.0f, 50.0f},     // kick
    {kGroupSnare, 0.0f, 185.0f},   // snare
    {kGroupSnare, -0.1f, 820.0f},  // rim
    {kGroupSnare, 0.1f, 1200.0f},  // clap
    {kGroupHat, 0.3f, 0.0f},       // hat (closed / pedal / open)
    {kGroupTom, 0.5f, 82.0f},      // floor tom low (41)
    {kGroupTom, 0.4f, 98.0f},      // floor tom high (43)
    {kGroupTom, 0.2f, 118.0f},     // low tom (45)
    {kGroupTom, 0.0f, 140.0f},     // low-mid tom (47)
    {kGroupTom, -0.2f, 165.0f},    // hi-mid tom (48)
    {kGroupTom, -0.4f, 196.0f},    // high tom (50)
    {kGroupCymbal, -0.4f, 1.0f},   // crash
    {kGroupCymbal, 0.4f, 1.0f},    // ride
    {kGroupCymbal, 0.4f, 1.0f},    // ride bell
    {kGroupCymbal, -0.2f, 1.0f},   // splash
    {kGroupCymbal, 0.5f, 1.0f},    // china
    {kGroupPerc, -0.3f, 540.0f},   // cowbell
    {kGroupPerc, 0.3f, 1.0f},      // tambourine
}};

// The classic six detuned square partials of an analogue cymbal.
constexpr std::array<float, 6> kMetalRatios = {1.0f, 1.4830f, 1.8005f, 2.5464f, 2.6306f, 3.8972f};

struct DrumVoice {
  bool active = false;
  double time = 0.0;  // seconds since the hit
  float velocity = 1.0f;
  float decayScale = 1.0f;  // hat: closed / pedal / open
  float phase = 0.0f, phase2 = 0.0f;
  std::array<float, 6> metal{};
  dsp::Noise noise;
  dsp::Biquad filterA, filterB;
};

int pieceForNote(int note, float& decayScale) {
  decayScale = 1.0f;
  switch (note) {
    case 35: case 36: return kKick;
    case 38: case 40: return kSnare;
    case 37: return kRim;
    case 39: return kClap;
    case 42: decayScale = 0.12f; return kHat;
    case 44: decayScale = 0.08f; return kHat;
    case 46: decayScale = 1.0f; return kHat;
    case 41: return kTomFloorLow;
    case 43: return kTomFloorHigh;
    case 45: return kTomLow;
    case 47: return kTomMidLow;
    case 48: return kTomMidHigh;
    case 50: return kTomHigh;
    case 49: case 57: return kCrash;
    case 51: case 59: return kRide;
    case 53: return kRideBell;
    case 55: return kSplash;
    case 52: return kChina;
    case 56: return kCowbell;
    case 54: return kTambourine;
    default: return -1;
  }
}

class DrumsDevice final : public BuiltinDevice {
 public:
  DrumsDevice() : BuiltinDevice("drums", "MaxDaw Drums", true, {.outputs = kGroupOutputs}) {
    level_ = addFloat("level", "Kit level", -40, 12, -3, "dB");
    kickLevel_ = addFloat("kickLevel", "Kick level", -40, 12, 0, "dB");
    kickTune_ = addFloat("kickTune", "Kick tune", -12, 12, 0, "st");
    kickDecay_ = addFloat("kickDecay", "Kick decay", 0.05f, 1.5f, 0.28f, "s", 0.3f);
    kickClick_ = addFloat("kickClick", "Kick click", 0, 1, 0.4f);
    snareLevel_ = addFloat("snareLevel", "Snare level", -40, 12, 0, "dB");
    snareTune_ = addFloat("snareTune", "Snare tune", -12, 12, 0, "st");
    snareSnap_ = addFloat("snareSnap", "Snare wires", 0, 1, 0.6f);
    snareDecay_ = addFloat("snareDecay", "Snare decay", 0.05f, 1.0f, 0.18f, "s", 0.25f);
    hatLevel_ = addFloat("hatLevel", "Hi-hat level", -40, 12, -4, "dB");
    hatDecay_ = addFloat("hatDecay", "Open hi-hat decay", 0.1f, 2.0f, 0.4f, "s", 0.5f);
    hatTone_ = addFloat("hatTone", "Hi-hat tone", 0, 1, 0.5f);
    tomLevel_ = addFloat("tomLevel", "Tom level", -40, 12, 0, "dB");
    tomTune_ = addFloat("tomTune", "Tom tune", -12, 12, 0, "st");
    tomDecay_ = addFloat("tomDecay", "Tom decay", 0.05f, 1.5f, 0.3f, "s", 0.35f);
    cymbalLevel_ = addFloat("cymbalLevel", "Cymbal level", -40, 12, -6, "dB");
    cymbalDecay_ = addFloat("cymbalDecay", "Cymbal decay", 0.2f, 4.0f, 1.2f, "s", 1.2f);
    percLevel_ = addFloat("percLevel", "Percussion level", -40, 12, -4, "dB");
    drive_ = addFloat("drive", "Drive", 0, 1, 0.15f);
    setPrograms(drumPrograms());
  }

  double getTailLengthSeconds() const override { return 2.0; }

  void prepareToPlay(double sampleRate, int) override {
    sampleRate_ = sampleRate;
    reset();
  }

  void reset() override {
    for (auto& voice : voices_) voice = DrumVoice{};
  }

  void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override {
    juce::ScopedNoDenormals noDenormals;
    const int numSamples = buffer.getNumSamples();
    buffer.clear();
    if (buffer.getNumChannels() < 1 || numSamples == 0) return;
    const Channels main{buffer.getWritePointer(0), buffer.getNumChannels() > 1 ? buffer.getWritePointer(1) : nullptr};
    outputs_.fill(main);
    for (int group = 0; group < kGroupCount; ++group) {
      const BusSpan span = outputSpan(*this, group + 2);
      if (span.count == 2 && span.first + 2 <= buffer.getNumChannels())
        outputs_[static_cast<std::size_t>(group)] = {buffer.getWritePointer(span.first), buffer.getWritePointer(span.first + 1)};
    }

    readParameters();
    int position = 0;
    for (const auto metadata : midi) {
      const int at = juce::jlimit(0, numSamples, metadata.samplePosition);
      if (at > position) render(main, position, at - position);
      position = at;
      const auto message = metadata.getMessage();
      if (message.isNoteOn())
        trigger(message.getNoteNumber(), message.getFloatVelocity());
      else if (message.isAllSoundOff())
        reset();
    }
    if (numSamples > position) render(main, position, numSamples - position);
  }

 private:
  struct Channels {
    float* left = nullptr;
    float* right = nullptr;  // nullptr when the buffer is mono
  };

  struct Settings {
    std::array<float, kGroupCount> groupGain{};
    float master = 1, kickTune = 1, kickDecay = 0.3f, kickClick = 0.4f;
    float snareTune = 1, snareSnap = 0.6f, snareDecay = 0.18f;
    float hatDecay = 0.4f, hatTone = 0.5f, tomTune = 1, tomDecay = 0.3f, cymbalDecay = 1.2f, drive = 0;
  };

  void readParameters() {
    Settings& s = settings_;
    s.master = dsp::dbToGain(level_->get());
    s.groupGain[kGroupKick] = dsp::dbToGain(kickLevel_->get());
    s.groupGain[kGroupSnare] = dsp::dbToGain(snareLevel_->get());
    s.groupGain[kGroupHat] = dsp::dbToGain(hatLevel_->get());
    s.groupGain[kGroupTom] = dsp::dbToGain(tomLevel_->get());
    s.groupGain[kGroupCymbal] = dsp::dbToGain(cymbalLevel_->get());
    s.groupGain[kGroupPerc] = dsp::dbToGain(percLevel_->get());
    s.kickTune = std::pow(2.0f, kickTune_->get() / 12.0f);
    s.kickDecay = kickDecay_->get();
    s.kickClick = kickClick_->get();
    s.snareTune = std::pow(2.0f, snareTune_->get() / 12.0f);
    s.snareSnap = snareSnap_->get();
    s.snareDecay = snareDecay_->get();
    s.hatDecay = hatDecay_->get();
    s.hatTone = hatTone_->get();
    s.tomTune = std::pow(2.0f, tomTune_->get() / 12.0f);
    s.tomDecay = tomDecay_->get();
    s.cymbalDecay = cymbalDecay_->get();
    s.drive = drive_->get();
  }

  void trigger(int note, float velocity) {
    float decayScale = 1.0f;
    const int piece = pieceForNote(note, decayScale);
    if (piece < 0) return;
    const Settings& s = settings_;
    DrumVoice& voice = voices_[static_cast<std::size_t>(piece)];
    voice = DrumVoice{};
    voice.active = true;
    voice.velocity = velocity * std::sqrt(velocity);
    voice.decayScale = decayScale;
    voice.noise.seed(0xC0FFEEu + static_cast<std::uint32_t>(piece) * 7919u);
    const double sr = sampleRate_;
    switch (piece) {
      case kSnare:
        voice.filterA.setHighPass(1400.0, 0.7, sr);
        voice.filterB.setLowPass(9000.0, 0.7, sr);
        break;
      case kRim:
        voice.filterA.setBandPass(1700.0, 3.0, sr);
        break;
      case kClap:
        voice.filterA.setBandPass(1200.0, 1.4, sr);
        voice.filterB.setHighPass(600.0, 0.7, sr);
        break;
      case kHat:
        voice.filterA.setHighPass(5500.0 + 4000.0 * s.hatTone, 0.8, sr);
        voice.filterB.setBandPass(9000.0 + 3000.0 * s.hatTone, 1.2, sr);
        break;
      case kCrash:
        voice.filterA.setHighPass(3200.0, 0.7, sr);
        voice.filterB.setBandPass(7000.0, 0.6, sr);
        break;
      case kSplash:
        voice.filterA.setHighPass(5000.0, 0.7, sr);
        voice.filterB.setBandPass(9000.0, 0.6, sr);
        break;
      case kChina:
        voice.filterA.setHighPass(2200.0, 0.7, sr);
        voice.filterB.setBandPass(4500.0, 0.8, sr);
        break;
      case kRide:
      case kRideBell:
        voice.filterA.setHighPass(2800.0, 0.7, sr);
        voice.filterB.setBandPass(5200.0, 1.5, sr);
        break;
      case kCowbell:
        voice.filterA.setBandPass(900.0, 2.5, sr);
        break;
      case kTambourine:
        voice.filterA.setHighPass(6500.0, 0.9, sr);
        break;
      default:
        voice.filterA.setLowPass(6000.0, 0.7, sr);  // kick click / tom stick noise
        break;
    }
  }

  // Sum of the six square partials at `baseHz`, in -1..1.
  float metallic(DrumVoice& voice, float baseHz) const {
    float sum = 0.0f;
    for (std::size_t i = 0; i < kMetalRatios.size(); ++i) {
      float& phase = voice.metal[i];
      phase += baseHz * kMetalRatios[i] / static_cast<float>(sampleRate_);
      if (phase >= 1.0f) phase -= 1.0f;
      sum += phase < 0.5f ? 1.0f : -1.0f;
    }
    return sum / 6.0f;
  }

  static float advance(float& phase, float hz, float sampleRate) {
    phase += hz / sampleRate;
    if (phase >= 1.0f) phase -= 1.0f;
    return std::sin(static_cast<float>(dsp::kTwoPi) * phase);
  }

  // One sample of `piece`; clears voice.active when it has decayed.
  float renderPiece(int piece, DrumVoice& voice) const {
    const Settings& s = settings_;
    const float sr = static_cast<float>(sampleRate_);
    const float t = static_cast<float>(voice.time);
    float out = 0.0f;
    float envelope = 0.0f;
    switch (piece) {
      case kKick: {
        const float hz = kPieces[kKick].baseHz * s.kickTune * (1.0f + 3.2f * std::exp(-t * 38.0f));
        envelope = std::exp(-t * 4.6f / s.kickDecay);
        const float body = advance(voice.phase, hz, sr) * envelope;
        const float click = voice.filterA.process(voice.noise.next()) * std::exp(-t * 350.0f) * s.kickClick;
        out = std::tanh((body + click) * 1.6f) * 0.9f;
        break;
      }
      case kSnare: {
        const float drop = 1.0f + 0.5f * std::exp(-t * 60.0f);
        const float toneEnv = std::exp(-t * 4.6f / (s.snareDecay * 0.7f));
        const float tone = (advance(voice.phase, kPieces[kSnare].baseHz * s.snareTune * drop, sr) +
                            0.6f * advance(voice.phase2, 330.0f * s.snareTune * drop, sr)) * toneEnv * 0.5f;
        envelope = std::exp(-t * 4.6f / s.snareDecay);
        const float wires = voice.filterB.process(voice.filterA.process(voice.noise.next())) * envelope * s.snareSnap;
        out = (tone + wires) * 0.9f;
        envelope = std::max(envelope, toneEnv);
        break;
      }
      case kRim: {
        envelope = std::exp(-t * 90.0f);
        out = (voice.filterA.process(voice.noise.next()) * 2.0f + advance(voice.phase, kPieces[kRim].baseHz, sr) * 0.6f) * envelope;
        break;
      }
      case kClap: {
        // Three quick bursts, then the room tail.
        float bursts = 0.0f;
        for (int i = 0; i < 3; ++i) {
          const float since = t - 0.011f * static_cast<float>(i);
          if (since >= 0.0f) bursts = std::max(bursts, std::exp(-since * 220.0f));
        }
        const float tail = t >= 0.03f ? std::exp(-(t - 0.03f) * 22.0f) * 0.7f : 0.0f;
        envelope = std::max(bursts, tail);
        out = voice.filterB.process(voice.filterA.process(voice.noise.next())) * envelope * 2.2f;
        if (t < 0.035f) envelope = 1.0f;  // keep alive between bursts
        break;
      }
      case kHat: {
        const float decay = std::max(s.hatDecay * voice.decayScale, 0.02f);
        envelope = std::exp(-t * 4.6f / decay);
        const float source = metallic(voice, 420.0f) * 0.6f + voice.noise.next() * 0.5f;
        out = (voice.filterA.process(source) + voice.filterB.process(source) * 0.8f) * envelope * 0.8f;
        break;
      }
      case kTomFloorLow: case kTomFloorHigh: case kTomLow: case kTomMidLow: case kTomMidHigh: case kTomHigh: {
        const float hz = kPieces[static_cast<std::size_t>(piece)].baseHz * s.tomTune * (1.0f + 0.7f * std::exp(-t * 28.0f));
        envelope = std::exp(-t * 4.6f / s.tomDecay);
        const float stick = voice.filterA.process(voice.noise.next()) * std::exp(-t * 180.0f) * 0.3f;
        out = (advance(voice.phase, hz, sr) * envelope + stick) * 0.9f;
        break;
      }
      case kCrash: case kSplash: case kChina: {
        const float decay = s.cymbalDecay * (piece == kSplash ? 0.4f : piece == kChina ? 0.7f : 1.0f);
        envelope = std::exp(-t * 4.6f / decay);
        const float base = piece == kChina ? 310.0f : piece == kSplash ? 520.0f : 380.0f;
        const float source = metallic(voice, base) * 0.5f + voice.noise.next() * 0.7f;
        const float attack = 1.0f + 1.5f * std::exp(-t * 40.0f);
        out = (voice.filterA.process(source) * 0.6f + voice.filterB.process(source)) * envelope * attack * 0.5f;
        break;
      }
      case kRide: case kRideBell: {
        const bool bell = piece == kRideBell;
        envelope = std::exp(-t * 4.6f / (s.cymbalDecay * (bell ? 0.8f : 1.1f)));
        const float source = metallic(voice, bell ? 560.0f : 470.0f) * 0.8f + voice.noise.next() * (bell ? 0.1f : 0.3f);
        const float ping = (1.0f + 2.0f * std::exp(-t * 55.0f)) * (bell ? 1.3f : 1.0f);
        out = (voice.filterA.process(source) * 0.3f + voice.filterB.process(source)) * envelope * ping * 0.45f;
        break;
      }
      case kCowbell: {
        envelope = std::exp(-t * 11.0f);
        voice.phase += 540.0f / sr;
        if (voice.phase >= 1.0f) voice.phase -= 1.0f;
        voice.phase2 += 800.0f / sr;
        if (voice.phase2 >= 1.0f) voice.phase2 -= 1.0f;
        const float squares = (voice.phase < 0.5f ? 1.0f : -1.0f) + (voice.phase2 < 0.5f ? 1.0f : -1.0f);
        out = voice.filterA.process(squares) * envelope * 0.7f;
        break;
      }
      case kTambourine: {
        envelope = std::exp(-t * 16.0f);
        const float jingle = 0.6f + 0.4f * std::sin(static_cast<float>(dsp::kTwoPi) * 42.0f * t);
        out = voice.filterA.process(voice.noise.next() * 0.7f + metallic(voice, 900.0f) * 0.5f) * envelope * jingle;
        break;
      }
      default:
        break;
    }
    voice.time += 1.0 / sampleRate_;
    if (envelope < 2.0e-4f) voice.active = false;
    return out * voice.velocity;
  }

  void render(const Channels& main, int start, int count) {
    const Settings& s = settings_;
    for (int piece = 0; piece < kPieceCount; ++piece) {
      DrumVoice& voice = voices_[static_cast<std::size_t>(piece)];
      if (!voice.active) continue;
      const PieceInfo& info = kPieces[static_cast<std::size_t>(piece)];
      const float gain = s.master * s.groupGain[info.group];
      const float gainL = gain * (1.0f - std::max(info.pan, 0.0f) * 0.6f);
      const float gainR = gain * (1.0f + std::min(info.pan, 0.0f) * 0.6f);
      const Channels& out = outputs_[static_cast<std::size_t>(info.group)];
      for (int i = 0; i < count && voice.active; ++i) {
        const float sample = renderPiece(piece, voice);
        out.left[start + i] += sample * gainL;
        if (out.right != nullptr) out.right[start + i] += sample * gainR;
      }
    }
    if (s.drive <= 0.0f) return;
    saturate(main, start, count);
    for (const auto& out : outputs_)
      if (out.left != main.left) saturate(out, start, count);
  }

  // Gentle saturation of an output's mix, level-compensated.
  void saturate(const Channels& out, int start, int count) const {
    const Settings& s = settings_;
    const float driveGain = 1.0f + 4.0f * s.drive;
    const float makeup = 1.0f / std::tanh(driveGain);
    for (int i = 0; i < count; ++i) {
      out.left[start + i] = std::tanh(out.left[start + i] * driveGain) * makeup / driveGain * (1.0f + s.drive);
      if (out.right != nullptr) out.right[start + i] = std::tanh(out.right[start + i] * driveGain) * makeup / driveGain * (1.0f + s.drive);
    }
  }

  FloatParameter *level_, *kickLevel_, *kickTune_, *kickDecay_, *kickClick_;
  FloatParameter *snareLevel_, *snareTune_, *snareSnap_, *snareDecay_;
  FloatParameter *hatLevel_, *hatDecay_, *hatTone_, *tomLevel_, *tomTune_, *tomDecay_;
  FloatParameter *cymbalLevel_, *cymbalDecay_, *percLevel_, *drive_;

  double sampleRate_ = 48000.0;
  Settings settings_;
  std::array<Channels, kGroupCount> outputs_;  // where each group plays this block
  std::array<DrumVoice, kPieceCount> voices_;
};

}  // namespace

std::vector<Program> drumPrograms() {
  return {
      {"Standard Kit", {},
       "General-purpose synthesised drum kit on the GM drum notes: kick 36, snare 38, closed hat 42, open hat 46, "
       "toms 41-50, crash 49, ride 51, clap 39, rim 37.",
       {"drums", "kit", "acoustic-style", "general"}, 35, 59},
      {"Tight Kit",
       {{"kickDecay", 0.16f}, {"kickClick", 0.7f}, {"snareDecay", 0.11f}, {"snareSnap", 0.8f}, {"snareTune", 2.0f},
        {"hatDecay", 0.2f}, {"tomDecay", 0.18f}, {"cymbalDecay", 0.7f}, {"drive", 0.25f}},
       "Short, dry, punchy kit for funk, pop and fast patterns.",
       {"drums", "kit", "tight", "dry", "funk"}, 35, 59},
      {"Deep 808",
       {{"kickTune", -5.0f}, {"kickDecay", 0.9f}, {"kickClick", 0.1f}, {"snareTune", -2.0f}, {"snareSnap", 0.85f},
        {"snareDecay", 0.22f}, {"hatTone", 0.8f}, {"hatDecay", 0.5f}, {"tomTune", -3.0f}, {"tomDecay", 0.5f},
        {"cymbalDecay", 1.6f}, {"drive", 0.3f}},
       "Drum-machine kit with a long booming kick and bright hats, for hip-hop, trap and electronic styles.",
       {"drums", "kit", "808", "electronic", "hip-hop", "trap"}, 35, 59},
  };
}

const std::vector<DrumNote>& drumNotes() {
  static const std::vector<DrumNote> notes = {
      {35, "Kick (alt)"},     {36, "Kick"},          {37, "Rim / side stick"}, {38, "Snare"},
      {39, "Clap"},           {40, "Snare (alt)"},   {41, "Floor tom low"},    {42, "Hi-hat closed"},
      {43, "Floor tom high"}, {44, "Hi-hat pedal"},  {45, "Tom low"},          {46, "Hi-hat open"},
      {47, "Tom low-mid"},    {48, "Tom hi-mid"},    {49, "Crash"},            {50, "Tom high"},
      {51, "Ride"},           {52, "China"},         {53, "Ride bell"},        {54, "Tambourine"},
      {55, "Splash"},         {56, "Cowbell"},       {57, "Crash 2"},          {59, "Ride 2"},
  };
  return notes;
}

std::unique_ptr<BuiltinDevice> createDrumsDevice() { return std::make_unique<DrumsDevice>(); }

}  // namespace maxdaw::devices
