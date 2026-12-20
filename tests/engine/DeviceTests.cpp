#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "PluginTestSupport.h"

using namespace maxdaw;
using namespace maxdaw::test;
using Catch::Approx;

namespace {

std::unique_ptr<devices::BuiltinDevice> device(const char* name) {
  auto created = devices::createBuiltinDevice(name);
  REQUIRE(created != nullptr);
  return created;
}

// A plain sine patch, so the pitch can be read from zero crossings.
void makeSinePatch(juce::AudioProcessor& synth) {
  setReal(synth, "osc1Wave", 0);
  setReal(synth, "osc2Level", 0);
  setReal(synth, "cutoff", 20000);
  setReal(synth, "filterEnv", 0);
  setReal(synth, "sustain", 1);
  setReal(synth, "vibrato", 0);
}

}  // namespace

TEST_CASE("every built-in device exists, is stereo and has parameters", "[devices]") {
  const std::vector<std::string> expected = {"synth", "drums", "sampler", "gain", "eq", "compressor", "limiter", "reverb", "delay", "chorus"};
  std::vector<std::string> names;
  for (const auto& info : devices::builtinDevices()) names.push_back(info.name);
  CHECK(names == expected);

  for (const auto& info : devices::builtinDevices()) {
    INFO(info.name);
    auto created = device(info.name.c_str());
    CHECK(created->isInstrument() == info.instrument);
    CHECK(created->acceptsMidi() == info.instrument);
    CHECK(created->getTotalNumOutputChannels() == 2);
    CHECK(created->getTotalNumInputChannels() == (info.instrument ? 0 : 2));
    CHECK(created->getParameters().size() >= 3);
    CHECK_FALSE(info.description.empty());
    CHECK(devices::createBuiltinDevice("nope") == nullptr);
  }
}

TEST_CASE("builtin:synth plays the right pitch, releases and is deterministic", "[devices]") {
  auto synth = device("synth");
  makeSinePatch(*synth);
  const std::vector<MidiEvent> events = {noteOn(0.0, 69), noteOff(0.5, 69)};
  const auto audio = renderProcessor(*synth, events, 1.5);

  CHECK(peakOf(audio, 0.1, 0.5) > 0.05f);
  CHECK(frequencyOf(audio, 0.1, 0.5) == Approx(440.0).margin(1.0));
  CHECK(peakOf(audio, 1.3, 1.5) < 1.0e-3f);  // released

  // An octave up doubles the frequency.
  auto other = device("synth");
  makeSinePatch(*other);
  const auto octave = renderProcessor(*other, {noteOn(0.0, 81)}, 0.5);
  CHECK(frequencyOf(octave, 0.1, 0.5) == Approx(880.0).margin(2.0));

  // Same input, same samples: a second instance, and the same one after reset().
  auto twin = device("synth");
  makeSinePatch(*twin);
  CHECK(identical(audio, renderProcessor(*twin, events, 1.5)));
  synth->reset();
  CHECK(identical(audio, renderProcessor(*synth, events, 1.5, nullptr, false)));
}

TEST_CASE("builtin:synth factory programs sound different and are polyphonic", "[devices]") {
  auto synth = device("synth");
  REQUIRE(synth->getNumPrograms() >= 6);
  const std::vector<MidiEvent> chord = {noteOn(0.0, 48), noteOn(0.0, 55), noteOn(0.0, 64), noteOff(0.8, 48), noteOff(0.8, 55), noteOff(0.8, 64)};
  std::vector<juce::AudioBuffer<float>> renders;
  std::vector<std::string> names;
  for (int program = 0; program < synth->getNumPrograms(); ++program) {
    auto instance = device("synth");
    instance->setCurrentProgram(program);
    CHECK(instance->getCurrentProgram() == program);
    names.push_back(instance->getProgramName(program).toStdString());
    renders.push_back(renderProcessor(*instance, chord, 1.0));
    INFO(names.back());
    CHECK(peakOf(renders.back()) > 0.01f);
    CHECK(peakOf(renders.back()) < 1.0f);  // a three-note chord must not clip
  }
  for (std::size_t a = 0; a < renders.size(); ++a)
    for (std::size_t b = a + 1; b < renders.size(); ++b) CHECK_FALSE(identical(renders[a], renders[b]));
  CHECK(std::find(names.begin(), names.end(), "Warm Pad") != names.end());
  CHECK(std::find(names.begin(), names.end(), "Sub Bass") != names.end());

  // More notes than voices: the oldest are stolen, nothing breaks.
  std::vector<MidiEvent> many;
  for (int i = 0; i < 40; ++i) many.push_back(noteOn(0.01 * i, 40 + i));
  const auto crowded = renderProcessor(*device("synth"), many, 1.0);
  CHECK(peakOf(crowded) > 0.01f);
  CHECK(std::isfinite(peakOf(crowded)));
}

TEST_CASE("builtin:synth follows pitch bend, sustain pedal and all-notes-off", "[devices]") {
  auto synth = device("synth");
  makeSinePatch(*synth);
  const auto bent = renderProcessor(*synth, {noteOn(0.0, 69), {0.0, juce::MidiMessage::pitchWheel(1, 16383)}}, 0.5);
  CHECK(frequencyOf(bent, 0.1, 0.5) == Approx(440.0 * std::pow(2.0, 2.0 / 12.0)).margin(2.0));

  auto pedalled = device("synth");
  makeSinePatch(*pedalled);
  const auto held = renderProcessor(*pedalled,
                                    {{0.0, juce::MidiMessage::controllerEvent(1, 64, 127)}, noteOn(0.0, 60), noteOff(0.2, 60),
                                     {1.0, juce::MidiMessage::controllerEvent(1, 64, 0)}},
                                    2.0);
  CHECK(peakOf(held, 0.7, 1.0) > 0.05f);    // the pedal holds the released key
  CHECK(peakOf(held, 1.8, 2.0) < 1.0e-3f);  // pedal up: released

  auto panicked = device("synth");
  const auto silenced = renderProcessor(*panicked, {noteOn(0.0, 60), {0.3, juce::MidiMessage::allSoundOff(1)}}, 0.6);
  CHECK(peakOf(silenced, 0.35, 0.6) == 0.0f);
}

TEST_CASE("builtin:drums plays the GM kit pieces deterministically", "[devices]") {
  auto drums = device("drums");
  const auto kick = renderProcessor(*drums, {noteOn(0.0, 36)}, 1.0);
  CHECK(peakOf(kick, 0.0, 0.2) > 0.1f);
  CHECK(peakOf(kick) < 1.0f);

  const auto hat = renderProcessor(*device("drums"), {noteOn(0.0, 42)}, 0.5);
  CHECK(peakOf(hat, 0.0, 0.1) > 0.01f);
  // A kick is low, a hi-hat is bright.
  CHECK(frequencyOf(kick, 0.05, 0.25) < 200.0);
  CHECK(frequencyOf(hat, 0.0, 0.04) > 3000.0);
  // A closed hat is short, an open one rings; closing it again chokes the open one.
  const auto open = renderProcessor(*device("drums"), {noteOn(0.0, 46)}, 0.5);
  CHECK(peakOf(open, 0.2, 0.3) > 10.0f * peakOf(hat, 0.2, 0.3));
  const auto choked = renderProcessor(*device("drums"), {noteOn(0.0, 46), noteOn(0.1, 42)}, 0.5);
  CHECK(peakOf(choked, 0.25, 0.3) < 0.2f * peakOf(open, 0.25, 0.3));

  for (const int note : {35, 36, 37, 38, 39, 40, 41, 42, 43, 44, 45, 46, 47, 48, 49, 50, 51, 52, 53, 54, 55, 56, 57, 59}) {
    INFO("note " << note);
    const auto hit = renderProcessor(*device("drums"), {noteOn(0.0, note)}, 0.3);
    CHECK(peakOf(hit) > 0.01f);
    CHECK(peakOf(hit) < 1.5f);
  }
  CHECK(peakOf(renderProcessor(*device("drums"), {noteOn(0.0, 90)}, 0.3)) == 0.0f);  // not a kit piece

  // Velocity matters; a pattern renders the same twice.
  const auto soft = renderProcessor(*device("drums"), {noteOn(0.0, 38, 40)}, 0.3);
  const auto loud = renderProcessor(*device("drums"), {noteOn(0.0, 38, 120)}, 0.3);
  CHECK(peakOf(loud) > 2.0f * peakOf(soft));
  const std::vector<MidiEvent> pattern = {noteOn(0.0, 36), noteOn(0.0, 42), noteOn(0.25, 42), noteOn(0.5, 38), noteOn(0.5, 42), noteOn(0.75, 46), noteOn(0.9, 49)};
  CHECK(identical(renderProcessor(*device("drums"), pattern, 1.5), renderProcessor(*device("drums"), pattern, 1.5)));

  // Programs change the sound.
  auto deep = device("drums");
  REQUIRE(deep->getNumPrograms() >= 3);
  deep->setCurrentProgram(2);
  CHECK_FALSE(identical(kick, renderProcessor(*deep, {noteOn(0.0, 36)}, 1.0)));
}

TEST_CASE("builtin:sampler maps one file across the keyboard and a folder by note name", "[devices]") {
  TempDir dir;
  writeSineWav(dir.path() / "tone.wav", 440.0, 1.0);

  auto sampler = device("sampler");
  CHECK(peakOf(renderProcessor(*sampler, {noteOn(0.0, 69)}, 0.3)) == 0.0f);  // nothing loaded: silent, not a crash
  sampler->setProperty("file", files::toUtf8(dir.path() / "tone.wav"));
  setReal(*sampler, "rootNote", 69);
  CHECK(sampler->property("file") == files::toUtf8(dir.path() / "tone.wav"));

  const auto unison = renderProcessor(*sampler, {noteOn(0.0, 69), noteOff(0.4, 69)}, 1.0);
  CHECK(peakOf(unison, 0.05, 0.4) > 0.2f);
  CHECK(frequencyOf(unison, 0.05, 0.4) == Approx(440.0).margin(1.0));
  CHECK(peakOf(unison, 0.9, 1.0) < 1.0e-3f);
  const auto octaveUp = renderProcessor(*sampler, {noteOn(0.0, 81)}, 0.4);
  CHECK(frequencyOf(octaveUp, 0.05, 0.35) == Approx(880.0).margin(2.0));
  const auto fifthDown = renderProcessor(*sampler, {noteOn(0.0, 62)}, 0.4);
  CHECK(frequencyOf(fifthDown, 0.05, 0.35) == Approx(440.0 * std::pow(2.0, -7.0 / 12.0)).margin(1.5));
  CHECK(identical(octaveUp, renderProcessor(*sampler, {noteOn(0.0, 81)}, 0.4)));

  // The state carries the file and the settings.
  juce::MemoryBlock state;
  sampler->getStateInformation(state);
  auto restored = device("sampler");
  restored->setStateInformation(state.getData(), static_cast<int>(state.getSize()));
  CHECK(restored->property("file") == sampler->property("file"));
  CHECK(realValue(*restored, "rootNote") == 69.0f);
  // Bit-identical: a reloaded project renders exactly like the one that was saved.
  CHECK(identical(octaveUp, renderProcessor(*restored, {noteOn(0.0, 81)}, 0.4)));

  // Folder: each key plays the nearest named sample at its own pitch.
  TempDir folder;
  writeSineWav(folder.path() / "Piano A3.wav", 220.0, 1.0);
  writeSineWav(folder.path() / "Piano_A5.wav", 880.0, 1.0);
  writeSineWav(folder.path() / "readme-no-note.wav", 100.0, 0.1);
  auto multi = device("sampler");
  multi->setProperty("folder", folder.utf8());
  CHECK(frequencyOf(renderProcessor(*multi, {noteOn(0.0, 57)}, 0.4), 0.05, 0.35) == Approx(220.0).margin(1.0));
  CHECK(frequencyOf(renderProcessor(*multi, {noteOn(0.0, 81)}, 0.4), 0.05, 0.35) == Approx(880.0).margin(2.0));
  CHECK(frequencyOf(renderProcessor(*multi, {noteOn(0.0, 59)}, 0.4), 0.05, 0.35) == Approx(246.94).margin(1.5));  // B3 from A3

  // Errors are reported, not swallowed.
  CHECK(expectError([&] { multi->setProperty("file", files::toUtf8(dir.path() / "missing.wav")); }).code == errc::notFound);
  CHECK(expectError([&] { multi->setProperty("folder", dir.utf8()); }).code == errc::invalid);
  CHECK(expectError([&] { multi->setProperty("nope", "x"); }).code == errc::notFound);
  // A state pointing at a file that is gone still loads (silent) and keeps the path.
  const std::string lost = json{{"device", "sampler"}, {"file", "Z:/gone/sample.wav"}}.dump();
  auto orphan = device("sampler");
  orphan->setStateInformation(lost.data(), static_cast<int>(lost.size()));
  CHECK(orphan->property("file") == "Z:/gone/sample.wav");
  CHECK(peakOf(renderProcessor(*orphan, {noteOn(0.0, 60)}, 0.2)) == 0.0f);
}

TEST_CASE("built-in effects do what their parameters say", "[devices]") {
  const auto tone = sineBuffer(1000.0, 1.0, 0.5f);

  SECTION("gain") {
    auto gain = device("gain");
    setReal(*gain, "gain", -6.0f);
    const auto out = renderProcessor(*gain, {}, 1.0, &tone);
    CHECK(peakOf(out, 0.5, 1.0) == Approx(0.5 * std::pow(10.0, -6.0 / 20.0)).margin(0.005));
    auto panned = device("gain");
    setReal(*panned, "pan", 1.0f);
    const auto right = renderProcessor(*panned, {}, 0.5, &tone);
    CHECK(right.getMagnitude(0, 12000, 12000) < 1.0e-4f);
    CHECK(right.getMagnitude(1, 12000, 12000) == Approx(0.5).margin(0.005));
  }
  SECTION("eq") {
    auto flat = device("eq");
    CHECK(peakOf(renderProcessor(*flat, {}, 1.0, &tone), 0.5, 1.0) == Approx(0.5).margin(0.01));
    auto boosted = device("eq");
    setReal(*boosted, "highMidFreq", 1000.0f);
    setReal(*boosted, "highMidGain", 12.0f);
    CHECK(peakOf(renderProcessor(*boosted, {}, 1.0, &tone), 0.5, 1.0) == Approx(0.5 * std::pow(10.0, 12.0 / 20.0)).margin(0.05));
    auto cut = device("eq");
    setReal(*cut, "highFreq", 1000.0f);
    setReal(*cut, "highGain", -24.0f);
    const auto high = sineBuffer(10000.0, 1.0, 0.5f);
    CHECK(peakOf(renderProcessor(*cut, {}, 1.0, &high), 0.5, 1.0) < 0.06f);
    auto lowCut = device("eq");
    setReal(*lowCut, "lowCut", 500.0f);
    const auto low = sineBuffer(50.0, 1.0, 0.5f);
    CHECK(peakOf(renderProcessor(*lowCut, {}, 1.0, &low), 0.5, 1.0) < 0.02f);
  }
  SECTION("compressor") {
    auto compressor = device("compressor");
    setReal(*compressor, "threshold", -30.0f);
    setReal(*compressor, "ratio", 10.0f);
    setReal(*compressor, "knee", 0.0f);
    const auto out = renderProcessor(*compressor, {}, 1.0, &tone);
    // -6 dBFS in, 24 dB over the threshold at 10:1 -> 21.6 dB of reduction.
    CHECK(20.0 * std::log10(peakOf(out, 0.6, 1.0)) == Approx(-6.02 - 21.6).margin(0.7));
    auto quiet = device("compressor");
    const auto soft = sineBuffer(1000.0, 1.0, 0.01f);
    CHECK(peakOf(renderProcessor(*quiet, {}, 1.0, &soft), 0.5, 1.0) == Approx(0.01).margin(0.0005));  // below threshold: untouched
  }
  SECTION("limiter") {
    auto limiter = device("limiter");
    setReal(*limiter, "input", 18.0f);
    setReal(*limiter, "ceiling", -1.0f);
    const auto out = renderProcessor(*limiter, {}, 1.0, &tone);
    const float ceiling = std::pow(10.0f, -1.0f / 20.0f);
    CHECK(peakOf(out) <= ceiling + 1.0e-5f);
    CHECK(peakOf(out, 0.5, 1.0) > ceiling * 0.9f);
    CHECK(limiter->getLatencySamples() > 0);
    auto transparent = device("limiter");
    const auto soft = sineBuffer(1000.0, 1.0, 0.1f);
    CHECK(peakOf(renderProcessor(*transparent, {}, 1.0, &soft), 0.5, 1.0) == Approx(0.1).margin(0.001));
  }
  SECTION("reverb") {
    auto reverb = device("reverb");
    setReal(*reverb, "mix", 0.5f);
    const auto burst = sineBuffer(1000.0, 0.2, 0.5f);
    const auto out = renderProcessor(*reverb, {}, 1.5, &burst);
    CHECK(peakOf(out, 0.4, 0.8) > 0.002f);  // the tail outlives the input
    CHECK(reverb->getTailLengthSeconds() > 1.0);
    auto dry = device("reverb");
    setReal(*dry, "mix", 0.0f);
    CHECK(peakOf(renderProcessor(*dry, {}, 1.5, &burst), 0.4, 0.8) == 0.0f);
  }
  SECTION("delay") {
    auto delay = device("delay");
    setReal(*delay, "time", 250.0f);
    setReal(*delay, "feedback", 0.0f);
    setReal(*delay, "mix", 0.5f);
    const auto click = sineBuffer(1000.0, 0.05, 0.8f);
    const auto out = renderProcessor(*delay, {}, 1.0, &click);
    CHECK(peakOf(out, 0.0, 0.05) > 0.3f);      // dry
    CHECK(peakOf(out, 0.1, 0.24) < 1.0e-3f);   // gap
    CHECK(peakOf(out, 0.25, 0.31) > 0.2f);     // the echo, 250 ms later
    CHECK(peakOf(out, 0.4, 1.0) < 1.0e-3f);    // no feedback: one echo only
    auto pingPong = device("delay");
    setReal(*pingPong, "time", 100.0f);
    setReal(*pingPong, "feedback", 0.6f);
    setReal(*pingPong, "mix", 1.0f);
    setReal(*pingPong, "pingPong", 1.0f);
    const auto bounced = renderProcessor(*pingPong, {}, 1.0, &click);
    CHECK(bounced.getMagnitude(0, 4800, 2400) > 5.0f * bounced.getMagnitude(1, 4800, 2400));   // first echo left
    CHECK(bounced.getMagnitude(1, 9600, 2400) > 5.0f * bounced.getMagnitude(0, 9600, 2400));   // second echo right
  }
  SECTION("chorus") {
    auto chorus = device("chorus");
    const auto out = renderProcessor(*chorus, {}, 1.0, &tone);
    CHECK_FALSE(identical(out, tone));
    CHECK(peakOf(out, 0.5, 1.0) > 0.2f);
    CHECK(identical(out, renderProcessor(*device("chorus"), {}, 1.0, &tone)));
  }
}

TEST_CASE("built-in effects are silent on silence and deterministic", "[devices]") {
  juce::Random random(42);
  juce::AudioBuffer<float> noise(2, static_cast<int>(kRate / 2));
  for (int ch = 0; ch < 2; ++ch)
    for (int i = 0; i < noise.getNumSamples(); ++i) noise.setSample(ch, i, random.nextFloat() * 0.6f - 0.3f);

  for (const auto& info : devices::builtinDevices()) {
    if (info.instrument) continue;
    INFO(info.name);
    CHECK(peakOf(renderProcessor(*device(info.name.c_str()), {}, 0.5)) == 0.0f);
    auto first = device(info.name.c_str());
    const auto a = renderProcessor(*first, {}, 1.0, &noise);
    CHECK(identical(a, renderProcessor(*device(info.name.c_str()), {}, 1.0, &noise)));
    CHECK(std::isfinite(peakOf(a)));
    first->reset();
    CHECK(identical(a, renderProcessor(*first, {}, 1.0, &noise, false)));
  }
}

TEST_CASE("device state round-trips parameters and programs", "[devices]") {
  for (const auto& info : devices::builtinDevices()) {
    INFO(info.name);
    auto original = device(info.name.c_str());
    if (original->getNumPrograms() > 1) original->setCurrentProgram(1);
    // Move every parameter somewhere else.
    int index = 0;
    for (auto* parameter : original->getParameters()) parameter->setValueNotifyingHost(0.15f + 0.07f * static_cast<float>(index++ % 10));
    juce::MemoryBlock state;
    original->getStateInformation(state);
    REQUIRE(state.getSize() > 0);
    CHECK(json::parse(state.toString().toStdString()).at("device") == info.name);  // readable JSON

    auto copy = device(info.name.c_str());
    copy->setStateInformation(state.getData(), static_cast<int>(state.getSize()));
    CHECK(copy->getCurrentProgram() == original->getCurrentProgram());
    for (int i = 0; i < original->getParameters().size(); ++i) {
      // Compared in real-world units: a switch stores on/off, not the 0..1 it was given.
      auto* a = dynamic_cast<juce::RangedAudioParameter*>(original->getParameters()[i]);
      auto* b = dynamic_cast<juce::RangedAudioParameter*>(copy->getParameters()[i]);
      REQUIRE(a != nullptr);
      REQUIRE(b != nullptr);
      CHECK(b->convertFrom0to1(b->getValue()) == a->convertFrom0to1(a->getValue()));
    }
    // Garbage is ignored, not fatal.
    const std::string garbage = "not json at all";
    copy->setStateInformation(garbage.data(), static_cast<int>(garbage.size()));
    CHECK(copy->getParameters()[0]->getValue() == Approx(original->getParameters()[0]->getValue()).margin(1.0e-4));
  }

  // A program resets what the previous one changed; texts carry units.
  auto synth = device("synth");
  const float initial = realValue(*synth, "cutoff");
  setReal(*synth, "cutoff", 123.0f);
  synth->setCurrentProgram(0);
  CHECK(realValue(*synth, "cutoff") == Approx(initial));
  bool found = false;
  for (auto* parameter : synth->getParameters()) {
    if (parameter->getName(64) != "Filter cutoff") continue;
    found = true;
    CHECK(parameter->getText(parameter->getValue(), 64).endsWith("Hz"));
    CHECK(parameter->getValueForText("20000 Hz") == Approx(1.0f));
  }
  CHECK(found);
}
