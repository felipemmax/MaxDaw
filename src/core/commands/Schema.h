#pragma once

#include <array>
#include <filesystem>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

#include "core/Json.h"

// The subset of JSON Schema MaxDaw commands use, a small builder for it, and the
// validator CommandRegistry::run applies before a handler is called.
//
//   spec.params = schema::object({
//       schema::str("id", "Track id").required(),
//       schema::num("volumeDb", "Fader level").min(-150).max(24),
//       schema::str("mode", "How to merge").oneOf({"replace", "merge"}).def("replace"),
//   });
//
// Supported keywords: type (one name or a list), enum, minimum, maximum,
// exclusiveMinimum, minLength, minItems, maxItems, items, properties, required,
// additionalProperties, default, description, and format "path" (see schema::path).

namespace maxdaw::schema {

class Param {
 public:
  Param(std::string name, const char* type, std::string description);

  Param& required();
  Param& def(json value);  // filled in when the caller omits the param
  Param& min(double value);
  Param& max(double value);
  Param& moreThan(double value);  // exclusiveMinimum
  Param& nonEmpty();              // minLength 1 / minItems 1
  Param& oneOf(std::initializer_list<const char*> values);
  Param& format(const char* value);  // "path" is the only format with a meaning (schema::path)
  Param& items(json itemSchema);  // element schema of an array param
  Param& properties(json objectSchema);  // nested object built with schema::object

  const std::string& name() const { return name_; }
  const json& schema() const { return schema_; }
  bool isRequired() const { return required_; }

 private:
  std::string name_;
  json schema_;
  bool required_ = false;
};

Param str(std::string name, std::string description);
// A filesystem path: {"type": "string", "format": "path"}. Clients (CLI, MCP) make a
// relative value absolute against THEIR working directory before sending it; the
// host rejects a relative one, because its own working directory means nothing to
// the caller. Use this for every param that names a file or directory on disk.
Param path(std::string name, std::string description);
Param num(std::string name, std::string description);
Param integer(std::string name, std::string description);
Param boolean(std::string name, std::string description);
Param array(std::string name, std::string description);   // add .items(...) to constrain elements
Param object(std::string name, std::string description);  // free-form unless .properties(...) is given
Param any(std::string name, std::string description);     // no type constraint

// {"type": "object", "properties": {...}, "required": [...], "additionalProperties": false}
json object(std::initializer_list<Param> params);
// Schema of a command that takes no params.
json none();

// Returns `params` normalised against `objectSchema`: defaults filled in, integral
// floats turned into integers where the schema says "integer". Throws CommandError
// E_INVALID naming the offending param; unknown keys get a "did you mean" hint.
// `subject` names what is being validated in messages (the command name).
json validate(const json& objectSchema, const json& params, std::string_view subject);

// "id*/track (string), name (string), volumeDb (number)" — required params are
// starred, aliases follow a slash.
std::string describeParams(const json& objectSchema);

// Names of the properties of an object schema, sorted.
std::vector<std::string> propertyNames(const json& objectSchema);

// Alternative names for top-level params, kept in the object schema as
// "aliases": {"track": "id"} (alias -> param). validate() renames an alias to its
// param before anything else; the CLI types an aliased flag by its param; help lists
// them. Passing a param under both names with different values is E_INVALID.
// CommandRegistry::add gives every command the aliases of its group (see there).
void addAlias(json& objectSchema, const std::string& alias, const std::string& param);
// The param `name` is an alias of, or "" when it is none.
std::string aliasTarget(const json& objectSchema, const std::string& name);
// The aliases of `param` ("track" for id in track.set), in schema order.
std::vector<std::string> aliasesOf(const json& objectSchema, const std::string& param);

// Param names no command may declare at the top level of its schema, because a
// front-end gives them a meaning of its own: the CLI consumes --json, --pretty,
// --text, --instance, --timeout, --help, --no-autostart, --as (caller kind) and
// --progress anywhere on the line, and `gesture` is the undo-coalescing key
// CommandRegistry::run strips from every call. CommandRegistry::add refuses a spec
// that uses one. (The CLI also consumes --author, the caller's name; it is not
// reserved because comment.* declare `author`, which that identity already fills.)
inline constexpr std::array<std::string_view, 11> kReservedParamNames = {
    "json", "pretty", "text", "instance", "timeout", "help", "autostart", "noAutostart", "gesture", "as", "progress"};
bool isReservedParamName(std::string_view name);

// Client side of format "path": returns `params` with every relative path value
// (also inside nested objects and arrays) made absolute against `baseDirectory`.
// Values that are not strings, and params the schema does not know, are left alone.
json absolutizePaths(const json& objectSchema, json params, const std::filesystem::path& baseDirectory);

}  // namespace maxdaw::schema
