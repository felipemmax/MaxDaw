#include "core/commands/Schema.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include "core/commands/CommandError.h"
#include "core/util/Files.h"
#include "core/util/Text.h"

namespace maxdaw::schema {

namespace {

const char* jsonTypeName(const json& value) {
  switch (value.type()) {
    case json::value_t::null: return "null";
    case json::value_t::object: return "object";
    case json::value_t::array: return "array";
    case json::value_t::string: return "string";
    case json::value_t::boolean: return "boolean";
    case json::value_t::number_integer:
    case json::value_t::number_unsigned: return "integer";
    case json::value_t::number_float: return "number";
    default: return "binary";
  }
}

bool isIntegral(const json& value) {
  if (value.is_number_integer()) return true;
  if (!value.is_number_float()) return false;
  const double d = value.get<double>();
  return std::isfinite(d) && d == std::floor(d) && std::fabs(d) < 9.0e15;
}

bool matchesType(const json& value, const std::string& type) {
  if (type == "string") return value.is_string();
  if (type == "boolean") return value.is_boolean();
  if (type == "number") return value.is_number();
  if (type == "integer") return isIntegral(value);
  if (type == "array") return value.is_array();
  if (type == "object") return value.is_object();
  if (type == "null") return value.is_null();
  return true;  // unknown type names do not constrain
}

std::vector<std::string> typeList(const json& schema) {
  std::vector<std::string> types;
  const auto it = schema.find("type");
  if (it == schema.end()) return types;
  if (it->is_string()) types.push_back(it->get<std::string>());
  if (it->is_array())
    for (const auto& entry : *it)
      if (entry.is_string()) types.push_back(entry.get<std::string>());
  return types;
}

std::string typeLabel(const json& schema) {
  const auto types = typeList(schema);
  return types.empty() ? "any" : text::join(types, "|");
}

std::string compact(const json& value) {
  std::string out = value.dump();
  if (out.size() > 60) out = out.substr(0, 57) + "...";
  return out;
}

bool isPathSchema(const json& schema) {
  const auto it = schema.find("format");
  return it != schema.end() && it->is_string() && it->get_ref<const std::string&>() == "path";
}

// Walks `value` along `schema` and rewrites relative format=path strings.
void absolutizeValue(const json& schema, json& value, const std::filesystem::path& base) {
  if (!schema.is_object()) return;
  if (value.is_string()) {
    if (!isPathSchema(schema)) return;
    const std::filesystem::path given = files::fromUtf8(value.get_ref<const std::string&>());
    if (given.empty() || given.is_absolute()) return;
    value = files::toUtf8((base / given).lexically_normal());
  } else if (value.is_array()) {
    if (const auto items = schema.find("items"); items != schema.end())
      for (auto& element : value) absolutizeValue(*items, element, base);
  } else if (value.is_object()) {
    const auto properties = schema.find("properties");
    if (properties == schema.end() || !properties->is_object()) return;
    for (auto& member : value.items())
      if (const auto property = properties->find(member.key()); property != properties->end())
        absolutizeValue(*property, member.value(), base);
  }
}

[[noreturn]] void fail(std::string_view subject, const std::string& message, const std::string& hint = {}) {
  const std::string helpHint = "See 'help " + std::string(subject) + "'.";
  throw CommandError(errc::invalid, std::string(subject) + ": " + message, hint.empty() ? helpHint : hint + " " + helpHint);
}

json validateObject(const json& schema, const json& value, std::string_view subject, const std::string& path);

json validateValue(const json& schema, const json& value, std::string_view subject, const std::string& path) {
  if (!schema.is_object()) return value;

  const auto types = typeList(schema);
  if (!types.empty()) {
    bool ok = false;
    for (const auto& type : types) ok = ok || matchesType(value, type);
    if (!ok)
      fail(subject, "param '" + path + "' must be " + typeLabel(schema) + ", got " + jsonTypeName(value) + " " +
                        compact(value));
  }

  json result = value;
  // 3.0 -> 3 when only an integer is acceptable, so handlers can get<int>().
  if (value.is_number_float() && types.size() == 1 && types.front() == "integer")
    result = static_cast<long long>(value.get<double>());

  if (const auto allowed = schema.find("enum"); allowed != schema.end() && allowed->is_array()) {
    bool found = false;
    for (const auto& candidate : *allowed) found = found || candidate == result;
    if (!found) {
      std::vector<std::string> names;
      for (const auto& candidate : *allowed)
        names.push_back(candidate.is_string() ? candidate.get<std::string>() : candidate.dump());
      const std::string guess = result.is_string() ? text::didYouMean(result.get<std::string>(), names) : std::string();
      fail(subject, "param '" + path + "' must be one of: " + text::join(names, ", ") + "; got " + compact(value), guess);
    }
  }

  if (result.is_number()) {
    const double number = result.get<double>();
    // Handlers read an "integer" with get<int>(), which would wrap a larger value into a
    // valid-looking one: without a declared range, an integer must fit in 32 bits.
    const bool integerOnly = std::find(types.begin(), types.end(), "integer") != types.end() &&
                             std::find(types.begin(), types.end(), "number") == types.end();
    if (integerOnly && !schema.contains("maximum") && number > std::numeric_limits<int>::max())
      fail(subject, "param '" + path + "' must be <= " + std::to_string(std::numeric_limits<int>::max()) + ", got " +
                        compact(result));
    if (integerOnly && !schema.contains("minimum") && number < std::numeric_limits<int>::min())
      fail(subject, "param '" + path + "' must be >= " + std::to_string(std::numeric_limits<int>::min()) + ", got " +
                        compact(result));
    if (const auto it = schema.find("minimum"); it != schema.end() && it->is_number() && number < it->get<double>())
      fail(subject, "param '" + path + "' must be >= " + text::formatNumber(it->get<double>()) + ", got " +
                        text::formatNumber(number));
    if (const auto it = schema.find("maximum"); it != schema.end() && it->is_number() && number > it->get<double>())
      fail(subject, "param '" + path + "' must be <= " + text::formatNumber(it->get<double>()) + ", got " +
                        text::formatNumber(number));
    if (const auto it = schema.find("exclusiveMinimum");
        it != schema.end() && it->is_number() && !(number > it->get<double>()))
      fail(subject, "param '" + path + "' must be > " + text::formatNumber(it->get<double>()) + ", got " +
                        text::formatNumber(number));
  }

  if (result.is_string()) {
    if (const auto it = schema.find("minLength");
        it != schema.end() && it->is_number() && result.get_ref<const std::string&>().size() < it->get<std::size_t>())
      fail(subject, "param '" + path + "' must not be empty");
    if (isPathSchema(schema) && !files::fromUtf8(result.get_ref<const std::string&>()).is_absolute())
      fail(subject, "param '" + path + "' must be an absolute path, got '" + result.get<std::string>() + "'",
           "The host does not share your working directory. The maxdaw CLI and MCP server resolve relative "
           "paths for you; over raw RPC send the full path.");
  }

  if (result.is_array()) {
    if (const auto it = schema.find("minItems"); it != schema.end() && it->is_number() && result.size() < it->get<std::size_t>())
      fail(subject, "param '" + path + "' needs at least " + std::to_string(it->get<std::size_t>()) + " item(s), got " +
                        std::to_string(result.size()));
    if (const auto it = schema.find("maxItems"); it != schema.end() && it->is_number() && result.size() > it->get<std::size_t>())
      fail(subject, "param '" + path + "' takes at most " + std::to_string(it->get<std::size_t>()) + " item(s), got " +
                        std::to_string(result.size()));
    if (const auto it = schema.find("items"); it != schema.end() && it->is_object())
      for (std::size_t i = 0; i < result.size(); ++i)
        result[i] = validateValue(*it, result[i], subject, path + "[" + std::to_string(i) + "]");
  }

  if (result.is_object() && schema.contains("properties")) return validateObject(schema, result, subject, path);
  return result;
}

json validateObject(const json& schema, const json& value, std::string_view subject, const std::string& path) {
  const std::string prefix = path.empty() ? std::string() : path + ".";
  static const json emptyObject = json::object();
  const auto propertiesIt = schema.find("properties");
  const json& properties = propertiesIt != schema.end() && propertiesIt->is_object() ? *propertiesIt : emptyObject;

  // additionalProperties defaults to false: a misspelt param must never be ignored.
  bool allowUnknown = false;
  if (const auto it = schema.find("additionalProperties"); it != schema.end())
    allowUnknown = !(it->is_boolean() && !it->get<bool>());

  json result = json::object();
  for (const auto& item : value.items()) {
    const auto property = properties.find(item.key());
    if (property == properties.end()) {
      if (allowUnknown) {
        result[item.key()] = item.value();
        continue;
      }
      const auto names = propertyNames(schema);
      std::string hint = text::didYouMean(item.key(), names);
      if (!hint.empty()) hint += " ";
      hint += names.empty() ? "This command takes no params." : "Valid params: " + describeParams(schema) + ".";
      fail(subject, "unknown param '" + prefix + item.key() + "'", hint);
    }
    // An explicit null means "not given".
    if (item.value().is_null()) {
      const auto types = typeList(*property);
      if (std::find(types.begin(), types.end(), "null") == types.end()) continue;
    }
    result[item.key()] = validateValue(*property, item.value(), subject, prefix + item.key());
  }

  for (const auto& property : properties.items()) {
    if (result.contains(property.key())) continue;
    if (const auto fallback = property.value().find("default"); fallback != property.value().end())
      result[property.key()] = *fallback;
  }

  if (const auto required = schema.find("required"); required != schema.end() && required->is_array()) {
    for (const auto& name : *required) {
      if (!name.is_string() || result.contains(name.get<std::string>())) continue;
      fail(subject, "missing required param '" + prefix + name.get<std::string>() + "'",
           "Params: " + describeParams(schema) + ".");
    }
  }
  return result;
}

}  // namespace

Param::Param(std::string name, const char* type, std::string description) : name_(std::move(name)) {
  schema_ = json::object();
  if (type != nullptr) schema_["type"] = type;
  if (!description.empty()) schema_["description"] = std::move(description);
}

Param& Param::required() {
  required_ = true;
  return *this;
}
Param& Param::def(json value) {
  schema_["default"] = std::move(value);
  return *this;
}
Param& Param::min(double value) {
  schema_["minimum"] = value;
  return *this;
}
Param& Param::max(double value) {
  schema_["maximum"] = value;
  return *this;
}
Param& Param::moreThan(double value) {
  schema_["exclusiveMinimum"] = value;
  return *this;
}
Param& Param::nonEmpty() {
  schema_[schema_.value("type", "") == "array" ? "minItems" : "minLength"] = 1;
  return *this;
}
Param& Param::oneOf(std::initializer_list<const char*> values) {
  json list = json::array();
  for (const char* value : values) list.push_back(value);
  schema_["enum"] = std::move(list);
  return *this;
}
Param& Param::format(const char* value) {
  schema_["format"] = value;
  return *this;
}
Param& Param::items(json itemSchema) {
  schema_["items"] = std::move(itemSchema);
  return *this;
}
Param& Param::properties(json objectSchema) {
  for (const char* key : {"properties", "required", "additionalProperties"})
    if (objectSchema.contains(key)) schema_[key] = objectSchema[key];
  return *this;
}

Param str(std::string name, std::string description) { return Param(std::move(name), "string", std::move(description)); }
Param path(std::string name, std::string description) {
  Param param(std::move(name), "string", std::move(description));
  return param.format("path");
}
Param num(std::string name, std::string description) { return Param(std::move(name), "number", std::move(description)); }
Param integer(std::string name, std::string description) { return Param(std::move(name), "integer", std::move(description)); }
Param boolean(std::string name, std::string description) { return Param(std::move(name), "boolean", std::move(description)); }
Param array(std::string name, std::string description) { return Param(std::move(name), "array", std::move(description)); }
Param object(std::string name, std::string description) { return Param(std::move(name), "object", std::move(description)); }
Param any(std::string name, std::string description) { return Param(std::move(name), nullptr, std::move(description)); }

json object(std::initializer_list<Param> params) {
  json schema = {{"type", "object"}, {"properties", json::object()}, {"additionalProperties", false}};
  json required = json::array();
  for (const auto& param : params) {
    schema["properties"][param.name()] = param.schema();
    if (param.isRequired()) required.push_back(param.name());
  }
  if (!required.empty()) schema["required"] = std::move(required);
  return schema;
}

json none() { return object({}); }

json validate(const json& objectSchema, const json& params, std::string_view subject) {
  if (!params.is_object())
    fail(subject, std::string("params must be a JSON object, got ") + jsonTypeName(params));
  const auto aliases = objectSchema.find("aliases");
  if (aliases == objectSchema.end() || !aliases->is_object()) return validateObject(objectSchema, params, subject, "");

  json renamed = params;
  for (const auto& alias : aliases->items()) {
    const auto given = renamed.find(alias.key());
    if (given == renamed.end() || !alias.value().is_string()) continue;
    const std::string param = alias.value().get<std::string>();
    if (const auto both = renamed.find(param); both != renamed.end() && *both != *given)
      fail(subject, "params '" + param + "' and '" + alias.key() + "' are the same param with different values",
           "Pass it once.");
    renamed[param] = *given;
    renamed.erase(alias.key());
  }
  return validateObject(objectSchema, renamed, subject, "");
}

void addAlias(json& objectSchema, const std::string& alias, const std::string& param) {
  if (!objectSchema.contains("aliases")) objectSchema["aliases"] = json::object();
  objectSchema["aliases"][alias] = param;
}

std::string aliasTarget(const json& objectSchema, const std::string& name) {
  const auto aliases = objectSchema.find("aliases");
  if (aliases == objectSchema.end() || !aliases->is_object()) return {};
  const auto it = aliases->find(name);
  return it != aliases->end() && it->is_string() ? it->get<std::string>() : std::string();
}

std::vector<std::string> aliasesOf(const json& objectSchema, const std::string& param) {
  std::vector<std::string> out;
  const auto aliases = objectSchema.find("aliases");
  if (aliases == objectSchema.end() || !aliases->is_object()) return out;
  for (const auto& alias : aliases->items())
    if (alias.value().is_string() && alias.value().get<std::string>() == param) out.push_back(alias.key());
  return out;
}

bool isReservedParamName(std::string_view name) {
  return std::find(kReservedParamNames.begin(), kReservedParamNames.end(), name) != kReservedParamNames.end();
}

json absolutizePaths(const json& objectSchema, json params, const std::filesystem::path& baseDirectory) {
  absolutizeValue(objectSchema, params, baseDirectory);
  return params;
}

std::vector<std::string> propertyNames(const json& objectSchema) {
  std::vector<std::string> names;
  const auto it = objectSchema.find("properties");
  if (it != objectSchema.end() && it->is_object())
    for (const auto& property : it->items()) names.push_back(property.key());
  return names;
}

std::string describeParams(const json& objectSchema) {
  std::vector<std::string> requiredNames;
  if (const auto it = objectSchema.find("required"); it != objectSchema.end() && it->is_array())
    for (const auto& name : *it)
      if (name.is_string()) requiredNames.push_back(name.get<std::string>());

  std::vector<std::string> parts;
  const auto it = objectSchema.find("properties");
  if (it == objectSchema.end() || !it->is_object()) return {};
  // Required params first: they are what the caller is most likely missing.
  for (const bool wantRequired : {true, false}) {
    for (const auto& property : it->items()) {
      const bool isRequired =
          std::find(requiredNames.begin(), requiredNames.end(), property.key()) != requiredNames.end();
      if (isRequired != wantRequired) continue;
      std::string names = property.key() + (isRequired ? "*" : "");
      for (const auto& alias : aliasesOf(objectSchema, property.key())) names += "/" + alias;
      parts.push_back(names + " (" + typeLabel(property.value()) + ")");
    }
  }
  return text::join(parts, ", ");
}

}  // namespace maxdaw::schema
