#pragma once

#ifndef MAXDAW_VERSION
#define MAXDAW_VERSION "0.0.0-dev"
#endif

namespace maxdaw {

// Product version (from the top-level CMake project()).
inline constexpr const char* kVersion = MAXDAW_VERSION;

// project.json header.
inline constexpr const char* kProjectFormat = "maxdaw-project";
inline constexpr int kProjectFormatVersion = 1;
inline constexpr const char* kProjectFileName = "project.json";

}  // namespace maxdaw
