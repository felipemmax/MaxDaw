#include "core/commands/ArgParser.h"

#include <charconv>
#include <cmath>
#include <optional>

#include "core/commands/CommandError.h"
#include "core/commands/Schema.h"
#include "core/util/Text.h"

namespace maxdaw {

namespace {

[[noreturn]] void usage(const std::string& message, const std::string& hint = {}) {
  throw CommandError(errc::usage, message, hint);
}

bool isFlag(const std::string& arg) { return arg.size() > 2 && arg[0] == '-' && arg[1] == '-'; }

std::string kebabToCamel(const std::string& name) {
  std::string out;
  bool upper = false;
  for (const char c : name) {
    if (c == '-') {
      upper = true;
    } else if (upper && c >= 'a' && c <= 'z') {
      out += static_cast<char>(c - 'a' + 'A');
      upper = false;
    } else {
      out += c;
      upper = false;
    }
  }
  return out;
}

std::optional<json> tryParseJson(const std::string& textValue) {
  json parsed = json::parse(textValue, nullptr, /*allow_exceptions=*/false);
  if (parsed.is_discarded()) return std::nullopt;
  return parsed;
}

std::optional<double> tryParseNumber(const std::string& textValue) {
  double value = 0;
  const char* begin = textValue.data();
  const char* end = begin + textValue.size();
  if (begin != end && *begin == '+') ++begin;
  const auto result = std::from_chars(begin, end, value);
  if (result.ec != std::errc() || result.ptr != end || begin == end) return std::nullopt;
  // from_chars also reads "nan", "inf" and "infinity"; none of them is a number a
  // command can use (and JSON cannot carry them).
  if (!std::isfinite(value)) return std::nullopt;
  return value;
}

json numberJson(double value, bool wantInteger) {
  // Converting a double outside the long long range is undefined behaviour; beyond
  // 2^53 a double is not an exact integer anyway, so leave it for validation to reject.
  if (wantInteger && std::fabs(value) < 9.0e15 && value == std::floor(value)) return static_cast<long long>(value);
  return value;
}

// Value for a flag the schema says nothing useful about: JSON if it parses, else text.
json guessValue(const std::string& textValue) {
  if (const auto parsed = tryParseJson(textValue)) return *parsed;
  return textValue;
}

std::string primaryType(const json& propertySchema) {
  const auto it = propertySchema.find("type");
  if (it != propertySchema.end() && it->is_string()) return it->get<std::string>();
  return {};
}

json convertValue(const std::string& flag, const std::string& type, const json& propertySchema, const std::string& textValue) {
  if (type == "string") return textValue;
  if (type == "number" || type == "integer") {
    const auto number = tryParseNumber(textValue);
    if (!number) usage("--" + flag + " needs a number, got '" + textValue + "'");
    return numberJson(*number, type == "integer");
  }
  if (type == "boolean") {
    const std::string lower = text::toLower(textValue);
    if (lower == "true" || lower == "1" || lower == "yes" || lower == "on") return true;
    if (lower == "false" || lower == "0" || lower == "no" || lower == "off") return false;
    usage("--" + flag + " is a boolean; got '" + textValue + "'", "Use --" + flag + " or --no-" + flag + ".");
  }
  if (type == "array") {
    if (const auto parsed = tryParseJson(textValue); parsed && parsed->is_array()) return *parsed;
    // a,b,c shorthand — elements typed by "items" when it names a type.
    std::string itemType;
    if (const auto items = propertySchema.find("items"); items != propertySchema.end() && items->is_object())
      itemType = primaryType(*items);
    json list = json::array();
    std::size_t start = 0;
    while (start <= textValue.size()) {
      const auto comma = textValue.find(',', start);
      std::string element = textValue.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
      element.erase(0, element.find_first_not_of(' '));  // "Violas, Cellos"
      element.erase(element.find_last_not_of(' ') + 1);
      if (!element.empty())
        list.push_back(itemType.empty() ? guessValue(element) : convertValue(flag, itemType, json::object(), element));
      if (comma == std::string::npos) break;
      start = comma + 1;
    }
    return list;
  }
  if (type == "object") {
    const auto parsed = tryParseJson(textValue);
    if (!parsed || !parsed->is_object())
      usage("--" + flag + " needs a JSON object, got '" + textValue + "'", "Example: --" + flag + " '{\"key\": 1}'.");
    return *parsed;
  }
  return guessValue(textValue);
}

}  // namespace

json parseFlagArgs(const json& paramsSchema, const std::vector<std::string>& args, std::string_view commandName) {
  static const json noProperties = json::object();
  const auto propertiesIt = paramsSchema.find("properties");
  const json& properties =
      propertiesIt != paramsSchema.end() && propertiesIt->is_object() ? *propertiesIt : noProperties;

  json base = json::object();
  json flags = json::object();

  for (std::size_t i = 0; i < args.size(); ++i) {
    const std::string& arg = args[i];
    if (!isFlag(arg)) {
      std::string hint = "Params are passed as --name value.";
      const std::string described = schema::describeParams(paramsSchema);
      if (!described.empty()) hint += " Params" + (commandName.empty() ? std::string() : " of " + std::string(commandName)) + ": " + described + ".";
      usage("Unexpected argument '" + arg + "'", hint);
    }

    std::string name = arg.substr(2);
    std::optional<std::string> inlineValue;
    if (const auto eq = name.find('='); eq != std::string::npos) {
      inlineValue = name.substr(eq + 1);
      name = name.substr(0, eq);
    }
    const auto takeValue = [&]() -> std::string {
      if (inlineValue) return *inlineValue;
      if (i + 1 >= args.size()) usage("--" + name + " needs a value");
      return args[++i];
    };

    if (name == "json") {
      const std::string textValue = takeValue();
      const auto parsed = tryParseJson(textValue);
      if (!parsed || !parsed->is_object())
        usage("--json needs a JSON object", "Example: --json '{\"name\": \"Piano\"}'. In PowerShell prefer individual --flags.");
      base.update(*parsed);
      continue;
    }

    // Resolve the schema property: exact, kebab-case, an alias, then --no-<boolean>.
    std::string key = name;
    bool negated = false;
    if (!properties.contains(key)) {
      if (const std::string camel = kebabToCamel(name); properties.contains(camel)) {
        key = camel;
      } else if (const std::string param = schema::aliasTarget(paramsSchema, camel); properties.contains(param)) {
        key = param;
      } else if (name.rfind("no-", 0) == 0) {
        const std::string positive = name.substr(3);
        const std::string positiveCamel = kebabToCamel(positive);
        const std::string candidate = properties.contains(positive) ? positive : positiveCamel;
        if (properties.contains(candidate) && primaryType(properties[candidate]) == "boolean") {
          key = candidate;
          negated = true;
        }
      }
    }

    if (negated) {
      if (inlineValue) usage("--" + name + " does not take a value");
      flags[key] = false;
      continue;
    }

    const auto property = properties.find(key);
    const std::string type = property == properties.end() ? std::string() : primaryType(*property);

    if (type == "boolean") {
      if (inlineValue) {
        flags[key] = convertValue(name, type, *property, *inlineValue);
      } else if (i + 1 < args.size() && (args[i + 1] == "true" || args[i + 1] == "false")) {
        flags[key] = args[++i] == "true";
      } else {
        flags[key] = true;
      }
      continue;
    }

    if (property == properties.end()) {
      // Unknown to the schema: forward it and let validation produce the hint.
      const bool hasValue = inlineValue || (i + 1 < args.size() && !isFlag(args[i + 1]));
      flags[key] = hasValue ? guessValue(takeValue()) : json(true);
      continue;
    }

    json value = convertValue(name, type, *property, takeValue());
    if (const auto before = flags.find(key); type == "array" && before != flags.end())
      before->insert(before->end(), value.begin(), value.end());
    else
      flags[key] = std::move(value);
  }

  base.update(flags);
  return base;
}

bool requestsHelp(const json& paramsSchema, const std::vector<std::string>& args) {
  static const json noProperties = json::object();
  const auto propertiesIt = paramsSchema.find("properties");
  const json& properties =
      propertiesIt != paramsSchema.end() && propertiesIt->is_object() ? *propertiesIt : noProperties;
  for (std::size_t i = 0; i < args.size(); ++i) {
    const std::string& arg = args[i];
    if (arg == "--help" || arg == "-h") return true;
    if (!isFlag(arg) || arg.find('=') != std::string::npos) continue;  // positional, or value inline
    const std::string name = arg.substr(2);
    std::string key = name;
    if (!properties.contains(key)) key = kebabToCamel(name);
    if (!properties.contains(key)) key = schema::aliasTarget(paramsSchema, key);
    const bool known = properties.contains(key);
    const bool negated = !known && name.rfind("no-", 0) == 0;
    if (negated) continue;
    if (known && primaryType(properties[key]) == "boolean") {
      if (i + 1 < args.size() && (args[i + 1] == "true" || args[i + 1] == "false")) ++i;
      continue;
    }
    if (!known && name != "json") {
      if (i + 1 < args.size() && !isFlag(args[i + 1])) ++i;  // as parseFlagArgs guesses
      continue;
    }
    ++i;  // its value, whatever it looks like
  }
  return false;
}

std::vector<std::string> splitCommandLine(std::string_view line) {
  std::vector<std::string> tokens;
  std::string current;
  bool inToken = false;
  char quote = 0;
  for (std::size_t i = 0; i < line.size(); ++i) {
    const char c = line[i];
    if (quote != 0) {
      if (c == quote) {
        quote = 0;
      } else if (c == '\\' && quote == '"' && i + 1 < line.size() && line[i + 1] == '"') {
        current += line[++i];
      } else {
        current += c;
      }
      continue;
    }
    if (c == '\'' || c == '"') {
      quote = c;
      inToken = true;
    } else if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
      if (inToken) tokens.push_back(current);
      current.clear();
      inToken = false;
    } else {
      current += c;
      inToken = true;
    }
  }
  if (quote != 0) usage(std::string("Unterminated ") + quote + " quote in: " + std::string(line));
  if (inToken) tokens.push_back(current);
  return tokens;
}

}  // namespace maxdaw
