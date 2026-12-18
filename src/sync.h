// The exchange itself, independent of Steam so it can be tested offline.
//
// After the DPS meter saves a fight, every other player in that fight's
// players[] (by Steam account) becomes a peer. We greet each peer every few
// seconds for a while. A peer running this plugin greets us back after
// its own meter saves the same fight; once we have heard from a peer, we
// send it every recent fight of ours that lists it, and it does the same.
//
// Steam only delivers a peer's messages once we have sent that peer
// something ourselves (ISteamNetworkingMessages accepts a session
// implicitly when you send to the other side). We send only to players
// in our own fight logs, so nobody outside them can reach us at all; the
// engine checks the sender again anyway.
#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "protocol.h"

namespace ps {

struct Received {
  uint64_t from = 0;
  std::vector<uint8_t> data;
};

class Transport {
 public:
  enum SendResult { Sent, Busy, Failed };
  virtual ~Transport() = default;
  virtual SendResult send(uint64_t to, const uint8_t* data, size_t len) = 0;
  // Appends up to max messages; returns how many it appended.
  virtual size_t receive(std::vector<Received>& out, size_t max) = 0;
};

using LogFn = std::function<void(const std::string&)>;

struct EngineConfig {
  std::wstring historyDir;  // hlx\mods\dps-meter\history
  std::wstring inboxDir;    // where fights from peers go
  std::string version = "0.0.0";
  bool sendTimeline = true;
  int64_t windowMs = 3 * 60 * 1000;       // greet peers this long after a save
  int64_t offerMs = 10 * 60 * 1000;       // a fight stays on offer this long
  int64_t helloEveryMs = 3000;
  int64_t aliveMs = 3 * 60 * 1000;        // a peer we heard from counts as present this long
  int64_t ackTimeoutMs = 60 * 1000;
  int maxAttempts = 3;
  int64_t maxFileAgeMs = 10 * 60 * 1000;  // a "new" file older than this is history, not a fight
};

class Engine {
 public:
  Engine(EngineConfig cfg, LogFn log);

  void setSelfSteamId(uint64_t id) { self_ = id; }

  // Marks every fight already on disk as seen, so only new ones are shared.
  size_t snapshotExisting();
  // Looks for new fight files; returns how many it took on.
  size_t scan(int64_t now);
  bool addLocalFight(const std::wstring& jsonPath, const std::string& encounter, int64_t now);

  // False when there is nothing to send or wait for, so the caller can
  // leave Steam alone.
  bool needsNetwork(int64_t now) const;
  void tick(int64_t now, Transport& t);

  size_t delivered() const { return delivered_; }
  size_t received() const { return received_; }
  size_t rejected() const { return rejected_; }
  size_t gaveUp() const { return gaveUp_; }

 private:
  struct PeerSend {
    bool done = false;
    bool failed = false;
    bool active = false;
    int attempts = 0;
    uint32_t transferId = 0;
    int64_t lastEndMs = 0;
  };
  struct LocalFight {
    std::wstring jsonPath;
    std::string encounter, fightId, name;
    double startedAt = 0;
    int64_t savedMs = 0;
    bool windowReported = false;
    std::vector<uint64_t> peers;
    std::map<uint64_t, PeerSend> send;
    std::vector<uint8_t> packed;
    uint32_t packedSize = 0;
    bool packFailed = false;
  };
  struct Peer {
    std::string name;
    int64_t listedMs = 0;
    int64_t heardMs = 0;
    int64_t helloMs = 0;
    bool heard = false;
    bool greeted = false;
    bool announced = false;
    int64_t rateStart = 0;
    int rateCount = 0;
    bool rateLogged = false;
  };
  struct Outgoing {
    uint64_t to = 0;
    uint32_t id = 0;
    LocalFight* fight = nullptr;
    uint16_t next = 0;
    uint16_t count = 0;
    int64_t doneMs = -1;
  };
  struct Control {
    uint64_t to;
    std::vector<uint8_t> msg;
  };

  bool alive(const Peer& p, int64_t now) const { return p.heard && now - p.heardMs < cfg_.aliveMs; }
  bool known(uint64_t id, int64_t now) const;
  std::string who(uint64_t id) const;
  void housekeeping(int64_t now);
  void handleMessage(int64_t now, Transport& t, uint64_t from, const uint8_t* data, size_t len);
  uint8_t acceptBundle(int64_t now, uint64_t from, const MsgHeader& h,
                       const std::vector<uint8_t>& blob);
  void onAck(uint64_t from, uint32_t id, uint8_t status);
  void sendHello(int64_t now, Transport& t, uint64_t to, bool reply);
  void sendAck(Transport& t, uint64_t to, uint32_t id, uint8_t status);
  void sendControl(Transport& t, uint64_t to, std::vector<uint8_t> msg);
  void schedule(int64_t now, Transport& t);
  void pump(int64_t now, Transport& t);
  bool pack(LocalFight& f);
  void purge(int64_t now);
  uint32_t newTransferId();

  EngineConfig cfg_;
  LogFn log_;
  uint64_t self_ = 0;
  std::set<std::wstring> seen_;
  std::map<std::wstring, int> parseFailures_;
  std::vector<std::unique_ptr<LocalFight>> fights_;
  std::map<uint64_t, Peer> peers_;
  std::deque<Outgoing> out_;
  std::deque<Control> control_;
  Reassembler reasm_;
  std::map<uint64_t, int64_t> strangerLogged_;
  uint32_t nextId_ = 0;
  size_t delivered_ = 0, received_ = 0, rejected_ = 0, gaveUp_ = 0;
};

}  // namespace ps
