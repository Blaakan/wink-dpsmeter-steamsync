// Offline tests: everything except Steam itself.
//
//   party_sync_tests.exe              run the tests
//   party_sync_tests.exe -v           ...and print every engine's log
//   party_sync_tests.exe --inspect <hlx\mods\dps-meter\history>
//                                     list recent fights and who this
//                                     plugin would offer each one to
//
// The end-to-end tests run several engines against a simulated network
// that behaves like SteamNetworkingMessages where it matters here: a
// peer's messages are held back until we have sent that peer something.
#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <deque>
#include <map>
#include <random>
#include <set>
#include <string>
#include <vector>

#include "../src/fsutil.h"
#include "../src/json.h"
#include "../src/protocol.h"
#include "../src/sync.h"

using namespace ps;

static int g_pass = 0, g_fail = 0;
static bool g_verbose = false;

#define CHECK(c)                                                    \
  do {                                                              \
    if (c) {                                                        \
      ++g_pass;                                                     \
    } else {                                                        \
      ++g_fail;                                                     \
      std::printf("  FAIL %s:%d  %s\n", __FILE__, __LINE__, #c);   \
    }                                                               \
  } while (0)

static bool parses(const std::string& s) {
  JsonValue v;
  return parseJson(s.data(), s.size(), v);
}

// ---------------------------------------------------------------------------

static void testJson() {
  std::printf("json\n");
  JsonValue v;
  std::string doc = "{\"a\":[1,2.5,-3e2,true,false,null,\"x\\u00e9\\ud83d\\ude00\\n\"],\"b\":{}}";
  CHECK(parseJson(doc.data(), doc.size(), v));
  const JsonValue* a = v.get("a");
  CHECK(a && a->type == JsonValue::Array && a->arr.size() == 7);
  if (a && a->arr.size() == 7) {
    CHECK(a->arr[2].num == -300);
    CHECK(a->arr[1].str == "2.5");
    CHECK(a->arr[3].b == true);
    CHECK(a->arr[6].str == "x\xC3\xA9\xF0\x9F\x98\x80\n");
  }
  CHECK(v.get("b") && v.get("b")->type == JsonValue::Object);
  CHECK(v.getString("missing", "d") == "d");

  const char* bad[] = {"", "{", "[1,]", "{\"a\":1,}", "01", "1.", "-", "\"\\x\"", "\"\x01\"",
                       "\"\\ud800\"", "\"\\udc00\"", "\"\\ud800\\u0041\"", "\"\xC0\xAF\"",
                       "\"\xED\xA0\x80\"", "\"\xF4\x90\x80\x80\"", "\"\x80\"", "[1] 2", "nul",
                       "tru", "{\"a\" 1}", "{1:2}", "[1 2]", "\"abc", "+1", ".5", "1e", "\xEF\xBB\xBF{}"};
  for (const char* b : bad) {
    bool ok = parses(b);
    if (ok) std::printf("  accepted bad input: %s\n", b);
    CHECK(!ok);
  }
  const char* good[] = {"0", "-0", "1e5", "1E+5", "1.5e-3", "\"\"", "[]", "{}", " [ 1 , 2 ] ",
                        "\"\\/\\b\\f\\r\\t\"", "\"\xF0\x9F\x98\x80\"", "null"};
  for (const char* g : good) {
    bool ok = parses(g);
    if (!ok) std::printf("  rejected good input: %s\n", g);
    CHECK(ok);
  }

  std::string deep64(64, '['), deep65(65, '[');
  deep64 += std::string(64, ']');
  deep65 += std::string(65, ']');
  CHECK(parses(deep64));
  CHECK(!parses(deep65));

  std::string lines = "{\"a\":1}\n[1]\r\n\n\"x\"\n";
  CHECK(validateJsonLines(lines.data(), lines.size(), 10));
  CHECK(!validateJsonLines(lines.data(), lines.size(), 2));
  std::string badLines = "{}\n{";
  CHECK(!validateJsonLines(badLines.data(), badLines.size(), 10));

  std::string weird = "quote\" back\\ nl\n tab\t ctl\x01\x1f end";
  std::string lit = "\"" + jsonEscape(weird) + "\"";
  CHECK(parseJson(lit.data(), lit.size(), v) && v.str == weird);

  // Mutations of a valid document must never crash the parser.
  std::mt19937 rng(1234);
  std::string base = "{\"id\":\"fight_1\",\"players\":[{\"isMe\":true,\"accountId\":\"S01020304\","
                     "\"name\":\"\xC3\xA9l\\u00e9\",\"damage\":12.5e1}],\"x\":[null,false,[{}]]}";
  for (int i = 0; i < 20000; ++i) {
    std::string m = base;
    int edits = 1 + rng() % 4;
    for (int e = 0; e < edits; ++e) {
      size_t pos = rng() % m.size();
      switch (rng() % 3) {
        case 0: m[pos] = static_cast<char>(rng()); break;
        case 1: m.erase(pos, 1 + rng() % 3); break;
        default: m.insert(pos, 1, static_cast<char>(rng())); break;
      }
      if (m.empty()) m = "x";
    }
    parseJson(m.data(), m.size(), v);
  }
  CHECK(true);
}

// ---------------------------------------------------------------------------

static void testIds() {
  std::printf("ids and names\n");
  uint64_t id = 0;
  CHECK(steamIdFromAccountUid("Sefbeadde", id) && id == 0x01100001deadbeefull);
  CHECK(accountUidFromSteamId(0x01100001deadbeefull) == "Sefbeadde");
  CHECK(steamIdFromAccountUid("SEFBEADDE", id) && id == 0x01100001deadbeefull);
  const char* badUids[] = {"", "S", "Sefbeadd", "Sefbeadde0", "sefbeadde", "Sefbeaddg", "S00000000",
                           "40711234"};
  for (const char* b : badUids) CHECK(!steamIdFromAccountUid(b, id));

  CHECK(isValidFightId("fight_20261218_200559_1001833797_1"));
  const char* badIds[] = {"fight_", "Fight_1", "fight_1a", "fight_1/..", "fight_1.json", "../fight_1",
                          "fight_1\\x", "fight_1 "};
  for (const char* b : badIds) CHECK(!isValidFightId(b));
  CHECK(!isValidFightId("fight_" + std::string(70, '1')));

  CHECK(sanitizeFolderName("Target dummy") == L"Target dummy");
  CHECK(sanitizeFolderName("../../x") == L".._.._x");
  CHECK(sanitizeFolderName("..") == L"unknown");
  CHECK(sanitizeFolderName("   ") == L"unknown");
  CHECK(sanitizeFolderName("") == L"unknown");
  CHECK(sanitizeFolderName("CON") == L"_CON");
  CHECK(sanitizeFolderName("con.txt") == L"_con.txt");
  CHECK(sanitizeFolderName("LPT1") == L"_LPT1");
  CHECK(sanitizeFolderName("a\x01" "b\x7f") == L"ab");
  CHECK(sanitizeFolderName("x. . ") == L"x");
  CHECK(sanitizeFolderName("C:\\Windows") == L"C__Windows");
  CHECK(sanitizeFolderName(std::string(300, 'a')).size() == 80);
  CHECK(sanitizeFolderName("Sanctuaire d\xC3\xA9vou\xC3\xA9") == L"Sanctuaire d\u00e9vou\u00e9");
}

// ---------------------------------------------------------------------------

static void testCompression() {
  std::printf("compression\n");
  std::vector<uint8_t> in;
  for (int i = 0; i < 200000; ++i) {
    std::string s = "{\"seq\":" + std::to_string(i) + ",\"kind\":\"damage\"}\n";
    in.insert(in.end(), s.begin(), s.end());
  }
  std::vector<uint8_t> c, d;
  CHECK(compressBuffer(in, c));
  CHECK(!c.empty() && c.size() < in.size() / 4);
  CHECK(decompressBuffer(c.data(), c.size(), in.size(), d) && d == in);
  CHECK(!decompressBuffer(c.data(), c.size(), in.size() - 1, d));
  CHECK(!decompressBuffer(c.data(), c.size(), in.size() + 1, d));
  CHECK(!decompressBuffer(c.data(), c.size() / 2, in.size(), d));
  CHECK(!decompressBuffer(c.data(), c.size(), kMaxUncompressed + 1ull, d));
  std::mt19937 rng(99);
  for (int i = 0; i < 300; ++i) {
    std::vector<uint8_t> junk(1 + rng() % 4096);
    for (auto& b : junk) b = static_cast<uint8_t>(rng());
    if (i % 2 && c.size() > 64) std::copy(c.begin(), c.begin() + 32, junk.begin() + 0 * junk.size());
    decompressBuffer(junk.data(), junk.size(), 1 + rng() % 100000, d);
  }
  CHECK(true);
}

static void testBundle() {
  std::printf("bundle\n");
  Bundle b{"Target dummy", "fight_1_2", "{\"id\":\"fight_1_2\"}", "{}\n{}\n"};
  std::vector<uint8_t> raw;
  encodeBundle(b, raw);
  Bundle o;
  CHECK(decodeBundle(raw.data(), raw.size(), o));
  CHECK(o.encounter == b.encounter && o.fightId == b.fightId && o.json == b.json && o.timeline == b.timeline);
  CHECK(!decodeBundle(raw.data(), raw.size() - 1, o));
  std::vector<uint8_t> longer = raw;
  longer.push_back(0);
  CHECK(!decodeBundle(longer.data(), longer.size(), o));
  std::vector<uint8_t> lie = raw;
  lie[8] = 0xFF;  // JSON length far beyond the data
  lie[9] = 0xFF;
  CHECK(!decodeBundle(lie.data(), lie.size(), o));
  std::mt19937 rng(7);
  for (int i = 0; i < 5000; ++i) {
    std::vector<uint8_t> m = raw;
    m[rng() % m.size()] = static_cast<uint8_t>(rng());
    if (decodeBundle(m.data(), m.size(), o))
      CHECK(16 + o.encounter.size() + o.fightId.size() + o.json.size() + o.timeline.size() == m.size());
  }
}

static std::vector<uint8_t> chunkMsg(uint32_t id, uint16_t idx, uint16_t count, uint32_t csize,
                                     uint32_t usize, const uint8_t* p, size_t n) {
  MsgHeader h;
  h.type = kMsgChunk;
  h.transferId = id;
  h.chunkIndex = idx;
  h.chunkCount = count;
  h.compressedSize = csize;
  h.uncompressedSize = usize;
  std::vector<uint8_t> m;
  appendHeader(m, h);
  m.insert(m.end(), p, p + n);
  return m;
}

static void testWire() {
  std::printf("wire format and reassembly\n");
  MsgHeader h, r;
  h.type = kMsgChunk;
  h.transferId = 0xA1B2C3D4;
  h.chunkIndex = 2;
  h.chunkCount = 3;
  h.compressedSize = 2 * kChunkSize + 5;
  h.uncompressedSize = 777;
  std::vector<uint8_t> m;
  appendHeader(m, h);
  CHECK(m.size() == kHeaderSize);
  m.resize(kHeaderSize + 5);
  CHECK(readHeader(m.data(), m.size(), r));
  CHECK(r.type == h.type && r.transferId == h.transferId && r.chunkIndex == 2 && r.chunkCount == 3 &&
        r.compressedSize == h.compressedSize && r.uncompressedSize == 777);

  std::vector<uint8_t> bad = m;
  bad[0] ^= 1;
  CHECK(!readHeader(bad.data(), bad.size(), r));  // magic
  bad = m;
  bad[5] = 2;
  CHECK(!readHeader(bad.data(), bad.size(), r));  // version
  bad = m;
  bad[4] = 9;
  CHECK(!readHeader(bad.data(), bad.size(), r));  // type
  CHECK(!readHeader(m.data(), kHeaderSize, r));   // chunk without payload
  CHECK(!readHeader(m.data(), 10, r));
  MsgHeader hello;
  hello.type = kMsgHello;
  std::vector<uint8_t> hm;
  appendHeader(hm, hello);
  CHECK(readHeader(hm.data(), hm.size(), r));
  hm.resize(kHeaderSize + 33);
  CHECK(!readHeader(hm.data(), hm.size(), r));
  MsgHeader ack;
  ack.type = kMsgAck;
  std::vector<uint8_t> am;
  appendHeader(am, ack);
  CHECK(!readHeader(am.data(), am.size(), r));
  am.push_back(0);
  CHECK(readHeader(am.data(), am.size(), r));
  std::vector<uint8_t> huge(kMaxMessage + 1, 0);
  std::copy(m.begin(), m.begin() + kHeaderSize, huge.begin());
  CHECK(!readHeader(huge.data(), huge.size(), r));

  // Out of order, with a duplicate.
  std::vector<uint8_t> blob(2 * kChunkSize + 1234);
  std::mt19937 rng(5);
  for (auto& b : blob) b = static_cast<uint8_t>(rng());
  uint32_t cs = static_cast<uint32_t>(blob.size());
  Reassembler ra;
  std::vector<uint8_t> done;
  std::string why;
  auto add = [&](uint64_t from, uint32_t id, uint16_t idx, uint16_t count, uint32_t csz,
                 const uint8_t* p, size_t n) {
    auto msg = chunkMsg(id, idx, count, csz, 999, p, n);
    MsgHeader hh;
    if (!readHeader(msg.data(), msg.size(), hh)) return Reassembler::Rejected;
    return ra.add(from, hh, msg.data() + kHeaderSize, msg.size() - kHeaderSize, 1000, done, &why);
  };
  CHECK(add(1, 7, 2, 3, cs, blob.data() + 2 * kChunkSize, 1234) == Reassembler::Pending);
  CHECK(add(1, 7, 0, 3, cs, blob.data(), kChunkSize) == Reassembler::Pending);
  CHECK(add(1, 7, 0, 3, cs, blob.data(), kChunkSize) == Reassembler::Pending);
  CHECK(add(1, 7, 1, 3, cs, blob.data() + kChunkSize, kChunkSize) == Reassembler::Complete);
  CHECK(done == blob);
  CHECK(ra.active() == 0);
  CHECK(add(1, 7, 1, 3, cs, blob.data() + kChunkSize, kChunkSize) == Reassembler::Pending);  // late duplicate
  CHECK(ra.active() == 0);

  CHECK(add(1, 8, 0, 3, cs, blob.data(), kChunkSize - 1) == Reassembler::Rejected);  // short chunk
  CHECK(add(1, 8, 0, 4, cs, blob.data(), kChunkSize) == Reassembler::Rejected);      // wrong count
  CHECK(add(1, 8, 2, 3, cs, blob.data(), kChunkSize) == Reassembler::Rejected);      // last chunk too long
  CHECK(add(1, 8, 0, 65, 64 * kChunkSize + 1, blob.data(), kChunkSize) == Reassembler::Rejected);
  CHECK(add(1, 9, 0, 3, cs, blob.data(), kChunkSize) == Reassembler::Pending);
  CHECK(add(1, 9, 1, 3, cs + 1, blob.data(), kChunkSize) == Reassembler::Rejected);  // disagrees
  CHECK(ra.active() == 0);

  for (uint32_t id = 100; id < 104; ++id)
    CHECK(add(2, id, 0, 3, cs, blob.data(), kChunkSize) == Reassembler::Pending);
  CHECK(add(2, 104, 0, 3, cs, blob.data(), kChunkSize) == Reassembler::Rejected);  // per-sender cap
  CHECK(add(3, 1, 0, 3, cs, blob.data(), kChunkSize) == Reassembler::Pending);
  CHECK(ra.active() == 5);
  ra.expire(1000 + 60001, 60000);
  CHECK(ra.active() == 0);

  // Random chunk headers must never crash or complete with the wrong size.
  Reassembler fz;
  for (int i = 0; i < 20000; ++i) {
    MsgHeader fh;
    fh.type = kMsgChunk;
    fh.transferId = rng() % 8;
    fh.chunkCount = static_cast<uint16_t>(rng() % 5);
    fh.chunkIndex = static_cast<uint16_t>(rng() % 5);
    fh.compressedSize = rng() % (3 * kChunkSize);
    fh.uncompressedSize = 1 + rng() % 1000;
    size_t n = rng() % 2 ? kChunkSize : 1 + rng() % kChunkSize;
    std::vector<uint8_t> out;
    auto res = fz.add(rng() % 4, fh, blob.data(), n, i, out, nullptr);
    if (res == Reassembler::Complete) CHECK(out.size() == fh.compressedSize);
    if (i % 1000 == 0) fz.expire(i, 500);
  }
  CHECK(true);
}

// --- simulated network ------------------------------------------------------

struct Net {
  std::map<uint64_t, std::deque<Received>> queues;
  std::set<std::pair<uint64_t, uint64_t>> sentTo;  // (a, b): a has sent to b, so a accepts b
  std::map<std::pair<uint64_t, uint64_t>, std::deque<std::vector<uint8_t>>> held;
  bool gating = true;
  int busyEvery = 0;
  int sends = 0;
  size_t bytes = 0;
};

struct NetTransport : Transport {
  Net* net;
  uint64_t me;
  NetTransport(Net* n, uint64_t id) : net(n), me(id) {}

  SendResult send(uint64_t to, const uint8_t* d, size_t n) override {
    if (n > 512 * 1024) return Failed;
    if (net->busyEvery && ++net->sends % net->busyEvery == 0) return Busy;
    net->bytes += n;
    net->sentTo.insert({me, to});
    auto h = net->held.find({to, me});  // sending to them accepts their pending session
    if (h != net->held.end()) {
      for (auto& m : h->second) net->queues[me].push_back({to, m});
      net->held.erase(h);
    }
    std::vector<uint8_t> m(d, d + n);
    if (!net->gating || net->sentTo.count({to, me})) net->queues[to].push_back({me, std::move(m)});
    else net->held[{me, to}].push_back(std::move(m));
    return Sent;
  }

  size_t receive(std::vector<Received>& out, size_t max) override {
    auto& q = net->queues[me];
    size_t n = 0;
    while (n < max && !q.empty()) {
      out.push_back(std::move(q.front()));
      q.pop_front();
      ++n;
    }
    return n;
  }
};

struct Player {
  std::string name;
  uint64_t steamId;
  std::wstring root, history, inbox;
  std::vector<std::string> log;
  std::unique_ptr<Engine> engine;
  std::unique_ptr<NetTransport> transport;
};

static std::wstring g_tmp;

static void removeTree(const std::wstring& dir) {
  WIN32_FIND_DATAW d;
  HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &d);
  if (h != INVALID_HANDLE_VALUE) {
    do {
      if (!wcscmp(d.cFileName, L".") || !wcscmp(d.cFileName, L"..")) continue;
      std::wstring p = dir + L"\\" + d.cFileName;
      if (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) removeTree(p);
      else DeleteFileW(p.c_str());
    } while (FindNextFileW(h, &d));
    FindClose(h);
  }
  RemoveDirectoryW(dir.c_str());
}

static std::unique_ptr<Player> makePlayer(Net& net, const std::string& scenario, const std::string& name,
                                          uint32_t account) {
  auto p = std::make_unique<Player>();
  p->name = name;
  p->steamId = 0x0110000100000000ull | account;
  p->root = g_tmp + L"\\" + utf8ToWide(scenario) + L"\\" + utf8ToWide(name);
  p->history = p->root + L"\\history";
  p->inbox = p->root + L"\\inbox";
  ensureDir(p->history);
  EngineConfig cfg;
  cfg.historyDir = p->history;
  cfg.inboxDir = p->inbox;
  cfg.version = "test";
  Player* raw = p.get();
  p->engine = std::make_unique<Engine>(cfg, [raw](const std::string& s) {
    raw->log.push_back(s);
    if (g_verbose) std::printf("    [%s] %s\n", raw->name.c_str(), s.c_str());
  });
  p->engine->setSelfSteamId(p->steamId);
  p->engine->snapshotExisting();
  p->transport = std::make_unique<NetTransport>(&net, p->steamId);
  return p;
}

struct Who {
  const Player* p;
  std::string claimedUid;  // empty: the player's own
  double damage;
};

static std::string writeFight(const Player& owner, const std::string& encounter, const std::string& id,
                              double startedAt, const std::vector<Who>& players, const std::string& timeline,
                              std::string* jsonOut = nullptr) {
  std::string json = "{\"id\":\"" + id + "\",\"name\":\"" + jsonEscape(encounter) +
                     "\",\"startedAt\":" + std::to_string(static_cast<long long>(startedAt)) +
                     ",\"duration\":42.5,\"players\":[";
  for (size_t i = 0; i < players.size(); ++i) {
    const Who& w = players[i];
    std::string uid = w.claimedUid.empty() ? accountUidFromSteamId(w.p->steamId) : w.claimedUid;
    json += (i ? "," : "") + std::string("{\"uid\":\"") + std::to_string(1000 + i) + "\",\"name\":\"" +
            w.p->name + "\",\"isMe\":" + (w.p == &owner ? "true" : "false") + ",\"accountId\":\"" + uid +
            "\",\"damage\":" + std::to_string(static_cast<long long>(w.damage)) + ",\"heal\":0}";
  }
  json += "]}";
  std::wstring dir = owner.history + L"\\" + utf8ToWide(encounter);
  ensureDir(dir);
  std::wstring path = dir + L"\\" + utf8ToWide(id) + L".json";
  if (!timeline.empty()) writeFileAtomic(path + L".timeline", timeline);
  writeFileAtomic(path, json);
  if (jsonOut) *jsonOut = json;
  return json;
}

static void run(std::vector<Player*> players, int64_t& now, int64_t untilMs) {
  int64_t end = now + untilMs;
  int64_t lastScan = now - 1000;
  while (now < end) {
    now += 50;
    bool scan = now - lastScan >= 1000;
    if (scan) lastScan = now;
    for (Player* p : players) {
      if (scan) p->engine->scan(now);
      if (p->engine->needsNetwork(now)) p->engine->tick(now, *p->transport);
    }
  }
}

static std::string readAll(const std::wstring& path) {
  std::string s;
  readFile(path, s, 256u << 20);
  return s;
}

static bool logHas(const Player& p, const std::string& text) {
  for (const auto& l : p.log)
    if (l.find(text) != std::string::npos) return true;
  return false;
}

static std::wstring inboxPath(const Player& at, const Player& from, const std::string& enc, const std::string& id) {
  return at.inbox + L"\\" + std::to_wstring(from.steamId) + L"\\" + utf8ToWide(enc) + L"\\" + utf8ToWide(id) + L".json";
}

static std::string bigTimeline(size_t approxBytes, unsigned seed) {
  std::mt19937 rng(seed);
  std::string t = "{\"clock\":\"client-observed\",\"version\":1}\n";
  static const char* hex = "0123456789abcdef";
  for (int seq = 0; t.size() < approxBytes; ++seq) {
    std::string pad;
    for (int i = 0; i < 64; ++i) pad.push_back(hex[rng() % 16]);
    t += "{\"seq\":" + std::to_string(seq) + ",\"kind\":\"damage\",\"amount\":" + std::to_string(rng() % 5000) +
         ",\"pad\":\"" + pad + "\"}\n";
  }
  return t;
}

static void testExchange() {
  std::printf("exchange: two players, saves 20 s apart\n");
  Net net;
  auto a = makePlayer(net, "exchange", "Alice", 0x11111111);
  auto b = makePlayer(net, "exchange", "Bob", 0x22222222);
  int64_t now = 1000000;
  double start = static_cast<double>(wallClockMs());
  std::string aJson, bJson;
  std::string aTl = "{\"clock\":\"client-observed\"}\n{\"seq\":0,\"kind\":\"damage\"}\n";
  std::string bTl = bigTimeline(200 * 1024, 1);
  writeFight(*a, "Grand Golem", "fight_20261218_210000_1_1", start, {{a.get(), "", 5000}, {b.get(), "", 300}}, aTl, &aJson);
  run({a.get(), b.get()}, now, 20000);
  CHECK(a->engine->needsNetwork(now));
  writeFight(*b, "Grand Golem", "fight_20261218_210001_7_1", start + 1500, {{b.get(), "", 4000}, {a.get(), "", 200}}, bTl, &bJson);
  run({a.get(), b.get()}, now, 30000);

  std::wstring atA = inboxPath(*a, *b, "Grand Golem", "fight_20261218_210001_7_1");
  std::wstring atB = inboxPath(*b, *a, "Grand Golem", "fight_20261218_210000_1_1");
  CHECK(readAll(atA) == bJson);
  CHECK(readAll(atA + L".timeline") == bTl);
  CHECK(readAll(atB) == aJson);
  CHECK(readAll(atB + L".timeline") == aTl);
  CHECK(a->engine->delivered() == 1 && b->engine->delivered() == 1);
  CHECK(a->engine->received() == 1 && b->engine->received() == 1);
  CHECK(a->engine->rejected() == 0 && b->engine->rejected() == 0);

  std::string idx = readAll(a->inbox + L"\\received.jsonl");
  JsonValue line;
  CHECK(parseJson(idx.data(), idx.size() - 1, line));
  CHECK(line.getString("fight") == "fight_20261218_210001_7_1");
  CHECK(line.getString("from") == std::to_string(b->steamId));
  CHECK(line.getString("fromName") == "Bob");
  CHECK(line.getString("localMatch") == "fight_20261218_210000_1_1");
  CHECK(line.getNumber("damage") == 4000);
  CHECK(logHas(*a, "same fight as our fight_20261218_210000_1_1"));

  // Everything settles: no traffic once both are delivered and the window closes.
  run({a.get(), b.get()}, now, 4 * 60 * 1000);
  CHECK(!a->engine->needsNetwork(now) && !b->engine->needsNetwork(now));
  size_t before = net.bytes;
  run({a.get(), b.get()}, now, 60000);
  CHECK(net.bytes == before);
}

static void testLargeAndBusy() {
  std::printf("exchange: multi-chunk timeline, full send buffers\n");
  Net net;
  net.busyEvery = 3;
  auto a = makePlayer(net, "large", "Alice", 0x11111111);
  auto b = makePlayer(net, "large", "Bob", 0x22222222);
  auto c = makePlayer(net, "large", "Cleo", 0x33333333);
  int64_t now = 1000000;
  double start = static_cast<double>(wallClockMs());
  std::string tl = bigTimeline(3 * 1024 * 1024, 2);
  std::string bJson;
  writeFight(*a, "Boss", "fight_1_1", start, {{a.get(), "", 1}, {b.get(), "", 1}, {c.get(), "", 1}}, "");
  writeFight(*b, "Boss", "fight_2_1", start, {{b.get(), "", 2}, {a.get(), "", 1}, {c.get(), "", 1}}, tl, &bJson);
  writeFight(*c, "Boss", "fight_3_1", start, {{c.get(), "", 3}, {a.get(), "", 1}, {b.get(), "", 1}}, "");
  run({a.get(), b.get(), c.get()}, now, 60000);
  CHECK(logHas(*b, "chunk(s)"));
  bool multi = false;
  for (auto& l : b->log)
    if (l.find("sending fight_2_1") != std::string::npos && l.find(" 1 chunk(s)") == std::string::npos) multi = true;
  CHECK(multi);
  CHECK(readAll(inboxPath(*a, *b, "Boss", "fight_2_1") + L".timeline") == tl);
  CHECK(readAll(inboxPath(*c, *b, "Boss", "fight_2_1") + L".timeline") == tl);
  CHECK(readAll(inboxPath(*a, *b, "Boss", "fight_2_1")) == bJson);
  CHECK(fileExists(inboxPath(*b, *a, "Boss", "fight_1_1")));
  CHECK(fileExists(inboxPath(*b, *c, "Boss", "fight_3_1")));
  CHECK(fileExists(inboxPath(*a, *c, "Boss", "fight_3_1")));
  CHECK(fileExists(inboxPath(*c, *a, "Boss", "fight_1_1")));
  CHECK(a->engine->delivered() == 2 && b->engine->delivered() == 2 && c->engine->delivered() == 2);
}

static void testStranger() {
  std::printf("a player who is not in our fight\n");
  for (int gating = 1; gating >= 0; --gating) {
    Net net;
    net.gating = gating != 0;
    std::string scen = gating ? "stranger-gated" : "stranger-open";
    auto a = makePlayer(net, scen, "Alice", 0x11111111);
    auto b = makePlayer(net, scen, "Bob", 0x22222222);
    auto m = makePlayer(net, scen, "Mallory", 0x66666666);
    int64_t now = 1000000;
    double start = static_cast<double>(wallClockMs());
    writeFight(*a, "Boss", "fight_1_1", start, {{a.get(), "", 1}, {b.get(), "", 1}}, "");
    writeFight(*m, "Boss", "fight_6_1", start, {{m.get(), "", 1}, {a.get(), "", 1}}, "");
    run({a.get(), b.get(), m.get()}, now, 5 * 60 * 1000);
    CHECK(!dirExists(a->inbox + L"\\" + std::to_wstring(m->steamId)));
    CHECK(a->engine->received() == 0);
    CHECK(m->engine->delivered() == 0);
    CHECK(logHas(*m, "no answer about fight_6_1"));
    if (!gating) CHECK(logHas(*a, "ignored a message from " + std::to_string(m->steamId)));
    else CHECK(!logHas(*a, "ignored a message"));  // Steam never even delivered it
    CHECK(logHas(*a, "no answer about fight_1_1 from Bob"));  // Bob has the plugin but no fight
  }
}

static void testForgedOwner() {
  std::printf("a log that is not the sender's own\n");
  Net net;
  auto a = makePlayer(net, "forged", "Alice", 0x11111111);
  auto b = makePlayer(net, "forged", "Bob", 0x22222222);
  auto c = makePlayer(net, "forged", "Cleo", 0x33333333);
  int64_t now = 1000000;
  double start = static_cast<double>(wallClockMs());
  writeFight(*a, "Boss", "fight_1_1", start, {{a.get(), "", 1}, {b.get(), "", 1}}, "");
  // Bob sends a log whose isMe entry claims to be Cleo.
  writeFight(*b, "Boss", "fight_2_1", start, {{b.get(), accountUidFromSteamId(c->steamId), 1}, {a.get(), "", 1}}, "");
  run({a.get(), b.get()}, now, 60000);
  CHECK(!fileExists(inboxPath(*a, *b, "Boss", "fight_2_1")));
  CHECK(a->engine->rejected() == 1);
  CHECK(logHas(*a, "not the sender's own"));
  CHECK(b->engine->gaveUp() == 1);
  CHECK(logHas(*b, "refused fight_2_1"));
  CHECK(fileExists(inboxPath(*b, *a, "Boss", "fight_1_1")));  // the honest direction still works
  CHECK(logHas(*b, "warning: fight_2_1 says this player is"));
}

static void testNoPlugin() {
  std::printf("a party member without the plugin\n");
  Net net;
  auto a = makePlayer(net, "noplugin", "Alice", 0x11111111);
  auto b = makePlayer(net, "noplugin", "Bob", 0x22222222);
  int64_t now = 1000000;
  writeFight(*a, "Boss", "fight_1_1", static_cast<double>(wallClockMs()), {{a.get(), "", 1}, {b.get(), "", 1}}, "");
  run({a.get()}, now, 2 * 60 * 1000);
  CHECK(a->engine->needsNetwork(now));
  size_t hellos = net.held[{a->steamId, b->steamId}].size();
  CHECK(hellos >= 30 && hellos <= 70);  // one greeting every 3 s, no more
  run({a.get()}, now, 2 * 60 * 1000);
  CHECK(!a->engine->needsNetwork(now));
  CHECK(logHas(*a, "no answer about fight_1_1 from Bob"));
}

static void testSoloAndOldFiles() {
  std::printf("solo fights and files that were already there\n");
  Net net;
  auto a = makePlayer(net, "solo", "Alice", 0x11111111);
  auto b = makePlayer(net, "solo", "Bob", 0x22222222);
  int64_t now = 1000000;
  writeFight(*a, "Target dummy", "fight_1_1", static_cast<double>(wallClockMs()), {{a.get(), "", 1}}, "");
  run({a.get()}, now, 5000);
  CHECK(logHas(*a, "nobody else in it"));
  CHECK(!a->engine->needsNetwork(now));
  CHECK(net.bytes == 0);

  // A log that appears now but for a fight from hours ago (an import) is not offered.
  writeFight(*a, "Boss", "fight_2_1", static_cast<double>(wallClockMs()) - 7.0 * 3600 * 1000,
             {{a.get(), "", 1}, {b.get(), "", 1}}, "");
  run({a.get()}, now, 5000);
  CHECK(logHas(*a, "not offering fight_2_1"));
  CHECK(!a->engine->needsNetwork(now));
  CHECK(net.bytes == 0);

  // A fight present before the engine started is left alone.
  writeFight(*b, "Boss", "fight_9_1", static_cast<double>(wallClockMs()), {{b.get(), "", 1}, {a.get(), "", 1}}, "");
  EngineConfig cfg;
  cfg.historyDir = b->history;
  cfg.inboxDir = b->inbox;
  std::vector<std::string> log2;
  Engine late(cfg, [&](const std::string& s) { log2.push_back(s); });
  CHECK(late.snapshotExisting() == 1);
  CHECK(late.scan(now) == 0);
  CHECK(!late.needsNetwork(now));
}

// --- inspect mode -----------------------------------------------------------

static int inspect(const std::wstring& history) {
  struct F {
    std::wstring path;
    std::string enc;
    FILETIME mtime;
  };
  std::vector<F> files;
  WIN32_FIND_DATAW d;
  HANDLE h = FindFirstFileW((history + L"\\*").c_str(), &d);
  if (h == INVALID_HANDLE_VALUE) {
    std::printf("no such folder\n");
    return 1;
  }
  do {
    if (!(d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || !wcscmp(d.cFileName, L".") || !wcscmp(d.cFileName, L".."))
      continue;
    std::wstring dir = history + L"\\" + d.cFileName;
    WIN32_FIND_DATAW f;
    HANDLE h2 = FindFirstFileW((dir + L"\\fight_*.json").c_str(), &f);
    if (h2 == INVALID_HANDLE_VALUE) continue;
    do {
      std::wstring n = f.cFileName;
      if (n.size() > 5 && n.compare(n.size() - 5, 5, L".json") == 0)
        files.push_back({dir + L"\\" + n, wideToUtf8(d.cFileName), f.ftLastWriteTime});
    } while (FindNextFileW(h2, &f));
    FindClose(h2);
  } while (FindNextFileW(h, &d));
  FindClose(h);
  std::sort(files.begin(), files.end(), [](const F& x, const F& y) { return CompareFileTime(&x.mtime, &y.mtime) > 0; });
  if (files.size() > 25) files.resize(25);
  std::printf("%zu most recent fight(s):\n", files.size());
  for (const F& f : files) {
    std::string bytes;
    JsonValue j;
    std::string err;
    if (!readFile(f.path, bytes, kMaxFightJson) || !parseJson(bytes.data(), bytes.size(), j, &err)) {
      std::printf("  %s: unreadable (%s)\n", wideToUtf8(leafName(f.path)).c_str(), err.c_str());
      continue;
    }
    std::printf("  %s  %s  partySize=%s\n", j.getString("id").c_str(), f.enc.c_str(),
                j.get("partySize") ? j.get("partySize")->str.c_str() : "?");
    const JsonValue* players = j.get("players");
    if (!players || players->type != JsonValue::Array) continue;
    for (const JsonValue& p : players->arr) {
      uint64_t sid = 0;
      std::string acc = p.getString("accountId");
      bool ok = steamIdFromAccountUid(acc, sid);
      std::printf("      %-4s %-20s accountId=%-10s %s\n", p.getBool("isMe") ? "me" : "", p.getString("name").c_str(),
                  acc.c_str(), ok ? (p.getBool("isMe") ? "" : ("-> would offer to " + std::to_string(sid)).c_str())
                                  : "(no Steam account: skipped)");
    }
  }
  return 0;
}

int wmain(int argc, wchar_t** argv) {
  SetConsoleOutputCP(CP_UTF8);
  if (argc >= 3 && !wcscmp(argv[1], L"--inspect")) return inspect(argv[2]);
  if (argc >= 2 && !wcscmp(argv[1], L"-v")) g_verbose = true;

  wchar_t tmp[MAX_PATH];
  GetTempPathW(MAX_PATH, tmp);
  g_tmp = std::wstring(tmp) + L"party-sync-tests-" + std::to_wstring(GetCurrentProcessId());
  removeTree(g_tmp);
  ensureDir(g_tmp);

  testJson();
  testIds();
  testCompression();
  testBundle();
  testWire();
  testExchange();
  testLargeAndBusy();
  testStranger();
  testForgedOwner();
  testNoPlugin();
  testSoloAndOldFiles();

  removeTree(g_tmp);
  std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}
