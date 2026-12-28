#pragma once

#include <string>

namespace maxdaw::live {

// The live window talks to the human who listens, not to a user of the program: in Portuguese
// where Windows is, else in English. MAXDAW_LANG=pt or en decides otherwise.
bool speaksPortuguese();

// The text in that language. Both are UTF-8 literals.
inline std::string say(const char* english, const char* portuguese) { return speaksPortuguese() ? portuguese : english; }

}  // namespace maxdaw::live
