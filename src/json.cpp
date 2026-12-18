#include "json.h"

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <locale.h>

namespace ps {

namespace {

_locale_t cLocale() {
  // The game may change the process locale; numbers in JSON always use '.'.
  static _locale_t l = _create_locale(LC_NUMERIC, "C");
  return l;
}

bool isDigit(unsigned char c) { return c >= '0' && c <= '9'; }

void putUtf8(std::string& s, uint32_t cp) {
  if (cp < 0x80) {
    s.push_back(static_cast<char>(cp));
  } else if (cp < 0x800) {
    s.push_back(static_cast<char>(0xC0 | (cp >> 6)));
    s.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else if (cp < 0x10000) {
    s.push_back(static_cast<char>(0xE0 | (cp >> 12)));
    s.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    s.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else {
    s.push_back(static_cast<char>(0xF0 | (cp >> 18)));
    s.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
    s.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    s.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  }
}

struct Parser {
  const unsigned char* p;
  const unsigned char* end;
  int depth = 0;
  int maxDepth;
  std::string err;

  bool fail(const char* m) {
    if (err.empty()) err = m;
    return false;
  }

  void ws() {
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) ++p;
  }

  bool literal(const char* s, size_t n) {
    if (static_cast<size_t>(end - p) < n || std::memcmp(p, s, n) != 0) return fail("bad literal");
    p += n;
    return true;
  }

  bool hex4(uint32_t& v) {
    if (end - p < 4) return fail("bad \\u escape");
    v = 0;
    for (int i = 0; i < 4; ++i) {
      unsigned char c = p[i];
      v <<= 4;
      if (c >= '0' && c <= '9') v |= c - '0';
      else if (c >= 'a' && c <= 'f') v |= c - 'a' + 10;
      else if (c >= 'A' && c <= 'F') v |= c - 'A' + 10;
      else return fail("bad \\u escape");
    }
    p += 4;
    return true;
  }

  bool string(std::string* out) {
    ++p;  // opening quote
    for (;;) {
      if (p >= end) return fail("unterminated string");
      unsigned char c = *p;
      if (c == '"') {
        ++p;
        return true;
      }
      if (c < 0x20) return fail("control character in string");
      if (c == '\\') {
        ++p;
        if (p >= end) return fail("bad escape");
        unsigned char e = *p++;
        char simple = 0;
        switch (e) {
          case '"': simple = '"'; break;
          case '\\': simple = '\\'; break;
          case '/': simple = '/'; break;
          case 'b': simple = '\b'; break;
          case 'f': simple = '\f'; break;
          case 'n': simple = '\n'; break;
          case 'r': simple = '\r'; break;
          case 't': simple = '\t'; break;
          case 'u': {
            uint32_t cp;
            if (!hex4(cp)) return false;
            if (cp >= 0xD800 && cp <= 0xDBFF) {
              if (end - p < 2 || p[0] != '\\' || p[1] != 'u') return fail("lone surrogate");
              p += 2;
              uint32_t lo;
              if (!hex4(lo)) return false;
              if (lo < 0xDC00 || lo > 0xDFFF) return fail("bad surrogate pair");
              cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
            } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
              return fail("lone surrogate");
            }
            if (out) putUtf8(*out, cp);
            continue;
          }
          default:
            return fail("bad escape");
        }
        if (out) out->push_back(simple);
        continue;
      }
      if (c < 0x80) {
        if (out) out->push_back(static_cast<char>(c));
        ++p;
        continue;
      }
      // Multi-byte UTF-8: reject overlong forms, surrogates, > U+10FFFF.
      int n;
      uint32_t cp, min;
      if ((c & 0xE0) == 0xC0) { n = 1; cp = c & 0x1F; min = 0x80; }
      else if ((c & 0xF0) == 0xE0) { n = 2; cp = c & 0x0F; min = 0x800; }
      else if ((c & 0xF8) == 0xF0) { n = 3; cp = c & 0x07; min = 0x10000; }
      else return fail("invalid UTF-8");
      if (end - p < n + 1) return fail("invalid UTF-8");
      for (int i = 1; i <= n; ++i) {
        if ((p[i] & 0xC0) != 0x80) return fail("invalid UTF-8");
        cp = (cp << 6) | (p[i] & 0x3F);
      }
      if (cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return fail("invalid UTF-8");
      if (out) out->append(reinterpret_cast<const char*>(p), n + 1);
      p += n + 1;
    }
  }

  bool number(JsonValue* out) {
    const unsigned char* s = p;
    if (p < end && *p == '-') ++p;
    if (p >= end) return fail("bad number");
    if (*p == '0') {
      ++p;
    } else if (*p >= '1' && *p <= '9') {
      while (p < end && isDigit(*p)) ++p;
    } else {
      return fail("unexpected character");
    }
    if (p < end && *p == '.') {
      ++p;
      if (p >= end || !isDigit(*p)) return fail("bad number");
      while (p < end && isDigit(*p)) ++p;
    }
    if (p < end && (*p == 'e' || *p == 'E')) {
      ++p;
      if (p < end && (*p == '+' || *p == '-')) ++p;
      if (p >= end || !isDigit(*p)) return fail("bad number");
      while (p < end && isDigit(*p)) ++p;
    }
    if (out) {
      out->type = JsonValue::Number;
      out->str.assign(reinterpret_cast<const char*>(s), p - s);
      out->num = _strtod_l(out->str.c_str(), nullptr, cLocale());
    }
    return true;
  }

  bool value(JsonValue* out) {
    ws();
    if (p >= end) return fail("unexpected end");
    switch (*p) {
      case '{': {
        if (++depth > maxDepth) return fail("nesting too deep");
        ++p;
        if (out) out->type = JsonValue::Object;
        ws();
        if (p < end && *p == '}') {
          ++p;
          --depth;
          return true;
        }
        for (;;) {
          ws();
          if (p >= end || *p != '"') return fail("expected key");
          std::string key;
          if (!string(out ? &key : nullptr)) return false;
          ws();
          if (p >= end || *p != ':') return fail("expected ':'");
          ++p;
          if (out) {
            out->obj.emplace_back(std::move(key), JsonValue());
            if (!value(&out->obj.back().second)) return false;
          } else if (!value(nullptr)) {
            return false;
          }
          ws();
          if (p >= end) return fail("unterminated object");
          if (*p == ',') { ++p; continue; }
          if (*p == '}') { ++p; --depth; return true; }
          return fail("expected ',' or '}'");
        }
      }
      case '[': {
        if (++depth > maxDepth) return fail("nesting too deep");
        ++p;
        if (out) out->type = JsonValue::Array;
        ws();
        if (p < end && *p == ']') {
          ++p;
          --depth;
          return true;
        }
        for (;;) {
          if (out) {
            out->arr.emplace_back();
            if (!value(&out->arr.back())) return false;
          } else if (!value(nullptr)) {
            return false;
          }
          ws();
          if (p >= end) return fail("unterminated array");
          if (*p == ',') { ++p; continue; }
          if (*p == ']') { ++p; --depth; return true; }
          return fail("expected ',' or ']'");
        }
      }
      case '"':
        if (out) out->type = JsonValue::String;
        return string(out ? &out->str : nullptr);
      case 't':
        if (!literal("true", 4)) return false;
        if (out) { out->type = JsonValue::Bool; out->b = true; }
        return true;
      case 'f':
        if (!literal("false", 5)) return false;
        if (out) { out->type = JsonValue::Bool; out->b = false; }
        return true;
      case 'n':
        if (!literal("null", 4)) return false;
        if (out) out->type = JsonValue::Null;
        return true;
      default:
        return number(out);
    }
  }
};

bool run(const char* data, size_t len, JsonValue* out, std::string* err, int maxDepth) {
  Parser ps{reinterpret_cast<const unsigned char*>(data),
            reinterpret_cast<const unsigned char*>(data) + len, 0, maxDepth, {}};
  bool ok = ps.value(out);
  if (ok) {
    ps.ws();
    if (ps.p != ps.end) ok = ps.fail("trailing data");
  }
  if (!ok && err) *err = ps.err;
  return ok;
}

}  // namespace

const JsonValue* JsonValue::get(const char* key) const {
  if (type != Object) return nullptr;
  for (const auto& kv : obj)
    if (kv.first == key) return &kv.second;
  return nullptr;
}

std::string JsonValue::getString(const char* key, const std::string& def) const {
  const JsonValue* v = get(key);
  return v && v->type == String ? v->str : def;
}

double JsonValue::getNumber(const char* key, double def) const {
  const JsonValue* v = get(key);
  return v && v->type == Number ? v->num : def;
}

bool JsonValue::getBool(const char* key, bool def) const {
  const JsonValue* v = get(key);
  return v && v->type == Bool ? v->b : def;
}

bool parseJson(const char* data, size_t len, JsonValue& out, std::string* err, int maxDepth) {
  out = JsonValue();
  return run(data, len, &out, err, maxDepth);
}

bool validateJson(const char* data, size_t len, int maxDepth) {
  return run(data, len, nullptr, nullptr, maxDepth);
}

bool validateJsonLines(const char* data, size_t len, size_t maxLines, int maxDepth) {
  size_t lines = 0;
  size_t start = 0;
  while (start < len) {
    const void* nl = std::memchr(data + start, '\n', len - start);
    size_t stop = nl ? static_cast<size_t>(static_cast<const char*>(nl) - data) : len;
    size_t e = stop;
    if (e > start && data[e - 1] == '\r') --e;
    if (e > start) {
      if (++lines > maxLines) return false;
      if (!validateJson(data + start, e - start, maxDepth)) return false;
    }
    start = stop + 1;
  }
  return true;
}

std::string jsonEscape(const std::string& s) {
  std::string o;
  o.reserve(s.size() + 8);
  for (unsigned char c : s) {
    switch (c) {
      case '"': o += "\\\""; break;
      case '\\': o += "\\\\"; break;
      case '\n': o += "\\n"; break;
      case '\r': o += "\\r"; break;
      case '\t': o += "\\t"; break;
      default:
        if (c < 0x20) {
          static const char* hex = "0123456789abcdef";
          o += "\\u00";
          o.push_back(hex[c >> 4]);
          o.push_back(hex[c & 15]);
        } else {
          o.push_back(static_cast<char>(c));
        }
    }
  }
  return o;
}

}  // namespace ps
