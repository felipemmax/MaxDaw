#include "core/rpc/Protocol.h"

#include <algorithm>
#include <cmath>

namespace maxdaw::rpc {

json makeRequest(const json& id, const std::string& method, const json& params) {
  json message = {{"jsonrpc", "2.0"}, {"method", method}, {"params", params.is_null() ? json::object() : params}};
  if (!id.is_null()) message["id"] = id;
  return message;
}

json makeResult(const json& id, json result) {
  return json{{"jsonrpc", "2.0"}, {"id", id}, {"result", std::move(result)}};
}

json makeError(const json& id, int rpcCode, const CommandError& error) {
  json data = {{"code", error.code}};
  if (!error.hint.empty()) data["hint"] = error.hint;
  return json{{"jsonrpc", "2.0"},
              {"id", id},
              {"error", {{"code", rpcCode}, {"message", error.what()}, {"data", std::move(data)}}}};
}

json makeProgress(const json& id, double fraction, const std::string& message) {
  const double rounded = std::round(std::clamp(fraction, 0.0, 1.0) * 1000.0) / 1000.0;
  return json{{"jsonrpc", "2.0"},
              {"method", kProgressMethod},
              {"params", {{"id", id}, {"fraction", rounded}, {"message", message}}}};
}

json makeNotice(const json& id, const std::string& method, json params) {
  params["id"] = id;
  return json{{"jsonrpc", "2.0"}, {"method", method}, {"params", std::move(params)}};
}

CommandError errorFromJson(const json& errorObject) {
  if (!errorObject.is_object()) return CommandError(errc::internal, "Malformed error response from host");
  std::string code = errc::internal;
  std::string hint;
  if (const auto data = errorObject.find("data"); data != errorObject.end() && data->is_object()) {
    code = data->value("code", code);
    hint = data->value("hint", hint);
  }
  return CommandError(code, errorObject.value("message", std::string("Unknown error")), hint);
}

std::string encode(const json& message) {
  return message.dump(-1, ' ', false, json::error_handler_t::replace);
}

}  // namespace maxdaw::rpc
