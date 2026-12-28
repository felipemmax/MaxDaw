#include "core/util/ProcessStart.h"

#include <map>

#include <juce_core/juce_core.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <unistd.h>
extern char** environ;
#endif

namespace maxdaw {

#if defined(_WIN32)

std::wstring toWide(const std::string& utf8) { return juce::String::fromUTF8(utf8.c_str()).toWideCharPointer(); }

void appendArgument(std::wstring& line, const std::wstring& arg) {
  if (!line.empty()) line += L' ';
  if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) {
    line += arg;
    return;
  }
  line += L'"';
  std::size_t backslashes = 0;
  for (const wchar_t c : arg) {
    if (c == L'\\') {
      ++backslashes;
      continue;
    }
    line.append(c == L'"' ? backslashes * 2 + 1 : backslashes, L'\\');
    backslashes = 0;
    line += c;
  }
  line.append(backslashes * 2, L'\\');
  line += L'"';
}

std::vector<wchar_t> environmentBlock(const EnvironmentChanges& changes) {
  struct NoCase {
    bool operator()(const std::wstring& a, const std::wstring& b) const {
      return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_LESS_THAN;
    }
  };
  std::map<std::wstring, std::wstring, NoCase> variables;
  wchar_t* const all = GetEnvironmentStringsW();
  for (const wchar_t* entry = all; entry != nullptr && *entry != 0; entry += wcslen(entry) + 1) {
    const std::wstring text = entry;
    // From the second character: "=C:=C:\dir" is how the directory of a drive is kept.
    const auto equals = text.find(L'=', 1);
    if (equals != std::wstring::npos) variables[text.substr(0, equals)] = text.substr(equals + 1);
  }
  if (all != nullptr) FreeEnvironmentStringsW(all);
  for (const auto& [name, value] : changes) {
    if (value)
      variables[toWide(name)] = toWide(*value);
    else
      variables.erase(toWide(name));
  }
  std::vector<wchar_t> block;
  for (const auto& [name, value] : variables) {
    const std::wstring entry = name + L"=" + value;
    block.insert(block.end(), entry.begin(), entry.end());
    block.push_back(0);
  }
  if (block.empty()) block.push_back(0);
  block.push_back(0);
  return block;
}

#else

std::vector<std::string> environmentList(const EnvironmentChanges& changes) {
  std::map<std::string, std::string> variables;
  for (char** entry = environ; entry != nullptr && *entry != nullptr; ++entry) {
    const std::string text = *entry;
    const auto equals = text.find('=');
    if (equals != std::string::npos) variables[text.substr(0, equals)] = text.substr(equals + 1);
  }
  for (const auto& [name, value] : changes) {
    if (value)
      variables[name] = *value;
    else
      variables.erase(name);
  }
  std::vector<std::string> environment;
  for (const auto& [name, value] : variables) environment.push_back(name + "=" + value);
  return environment;
}

#endif

}  // namespace maxdaw
