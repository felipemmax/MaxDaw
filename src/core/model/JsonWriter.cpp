#include "core/model/JsonWriter.h"

#include "core/util/Text.h"

namespace maxdaw {

namespace {

bool isScalar(const ordered_json& value) { return value.is_primitive(); }

bool isEmptyContainer(const ordered_json& value) {
  return (value.is_array() || value.is_object()) && value.empty();
}

bool isInlineArray(const ordered_json& value) {
  for (const auto& element : value)
    if (!isScalar(element)) return false;
  return true;
}

bool isFlatObject(const ordered_json& value) {
  for (const auto& item : value.items())
    if (!isScalar(item.value()) && !isEmptyContainer(item.value())) return false;
  return true;
}

void writeScalar(const ordered_json& value, std::string& out) {
  if (value.is_number_float())
    out += text::formatNumber(value.get<double>());
  else
    out += value.dump(-1, ' ', false, ordered_json::error_handler_t::replace);
}

std::string quoted(const std::string& s) {
  return ordered_json(s).dump(-1, ' ', false, ordered_json::error_handler_t::replace);
}

void writeInline(const ordered_json& value, std::string& out) {
  if (value.is_array()) {
    out += '[';
    bool first = true;
    for (const auto& element : value) {
      if (!first) out += ", ";
      first = false;
      writeInline(element, out);
    }
    out += ']';
  } else if (value.is_object()) {
    out += '{';
    bool first = true;
    for (const auto& item : value.items()) {
      if (!first) out += ", ";
      first = false;
      out += quoted(item.key());
      out += ": ";
      writeInline(item.value(), out);
    }
    out += '}';
  } else {
    writeScalar(value, out);
  }
}

class Writer {
 public:
  Writer(int indent, int maxInlineWidth) : indent_(indent), maxInlineWidth_(maxInlineWidth) {}

  // `column` is where the value starts on its line (for the inline-width decision).
  void write(const ordered_json& value, int depth, std::size_t column, bool isRoot, std::string& out) const {
    if (value.is_array()) {
      if (value.empty() || isInlineArray(value)) {
        writeInline(value, out);
        return;
      }
      out += "[\n";
      std::size_t index = 0;
      for (const auto& element : value) {
        pad(depth + 1, out);
        write(element, depth + 1, padding(depth + 1), false, out);
        if (++index < value.size()) out += ',';
        out += '\n';
      }
      pad(depth, out);
      out += ']';
      return;
    }
    if (value.is_object()) {
      if (value.empty()) {
        out += "{}";
        return;
      }
      if (!isRoot && isFlatObject(value)) {
        std::string inlineText;
        writeInline(value, inlineText);
        if (column + inlineText.size() < static_cast<std::size_t>(maxInlineWidth_)) {
          out += inlineText;
          return;
        }
      }
      out += "{\n";
      std::size_t index = 0;
      for (const auto& item : value.items()) {
        pad(depth + 1, out);
        const std::string key = quoted(item.key()) + ": ";
        out += key;
        write(item.value(), depth + 1, padding(depth + 1) + key.size(), false, out);
        if (++index < value.size()) out += ',';
        out += '\n';
      }
      pad(depth, out);
      out += '}';
      return;
    }
    writeScalar(value, out);
  }

 private:
  std::size_t padding(int depth) const { return static_cast<std::size_t>(depth * indent_); }
  void pad(int depth, std::string& out) const { out.append(padding(depth), ' '); }

  int indent_;
  int maxInlineWidth_;
};

}  // namespace

std::string writeDiffableJson(const ordered_json& value, int indent, int maxInlineWidth) {
  std::string out;
  Writer(indent, maxInlineWidth).write(value, 0, 0, true, out);
  return out;
}

}  // namespace maxdaw
