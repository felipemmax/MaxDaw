#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "core/Json.h"

// Turns command-line style arguments into a params object, typed by the command's
// JSON Schema. Shared by the CLI (argv), `maxdaw batch` (one command per line) and
// anything else that accepts commands as text.
//
//   --name Piano            string / number / integer: next argument is the value
//   --name=Piano            same
//   --mute / --no-mute      boolean true / false (also --mute true|false)
//   --ids '["c1","c2"]'     arrays and objects as JSON; arrays also as a,b,c
//                            or with the flag repeated: --ids c1 --ids c2
//   --volume-db -6          kebab-case is accepted for camelCase params
//   --json '{"name":"x"}'   whole params object; individual flags override its keys
//
// A flag the schema does not know is passed through with a best-guess type so the
// registry can answer with its "did you mean" error.

namespace maxdaw {

// Throws CommandError E_USAGE for malformed input (missing value, bad number, a
// positional argument, invalid JSON).
json parseFlagArgs(const json& paramsSchema, const std::vector<std::string>& args,
                   std::string_view commandName = {});

// True when --help or -h stands where a flag is expected, not as the value of the
// flag before it (`--text --help` is a comment that says "--help"). Reads the
// arguments the way parseFlagArgs does.
bool requestsHelp(const json& paramsSchema, const std::vector<std::string>& args);

// Splits a line into arguments: whitespace separates, '...' and "..." group, and
// \" is a literal quote inside "...". Backslashes are otherwise literal, so Windows
// paths need no escaping.
// Throws CommandError E_USAGE on an unterminated quote.
std::vector<std::string> splitCommandLine(std::string_view line);

}  // namespace maxdaw
