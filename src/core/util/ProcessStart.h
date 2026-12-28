#pragma once

#include <optional>
#include <string>
#include <utility>
#include <vector>

// What ChildProcess and DetachedProcess share: how a program gets its arguments and its
// environment.

namespace maxdaw {

// Changes to this process's environment for a program it starts; nullopt removes the variable.
using EnvironmentChanges = std::vector<std::pair<std::string, std::optional<std::string>>>;

#if defined(_WIN32)
std::wstring toWide(const std::string& utf8);
// Adds one argument to a command line, quoted the way CommandLineToArgvW and the C runtime take
// it apart again.
void appendArgument(std::wstring& line, const std::wstring& arg);
// "NAME=value\0NAME=value\0\0", sorted by name without regard to case, as Windows wants it.
std::vector<wchar_t> environmentBlock(const EnvironmentChanges& changes);
#else
// "NAME=value" of every variable.
std::vector<std::string> environmentList(const EnvironmentChanges& changes);
#endif

}  // namespace maxdaw
