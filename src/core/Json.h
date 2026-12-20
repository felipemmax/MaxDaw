#pragma once

#include <nlohmann/json.hpp>

namespace maxdaw {

// `json` keeps keys sorted (results, params, schemas). `ordered_json` keeps
// insertion order and is used wherever the key order is part of the output
// (project.json on disk, help output).
using json = nlohmann::json;
using ordered_json = nlohmann::ordered_json;

}  // namespace maxdaw
