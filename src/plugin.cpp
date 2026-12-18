// dps_party_sync.hdll: entry point.
//
// hlx-boot LoadLibrary's every hlx\plugins\<folder>\*.hdll when the game
// starts, before any game code runs. That is all this plugin needs: it
// exports nothing to HashLink, hooks nothing and reads no game memory.
// DllMain only starts one background thread, which
//
//   1. watches hlx\mods\dps-meter\history\ for fight logs the meter saves,
//   2. once Steam is up, exchanges each new fight with the other players
//      listed in it, over SteamNetworkingMessages,
//   3. writes what they send to hlx\plugins\dps-party-sync\inbox\.
//
// It logs to party-sync.log next to this file.
#include <windows.h>

#include <cstdio>
#include <string>

#include "fsutil.h"
#include "json.h"
#include "protocol.h"
#include "steam.h"
#include "sync.h"
#include "version.h"

namespace {

HMODULE g_self = nullptr;
std::wstring g_logPath;
SRWLOCK g_logLock = SRWLOCK_INIT;

void logLine(const std::string& s) {
  SYSTEMTIME t;
  GetLocalTime(&t);
  char ts[40];
  snprintf(ts, sizeof ts, "%04u-%02u-%02u %02u:%02u:%02u.%03u ", t.wYear, t.wMonth, t.wDay, t.wHour,
           t.wMinute, t.wSecond, t.wMilliseconds);
  AcquireSRWLockExclusive(&g_logLock);
  ps::appendFile(g_logPath, ts + s + "\r\n");
  ReleaseSRWLockExclusive(&g_logLock);
}

struct Config {
  bool enabled = true;
  bool relayOnly = true;
  bool sendTimeline = true;
};

const char* kDefaultConfig =
    "{\r\n"
    "  \"enabled\": true,\r\n"
    "  \"relayOnly\": true,\r\n"
    "  \"sendTimeline\": true\r\n"
    "}\r\n";

Config loadConfig(const std::wstring& path) {
  Config c;
  std::string text;
  if (!ps::readFile(path, text, 64 * 1024)) {
    if (!ps::fileExists(path) && ps::writeFileAtomic(path, kDefaultConfig))
      logLine("wrote config.json with the defaults");
    return c;
  }
  ps::JsonValue j;
  std::string err;
  if (!ps::parseJson(text.data(), text.size(), j, &err) || j.type != ps::JsonValue::Object) {
    logLine("config.json is not valid JSON (" + err + "); using the defaults");
    return c;
  }
  c.enabled = j.getBool("enabled", true);
  c.relayOnly = j.getBool("relayOnly", true);
  c.sendTimeline = j.getBool("sendTimeline", true);
  return c;
}

void run() {
  wchar_t path[MAX_PATH * 2];
  DWORD n = GetModuleFileNameW(g_self, path, ARRAYSIZE(path));
  if (n == 0 || n >= ARRAYSIZE(path)) return;
  std::wstring pluginDir = ps::parentDir(path);
  std::wstring hlxDir = ps::parentDir(ps::parentDir(pluginDir));

  g_logPath = pluginDir + L"\\party-sync.log";
  WIN32_FILE_ATTRIBUTE_DATA a;
  if (GetFileAttributesExW(g_logPath.c_str(), GetFileExInfoStandard, &a) &&
      (a.nFileSizeHigh != 0 || a.nFileSizeLow > 2 * 1024 * 1024))
    MoveFileExW(g_logPath.c_str(), (g_logPath + L".old").c_str(), MOVEFILE_REPLACE_EXISTING);

  logLine("dps-party-sync " PARTY_SYNC_VERSION " started in process " +
          std::to_string(GetCurrentProcessId()));

  // Two copies (say, an old folder left behind) would answer every peer twice.
  std::wstring mutexName = L"Local\\dps-party-sync-" + std::to_wstring(GetCurrentProcessId());
  HANDLE mutex = CreateMutexW(nullptr, FALSE, mutexName.c_str());
  if (!mutex || GetLastError() == ERROR_ALREADY_EXISTS) {
    logLine("another copy of this plugin is already running in this game; this one stays idle");
    return;
  }

  if (_wcsicmp(ps::leafName(hlxDir).c_str(), L"hlx") != 0) {
    logLine("expected to be at hlx\\plugins\\<folder>\\, but this file is at " + ps::wideToUtf8(path) +
            "; doing nothing");
    return;
  }

  Config cfg = loadConfig(pluginDir + L"\\config.json");
  if (!cfg.enabled) {
    logLine("disabled in config.json; doing nothing");
    return;
  }

  ps::EngineConfig ec;
  ec.historyDir = hlxDir + L"\\mods\\dps-meter\\history";
  ec.inboxDir = pluginDir + L"\\inbox";
  ec.version = PARTY_SYNC_VERSION;
  ec.sendTimeline = cfg.sendTimeline;
  ps::Engine engine(ec, logLine);
  ps::SteamNet steam;

  bool watching = false;
  bool saidWaiting = false;
  bool steamReady = false;
  std::string lastWhy;
  int64_t lastScan = 0, lastBind = 0;

  for (;;) {
    int64_t now = static_cast<int64_t>(GetTickCount64());

    if (!watching) {
      if (ps::dirExists(ec.historyDir)) {
        watching = true;
        size_t existing = engine.snapshotExisting();
        logLine("watching " + ps::wideToUtf8(ec.historyDir) + " (" + std::to_string(existing) +
                " earlier fight(s) there are left alone)");
      } else if (!saidWaiting) {
        saidWaiting = true;
        logLine("waiting for the DPS meter to create " + ps::wideToUtf8(ec.historyDir));
      }
    }
    if (watching && now - lastScan >= 1000) {
      lastScan = now;
      engine.scan(now);
    }

    if (!engine.needsNetwork(now)) {
      Sleep(250);
      continue;
    }

    // Steam is touched only once a fight with other players has been saved.
    if (!steamReady && now - lastBind >= 5000) {
      lastBind = now;
      std::string why;
      if (steam.bind(why)) {
        steamReady = true;
        uint64_t me = steam.selfSteamId();
        engine.setSelfSteamId(me);
        if (cfg.relayOnly)
          logLine(steam.setRelayOnly() ? "relay only: peers will not see this player's IP address"
                                       : "could not switch to relay only");
        steam.initRelayAccess();
        logLine("Steam networking ready; this player is " + std::to_string(me));
      } else if (why != lastWhy) {
        lastWhy = why;
        logLine("Steam networking not available yet: " + why);
      }
    }
    if (steamReady) {
      if (ps::Transport* t = steam.transport()) engine.tick(now, *t);
    }
    Sleep(50);
  }
}

void reportCrash(DWORD code) {
  char buf[96];
  snprintf(buf, sizeof buf, "stopped after an unexpected error 0x%08lX; the game is unaffected",
           static_cast<unsigned long>(code));
  // No lock: the error may have happened while the log lock was held.
  if (!g_logPath.empty()) ps::appendFile(g_logPath, std::string(buf) + "\r\n");
}

DWORD WINAPI worker(LPVOID) {
  __try {
    run();
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    reportCrash(GetExceptionCode());
  }
  return 0;
}

}  // namespace

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
  if (reason == DLL_PROCESS_ATTACH) {
    g_self = instance;
    DisableThreadLibraryCalls(instance);
    // Pin the module so it cannot be unloaded under the running thread.
    HMODULE pinned;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                       reinterpret_cast<LPCWSTR>(&DllMain), &pinned);
    HANDLE t = CreateThread(nullptr, 0, worker, nullptr, 0, nullptr);
    if (t) CloseHandle(t);
  }
  return TRUE;
}
