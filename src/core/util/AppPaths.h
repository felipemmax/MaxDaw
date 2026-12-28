#pragma once

#include <filesystem>
#include <string>

namespace maxdaw {

// Per-user MaxDaw data root: <home>/.maxdaw, i.e. %USERPROFILE%\.maxdaw on Windows
// (instances/, plugin-cache.json, instruments/). The environment variable
// MAXDAW_DATA_DIR overrides it, which is how tests keep away from the user's real
// data. A host and its clients must agree on this directory to find each other.
// A relative MAXDAW_DATA_DIR is taken relative to the current directory.
std::filesystem::path appDataDirectory();
// <home>/.maxdaw, whatever MAXDAW_DATA_DIR says: for what all hosts of the user share.
std::filesystem::path userDataDirectory();

// Replaces a relative MAXDAW_DATA_DIR or MAXDAW_LIVE_DIR in this process's environment
// with its absolute form, so child processes (the host a client starts runs in another
// directory) inherit the same directories. Call before starting children.
void exportAbsoluteDirectories();

// Directory containing the running executable (maxdaw.exe, maxdaw-host.exe, a test).
std::filesystem::path executableDirectory();

// Value of an environment variable as UTF-8, or `fallback` when unset/empty.
std::string environmentVariable(const std::string& name, const std::string& fallback = {});

}  // namespace maxdaw
