// Steam networking, reached through the game's own steam_api64.dll.
//
// Nothing here links against Steam: every function is looked up by name at
// run time, so a game build whose steam_api64.dll lacks one simply leaves
// the plugin idle. The struct layouts follow Valve's BSD-licensed
// GameNetworkingSockets headers (steamnetworkingtypes.h), which the
// Steamworks SDK shares.
#pragma once

#include <cstdint>
#include <string>

#include "sync.h"

namespace ps {

class SteamNet {
 public:
  // Looks up the API. False, with a reason, until the game has started Steam.
  bool bind(std::string& why);
  uint64_t selfSteamId() const;
  // ICE off: peers reach each other only through Valve's relays and never
  // learn each other's IP address. Process-wide; the game itself does not
  // use SteamNetworkingSockets.
  bool setRelayOnly();
  void initRelayAccess();
  // Null when Steam has shut down; call every tick, never keep the pointer.
  Transport* transport();

 private:
  bool bound_ = false;
};

}  // namespace ps
