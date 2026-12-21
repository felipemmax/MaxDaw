#pragma once

#include <string>
#include <string_view>

#include "core/model/Project.h"

// Project <-> JSON (the project.json schema of ARCHITECTURE.md section 6).
//
// Reading is tolerant: missing keys take their defaults, unknown keys are kept in
// the `extra` member of the object they were found in and written back on save.
// Reading throws CommandError E_INVALID with the JSON path of the offending value
// when a key has the wrong type. It does NOT run validateProject — callers decide.

namespace maxdaw {

ordered_json projectToJson(const Project&);
Project projectFromJson(const json&);

// Text of project.json (diffable layout, trailing newline) and back.
std::string serializeProject(const Project&);
Project parseProject(std::string_view text);

// Pieces, for commands that return part of the model. With `withEvents == false`
// MIDI clips carry event counts ("notes": 32) instead of the event arrays.
ordered_json trackToJson(const Track&, bool withEvents = true);
ordered_json clipToJson(const Clip&, bool withEvents = true);
ordered_json slotToJson(const PluginSlot&);
// A comment exactly as stored in project.json (no computed fields).
ordered_json commentToJson(const Comment&);
ordered_json commentAnchorToJson(const CommentAnchor&);  // only the fields that are set
ordered_json commentMessageToJson(const CommentMessage&);

const char* clipTypeName(ClipType);

}  // namespace maxdaw
