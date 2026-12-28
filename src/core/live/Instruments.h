#pragma once

#include <string>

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

}  // namespace maxdaw::live
