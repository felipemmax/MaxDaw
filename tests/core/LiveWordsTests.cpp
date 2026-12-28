// What happened in a project, for somebody who makes music and has never seen a command: the
// log of a host (ActivityLog) and the words in it (ActivityWords), in English and Portuguese.

#include <functional>

#include "LiveTestSupport.h"
#include "core/live/ActivityLog.h"
#include "core/live/ActivityWords.h"
#include "core/live/Instruments.h"
#include "core/live/Language.h"
#include "core/util/Files.h"

using namespace maxdaw;
using namespace maxdaw::test;

namespace {

using Strings = std::vector<std::string>;

ActivityEvent happened(const std::string& text, const std::string& key = {}, const std::string& by = "composer", std::int64_t at = 0) {
  ActivityEvent event;
  event.kind = "edit";
  event.text = text;
  event.key = key;
  event.by = by;
  event.at = at;
  return event;
}

Strings textsOf(const json& log) {
  Strings out;
  for (const json& event : log.at("events")) out.push_back(event.at("text"));
  return out;
}

// "Samuel": Violas with 48 notes in bars 1-8, and Violoncelos without any.
struct Song {
  Project project = smallProject("Samuel");
  std::string violas = addTrack(project, "Violas");
  std::string cellos = addTrack(project, "Violoncelos");
  std::string clip = addNotes(project, violas, 0, 32, 48);

  Track& track(const std::string& id) { return project.requireTrack(id); }
  std::optional<ActivityEvent> event(const std::function<void(Project&)>& edit) const {
    Project after = project;
    edit(after);
    return live::describeEdit(project, after, diffProjects(project, after));
  }
  // What is said of an edit; "" when nothing is.
  std::string words(const std::function<void(Project&)>& edit) const {
    const auto said = event(edit);
    return said ? said->text : std::string();
  }
};

PluginSlot plugin(Project& project, const std::string& id, const std::string& preset = {}) {
  PluginSlot slot;
  slot.id = project.allocId(idPrefix::pluginSlot);
  slot.plugin = id;
  slot.preset = preset;
  return slot;
}

Project openedProject(const std::string& name, int tracks) {
  Project project = smallProject(name);
  for (int i = 0; i < tracks; ++i) addTrack(project, "k");
  return project;
}

std::string opened(const Project& project) {
  ChangeSet changes;
  changes.reset = true;
  const auto event = live::describeEdit(Project{}, project, changes);
  REQUIRE(event.has_value());
  CHECK(event->kind == "project");
  return event->text;
}

std::string resultText(const std::string& command, const json& params, const json& result, const Project& project) {
  const auto event = live::describeResult(command, params, result, project);
  return event ? event->text : std::string();
}

}  // namespace

// --- the log -----------------------------------------------------------------------------------

TEST_CASE("the log gives each reader what is new to it", "[live]") {
  ActivityLog log;
  CHECK(log.since(0).at("events").empty());
  CHECK(log.since(0).at("seq") == 0);
  CHECK(log.lastAgentWork() == 0);

  const std::int64_t before = ActivityLog::now();
  log.add(happened("um"));
  log.add(happened("dois"));
  log.add(happened("três"));
  const json all = log.since(0);
  CHECK(textsOf(all) == Strings{"um", "dois", "três"});
  CHECK(all.at("seq") == 3);
  CHECK(all.at("events").at(0).at("at").get<std::int64_t>() >= before);
  CHECK(log.lastAgentWork() >= before);
  CHECK(textsOf(log.since(2)) == Strings{"três"});
  CHECK(log.since(3).at("events").empty());
  CHECK(log.since(99).at("events").empty());
  CHECK(textsOf(log.since(0, 2)) == Strings{"dois", "três"});  // the last ones, oldest first
  CHECK(log.since(0, 0).at("events").empty());
}

TEST_CASE("an event says only what there is to say", "[live]") {
  ActivityEvent event = happened("x", "", "composer", 5);
  event.id = 1;
  event.seq = 2;
  CHECK(event.toJson() == json{{"id", 1}, {"seq", 2}, {"at", 5}, {"by", "composer"}, {"byKind", "agent"}, {"kind", "edit"}, {"text", "x"}});
  event.count = 2;
  event.tracks = {"t1"};
  event.clips = {"c2"};
  event.start = 0;
  event.end = 32;
  event.file = "D:/a.wav";
  const json all = event.toJson();
  CHECK(all.at("count") == 2);
  CHECK(all.at("tracks") == json::array({"t1"}));
  CHECK(all.at("clips") == json::array({"c2"}));
  CHECK(all.at("start") == 0);
  CHECK(all.at("end") == 32);
  CHECK(all.at("file") == "D:/a.wav");
}

TEST_CASE("one thing done again and again is one event", "[live]") {
  ActivityLog log;
  const auto turn = [](const std::string& text, std::int64_t at, const std::string& by = "composer") {
    ActivityEvent event = happened(text, "mix:t1", by, at);
    event.repeatedText = "Violas: volume, effects and sound";
    return event;
  };
  log.add(turn("Violas: volume -3 dB", 1000));
  const json first = log.since(0).at("events").at(0);
  CHECK(first.at("text") == "Violas: volume -3 dB");
  CHECK_FALSE(first.contains("count"));

  log.add(turn("Violas: volume -4 dB", 2000));
  log.add(turn("Violas: volume -5 dB", 3000));
  json log2 = log.since(1);  // who has seen the first one is told that it goes on
  REQUIRE(log2.at("events").size() == 1);
  const json merged = log2.at("events").at(0);
  CHECK(merged.at("id") == first.at("id"));
  CHECK(merged.at("seq") == 3);
  CHECK(merged.at("count") == 3);
  CHECK(merged.at("at") == 3000);
  CHECK(merged.at("text") == "Violas: volume, effects and sound");

  // Somebody else, something else in between, or much later: a new event.
  log.add(turn("Violas: volume -6 dB", 4000, "mixer"));
  log.add(turn("Violas: volume -7 dB", 5000));
  log.add(happened("Violas: 12 notes in bar 1", "", "composer", 5500));
  log.add(turn("Violas: volume -8 dB", 6000));
  log.add(turn("Violas: volume -9 dB", 6000 + ActivityLog::kRepeatWindowMs));
  CHECK(log.since(0).at("events").size() == 6);

  // Each repetition starts the time anew, and without a text for them the last one counts.
  ActivityLog saves;
  for (int i = 0; i < 4; ++i) saves.add(happened("Saved " + std::to_string(i), "save", "composer", 1000 + i * (ActivityLog::kRepeatWindowMs - 1)));
  CHECK(textsOf(saves.since(0)) == Strings{"Saved 3"});
  CHECK(saves.since(0).at("events").at(0).at("count") == 4);

  // Events without a key are never one.
  ActivityLog notes;
  notes.add(happened("x", "", "composer", 1000));
  notes.add(happened("x", "", "composer", 1000));
  CHECK(notes.since(0).at("events").size() == 2);
}

TEST_CASE("the log keeps the newest events", "[live]") {
  ActivityLog log;
  const int more = 25;
  for (int i = 1; i <= static_cast<int>(ActivityLog::kMaxEvents) + more; ++i) log.add(happened(std::to_string(i)));
  const Strings kept = textsOf(log.since(0, 100000));
  REQUIRE(kept.size() == ActivityLog::kMaxEvents);
  CHECK(kept.front() == std::to_string(more + 1));
  CHECK(kept.back() == std::to_string(ActivityLog::kMaxEvents + more));
}

TEST_CASE("the log shows what runs until it ends", "[live]") {
  ActivityLog log;
  const std::int64_t before = ActivityLog::now();
  const auto render = log.begin("render", "recording", {"agent", "composer"});
  const auto scan = log.begin("plugin.scan", "looking for plugins", {"human", "Felipe"});
  CHECK(render != scan);
  json running = log.since(0).at("running");
  REQUIRE(running.size() == 2);
  CHECK(running[0].at("command") == "render");
  CHECK(running[0].at("text") == "recording");
  CHECK(running[0].at("by") == "composer");
  CHECK(running[0].at("since").get<std::int64_t>() >= before);
  CHECK_FALSE(running[0].contains("fraction"));
  CHECK_FALSE(running[0].contains("message"));
  CHECK(running[1].at("byKind") == "human");

  log.progress(render, 0.5, "compasso 4");
  log.progress(99, 0.9, "nobody");
  running = log.since(0).at("running");
  CHECK(running[0].at("fraction") == 0.5);
  CHECK(running[0].at("message") == "compasso 4");
  CHECK_FALSE(running[1].contains("fraction"));

  log.end(render);
  log.end(render);
  CHECK(log.since(0).at("running").size() == 1);
  log.end(scan);
  CHECK(log.since(0).at("running").empty());
}

TEST_CASE("only what agents do counts as their work", "[live]") {
  ActivityLog log;
  ActivityEvent mine = happened("Violas muted");
  mine.byKind = "human";
  log.add(mine);
  log.end(log.begin("render", "recording", {"human", "Felipe"}));
  CHECK(log.lastAgentWork() == 0);
  const auto work = log.begin("render", "recording", {"agent", "composer"});
  CHECK(log.lastAgentWork() > 0);
  log.end(work);
  // One that was logged late does not turn the time back.
  const std::int64_t last = log.lastAgentWork();
  log.add(happened("x", "", "composer", 1000));
  CHECK(log.lastAgentWork() == last);

  const auto revision = log.revision();
  log.projectTouched();
  CHECK(log.revision() == revision + 1);
  CHECK(log.since(0).at("revision") == log.revision());
}

TEST_CASE("the log knows from when to when there was work on the music", "[live]") {
  ActivityLog log;
  CHECK(log.music().from == 0);
  const auto add = [&](const std::string& kind, std::int64_t at, const std::string& key = {}) {
    ActivityEvent event = happened(kind, key, "composer", at);
    event.kind = kind;
    log.add(event);
  };
  add("edit", 1000);
  add("sound", 2000, "sound:p1");
  add("project", 3000);  // saved
  add("comment", 3000);
  add("measure", 3000);
  CHECK(log.music().from == 1000);
  CHECK(log.music().to == 2000);

  // Another project: what follows is about that, and only that is told.
  const std::uint64_t seen = log.since(0).at("seq");
  CHECK(log.turn().to == 2000);
  CHECK(log.music().from == 0);
  CHECK(log.since(0).at("events").empty());
  CHECK(log.since(0).at("seq") == seen);
  add("sound", 2500, "sound:p1");  // the first plugin of the new one
  CHECK(textsOf(log.since(0)) == Strings{"sound"});
  CHECK(log.since(0).at("events").at(0).value("count", 1) == 1);
  CHECK(log.music().from == 2500);
}

// --- small words ----------------------------------------------------------------------------------

TEST_CASE("the window speaks the language it is told to", "[live]") {
  LiveScope scope;
  CHECK_FALSE(live::speaksPortuguese());
  CHECK(live::say("bar", "compasso") == "bar");
  for (const char* language : {"pt", "pt-BR", "PT_br"}) {
    scope.speak(language);
    CHECK(live::speaksPortuguese());
  }
  CHECK(live::say("section", "seção") == "seção");
  scope.speak("en-US");
  CHECK_FALSE(live::speaksPortuguese());
}

TEST_CASE("accented letters have a small and a capital form", "[files]") {
  CHECK(files::lowerCase("CANÇÃO do Óscar 2") == "canção do óscar 2");
  CHECK(files::upperCase("Percussão e metais") == "PERCUSSÃO E METAIS");
  CHECK(files::upperCase("").empty());
}

TEST_CASE("the tracks of a song that have music are counted once each", "[live]") {
  Project project;
  const auto add = [&](const std::string& name, ClipType type, bool mute) {
    Clip clip;
    clip.type = type;
    clip.length = 16;
    Track& track = project.requireTrack(addTrack(project, name));
    track.mute = mute;
    track.clips.push_back(clip);
  };
  addTrack(project, "Reverb");
  add("Violas", ClipType::Audio, false);
  add("MIDI - Violas", ClipType::Midi, true);  // its notes
  add("Cellos", ClipType::Midi, false);
  add("Cellos antigos", ClipType::Midi, true);  // another way to play them
  CHECK(live::tracksWithMusic(project) == 3);
  CHECK(live::recordedAs(project, project.tracks[2]) == &project.tracks[1]);
  CHECK(live::recordedAs(project, project.tracks[4]) == nullptr);
}

TEST_CASE("an instrument is of the family that its name says", "[live]") {
  using live::Family;
  using live::familyOf;
  CHECK(familyOf("Violas") == Family::Strings);
  CHECK(familyOf("Violas suaves") == Family::Strings);
  CHECK(familyOf("Contrabaixos, graves") == Family::Strings);
  CHECK(familyOf("Viola caipira") == Family::Plucked);
  CHECK(familyOf("VIOLÃO de aço") == Family::Plucked);
  CHECK(familyOf("Baixo elétrico") == Family::Bass);
  CHECK(familyOf("Sub 808") == Family::Bass);
  CHECK(familyOf("Oboé") == Family::Woodwinds);
  CHECK(familyOf("Trumpets Legato (long)") == Family::Brass);
  CHECK(familyOf("Órgão") == Family::Keys);
  CHECK(familyOf("Coro feminino") == Family::Voices);
  CHECK(familyOf("Tambores graves") == Family::Percussion);
  CHECK(familyOf("Pratos a dois") == Family::Percussion);
  CHECK(familyOf("Riser") == Family::Effects);
  // What a voice or another instrument is called too.
  CHECK(familyOf("Tenor Sax") == Family::Woodwinds);
  CHECK(familyOf("Tenor") == Family::Voices);
  CHECK(familyOf("Bass Trombone") == Family::Brass);
  CHECK(familyOf("Bass Clarinet") == Family::Woodwinds);
  CHECK(familyOf("Bass Drum") == Family::Percussion);
  CHECK(familyOf("Bass Guitar") == Family::Bass);
  CHECK(familyOf("Double Bass") == Family::Strings);
  CHECK(familyOf("Celli") == Family::Strings);
  CHECK(familyOf("Corno inglês") == Family::Woodwinds);
  // As in a score.
  CHECK(familyOf("Vln 1") == Family::Strings);
  CHECK(familyOf("Vc.") == Family::Strings);
  CHECK(familyOf("Hn2") == Family::Brass);
  CHECK(familyOf("Cl") == Family::Woodwinds);
  CHECK(familyOf("Clima") == Family::Other);
  CHECK(familyOf("Cor anglais") == Family::Woodwinds);
  CHECK(familyOf("Lead Guitar") == Family::Plucked);
  CHECK(familyOf("Lead Vocals") == Family::Voices);
  CHECK(familyOf("Acordeom") == Family::Keys);
  CHECK(familyOf("Zabumba") == Family::Percussion);
  CHECK(familyOf("Chimbau") == Family::Percussion);
  // The first word that says it counts, and only where a word begins.
  CHECK(familyOf("01 - Pad das cordas") == Family::Synths);
  CHECK(familyOf("Subida") == Family::Other);
  CHECK(familyOf("k") == Family::Other);
  CHECK(familyOf("") == Family::Other);

  LiveScope scope;
  CHECK(live::familyName(Family::Strings) == "Strings");
  scope.speak("pt");
  CHECK(live::familyName(Family::Percussion) == "Percussão");
}

TEST_CASE("names, times and bars are said as people say them", "[live]") {
  LiveScope scope;
  CHECK(live::nameList({}).empty());
  CHECK(live::nameList({"Violas"}) == "Violas");
  CHECK(live::nameList({"Violas", "Trompas"}) == "Violas and Trompas");
  CHECK(live::nameList({"Violas", "Trompas", "Tímpanos"}) == "Violas, Trompas and Tímpanos");
  CHECK(live::nameList({"Violas", "Trompas", "Tímpanos", "Harpa", "Coro"}) == "Violas, Trompas and 3 more");

  CHECK(live::pluginName("vst3:Kontakt 8") == "Kontakt 8");
  CHECK(live::pluginName("builtin:synth") == "synth");
  CHECK(live::pluginName("vst2:A: B") == "A: B");
  CHECK(live::pluginName("Kontakt 8") == "Kontakt 8");

  CHECK(live::clockText(45) == "0:45");
  CHECK(live::clockText(723) == "12:03");
  CHECK(live::clockText(0) == "0:00");
  CHECK(live::clockText(59.7) == "1:00");
  CHECK(live::clockText(3600) == "60:00");
  CHECK(live::clockText(-3) == "0:00");

  const Project project;
  CHECK(live::barsText(project, 0, 32) == "bars 1-8");
  CHECK(live::barsText(project, 0, 4) == "bar 1");
  CHECK(live::barsText(project, 3.5, 4.5) == "bars 1-2");  // every bar it touches
  CHECK(live::barsText(project, 16, 16) == "bar 5");
  CHECK(live::barsText(project, 17, 18) == "bar 5");
  Project waltz;
  waltz.timeSig = {{0, 3, 4}, {12, 4, 4}};
  CHECK(live::barsText(waltz, 0, 12) == "bars 1-4");
  CHECK(live::barsText(waltz, 9, 20) == "bars 4-6");

  scope.speak("pt");
  CHECK(live::nameList({"Violas", "Trompas"}) == "Violas e Trompas");
  CHECK(live::nameList({"Violas", "Trompas", "Tímpanos"}) == "Violas, Trompas e Tímpanos");
  CHECK(live::nameList({"Violas", "Trompas", "Tímpanos", "Harpa", "Coro"}) == "Violas, Trompas e mais 3");
  CHECK(live::barsText(project, 0, 32) == "compassos 1-8");
  CHECK(live::barsText(project, 0, 4) == "compasso 1");
}

// --- edits ------------------------------------------------------------------------------------------

TEST_CASE("writing music is told with the notes and the bars", "[live]") {
  LiveScope scope;
  const Song song;
  const auto event = song.event([&](Project& p) { addNotes(p, song.cellos, 32, 16, 12); });
  REQUIRE(event.has_value());
  CHECK(event->kind == "edit");
  CHECK(event->text == "Violoncelos: 12 notes in bars 9-12");
  CHECK(event->tracks == Strings{song.cellos});
  CHECK(event->clips.size() == 1);
  CHECK(event->start == 32);
  CHECK(event->end == 48);
  CHECK(event->key.empty());  // each clip is news

  const auto one = [&](Project& p) { addNotes(p, song.cellos, 0, 4, 1); };
  const auto two = [&](Project& p) {
    addNotes(p, song.violas, 32, 4, 4);
    addNotes(p, song.cellos, 36, 4, 4);
  };
  const auto change = [&](Project& p) { p.requireTrack(song.violas).clips[0].notes.pop_back(); };
  const auto move = [&](Project& p) { p.requireTrack(song.violas).clips[0].start = 16; };
  const auto clear = [&](Project& p) { p.requireTrack(song.violas).clips.clear(); };
  const auto audio = [&](Project& p) {
    Clip clip;
    clip.id = p.allocId(idPrefix::clip);
    clip.type = ClipType::Audio;
    clip.file = "audio/coro.wav";
    p.requireTrack(song.cellos).clips.push_back(clip);
  };
  CHECK(song.words(one) == "Violoncelos: 1 note in bar 1");
  CHECK(song.words(two) == "Violas and Violoncelos: 8 notes in bars 9-10");
  CHECK(song.words(change) == "Violas: changed bars 1-8, 47 notes");
  CHECK(song.words(move) == "Violas: moved to bars 5-12");
  CHECK(song.words(clear) == "Violas: cleared bars 1-8");
  CHECK(song.words(audio) == "Violoncelos: an audio clip in bar 1");

  scope.speak("pt");
  CHECK(song.words(one) == "Violoncelos: 1 nota no compasso 1");
  CHECK(song.words(two) == "Violas e Violoncelos: 8 notas nos compassos 9-10");
  CHECK(song.words(change) == "Violas: mudou os compassos 1-8, 47 notas");
  CHECK(song.words(move) == "Violas: foi para os compassos 5-12");
  CHECK(song.words(clear) == "Violas: limpou os compassos 1-8");
  CHECK(song.words(audio) == "Violoncelos: um áudio no compasso 1");
}

TEST_CASE("clearing one passage after the other stays what it is", "[live]") {
  const LiveScope scope;
  Song song;
  addNotes(song.project, song.violas, 32, 16, 8);
  ActivityLog log;
  for (int i = 0; i < 2; ++i) {
    Project after = song.project;
    after.requireTrack(song.violas).clips.pop_back();
    auto event = live::describeEdit(song.project, after, diffProjects(song.project, after));
    REQUIRE(event.has_value());
    log.add(std::move(*event));
    song.project = after;
  }
  CHECK(textsOf(log.since(0)) == Strings{"Violas: cleared bars 9-12", "Violas: cleared bars 1-8"});
}

TEST_CASE("tracks that come and go are told with their sound", "[live]") {
  LiveScope scope;
  const Song song;
  const auto add = [](Project& p) {
    const std::string id = addTrack(p, "Órgão");
    p.requireTrack(id).instrument = plugin(p, "vst3:Kontakt 8");
  };
  const auto addWithNotes = [](Project& p) { addNotes(p, addTrack(p, "Trompas"), 0, 8, 6); };
  const auto addMany = [](Project& p) {
    for (const char* name : {"Trompas", "Harpa", "Coro", "Tuba"}) addTrack(p, name);
  };
  const auto remove = [&](Project& p) { p.tracks.erase(p.tracks.begin()); };
  const auto rename = [&](Project& p) { p.requireTrack(song.violas).name = "Violas divididas"; };
  CHECK(song.words(add) == "New track Órgão (Kontakt 8)");
  CHECK(song.words(addWithNotes) == "New track Trompas; Trompas: 6 notes in bars 1-2");
  CHECK(song.words(addMany) == "4 new tracks: Trompas, Harpa and 2 more");
  CHECK(song.words(remove) == "Removed Violas");  // its clip went with it: nobody needs to hear that
  CHECK(song.words(rename) == "Violas is now called Violas divididas");
  CHECK(song.words([](Project& p) { addTrack(p, ""); }) == "New track Track t4");

  scope.speak("pt");
  CHECK(song.words(add) == "Nova pista Órgão (Kontakt 8)");
  CHECK(song.words(addMany) == "4 pistas novas: Trompas, Harpa e mais 2");
  CHECK(song.words(remove) == "Removeu Violas");
  CHECK(song.words(rename) == "Violas agora se chama Violas divididas");
}

TEST_CASE("mixing one track is one event, however many steps it takes", "[live]") {
  LiveScope scope;
  const Song song;
  const auto volume = [&](Project& p) { p.requireTrack(song.violas).volumeDb = -6.5; };
  const auto event = song.event(volume);
  REQUIRE(event.has_value());
  CHECK(event->text == "Violas: volume -6.5 dB");
  CHECK(event->tracks == Strings{song.violas});
  CHECK(event->clips.empty());
  CHECK_FALSE(event->start.has_value());
  CHECK(event->repeatedText == "Violas: volume, effects and sound");
  const auto pan = song.event([&](Project& p) { p.requireTrack(song.violas).pan = -0.3; });
  REQUIRE(pan.has_value());
  CHECK(pan->text == "Violas: 30% left");
  CHECK_FALSE(event->key.empty());
  CHECK(pan->key == event->key);
  const auto other = song.event([&](Project& p) { p.requireTrack(song.cellos).volumeDb = -6.5; });
  REQUIRE(other.has_value());
  CHECK(other->key != event->key);

  CHECK(song.words([&](Project& p) { p.requireTrack(song.violas).volumeDb = -150; }) == "Violas: volume off");
  Song panned = song;
  panned.track(panned.violas).pan = 0.5;
  CHECK(panned.words([&](Project& p) { p.requireTrack(song.violas).pan = 0; }) == "Violas: centre");
  CHECK(song.words([](Project& p) {
    for (Track& track : p.tracks) track.volumeDb = -3;
  }) == "Mix: levels of Violas and Violoncelos");
  CHECK(song.words([](Project& p) { p.master.volumeDb = -1; }) == "Master: volume -1 dB");

  scope.speak("pt");
  CHECK(song.words([&](Project& p) { p.requireTrack(song.violas).pan = 0.3; }) == "Violas: 30% à direita");
  CHECK(panned.words([&](Project& p) { p.requireTrack(song.violas).pan = 0; }) == "Violas: no centro");
  CHECK(song.words([&](Project& p) { p.requireTrack(song.violas).volumeDb = -150; }) == "Violas: volume mudo");
}

TEST_CASE("sounds and effects are called by their names", "[live]") {
  LiveScope scope;
  Song song;
  const auto play = [&](const std::string& id, const std::string& preset = {}) {
    return [&song, id, preset](Project& p) { p.requireTrack(song.violas).instrument = plugin(p, id, preset); };
  };
  CHECK(song.words(play("vst3:Kontakt 8")) == "Violas plays Kontakt 8");
  CHECK(song.words(play("vst3:Kontakt 8", "Cordas suaves")) == "Violas plays Cordas suaves");

  const auto reverb = [&](Project& p) { p.requireTrack(song.violas).fx.push_back(plugin(p, "builtin:reverb")); };
  CHECK(song.words(reverb) == "Violas: added reverb");
  CHECK(song.words([](Project& p) { p.master.fx.push_back(plugin(p, "builtin:limiter")); }) == "Master: added limiter");
  const auto mute = [&](Project& p) { p.requireTrack(song.violas).mute = true; };
  const auto solo = [&](Project& p) { p.requireTrack(song.violas).solo = true; };
  const auto automate = [&](Project& p) {
    p.requireTrack(song.violas).automation.push_back({p.allocId(idPrefix::automation), "volume", {{0, -6}}, json::object()});
  };
  const auto route = [&](Project& p) { p.requireTrack(song.violas).output = song.cellos; };
  CHECK(song.words(mute) == "Violas muted");
  CHECK(song.words(solo) == "Violas alone (solo)");
  CHECK(song.words(automate) == "Automation of Violas");
  CHECK(song.words(route) == "Routing of Violas");

  // And off again.
  song.track(song.violas).instrument = plugin(song.project, "vst3:Kontakt 8");
  song.track(song.violas).fx.push_back(plugin(song.project, "builtin:reverb"));
  song.track(song.violas).mute = true;
  const auto none = [&](Project& p) { p.requireTrack(song.violas).instrument.reset(); };
  const auto dry = [&](Project& p) { p.requireTrack(song.violas).fx.clear(); };
  const auto bypass = [&](Project& p) { p.requireTrack(song.violas).fx[0].bypass = true; };
  const auto off = [&](Project& p) { p.requireTrack(song.violas).instrument->bypass = true; };
  const auto unmute = [&](Project& p) { p.requireTrack(song.violas).mute = false; };
  CHECK(song.words(none) == "Violas: no instrument");
  CHECK(song.words(dry) == "Violas: took out reverb");
  CHECK(song.words(bypass) == "Violas: effects changed");
  CHECK(song.words(off) == "Violas: instrument off");
  CHECK(song.words(unmute) == "Violas unmuted");

  scope.speak("pt");
  CHECK(song.words(play("vst3:Spitfire")) == "Violas toca com Spitfire");
  CHECK(song.words(none) == "Violas: sem instrumento");
  CHECK(song.words(dry) == "Violas: saiu reverb");
  CHECK(song.words(bypass) == "Violas: efeitos alterados");
  CHECK(song.words(unmute) == "Violas de volta");
  CHECK(song.words(solo) == "Violas sozinha (solo)");
  CHECK(song.words(automate) == "Automação de Violas");
}

TEST_CASE("what changes the whole song is told in the words of a musician", "[live]") {
  LiveScope scope;
  const Song song;
  const auto tempo = [](Project& p) { p.tempo = {{0, 92.5}}; };
  const auto tempos = [](Project& p) { p.tempo = {{0, 92}, {16, 100}}; };
  const auto waltz = [](Project& p) { p.timeSig = {{0, 3, 4}}; };
  const auto key = [](Project& p) { p.key = "D minor"; };
  const auto section = [](Project& p) { p.markers.push_back({p.allocId(idPrefix::marker), 16, "Refrão", 16, json::object()}); };
  const auto name = [](Project& p) { p.name = "Canção"; };
  const auto much = [&](Project& p) {
    addTrack(p, "Harpa");
    for (const auto& edit : {std::function<void(Project&)>(tempo), std::function<void(Project&)>(waltz), std::function<void(Project&)>(key)}) edit(p);
  };
  CHECK(song.words(tempo) == "Tempo 92.5 BPM");
  CHECK(song.words(tempos) == "2 tempos along the song");
  CHECK(song.words(waltz) == "Time signature 3/4");
  CHECK(song.words(key) == "Key D minor");
  CHECK(song.words(section) == "Section Refrão");
  CHECK(song.words(name) == "The song is called Canção");
  CHECK(song.words(much) == "New track Harpa; tempo 92.5 BPM; time signature 3/4; and more");

  scope.speak("pt");
  CHECK(song.words(tempo) == "Andamento 92.5 BPM");
  CHECK(song.words(tempos) == "2 andamentos ao longo da música");
  CHECK(song.words(waltz) == "Compasso 3/4");
  CHECK(song.words(key) == "Tom D minor");
  CHECK(song.words(section) == "Seção Refrão");
  CHECK(song.words(name) == "A música se chama Canção");
  CHECK(song.words(much) == "Nova pista Harpa; andamento 92.5 BPM; compasso 3/4; e mais");
}

TEST_CASE("comments are told with what they say", "[live]") {
  LiveScope scope;
  Song song;
  const auto comment = [](Project& p) {
    Comment one;
    one.id = p.allocId(idPrefix::comment);
    one.text = "Mais agressiva";
    one.label = "Violas · bars 5-6";
    p.comments.push_back(one);
  };
  const auto event = song.event(comment);
  REQUIRE(event.has_value());
  CHECK(event->kind == "comment");
  CHECK(event->text == "Comment (Violas · bars 5-6): Mais agressiva");
  CHECK(event->key.empty());

  comment(song.project);
  const auto reply = [](Project& p) { p.comments[0].replies.push_back({"composer", "agent", "", "Assim?", json::object()}); };
  const auto resolve = [](Project& p) {
    p.comments[0].status = commentStatus::done;
    p.comments[0].resolution = "Virada nova";
  };
  CHECK(song.words(reply) == "Reply (Violas · bars 5-6): Assim?");
  CHECK(song.words(resolve) == "Comment done (Violas · bars 5-6): Virada nova");
  scope.speak("pt");
  CHECK(song.words(comment) == "Comentário (Violas · bars 5-6): Mais agressiva");
  CHECK(song.words(reply) == "Resposta (Violas · bars 5-6): Assim?");
  CHECK(song.words(resolve) == "Comentário resolvido (Violas · bars 5-6): Virada nova");
}

TEST_CASE("nothing is told of what nobody hears or sees", "[live]") {
  const LiveScope scope;
  const Song song;
  CHECK_FALSE(song.event([](Project&) {}).has_value());
  CHECK_FALSE(song.event([](Project& p) { p.loop = {4, 12, true}; }).has_value());
  CHECK_FALSE(song.event([](Project& p) { p.tracks[0].color = "#112233"; }).has_value());
}

TEST_CASE("a project that is opened is told by its name", "[live]") {
  LiveScope scope;
  CHECK(opened(openedProject("Canção", 0)) == "New project Canção");
  CHECK(opened(openedProject("Canção", 1)) == "Opened Canção (1 track)");
  CHECK(opened(openedProject("Canção", 3)) == "Opened Canção (3 tracks)");
  scope.speak("pt");
  CHECK(opened(openedProject("Canção", 0)) == "Projeto novo: Canção");
  CHECK(opened(openedProject("Canção", 1)) == "Abriu Canção (1 pista)");
  CHECK(opened(openedProject("Canção", 3)) == "Abriu Canção (3 pistas)");
}

TEST_CASE("when everything is called k, the host's name says what it is", "[live]") {
  LiveScope scope;
  Project before = smallProject("k");
  const std::string track = addTrack(before, "k");
  Project after = before;
  addNotes(after, track, 0, 32, 48);
  const auto words = [&] {
    const auto event = live::describeEdit(before, after, diffProjects(before, after));
    REQUIRE(event.has_value());
    return event->text;
  };
  const json rendered = {{"file", "D:/take/k.wav"}, {"durationSec", 45.2}, {"lufs", -18.04}};
  // Nothing better is known of it.
  CHECK(words() == "K: 48 notes in bars 1-8");
  CHECK(resultText("render", json::object(), rendered, after) == "Recorded 0:45, -18 LUFS");

  scope.actAs("ni-samuel-violinos");
  CHECK(words() == "Violinos: 48 notes in bars 1-8");
  CHECK(opened(openedProject("k", 0)) == "New project Violinos");
  CHECK(resultText("render", json::object(), rendered, after) == "Violinos: recorded 0:45, -18 LUFS");
  CHECK(resultText("project.save", json::object(), json::object(), after) == "Saved Violinos");

  scope.speak("pt");
  CHECK(words() == "Violinos: 48 notas nos compassos 1-8");
  CHECK(opened(openedProject("k", 0)) == "Projeto novo: Violinos");
  CHECK(resultText("render", json::object(), rendered, after) == "Violinos: gravou 0:45, -18 LUFS");
  CHECK(resultText("project.save", json::object(), json::object(), after) == "Salvou Violinos");

  // A track that has a name keeps it.
  before.requireTrack(track).name = after.requireTrack(track).name = "Violas";
  CHECK(words() == "Violas: 48 notas nos compassos 1-8");
}

// --- commands ----------------------------------------------------------------------------------------

TEST_CASE("work that takes a while has a name while it runs", "[live]") {
  LiveScope scope;
  const auto words = [](const std::string& command, const json& params = json::object()) { return live::workText(command, params); };
  CHECK(words("render") == "recording");
  CHECK(words("analyze") == "measuring the sound");
  CHECK(words("project.open", {{"dir", "D:/Músicas/Canção"}}) == "opening Canção");
  CHECK(words("project.open", {{"dir", "D:/Músicas/Canção/"}}) == "opening Canção");
  CHECK(words("track.setInstrument", {{"track", "t1"}, {"plugin", "vst3:Kontakt 8"}}) == "loading Kontakt 8");
  CHECK(words("track.setInstrument", {{"track", "t1"}, {"instrument", "Cordas suaves"}}) == "loading Cordas suaves");
  CHECK(words("fx.add", {{"plugin", "builtin:reverb"}}) == "loading reverb");
  CHECK(words("fx.add") == "loading a plugin");
  CHECK(words("plugin.loadState", {{"slot", "p1"}, {"file", "D:/est/violinos.state"}}) == "loading the sound violinos");
  CHECK(words("midi.import", {{"file", "D:/a/Refrão.mid"}}) == "importing Refrão.mid");
  CHECK(words("batch") == "writing");
  // Reading, waiting, and what is over at once.
  for (const char* command : {"project.overview", "comment.wait", "clip.write", "live.say", "", "unknown.command"}) {
    CAPTURE(command);
    CHECK(words(command).empty());
  }
  // The params come from a client: anything can be in them.
  CHECK(words("project.open", {{"dir", 5}}).rfind("opening", 0) == 0);
  CHECK(words("fx.add", json::array()) == "loading a plugin");
  CHECK(words("fx.add", nullptr) == "loading a plugin");

  scope.speak("pt");
  CHECK(words("render") == "gravando");
  CHECK(words("project.open", {{"dir", "D:/Músicas/Canção"}}) == "abrindo Canção");
  CHECK(words("version.save") == "guardando uma versão");
  CHECK(words("media.move") == "movendo os áudios");
  CHECK(words("track.setInstrument", {{"plugin", "vst3:Kontakt 8"}}) == "carregando Kontakt 8");
}

TEST_CASE("a recording is told with its length and loudness, and can be heard", "[live]") {
  LiveScope scope;
  const Song song;
  json result = {{"file", "D:/take/refrão.wav"}, {"startBeat", 0}, {"endBeat", 32}, {"durationSec", 83.4}, {"lufs", -14.26}, {"silent", false}};
  const auto event = live::describeResult("render", json::object(), result, song.project);
  REQUIRE(event.has_value());
  CHECK(event->kind == "recording");
  CHECK(event->text == "Recorded 1:23, -14.3 LUFS");
  CHECK(event->file == "D:/take/refrão.wav");
  CHECK(event->start == 0);
  CHECK(event->end == 32);
  CHECK(event->key.empty());

  scope.speak("pt");
  CHECK(resultText("render", json::object(), result, song.project) == "Gravou 1:23, -14.3 LUFS");
  result["silent"] = true;
  CHECK(resultText("render", json::object(), result, song.project) == "Gravou 1:23: silêncio");
  scope.speak("en");
  CHECK(resultText("render", json::object(), result, song.project) == "Recorded 1:23: silence");
  // render --analyze false measures nothing.
  CHECK(resultText("render", json::object(), {{"file", "D:/a.wav"}, {"durationSec", 5}}, song.project) == "Recorded 0:05");
}

TEST_CASE("the sound of a plugin is told by the track that has it", "[live]") {
  LiveScope scope;
  Song song;
  song.track(song.violas).instrument = plugin(song.project, "vst3:Kontakt 8");
  const std::string slot = song.track(song.violas).instrument->id;
  song.project.master.fx.push_back(plugin(song.project, "builtin:limiter"));
  const std::string limiter = song.project.master.fx[0].id;
  const json cutoff = {{"slot", slot}, {"name", "Cutoff"}, {"value", 0.5}, {"text", "800 Hz"}};

  const auto event = live::describeResult("plugin.setParam", {{"slot", slot}, {"param", "cutoff"}, {"value", 0.5}}, cutoff, song.project);
  REQUIRE(event.has_value());
  CHECK(event->kind == "sound");
  CHECK(event->text == "Violas: Cutoff 800 Hz");
  CHECK(event->tracks == Strings{song.violas});
  CHECK(event->repeatedText == "Violas: adjusting the sound");
  const auto program = live::describeResult("plugin.setProgram", {{"slot", slot}, {"program", 3}}, {{"slot", slot}, {"name", "Warm Pad"}}, song.project);
  REQUIRE(program.has_value());
  CHECK(program->text == "Violas: sound Warm Pad");
  CHECK_FALSE(event->key.empty());
  CHECK(program->key == event->key);

  CHECK(resultText("plugin.loadState", {{"slot", slot}, {"file", "D:/est/violinos.state"}}, {{"slot", slot}}, song.project) == "Violas: sound violinos");
  CHECK(resultText("plugin.setParam", {{"slot", limiter}}, {{"name", "Ceiling"}, {"text", "-1 dB"}}, song.project) == "Master: Ceiling -1 dB");
  scope.speak("pt");
  CHECK(resultText("plugin.loadState", {{"slot", slot}, {"file", "D:/est/violinos.state"}}, {{"slot", slot}}, song.project) == "Violas: som violinos");
  CHECK(resultText("plugin.setParam", {{"slot", slot}}, json::object(), song.project) == "Violas: som ajustado");
}

TEST_CASE("a slot that is named by the other name of the param is found as well", "[live]") {
  // `id` is an alias of `slot`, and what a client sent is what the host has in hand.
  const LiveScope scope;
  Song song;
  song.track(song.violas).instrument = plugin(song.project, "vst3:Kontakt 8");
  const std::string slot = song.track(song.violas).instrument->id;
  const json result = {{"slot", slot}, {"name", "Cutoff"}, {"value", 0.5}, {"text", "800 Hz"}};
  CHECK(resultText("plugin.setParam", {{"id", slot}, {"param", "cutoff"}, {"value", 0.5}}, result, song.project) == "Violas: Cutoff 800 Hz");
}

TEST_CASE("measuring, saving and keeping a version are told as well", "[live]") {
  LiveScope scope;
  const Song song;
  const auto measured = live::describeResult("analyze", {{"track", song.violas}}, {{"lufs", -20.0}}, song.project);
  REQUIRE(measured.has_value());
  CHECK(measured->kind == "measure");
  CHECK(measured->text == "Measured Violas: -20 LUFS");
  CHECK(measured->tracks == Strings{song.violas});
  CHECK(resultText("analyze", {{"file", "D:/a/mix final.wav"}}, json::object(), song.project) == "Measured mix final.wav");

  const auto saved = live::describeResult("project.save", json::object(), json::object(), song.project);
  REQUIRE(saved.has_value());
  CHECK(saved->text == "Saved Samuel");
  CHECK(saved->key == "save");
  CHECK(resultText("version.save", {{"message", "Primeira ideia: cordas"}}, json::object(), song.project) == "Version kept: Primeira ideia: cordas");
  CHECK_FALSE(live::describeResult("version.save", json::object(), json::object(), song.project).has_value());
  CHECK_FALSE(live::describeResult("project.overview", json::object(), json::object(), song.project).has_value());

  scope.speak("pt");
  CHECK(resultText("analyze", {{"track", song.violas}}, {{"lufs", -20.0}}, song.project) == "Mediu Violas: -20 LUFS");
  CHECK(resultText("project.save", json::object(), json::object(), song.project) == "Salvou Samuel");
  CHECK(resultText("version.save", {{"message", "Refrão"}}, json::object(), song.project) == "Versão guardada: Refrão");
}

TEST_CASE("two files that are measured one after the other are two events", "[live]") {
  const LiveScope scope;
  const Song song;
  ActivityLog log;
  for (const char* file : {"D:/a/violas.wav", "D:/a/coro.wav"}) {
    auto event = live::describeResult("analyze", {{"file", file}}, {{"lufs", -20.0}}, song.project);
    REQUIRE(event.has_value());
    log.add(std::move(*event));
  }
  CHECK(textsOf(log.since(0)) == Strings{"Measured violas.wav: -20 LUFS", "Measured coro.wav: -20 LUFS"});
}
