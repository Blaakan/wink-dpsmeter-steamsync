#include "protocol.h"

#include <windows.h>
#include <compressapi.h>

#include <cstring>

namespace ps {

namespace {

void put16(std::vector<uint8_t>& o, uint16_t v) {
  o.push_back(static_cast<uint8_t>(v));
  o.push_back(static_cast<uint8_t>(v >> 8));
}

void put32(std::vector<uint8_t>& o, uint32_t v) {
  for (int i = 0; i < 4; ++i) o.push_back(static_cast<uint8_t>(v >> (8 * i)));
}

uint16_t get16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }

uint32_t get32(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

int hexVal(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

// Individual account in the public universe: universe 1, type 1, instance 1.
constexpr uint64_t kSteamIdBase = 0x0110000100000000ull;

}  // namespace

void appendHeader(std::vector<uint8_t>& out, const MsgHeader& h) {
  put32(out, kMsgMagic);
  out.push_back(h.type);
  out.push_back(h.version);
  put16(out, h.flags);
  put32(out, h.transferId);
  put16(out, h.chunkIndex);
  put16(out, h.chunkCount);
  put32(out, h.compressedSize);
  put32(out, h.uncompressedSize);
}

bool readHeader(const uint8_t* data, size_t len, MsgHeader& h) {
  if (len < kHeaderSize || len > kMaxMessage) return false;
  if (get32(data) != kMsgMagic) return false;
  h.type = data[4];
  h.version = data[5];
  h.flags = get16(data + 6);
  h.transferId = get32(data + 8);
  h.chunkIndex = get16(data + 12);
  h.chunkCount = get16(data + 14);
  h.compressedSize = get32(data + 16);
  h.uncompressedSize = get32(data + 20);
  if (h.version != kProtoVersion) return false;
  size_t payload = len - kHeaderSize;
  switch (h.type) {
    case kMsgHello: return payload <= 32;
    case kMsgAck: return payload == 1;
    case kMsgChunk: return payload >= 1 && payload <= kChunkSize;
    default: return false;
  }
}

bool steamIdFromAccountUid(const std::string& uid, uint64_t& steamId64) {
  if (uid.size() != 9 || uid[0] != 'S') return false;
  uint32_t account = 0;
  for (int i = 0; i < 4; ++i) {
    int hi = hexVal(uid[1 + 2 * i]);
    int lo = hexVal(uid[2 + 2 * i]);
    if (hi < 0 || lo < 0) return false;
    account |= static_cast<uint32_t>((hi << 4) | lo) << (8 * i);
  }
  if (account == 0) return false;
  steamId64 = kSteamIdBase | account;
  return true;
}

std::string accountUidFromSteamId(uint64_t steamId64) {
  static const char* hex = "0123456789abcdef";
  uint32_t account = static_cast<uint32_t>(steamId64);
  std::string s = "S";
  for (int i = 0; i < 4; ++i) {
    uint8_t b = static_cast<uint8_t>(account >> (8 * i));
    s.push_back(hex[b >> 4]);
    s.push_back(hex[b & 15]);
  }
  return s;
}

bool isValidFightId(const std::string& id) {
  if (id.size() < 7 || id.size() > 64 || id.compare(0, 6, "fight_") != 0) return false;
  for (size_t i = 6; i < id.size(); ++i) {
    char c = id[i];
    if (!((c >= '0' && c <= '9') || c == '_')) return false;
  }
  return true;
}

std::wstring utf8ToWide(const std::string& s) {
  if (s.empty()) return std::wstring();
  int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  if (n <= 0) return std::wstring();
  std::wstring w(static_cast<size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), &w[0], n);
  return w;
}

std::string wideToUtf8(const std::wstring& w) {
  if (w.empty()) return std::string();
  int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0,
                              nullptr, nullptr);
  if (n <= 0) return std::string();
  std::string s(static_cast<size_t>(n), '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), &s[0], n, nullptr,
                      nullptr);
  return s;
}

std::wstring sanitizeFolderName(const std::string& utf8) {
  std::wstring in = utf8ToWide(utf8);
  std::wstring out;
  for (wchar_t c : in) {
    if (out.size() >= 80) break;
    if (c < 0x20 || c == 0x7F) continue;
    if (wcschr(L"<>:\"/\\|?*", c)) {
      out.push_back(L'_');
      continue;
    }
    out.push_back(c);
  }
  while (!out.empty() && (out.back() == L' ' || out.back() == L'.')) out.pop_back();
  while (!out.empty() && out.front() == L' ') out.erase(out.begin());
  if (out.empty() || out == L"." || out == L"..") return L"unknown";
  // Device names are reserved with or without an extension.
  std::wstring stem = out.substr(0, out.find(L'.'));
  static const wchar_t* reserved[] = {L"CON", L"PRN", L"AUX", L"NUL", L"COM1", L"COM2", L"COM3",
                                      L"COM4", L"COM5", L"COM6", L"COM7", L"COM8", L"COM9",
                                      L"LPT1", L"LPT2", L"LPT3", L"LPT4", L"LPT5", L"LPT6",
                                      L"LPT7", L"LPT8", L"LPT9"};
  for (const wchar_t* r : reserved)
    if (_wcsicmp(stem.c_str(), r) == 0) return L"_" + out;
  return out;
}

bool compressBuffer(const std::vector<uint8_t>& in, std::vector<uint8_t>& out) {
  COMPRESSOR_HANDLE h = nullptr;
  if (!CreateCompressor(COMPRESS_ALGORITHM_XPRESS_HUFF, nullptr, &h)) return false;
  SIZE_T need = 0;
  Compress(h, in.data(), in.size(), nullptr, 0, &need);
  bool ok = false;
  if (need > 0) {
    out.resize(need);
    SIZE_T got = 0;
    if (Compress(h, in.data(), in.size(), out.data(), out.size(), &got)) {
      out.resize(got);
      ok = true;
    }
  }
  CloseCompressor(h);
  if (!ok) out.clear();
  return ok;
}

bool decompressBuffer(const uint8_t* in, size_t inLen, size_t expected, std::vector<uint8_t>& out) {
  out.clear();
  if (expected == 0 || expected > kMaxUncompressed || inLen == 0) return false;
  DECOMPRESSOR_HANDLE h = nullptr;
  if (!CreateDecompressor(COMPRESS_ALGORITHM_XPRESS_HUFF, nullptr, &h)) return false;
  out.resize(expected);
  SIZE_T got = 0;
  BOOL ok = Decompress(h, in, inLen, out.data(), out.size(), &got);
  CloseDecompressor(h);
  if (!ok || got != expected) {
    out.clear();
    return false;
  }
  return true;
}

void encodeBundle(const Bundle& b, std::vector<uint8_t>& out) {
  out.clear();
  out.reserve(16 + b.encounter.size() + b.fightId.size() + b.json.size() + b.timeline.size());
  put32(out, kBundleMagic);
  put16(out, static_cast<uint16_t>(b.encounter.size()));
  put16(out, static_cast<uint16_t>(b.fightId.size()));
  put32(out, static_cast<uint32_t>(b.json.size()));
  put32(out, static_cast<uint32_t>(b.timeline.size()));
  out.insert(out.end(), b.encounter.begin(), b.encounter.end());
  out.insert(out.end(), b.fightId.begin(), b.fightId.end());
  out.insert(out.end(), b.json.begin(), b.json.end());
  out.insert(out.end(), b.timeline.begin(), b.timeline.end());
}

bool decodeBundle(const uint8_t* data, size_t len, Bundle& out) {
  if (len < 16 || get32(data) != kBundleMagic) return false;
  uint64_t encLen = get16(data + 4);
  uint64_t idLen = get16(data + 6);
  uint64_t jsonLen = get32(data + 8);
  uint64_t tlLen = get32(data + 12);
  if (encLen > 256 || idLen > 64 || jsonLen == 0 || jsonLen > kMaxFightJson) return false;
  if (16 + encLen + idLen + jsonLen + tlLen != len) return false;
  const char* p = reinterpret_cast<const char*>(data) + 16;
  out.encounter.assign(p, encLen);
  p += encLen;
  out.fightId.assign(p, idLen);
  p += idLen;
  out.json.assign(p, jsonLen);
  p += jsonLen;
  out.timeline.assign(p, tlLen);
  return true;
}

Reassembler::Result Reassembler::add(uint64_t from, const MsgHeader& h, const uint8_t* payload,
                                     size_t len, int64_t now, std::vector<uint8_t>& completed,
                                     std::string* why) {
  auto reject = [&](const char* m) {
    if (why) *why = m;
    return Rejected;
  };
  Key key{from, h.transferId};
  if (finished_.count(key)) return Pending;  // late duplicate of a finished transfer

  if (h.compressedSize == 0 || h.compressedSize > kMaxCompressed) return reject("bad size");
  if (h.uncompressedSize == 0 || h.uncompressedSize > kMaxUncompressed)
    return reject("bad uncompressed size");
  uint32_t count = (h.compressedSize + kChunkSize - 1) / kChunkSize;
  if (h.chunkCount != count || count > kMaxChunks || h.chunkIndex >= count)
    return reject("bad chunk numbering");
  uint32_t expectLen = static_cast<uint32_t>(h.chunkIndex) + 1u < count ? kChunkSize
                                                : h.compressedSize - kChunkSize * (count - 1);
  if (len != expectLen) return reject("bad chunk length");

  auto it = parts_.find(key);
  if (it == parts_.end()) {
    size_t mine = 0;
    for (const auto& kv : parts_)
      if (kv.first.first == from) ++mine;
    if (mine >= kMaxPerSender) return reject("too many transfers from this sender");
    if (parts_.size() >= kMaxTotal) return reject("too many transfers");
    if (buffered_ + h.compressedSize > kMaxBufferedBytes) return reject("too much buffered");
    Part part;
    part.compressedSize = h.compressedSize;
    part.uncompressedSize = h.uncompressedSize;
    part.count = static_cast<uint16_t>(count);
    part.data.resize(h.compressedSize);
    part.have.assign(count, false);
    buffered_ += h.compressedSize;
    it = parts_.emplace(key, std::move(part)).first;
  }
  Part& part = it->second;
  if (part.compressedSize != h.compressedSize || part.uncompressedSize != h.uncompressedSize) {
    buffered_ -= part.compressedSize;
    parts_.erase(it);
    return reject("chunk headers disagree");
  }
  part.lastMs = now;
  if (part.have[h.chunkIndex]) return Pending;
  std::memcpy(part.data.data() + static_cast<size_t>(h.chunkIndex) * kChunkSize, payload, len);
  part.have[h.chunkIndex] = true;
  if (++part.received < part.count) return Pending;

  completed = std::move(part.data);
  buffered_ -= part.compressedSize;
  parts_.erase(it);
  finished_[key] = now;
  return Complete;
}

void Reassembler::expire(int64_t now, int64_t idleMs) {
  for (auto it = parts_.begin(); it != parts_.end();) {
    if (now - it->second.lastMs > idleMs) {
      buffered_ -= it->second.compressedSize;
      it = parts_.erase(it);
    } else {
      ++it;
    }
  }
  for (auto it = finished_.begin(); it != finished_.end();) {
    if (now - it->second > 10 * 60 * 1000) it = finished_.erase(it);
    else ++it;
  }
}

}  // namespace ps
