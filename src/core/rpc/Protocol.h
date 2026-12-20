#pragma once

#include <string>

#include "core/Json.h"
#include "core/commands/CommandError.h"

// Wire format: newline-delimited JSON-RPC 2.0 over TCP on 127.0.0.1.
//
//   -> {"jsonrpc":"2.0","id":0,"method":"auth","params":{"token":"..."}}   (must be first)
//   <- {"jsonrpc":"2.0","id":0,"result":{"ok":true,"version":"0.1.0"}}
//   -> {"jsonrpc":"2.0","id":1,"method":"track.add","params":{"name":"Piano"}}
//   <- {"jsonrpc":"2.0","id":1,"result":{"id":"t1","index":0,"name":"Piano"}}
//   <- {"jsonrpc":"2.0","id":2,"error":{"code":-32000,"message":"...",
//                                        "data":{"code":"E_NOT_FOUND","hint":"..."}}}
//
// `method` is a command name, `params` its params object. One message per line;
// a line may be megabytes long. A request without "id" is a notification: it is
// executed and gets no response.

namespace maxdaw::rpc {

inline constexpr int kParseError = -32700;
inline constexpr int kInvalidRequest = -32600;
inline constexpr int kCommandFailed = -32000;  // any CommandError; see error.data.code
inline constexpr int kUnauthorized = -32001;

inline constexpr const char* kAuthMethod = "auth";

json makeRequest(const json& id, const std::string& method, const json& params);
json makeResult(const json& id, json result);
json makeError(const json& id, int rpcCode, const CommandError& error);

// Rebuilds the CommandError carried by a response's "error" member.
CommandError errorFromJson(const json& errorObject);

// One line of wire text (no trailing newline). Never throws: invalid UTF-8 inside
// strings is replaced rather than rejected.
std::string encode(const json& message);

}  // namespace maxdaw::rpc
