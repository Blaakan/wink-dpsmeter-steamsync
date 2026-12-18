# dps-party-sync (proof of concept)

An add-on for xWink's DPS meter. After each fight it sends the meter's saved
fight log to the other players in that fight, over Steam, and keeps theirs.
Each player then has every party member's own numbers, not only the part
their meter could see.

It runs beside the meter and changes nothing in it. There is no server: data
goes from player to player through Steam's relays.

**Status: 0.1.0. The plugin has been tested offline and has loaded outside
the game. Two players have not yet run it against each other. That first
live test is what this build is for.**

## Install

Requires the DPS meter (hlx) installed and working.

1. Close the game.
2. Download `dps-party-sync-<version>.zip` from this repo's
   [Releases](https://github.com/Blaakan/wink-dpsmeter-steamsync/releases)
   and unzip it into the Farever game folder. That adds one folder:
   `hlx\plugins\dps-party-sync\` holding `dps_party_sync.hdll` and this README.
3. Start the game.

hlx loads the plugin at startup. Check that `hlx\logs\hlx.log` contains a
line like `LoadPlugin: loaded ...\hlx\plugins\dps-party-sync\dps_party_sync.hdll`,
and that `hlx\plugins\dps-party-sync\party-sync.log` was created.

To uninstall, close the game and delete the `hlx\plugins\dps-party-sync\`
folder.

## Testing it with two players

Both players install the meter and this plugin, and group up.

1. Fight something together where both players act. A solo target dummy is
   never shared.
2. Wait for the meter to save the fight. Within about 10 to 30 seconds each
   player's `party-sync.log` should show lines like these:
   ```
   new fight fight_... (Encounter): offering it to <name> [7656...]
   <name> [7656...] answered (party-sync 0.1.0)
   sending fight_... to <name> [7656...]: ... KB in 1 chunk(s), attempt 1
   received fight_... (Encounter) from <name> [7656...]: damage ..., heal ..., same fight as our fight_...
   delivered fight_... to <name> [7656...]
   ```
3. The other player's log is then in
   `hlx\plugins\dps-party-sync\inbox\<their SteamID64>\<Encounter>\`.

Please send both `party-sync.log` files, whether it worked or not.

## What it sends, and to whom

- **What:** the two files the meter saved for the fight:
  `history\<Encounter>\fight_<id>.json` and its `.json.timeline`. That is
  your character name, class, Steam account id (the game already shares it
  with other players), damage, healing, skills, gear, and the event timeline.
  Nothing else is read or sent.
- **To whom:** only players in that fight's `players` list who have a Steam
  account id, minus you. They get it only if they also run this plugin and
  their meter listed you in the same fight.
- **When:** only fights that end while the game is running. Fights already
  in history when the game starts are never sent.
- **How:** Steam's `SteamNetworkingMessages`, through the game's own
  `steam_api64.dll`. Messages go through Valve's relays. By default
  (`relayOnly`) the plugin turns off direct connections, so other players
  never learn your IP address. Valve encrypts and authenticates the traffic.

Steam delivers a player's messages only after we have sent that player
something. The plugin sends only to people in your own fight logs, so nobody
else can reach it. It also checks that every fight it receives comes from
someone in a recent fight of yours, and that the log is the sender's own:
its `isMe` entry must match the sender's Steam account. It rejects anything
that is not well-formed JSON, and caps sizes: at most 12 MB compressed and
64 MB unpacked per fight.

## What you get

```
hlx\plugins\dps-party-sync\
  party-sync.log                  what happened, with times (party-sync.log.old past 2 MB)
  config.json                     settings, created on first start
  inbox\
    received.jsonl                one line per fight received
    <SteamID64>\<Encounter>\fight_<id>.json            their fight log, as their meter wrote it
    <SteamID64>\<Encounter>\fight_<id>.json.timeline   their timeline, when sent
```

Each `received.jsonl` line looks like this:

```json
{"receivedAt":1797624000000,"from":"76561198...","fromName":"Name","fight":"fight_...",
 "encounter":"Grand Golem","name":"Grand Golem","startedAt":1797623958000,"duration":42.5,
 "damage":4000,"heal":0,"json":"76561198.../Grand Golem/fight_....json",
 "timeline":"76561198.../Grand Golem/fight_....json.timeline","localMatch":"fight_..."}
```

`localMatch` is your own saved fight that started within two minutes of
theirs, or `null`. Use it to line up the same pull across players. The meter
could read this file to show every party member's real numbers.

## Settings

`hlx\plugins\dps-party-sync\config.json`; changes apply at the next game start.

| key | default | meaning |
|---|---|---|
| `enabled` | `true` | `false` turns the plugin off without uninstalling it |
| `relayOnly` | `true` | Valve relays only, so no IP address is shared. `false` lets Steam connect players directly when it can |
| `sendTimeline` | `true` | `false` sends the fight log without its timeline (much smaller) |

## How it works

- hlx-boot loads every `hlx\plugins\<folder>\*.hdll` when the game starts.
  The plugin's start-up code only starts one background thread. It hooks
  nothing, reads no game memory and runs no game code, so game updates do
  not break it. It does depend on how the meter lays out its history folder,
  and on the Steam functions it looks up in `steam_api64.dll`.
- The thread checks `hlx\mods\dps-meter\history\` every second. The plugin
  does not touch Steam until a fight with other players in it is saved.
- **Handshake:** for three minutes after such a fight, it greets each player
  in it every 3 seconds. A player who answers gets every fight from the last
  10 minutes that lists both of you.
- **Sending:** each fight goes out compressed, in chunks of up to 192 KB.
  The receiver confirms what it stored. A fight is sent at most 3 times
  in all until it is confirmed.
- **Wire format:** described at the top of `src/protocol.h`.

## Limits

- The meter lists a party member in a fight only after seeing them act. A
  party member who did nothing visible is not listed, so they are not
  contacted.
- Both players need the plugin. Without it, the other player's Steam client
  ignores the greetings, and the log reports "no answer" after three minutes.
- If one player's meter saves a fight more than three minutes after the
  other's, that fight may not be exchanged.
- The inbox is never cleaned up.
- Not affiliated with Farever's developers or with Valve. Use it at your own
  risk.

## Building

Needs Visual Studio 2019 or later (or the Build Tools) with the C++ x64
toolset.

```
build.cmd          builds build\dps_party_sync.hdll and build\party_sync_tests.exe
build.cmd test     ...and runs the offline tests
build.cmd dist     ...and zips the plugin into dist\
```

`party_sync_tests.exe --inspect <game>\hlx\mods\dps-meter\history` lists your
latest saved fights and who the plugin would offer each one to. It reads
only.

Struct layouts for the Steam networking API come from Valve's BSD-licensed
[GameNetworkingSockets](https://github.com/ValveSoftware/GameNetworkingSockets)
headers. The Steamworks SDK is not used.
