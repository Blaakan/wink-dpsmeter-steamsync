// Strict JSON reader (RFC 8259) with a nesting limit.
//
// It reads the DPS meter's fight logs, our own and the ones party members
// send us. Anything a peer sends goes through here before it touches disk,
// so it rejects anything that is not well-formed JSON: invalid UTF-8,
// lone surrogates, control characters in strings, trailing data, and
// nesting deeper than maxDepth.
#pragma once

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace ps {

struct JsonValue {
  enum Type { Null, Bool, Number, String, Array, Object };

  Type type = Null;
  bool b = false;
  double num = 0;
  std::string str;  // String: decoded UTF-8. Number: the literal as written.
  std::vector<JsonValue> arr;
  std::vector<std::pair<std::string, JsonValue>> obj;

  // Object member lookup (first match). nullptr when absent or not an object.
  const JsonValue* get(const char* key) const;
  std::string getString(const char* key, const std::string& def = std::string()) const;
  double getNumber(const char* key, double def = 0) const;
  bool getBool(const char* key, bool def = false) const;
};

bool parseJson(const char* data, size_t len, JsonValue& out, std::string* err = nullptr,
               int maxDepth = 64);
bool validateJson(const char* data, size_t len, int maxDepth = 64);

// Each non-empty line ("\n" or "\r\n") must be one JSON value.
bool validateJsonLines(const char* data, size_t len, size_t maxLines, int maxDepth = 64);

// Escapes s for use inside a JSON string literal (without the quotes).
std::string jsonEscape(const std::string& s);

}  // namespace ps
