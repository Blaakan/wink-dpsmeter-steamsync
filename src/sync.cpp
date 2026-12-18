#define _CRT_RAND_S
#include "sync.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>

#include "fsutil.h"
#include "json.h"

namespace ps {

namespace {

std::string fmt(const char* f, ...) {
  char buf[1024];
  va_list ap;
  va_start(ap, f);
  vsnprintf(buf, sizeof buf, f, ap);
  va_end(ap);
  return buf;
}

std::string kb(size_t n) { return fmt("%.1f KB", n / 1024.0); }

// Names come from other people's logs; keep them from forging log lines.
std::string printable(const std::string& s) {
  std::string o;
  for (unsigned char c : s) o.push_back(c < 0x20 || c == 0x7F ? '?' : static_cast<char>(c));
  return o;
}

bool endsWithJson(const std::wstring& name) {
  return name.size() > 5 && _wcsicmp(name.c_str() + name.size() - 5, L".json") == 0;
}

// history\<encounter>\fight_*.json, one level deep, as the meter lays it out.
void listFights(const std::wstring& historyDir,
                std::vector<std::pair<std::wstring, std::string>>& out) {
  WIN32_FIND_DATAW d;
  HANDLE h = FindFirstFileW((historyDir + L"\\*").c_str(), &d);
  if (h == INVALID_HANDLE_VALUE) return;
  do {
    if (!(d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
    if (wcscmp(d.cFileName, L".") == 0 || wcscmp(d.cFileName, L"..") == 0) continue;
    std::wstring dir = historyDir + L"\\" + d.cFileName;
    std::string encounter = wideToUtf8(d.cFileName);
    WIN32_FIND_DATAW f;
    HANDLE h2 = FindFirstFileW((dir + L"\\fight_*.json").c_str(), &f);
    if (h2 == INVALID_HANDLE_VALUE) continue;
    do {
      if (f.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
      if (!endsWithJson(f.cFileName)) continue;
      out.emplace_back(dir + L"\\" + f.cFileName, encounter);
    } while (FindNextFileW(h2, &f));
    FindClose(h2);
  } while (FindNextFileW(h, &d));
  FindClose(h);
}

}  // namespace

Engine::Engine(EngineConfig cfg, LogFn log) : cfg_(std::move(cfg)), log_(std::move(log)) {}

std::string Engine::who(uint64_t id) const {
  auto it = peers_.find(id);
  std::string name = it != peers_.end() ? printable(it->second.name) : std::string();
  return name.empty() ? std::to_string(id) : name + " [" + std::to_string(id) + "]";
}

bool Engine::known(uint64_t id, int64_t now) const {
  auto it = peers_.find(id);
  return it != peers_.end() && now - it->second.listedMs < cfg_.offerMs + cfg_.windowMs;
}

uint32_t Engine::newTransferId() {
  unsigned v = 0;
  if (rand_s(&v) != 0) v = static_cast<unsigned>(GetTickCount64()) ^ (++nextId_ * 2654435761u);
  return v ? v : 1;
}

size_t Engine::snapshotExisting() {
  std::vector<std::pair<std::wstring, std::string>> found;
  listFights(cfg_.historyDir, found);
  for (auto& f : found) seen_.insert(f.first);
  return found.size();
}

size_t Engine::scan(int64_t now) {
  std::vector<std::pair<std::wstring, std::string>> found;
  listFights(cfg_.historyDir, found);
  size_t added = 0;
  for (auto& f : found) {
    if (seen_.count(f.first)) continue;
    int64_t age = fileAgeMs(f.first);
    if (age < 0 || age > cfg_.maxFileAgeMs) {
      seen_.insert(f.first);  // an old log copied or imported in: not a fight that just ended
      continue;
    }
    size_t before = fights_.size();
    if (addLocalFight(f.first, f.second, now)) {
      seen_.insert(f.first);
      parseFailures_.erase(f.first);
      added += fights_.size() - before;
    } else if (++parseFailures_[f.first] >= 3) {
      seen_.insert(f.first);
      parseFailures_.erase(f.first);
      log_("giving up on " + wideToUtf8(leafName(f.first)));
    }
  }
  housekeeping(now);
  return added;
}

bool Engine::addLocalFight(const std::wstring& jsonPath, const std::string& encounter, int64_t now) {
  std::string file = wideToUtf8(leafName(jsonPath));
  std::string bytes;
  if (!readFile(jsonPath, bytes, kMaxFightJson)) {
    log_("could not read " + file);
    return false;
  }
  JsonValue j;
  std::string err;
  if (!parseJson(bytes.data(), bytes.size(), j, &err)) {
    log_("could not parse " + file + ": " + err);
    return false;
  }
  std::string id = j.getString("id");
  if (!isValidFightId(id) || id + ".json" != file) {
    log_("skipping " + file + ": its id is \"" + printable(id) + "\"");
    return false;
  }

  // The meter also files old logs into history/ (imports, layout moves). A
  // fight that started hours ago is not one that just ended.
  double startedAt = j.getNumber("startedAt");
  if (startedAt > 0 && static_cast<double>(wallClockMs()) - startedAt > 6.0 * 3600 * 1000) {
    log_("not offering " + id + ": it started more than six hours ago");
    return true;
  }

  auto f = std::make_unique<LocalFight>();
  f->jsonPath = jsonPath;
  f->encounter = encounter;
  f->fightId = id;
  f->name = j.getString("name");
  f->startedAt = startedAt;
  f->savedMs = now;

  uint64_t logSelf = 0;
  std::vector<std::pair<uint64_t, std::string>> others;
  const JsonValue* players = j.get("players");
  if (players && players->type == JsonValue::Array) {
    for (const JsonValue& p : players->arr) {
      uint64_t sid;
      if (!steamIdFromAccountUid(p.getString("accountId"), sid)) continue;
      if (p.getBool("isMe")) logSelf = sid;
      else others.emplace_back(sid, p.getString("name"));
    }
  }
  if (self_ && logSelf && logSelf != self_)
    log_(fmt("warning: %s says this player is %llu, Steam says %llu", id.c_str(),
             static_cast<unsigned long long>(logSelf), static_cast<unsigned long long>(self_)));
  uint64_t me = self_ ? self_ : logSelf;

  std::string names;
  for (auto& o : others) {
    if (o.first == me) continue;
    if (std::find(f->peers.begin(), f->peers.end(), o.first) != f->peers.end()) continue;
    f->peers.push_back(o.first);
    Peer& p = peers_[o.first];
    if (!o.second.empty()) p.name = o.second;
    p.listedMs = now;
    names += (names.empty() ? "" : ", ") + who(o.first);
  }
  if (f->peers.empty())
    log_("new fight " + id + " (" + printable(encounter) + "): nobody else in it, nothing to share");
  else
    log_("new fight " + id + " (" + printable(encounter) + "): offering it to " + names);
  fights_.push_back(std::move(f));
  return true;
}

bool Engine::needsNetwork(int64_t now) const {
  if (!out_.empty() || !control_.empty() || reasm_.active() > 0) return true;
  for (const auto& kv : peers_)
    if (kv.second.heard && now - kv.second.heardMs < 60 * 1000) return true;
  for (const auto& fp : fights_) {
    const LocalFight& f = *fp;
    if (now - f.savedMs >= cfg_.offerMs) continue;
    for (uint64_t pid : f.peers) {
      auto s = f.send.find(pid);
      if (s != f.send.end() && (s->second.done || s->second.failed)) continue;
      if (now - f.savedMs < cfg_.windowMs) return true;
      auto p = peers_.find(pid);
      if (p != peers_.end() && alive(p->second, now)) return true;
    }
  }
  return false;
}

void Engine::tick(int64_t now, Transport& t) {
  while (!control_.empty()) {
    Control& c = control_.front();
    if (t.send(c.to, c.msg.data(), c.msg.size()) == Transport::Busy) break;
    control_.pop_front();
  }

  std::vector<Received> msgs;
  for (int round = 0; round < 8; ++round) {
    msgs.clear();
    size_t n = t.receive(msgs, 32);
    for (auto& m : msgs) handleMessage(now, t, m.from, m.data.data(), m.data.size());
    if (n < 32) break;
  }

  schedule(now, t);
  pump(now, t);
  reasm_.expire(now, 60 * 1000);
  housekeeping(now);
}

void Engine::handleMessage(int64_t now, Transport& t, uint64_t from, const uint8_t* data,
                           size_t len) {
  if (!known(from, now)) {
    auto it = strangerLogged_.find(from);
    if (it == strangerLogged_.end() || now - it->second > 10 * 60 * 1000) {
      strangerLogged_[from] = now;
      log_("ignored a message from " + std::to_string(from) +
           ", who is in none of this player's recent fights");
    }
    return;
  }
  MsgHeader h;
  if (!readHeader(data, len, h)) {
    log_("ignored a malformed message from " + who(from));
    return;
  }
  Peer& p = peers_[from];
  if (now - p.rateStart > 10 * 1000) {
    p.rateStart = now;
    p.rateCount = 0;
    p.rateLogged = false;
  }
  if (++p.rateCount > 1000) {
    if (!p.rateLogged) log_("too many messages from " + who(from) + ", dropping some");
    p.rateLogged = true;
    return;
  }
  p.heard = true;
  p.heardMs = now;

  switch (h.type) {
    case kMsgHello: {
      if (!p.announced) {
        std::string ver(reinterpret_cast<const char*>(data) + kHeaderSize, len - kHeaderSize);
        log_(who(from) + " answered (party-sync " + printable(ver) + ")");
        p.announced = true;
      }
      // Any greeting of ours tells them we are here; one a second is plenty.
      if (!(h.flags & kFlagReply) && (!p.greeted || now - p.helloMs >= 1000))
        sendHello(now, t, from, true);
      break;
    }
    case kMsgAck:
      onAck(from, h.transferId, data[kHeaderSize]);
      break;
    case kMsgChunk: {
      if (!p.announced) {
        log_(who(from) + " answered");
        p.announced = true;
      }
      std::vector<uint8_t> blob;
      std::string why;
      auto r = reasm_.add(from, h, data + kHeaderSize, len - kHeaderSize, now, blob, &why);
      if (r == Reassembler::Rejected) {
        ++rejected_;
        log_("rejected a transfer from " + who(from) + ": " + why);
        sendAck(t, from, h.transferId, 1);
      } else if (r == Reassembler::Complete) {
        sendAck(t, from, h.transferId, acceptBundle(now, from, h, blob));
      }
      break;
    }
  }
}

uint8_t Engine::acceptBundle(int64_t now, uint64_t from, const MsgHeader& h,
                             const std::vector<uint8_t>& blob) {
  (void)now;
  auto reject = [&](const std::string& why) -> uint8_t {
    ++rejected_;
    log_("rejected a fight from " + who(from) + ": " + why);
    return 1;
  };
  Bundle b;
  {
    std::vector<uint8_t> raw;
    if (!decompressBuffer(blob.data(), blob.size(), h.uncompressedSize, raw))
      return reject("it does not decompress");
    if (!decodeBundle(raw.data(), raw.size(), b)) return reject("malformed bundle");
  }
  if (!isValidFightId(b.fightId)) return reject("bad fight id");
  JsonValue j;
  std::string err;
  if (!parseJson(b.json.data(), b.json.size(), j, &err))
    return reject("the fight log is not valid JSON (" + err + ")");
  if (j.type != JsonValue::Object || j.getString("id") != b.fightId)
    return reject("the fight id does not match the log");
  const JsonValue* owner = nullptr;
  const JsonValue* players = j.get("players");
  if (players && players->type == JsonValue::Array)
    for (const JsonValue& p : players->arr)
      if (p.type == JsonValue::Object && p.getBool("isMe")) {
        owner = &p;
        break;
      }
  uint64_t ownerId = 0;
  if (!owner || !steamIdFromAccountUid(owner->getString("accountId"), ownerId) || ownerId != from)
    return reject("the log is not the sender's own");
  if (!b.timeline.empty() && !validateJsonLines(b.timeline.data(), b.timeline.size(), 4000000))
    return reject("the timeline is not valid JSON lines");

  std::wstring enc = sanitizeFolderName(b.encounter);
  std::wstring dir = cfg_.inboxDir + L"\\" + std::to_wstring(from) + L"\\" + enc;
  std::wstring jsonPath = dir + L"\\" + utf8ToWide(b.fightId) + L".json";
  if (fileExists(jsonPath)) {
    log_("already have " + b.fightId + " from " + who(from));
    return 0;
  }
  if (!ensureDir(dir)) {
    log_("could not create " + wideToUtf8(dir));
    return 1;
  }
  bool ok = true;
  if (!b.timeline.empty()) ok = writeFileAtomic(jsonPath + L".timeline", b.timeline);
  ok = ok && writeFileAtomic(jsonPath, b.json);  // the log last: its presence means complete
  if (!ok) {
    log_("could not write " + wideToUtf8(jsonPath));
    return 1;
  }
  ++received_;

  double theirStart = j.getNumber("startedAt");
  const LocalFight* match = nullptr;
  double best = 2 * 60 * 1000;
  if (theirStart > 0)
    for (const auto& f : fights_) {
      double d = std::fabs(f->startedAt - theirStart);
      if (d <= best) {
        best = d;
        match = f.get();
      }
    }

  auto num = [](const JsonValue* v) {
    return v && v->type == JsonValue::Number ? v->str : std::string("null");
  };
  std::string encUtf8 = wideToUtf8(enc);
  std::string rel = std::to_string(from) + "/" + encUtf8 + "/" + b.fightId + ".json";
  std::string ownerName = owner->getString("name");
  std::string line =
      "{\"receivedAt\":" + std::to_string(wallClockMs()) + ",\"from\":\"" + std::to_string(from) +
      "\",\"fromName\":\"" + jsonEscape(ownerName) + "\",\"fight\":\"" + b.fightId +
      "\",\"encounter\":\"" + jsonEscape(encUtf8) + "\",\"name\":\"" +
      jsonEscape(j.getString("name")) + "\",\"startedAt\":" + num(j.get("startedAt")) +
      ",\"duration\":" + num(j.get("duration")) + ",\"damage\":" + num(owner->get("damage")) +
      ",\"heal\":" + num(owner->get("heal")) + ",\"json\":\"" + jsonEscape(rel) +
      "\",\"timeline\":" + (b.timeline.empty() ? std::string("null") : "\"" + jsonEscape(rel + ".timeline") + "\"") +
      ",\"localMatch\":" + (match ? "\"" + match->fightId + "\"" : std::string("null")) + "}\n";
  appendFile(cfg_.inboxDir + L"\\received.jsonl", line);

  log_("received " + b.fightId + " (" + printable(encUtf8) + ") from " + who(from) + ": damage " +
       num(owner->get("damage")) + ", heal " + num(owner->get("heal")) + ", " + kb(b.json.size()) +
       (b.timeline.empty() ? std::string(", no timeline") : " + timeline " + kb(b.timeline.size())) +
       (match ? ", same fight as our " + match->fightId : std::string(", no matching fight of ours")));
  return 0;
}

void Engine::onAck(uint64_t from, uint32_t id, uint8_t status) {
  auto finish = [&](LocalFight& f, PeerSend& st) {
    st.active = false;
    if (status == 0) {
      if (!st.done) ++delivered_;
      st.done = true;
      log_("delivered " + f.fightId + " to " + who(from));
    } else {
      if (!st.failed) ++gaveUp_;
      st.failed = true;
      log_(who(from) + " refused " + f.fightId + " (see their log)");
    }
  };
  for (auto it = out_.begin(); it != out_.end(); ++it) {
    if (it->to == from && it->id == id) {
      LocalFight& f = *it->fight;
      out_.erase(it);
      finish(f, f.send[from]);
      return;
    }
  }
  // A receipt that arrived after we stopped waiting for it still counts.
  for (auto& fp : fights_) {
    auto s = fp->send.find(from);
    if (s != fp->send.end() && s->second.transferId == id && !s->second.done) {
      finish(*fp, s->second);
      return;
    }
  }
}

void Engine::sendHello(int64_t now, Transport& t, uint64_t to, bool reply) {
  MsgHeader h;
  h.type = kMsgHello;
  h.flags = reply ? kFlagReply : 0;
  std::vector<uint8_t> m;
  appendHeader(m, h);
  std::string v = cfg_.version.substr(0, 32);
  m.insert(m.end(), v.begin(), v.end());
  sendControl(t, to, std::move(m));
  Peer& p = peers_[to];
  p.helloMs = now;
  p.greeted = true;
}

void Engine::sendAck(Transport& t, uint64_t to, uint32_t id, uint8_t status) {
  MsgHeader h;
  h.type = kMsgAck;
  h.transferId = id;
  std::vector<uint8_t> m;
  appendHeader(m, h);
  m.push_back(status);
  sendControl(t, to, std::move(m));
}

void Engine::sendControl(Transport& t, uint64_t to, std::vector<uint8_t> msg) {
  if (control_.empty()) {
    Transport::SendResult r = t.send(to, msg.data(), msg.size());
    if (r == Transport::Sent) return;
    if (r == Transport::Failed) {
      log_("could not send to " + who(to));
      return;
    }
  }
  if (control_.size() < 64) control_.push_back({to, std::move(msg)});
}

void Engine::schedule(int64_t now, Transport& t) {
  for (auto& fp : fights_) {
    LocalFight& f = *fp;
    if (now - f.savedMs >= cfg_.offerMs) continue;
    for (uint64_t pid : f.peers) {
      PeerSend& st = f.send[pid];
      if (st.done || st.failed || st.active) continue;
      Peer& p = peers_[pid];
      if (alive(p, now)) {
        if (st.attempts > 0 && now - st.lastEndMs < 5000) continue;
        if (!pack(f)) {
          st.failed = true;
          ++gaveUp_;
          continue;
        }
        Outgoing o;
        o.to = pid;
        o.id = newTransferId();
        o.fight = &f;
        o.count = static_cast<uint16_t>((f.packed.size() + kChunkSize - 1) / kChunkSize);
        st.active = true;
        st.transferId = o.id;
        ++st.attempts;
        out_.push_back(o);
        log_(fmt("sending %s to %s: %s in %u chunk(s), attempt %d", f.fightId.c_str(),
                 who(pid).c_str(), kb(f.packed.size()).c_str(), o.count, st.attempts));
      } else if (now - f.savedMs < cfg_.windowMs &&
                 (!p.greeted || now - p.helloMs >= cfg_.helloEveryMs)) {
        sendHello(now, t, pid, false);
      }
    }
  }
}

void Engine::pump(int64_t now, Transport& t) {
  std::vector<uint8_t> msg;
  for (auto it = out_.begin(); it != out_.end();) {
    Outgoing& o = *it;
    LocalFight& f = *o.fight;
    bool drop = false;
    while (o.next < o.count) {
      size_t off = static_cast<size_t>(o.next) * kChunkSize;
      size_t n = std::min<size_t>(kChunkSize, f.packed.size() - off);
      MsgHeader h;
      h.type = kMsgChunk;
      h.transferId = o.id;
      h.chunkIndex = o.next;
      h.chunkCount = o.count;
      h.compressedSize = static_cast<uint32_t>(f.packed.size());
      h.uncompressedSize = f.packedSize;
      msg.clear();
      appendHeader(msg, h);
      msg.insert(msg.end(), f.packed.begin() + off, f.packed.begin() + off + n);
      Transport::SendResult r = t.send(o.to, msg.data(), msg.size());
      if (r == Transport::Sent) {
        ++o.next;
        continue;
      }
      if (r == Transport::Failed) {
        log_("sending " + f.fightId + " to " + who(o.to) + " failed");
        drop = true;
      }
      break;  // Busy: Steam's send buffer for this peer is full, try next tick
    }
    if (!drop && o.next == o.count && o.doneMs < 0) o.doneMs = now;
    if (!drop && o.doneMs >= 0 && now - o.doneMs > cfg_.ackTimeoutMs) {
      log_("no receipt from " + who(o.to) + " for " + f.fightId);
      drop = true;
    }
    if (drop) {
      PeerSend& st = f.send[o.to];
      st.active = false;
      st.lastEndMs = now;
      if (st.attempts >= cfg_.maxAttempts) {
        st.failed = true;
        ++gaveUp_;
        log_("gave up sending " + f.fightId + " to " + who(o.to));
      }
      it = out_.erase(it);
    } else {
      ++it;
    }
  }
}

bool Engine::pack(LocalFight& f) {
  if (!f.packed.empty()) return true;
  if (f.packFailed) return false;
  Bundle b;
  b.encounter = f.encounter.size() > 200 ? f.encounter.substr(0, 200) : f.encounter;
  b.fightId = f.fightId;
  if (!readFile(f.jsonPath, b.json, kMaxFightJson) || b.json.empty()) {
    log_("could not read " + f.fightId + " to send it");
    f.packFailed = true;
    return false;
  }
  if (cfg_.sendTimeline) {
    std::string tl;
    if (readFile(f.jsonPath + L".timeline", tl, kMaxUncompressed)) b.timeline.swap(tl);
  }
  for (;;) {
    size_t total = 16 + b.encounter.size() + b.fightId.size() + b.json.size() + b.timeline.size();
    std::vector<uint8_t> packed;
    if (total <= kMaxUncompressed) {
      std::vector<uint8_t> raw;
      encodeBundle(b, raw);
      if (compressBuffer(raw, packed) && !packed.empty() && packed.size() <= kMaxCompressed) {
        f.packed.swap(packed);
        f.packedSize = static_cast<uint32_t>(raw.size());
        log_("packed " + f.fightId + ": log " + kb(b.json.size()) + " + timeline " +
             kb(b.timeline.size()) + " -> " + kb(f.packed.size()));
        return true;
      }
    }
    if (b.timeline.empty()) break;
    log_(f.fightId + ": too large with its timeline, sending the log alone");
    b.timeline.clear();
  }
  log_("could not pack " + f.fightId);
  f.packFailed = true;
  return false;
}

void Engine::housekeeping(int64_t now) {
  for (auto& fp : fights_) {
    LocalFight& f = *fp;
    if (f.windowReported || now - f.savedMs < cfg_.windowMs) continue;
    f.windowReported = true;
    std::string silent;
    for (uint64_t pid : f.peers) {
      const PeerSend& st = f.send[pid];
      if (st.done || st.failed || peers_[pid].heard) continue;
      silent += (silent.empty() ? "" : ", ") + who(pid);
    }
    if (!silent.empty())
      log_("no answer about " + f.fightId + " from " + silent +
           " (no party-sync, offline, or their meter did not list this player)");
  }
  purge(now);
}

void Engine::purge(int64_t now) {
  int64_t keep = cfg_.offerMs + cfg_.windowMs;
  for (auto it = fights_.begin(); it != fights_.end();) {
    LocalFight* f = it->get();
    bool busy = std::any_of(out_.begin(), out_.end(), [f](const Outgoing& o) { return o.fight == f; });
    if (busy || now - f->savedMs < keep) ++it;
    else it = fights_.erase(it);
  }
  for (auto it = peers_.begin(); it != peers_.end();) {
    const Peer& p = it->second;
    bool stale = now - p.listedMs > 2 * keep && (!p.heard || now - p.heardMs > cfg_.aliveMs);
    if (stale) it = peers_.erase(it);
    else ++it;
  }
}

}  // namespace ps
