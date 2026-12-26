#pragma once

#include <string>

#include "core/Json.h"

namespace maxdaw {

// <appDataDirectory()>/settings.json: choices that belong to this computer, not to a
// project (where audio is kept, ...). Shared by every host that uses the data
// directory; keys this version does not know are kept.

// The whole object; {} when there is no file or it cannot be read.
json readAppSettings();
// Sets one key (null removes it) and writes the file atomically. A file that is not JSON is
// kept as settings.json.broken. Throws CommandError E_IO.
void writeAppSetting(const std::string& key, const json& value);

}  // namespace maxdaw
