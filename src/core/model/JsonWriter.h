#pragma once

#include <string>

#include "core/Json.h"

namespace maxdaw {

// Diff-friendly JSON text:
//  * objects are pretty-printed with `indent` spaces, keys in insertion order;
//  * arrays that hold only scalars stay on ONE line ("[0, 1, 60, 96]"), so a list
//    of notes is one line per note;
//  * an object that holds only scalars / empty containers also stays on one line
//    when it fits in `maxInlineWidth` columns (a tempo point, a marker, a send);
//  * numbers print in their shortest round-tripping form (4, not 4.0).
// The output is plain JSON; any parser reads it back. Ends without a newline.
std::string writeDiffableJson(const ordered_json& value, int indent = 2, int maxInlineWidth = 100);

}  // namespace maxdaw
