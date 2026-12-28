#pragma once

#include <cstddef>
#include <string>

#include "core/model/Project.h"

// To which family an instrument belongs, as far as its name says: so that the lines of a song
// which many hosts record one by one stand in some order.

namespace maxdaw::live {

// In the order in which the window shows them.
enum class Family { Voices, Woodwinds, Brass, Strings, Plucked, Keys, Synths, Bass, Percussion, Effects, Other };

// By the first word of the name that says it: "Violas suaves" are strings. English and
// Portuguese; accents do not matter.
Family familyOf(const std::string& name);
// "Cordas"
std::string familyName(Family family);

// Tracks with music: a project of a host that is about something in particular ("Violas", "abc")
// is a part of a song when it has fewer.
constexpr std::size_t kTracksOfSong = 4;
// The muted notes that were turned into audio are the track of that audio.
std::size_t tracksWithMusic(const Project& project);
bool isAudio(const Track& track);
// The track whose notes these are: "MIDI - Violas" is what "Violas" was recorded from.
const Track* recordedAs(const Project& project, const Track& track);

}  // namespace maxdaw::live
