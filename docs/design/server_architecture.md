# Server architecture

Status: in place, 2026-11-23. The dedicated server (`code/server/src`) is split into feature folders,
after the Framework's `project_architecture.md` and Kingdoms Connected's server layout: one folder per
feature, `features/<name>/<name>_module.{h,cpp}`, each module owning its state and registering its own
ticks, RPC handlers and commands.

## Layout

```
code/server/src/
  main.cpp                      options and server.json schema, then Server::Init/Run/Shutdown
  core/server.{h,cpp}           composition only: builds the modules, ticks them, forwards callbacks
  core/module_support.h         stateless helpers: Replication(server), Seconds(), the Say callback type
  features/api/                 HTTP: GET /avatarmp, POST /avatarmp/report, POST /avatarmp/test (queue)
  features/bot/                 the test bot (follow / stand / record / play / twin / look / items)
  features/combat/              shot and arrow relays, PvP damage forwarding
  features/commands/            chat relay, "/" command dispatch, test-line dispatch, Say
  features/player/              avatars on connect, looks, animation relay, position log, player list
  features/player/player_snapshot.h   the copy of a player the tick reads (shared by bot, commands, rules)
  features/recording/           RecordingService: every session on disk, replays (rec ...)
  features/rules/               the session's GameRules (server.json "mod", /time, /setspawn)
```

Sources are globbed (`src/features/*/*.cpp`): a new feature needs no CMake edit.

## Rules

- **State belongs to a module.** No mutable file-scope or function-`static` state: what was a
  `static double last` is a member of the module that ticks it. `core/module_support.h` holds only
  stateless functions.
- **Dependencies are constructor references.** A module takes the `Server` (for the Framework's
  engine, webserver, options and mod config, and `PostToTick`) and the modules it uses. `Say` is
  handed in as a callback (`AvatarMP::Say`), as `RecordingService` always took it, because the
  commands module that owns it is built last.
- **The server composes, it does not decide.** `Server::PostInit` builds the modules in dependency
  order (recording, bot, rules, player, combat, api, commands), then registers endpoints and RPCs.
  `Server::PostUpdate` runs the tick in a fixed order: queued tick tasks, test commands, bot,
  recording, position log, player list, rules. The Framework's `On*` callbacks forward to the module
  that owns them.
- **Lifetime.** The modules are built in `PostInit`, before the Framework starts the packet thread.
  `_recordingService` is declared last in `Server` so it is destroyed first, while `_commands` (which
  its Say callback reaches) still exists.

## Threads

| Thread | What runs there |
|---|---|
| Tick (`PostUpdate`) | every `Update`, test commands, chat commands, bot state, rules, recording |
| Packet (Framework 41+) | RPC handlers, `OnPlayerConnect/Disconnect`, `OnChatMessage/Command` |
| Webserver workers | the `features/api` endpoints |

- The packet thread relays at once and hands anything stateful to the tick thread with
  `Server::PostToTick`; the queue is drained at the start of the next `PostUpdate`. Chat commands
  are posted whole, so every command runs on the tick thread.
- Data read across threads is behind the owner's own lock: the player list (`PlayerModule`,
  read by GET /avatarmp), looks by nickname (`PlayerModule`, packet thread only), the test queue
  (`ApiModule`, taken by the tick), the report writer (`ApiModule`). The bot's entity id is an atomic
  (`BotModule::Id`, read by the damage handler).
- `RecordingService` keeps its own rules (its header): `Notify*` queue from the packet thread, a
  writer thread of its own, loads on the Framework's background workers.
