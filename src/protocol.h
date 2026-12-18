// Wire format, identity helpers and reassembly.
//
// Every message is a 24-byte header followed by a payload, all little-endian:
//
//   0  u32  magic           "PSY1"
//   4  u8   type            1 HELLO, 2 CHUNK, 3 ACK
//   5  u8   version         kProtoVersion
//   6  u16  flags           HELLO: bit 0 = this is a reply
//   8  u32  transferId      CHUNK/ACK: which transfer
//  12  u16  chunkIndex      CHUNK
//  14  u16  chunkCount      CHUNK
//  16  u32  compressedSize  CHUNK: size of the whole compressed bundle
//  20  u32  uncompressed    CHUNK: size of the bundle once decompressed
//  24  ...  payload         HELLO: plugin version text; CHUNK: bundle bytes;
//                           ACK: one status byte (0 stored, 1 rejected)
//
// A transfer carries one bundle: one fight log and its timeline, compressed
// with XPRESS+Huffman (Windows Compression API) and cut into chunks of
// kChunkSize bytes. The bundle itself is:
//
//   0  u32  magic "PSB1"
//   4  u16  encounter length    (UTF-8 folder name under history/)
//   6  u16  fight id length
//   8  u32  fight JSON length
//  12  u32  timeline length     (0 when not sent)
//  16  ...  encounter, fight id, fight JSON, timeline
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace ps {

constexpr uint32_t kMsgMagic = 0x31595350u;     // "PSY1"
constexpr uint32_t kBundleMagic = 0x31425350u;  // "PSB1"
constexpr uint8_t kProtoVersion = 1;
constexpr int kChannel = 0x5053;  // ISteamNetworkingMessages channel; the game uses none

enum MsgType : uint8_t { kMsgHello = 1, kMsgChunk = 2, kMsgAck = 3 };
constexpr uint16_t kFlagReply = 1;

constexpr size_t kHeaderSize = 24;
constexpr uint32_t kChunkSize = 192 * 1024;  // Steam's limit is 512 KiB per message
constexpr uint32_t kMaxChunks = 64;
constexpr uint32_t kMaxCompressed = kChunkSize * kMaxChunks;  // 12 MiB on the wire
constexpr uint32_t kMaxUncompressed = 64u * 1024 * 1024;
constexpr uint32_t kMaxFightJson = 8u * 1024 * 1024;
constexpr size_t kMaxMessage = kHeaderSize + kChunkSize;

struct MsgHeader {
  uint8_t type = 0;
  uint8_t version = kProtoVersion;
  uint16_t flags = 0;
  uint32_t transferId = 0;
  uint16_t chunkIndex = 0;
  uint16_t chunkCount = 0;
  uint32_t compressedSize = 0;
  uint32_t uncompressedSize = 0;
};

void appendHeader(std::vector<uint8_t>& out, const MsgHeader& h);
// Checks magic, version, type and the payload size allowed for the type.
bool readHeader(const uint8_t* data, size_t len, MsgHeader& h);

// Farever's st.Player.uid for a Steam account is "S" + the 32-bit account
// id's four bytes as hex, low byte first: "Sefbeadde" is account 0xdeadbeef.
// (mpman.UserID.getPlatform decodes it the same way.)
bool steamIdFromAccountUid(const std::string& uid, uint64_t& steamId64);
std::string accountUidFromSteamId(uint64_t steamId64);

// "fight_" followed by digits and underscores, as the DPS meter names them.
bool isValidFightId(const std::string& id);

std::wstring utf8ToWide(const std::string& s);
std::string wideToUtf8(const std::wstring& s);

// Turns a peer-supplied encounter name into one safe folder name: no path
// separators, reserved characters or device names, at most 80 characters.
std::wstring sanitizeFolderName(const std::string& utf8);

bool compressBuffer(const std::vector<uint8_t>& in, std::vector<uint8_t>& out);
// Fails unless the data decompresses to exactly `expected` bytes.
bool decompressBuffer(const uint8_t* in, size_t inLen, size_t expected, std::vector<uint8_t>& out);

struct Bundle {
  std::string encounter;
  std::string fightId;
  std::string json;
  std::string timeline;
};

void encodeBundle(const Bundle& b, std::vector<uint8_t>& out);
bool decodeBundle(const uint8_t* data, size_t len, Bundle& out);

// Collects CHUNK messages into whole compressed bundles, with caps on how
// much any one sender, and everyone together, can make us hold.
class Reassembler {
 public:
  enum Result { Pending, Complete, Rejected };

  Result add(uint64_t from, const MsgHeader& h, const uint8_t* payload, size_t len, int64_t now,
             std::vector<uint8_t>& completed, std::string* why);
  void expire(int64_t now, int64_t idleMs);
  size_t active() const { return parts_.size(); }

  static constexpr size_t kMaxPerSender = 4;
  static constexpr size_t kMaxTotal = 16;
  static constexpr uint64_t kMaxBufferedBytes = 64ull * 1024 * 1024;

 private:
  struct Part {
    uint32_t compressedSize = 0;
    uint32_t uncompressedSize = 0;
    uint16_t count = 0;
    uint16_t received = 0;
    std::vector<uint8_t> data;
    std::vector<bool> have;
    int64_t lastMs = 0;
  };
  using Key = std::pair<uint64_t, uint32_t>;
  std::map<Key, Part> parts_;
  std::map<Key, int64_t> finished_;  // recently completed, to drop late duplicates
  uint64_t buffered_ = 0;
};

}  // namespace ps
