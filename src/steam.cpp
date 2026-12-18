#include "steam.h"

#include <windows.h>

#include <cstddef>
#include <initializer_list>

#include "protocol.h"

namespace ps {

namespace {

// --- layouts from GameNetworkingSockets' steamnetworkingtypes.h -------------

#pragma pack(push, 1)
struct SNIdentity {
  int32_t type;  // ESteamNetworkingIdentityType
  int32_t size;
  union {
    uint64_t steamId64;
    uint8_t raw[128];
  };
};
#pragma pack(pop)
static_assert(sizeof(SNIdentity) == 136, "SteamNetworkingIdentity is 136 bytes");

struct SNMessage {  // SteamNetworkingMessage_t, default packing
  void* data;
  int32_t size;
  uint32_t conn;
  SNIdentity peer;
  int64_t connUserData;
  int64_t usecTimeReceived;
  int64_t messageNumber;
  void* pfnFreeData;
  void* pfnRelease;
  int32_t channel;
  int32_t flags;
  int64_t userData;
  uint16_t lane;
  uint16_t pad;
};
static_assert(offsetof(SNMessage, peer) == 16, "m_identityPeer offset");
static_assert(offsetof(SNMessage, connUserData) == 152, "m_nConnUserData offset");
static_assert(offsetof(SNMessage, channel) == 192, "m_nChannel offset");

constexpr int32_t kIdentitySteamID = 16;          // k_ESteamNetworkingIdentityType_SteamID
constexpr int kSendReliable = 8;                  // k_nSteamNetworkingSend_Reliable
constexpr int kSendAutoRestartBrokenSession = 32; // k_nSteamNetworkingSend_AutoRestartBrokenSession
constexpr int kResultOK = 1;                      // k_EResultOK
constexpr int kResultLimitExceeded = 25;          // k_EResultLimitExceeded: send buffer full
constexpr int kConfigIceEnable = 104;             // k_ESteamNetworkingConfig_P2P_Transport_ICE_Enable
constexpr int32_t kIceDisable = 0;                // k_nSteamNetworkingConfig_P2P_Transport_ICE_Enable_Disable

using FnHSteamUser = int32_t (*)();
using FnAccessor = void* (*)();
using FnGetSteamID = uint64_t (*)(void*);
using FnSend = int (*)(void*, const SNIdentity*, const void*, uint32_t, int, int);
using FnReceive = int (*)(void*, int, SNMessage**, int);
using FnRelease = void (*)(SNMessage*);
using FnSetGlobalInt32 = bool (*)(void*, int, int32_t);
using FnInitRelay = void (*)(void*);

struct Api {
  FnHSteamUser hSteamUser = nullptr;
  FnAccessor messages = nullptr;
  FnAccessor utils = nullptr;
  FnAccessor user = nullptr;
  FnGetSteamID getSteamId = nullptr;
  FnSend send = nullptr;
  FnReceive receive = nullptr;
  FnRelease release = nullptr;
  FnSetGlobalInt32 setGlobalInt32 = nullptr;
  FnInitRelay initRelay = nullptr;
};

Api g_api;

template <typename T>
T find(HMODULE m, const char* name) {
  return reinterpret_cast<T>(reinterpret_cast<void*>(GetProcAddress(m, name)));
}

template <typename T>
T findAny(HMODULE m, std::initializer_list<const char*> names) {
  for (const char* n : names)
    if (T f = find<T>(m, n)) return f;
  return nullptr;
}

class SteamTransport : public Transport {
 public:
  void* iface = nullptr;

  SendResult send(uint64_t to, const uint8_t* data, size_t len) override {
    SNIdentity id = {};
    id.type = kIdentitySteamID;
    id.size = sizeof(uint64_t);
    id.steamId64 = to;
    int r = g_api.send(iface, &id, data, static_cast<uint32_t>(len),
                       kSendReliable | kSendAutoRestartBrokenSession, kChannel);
    if (r == kResultOK) return Sent;
    if (r == kResultLimitExceeded) return Busy;
    return Failed;
  }

  size_t receive(std::vector<Received>& out, size_t max) override {
    SNMessage* msgs[32];
    int want = static_cast<int>(max < 32 ? max : 32);
    int n = g_api.receive(iface, kChannel, msgs, want);
    if (n <= 0) return 0;
    for (int i = 0; i < n; ++i) {
      SNMessage* m = msgs[i];
      if (!m) continue;
      if (m->peer.type == kIdentitySteamID && m->data && m->size > 0 &&
          static_cast<size_t>(m->size) <= kMaxMessage) {
        Received r;
        r.from = m->peer.steamId64;
        const uint8_t* p = static_cast<const uint8_t*>(m->data);
        r.data.assign(p, p + m->size);
        out.push_back(std::move(r));
      }
      g_api.release(m);
    }
    return static_cast<size_t>(n);
  }
};

SteamTransport g_transport;

}  // namespace

bool SteamNet::bind(std::string& why) {
  HMODULE m = GetModuleHandleW(L"steam_api64.dll");
  if (!m) {
    why = "steam_api64.dll is not loaded";
    return false;
  }
  Api a;
  a.hSteamUser = find<FnHSteamUser>(m, "SteamAPI_GetHSteamUser");
  a.messages = find<FnAccessor>(m, "SteamAPI_SteamNetworkingMessages_SteamAPI_v002");
  a.utils = findAny<FnAccessor>(m, {"SteamAPI_SteamNetworkingUtils_SteamAPI_v004",
                                    "SteamAPI_SteamNetworkingUtils_SteamAPI_v003"});
  a.user = findAny<FnAccessor>(m, {"SteamAPI_SteamUser_v023", "SteamAPI_SteamUser_v022",
                                   "SteamAPI_SteamUser_v021", "SteamAPI_SteamUser_v020"});
  a.getSteamId = find<FnGetSteamID>(m, "SteamAPI_ISteamUser_GetSteamID");
  a.send = find<FnSend>(m, "SteamAPI_ISteamNetworkingMessages_SendMessageToUser");
  a.receive = find<FnReceive>(m, "SteamAPI_ISteamNetworkingMessages_ReceiveMessagesOnChannel");
  a.release = find<FnRelease>(m, "SteamAPI_SteamNetworkingMessage_t_Release");
  a.setGlobalInt32 = find<FnSetGlobalInt32>(m, "SteamAPI_ISteamNetworkingUtils_SetGlobalConfigValueInt32");
  a.initRelay = find<FnInitRelay>(m, "SteamAPI_ISteamNetworkingUtils_InitRelayNetworkAccess");
  if (!a.hSteamUser || !a.messages || !a.send || !a.receive || !a.release) {
    why = "this steam_api64.dll lacks the SteamNetworkingMessages functions";
    return false;
  }
  if (a.hSteamUser() == 0) {
    why = "the game has not started Steam yet";
    return false;
  }
  if (!a.messages()) {
    why = "SteamNetworkingMessages is unavailable";
    return false;
  }
  g_api = a;
  bound_ = true;
  return true;
}

uint64_t SteamNet::selfSteamId() const {
  if (!bound_ || !g_api.user || !g_api.getSteamId || g_api.hSteamUser() == 0) return 0;
  void* u = g_api.user();
  return u ? g_api.getSteamId(u) : 0;
}

bool SteamNet::setRelayOnly() {
  if (!bound_ || !g_api.utils || !g_api.setGlobalInt32) return false;
  void* u = g_api.utils();
  return u && g_api.setGlobalInt32(u, kConfigIceEnable, kIceDisable);
}

void SteamNet::initRelayAccess() {
  if (!bound_ || !g_api.utils || !g_api.initRelay) return;
  if (void* u = g_api.utils()) g_api.initRelay(u);
}

Transport* SteamNet::transport() {
  if (!bound_ || g_api.hSteamUser() == 0) return nullptr;
  void* iface = g_api.messages();
  if (!iface) return nullptr;
  g_transport.iface = iface;
  return &g_transport;
}

}  // namespace ps
