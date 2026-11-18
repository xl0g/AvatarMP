# State of the project

Where AvatarMP stands, what the game puts in the way, and what comes next. Last reviewed 2026-11-18.

## The game

| | |
|---|---|
| Game | Avatar: Frontiers of Pandora (Massive Entertainment / Ubisoft, PC release December 2023) |
| Engine | Snowdrop (also The Division 2, Star Wars Outlaws) |
| Executable | `afop.exe` (`afop_plus.exe` for the Ubisoft+ build) |
| Graphics API | Direct3D 12 only |
| Stores | Ubisoft Connect; Steam (app 2840770), which still runs through Ubisoft Connect |
| Protection | Denuvo Anti-Tamper and VMProtect; Denuvo limits a copy to 5 machine activations a day |
| Built-in multiplayer | Two-player online co-op through Ubisoft services |

## The executable (build of 2026-03-19)

Analysed on disk: `afop.exe`, 339 MB, SHA-256 `98588da283e8dcf4bb8ba420ac220dc70892222329dfce115eb1dd6d42db1e91`, PE timestamp `0x69bc83b2`. Installed through Ubisoft Connect in the Heroic prefix `~/Games/Heroic/Prefixes/default/Title`, under `Program Files (x86)/Ubisoft/Ubisoft Game Launcher/games/AFOP`.

- **Section names are scrambled** (`.xpdata`, `.udata`, `.sbss`…), and the entry point is in a small `.tls` stub, as Denuvo does.
- **The game code is in clear on disk.** `.xpdata` holds 89 MB of ordinary MSVC code: about 100,000 `mov [rsp+8], rbx` prologues and int3 padding. Ghidra can analyse the shipped file without a dump.
- `.sbss` (178 MB, read-write-execute) holds the protection's code and data, and some game code.
- `.udata` holds the strings (75,000 of 12 characters or more). The internal project name is `ProjectBlue` (`Massive\Blue\...` source paths). The game data classes are named `…ConstantData` (`LoadThreaded()`).
- **The exception directory is intact:** 486,054 `RUNTIME_FUNCTION`s give the function boundaries.
- RTTI is almost entirely stripped: three `.?AV` names in the whole file. Class names will come from strings and vtables, not RTTI.
- The game exports Audiokinetic Wwise (`AK::SoundEngine`…), 534 symbols.
- **It imports `DINPUT8.dll!DirectInput8Create`**, so a `dinput8.dll` beside it is loaded at startup. It also ships its own `dbgcore.dll`, `dbghelp.dll` and `xinput1_4.dll`.
- Rendering goes through NVIDIA Streamline (`sl.interposer.dll`), DLSS and FSR, XeSS with frame generation, and DirectStorage. The `IDXGISwapChain::Present` the game calls may be Streamline's proxy; check which one the client hooks.
- The game had already run under vkd3d-proton (its `vkd3d-proton.cache.write` is there).

## Constraints

### Protection

- **Static analysis.** The bulk of the code can be read as shipped (see above). Functions the protection virtualized or encrypts at load time can only be read from a dump of the running game.
- **Patterns.** Find functions by pattern at runtime, on the unpacked image, as MafiaMP does. Some functions are virtualized by VMProtect and cannot be read or patched. Hook their callers or the data they use instead.
- **Code integrity.** Denuvo and VMProtect may check parts of the game's own code. Hooks on system DLLs (`dxgi`, `d3d12`, `dinput8`) are safe. Each inline hook in the game image must be tested on its own, and a crash may come from an integrity check.
- **Activations.** Every new Wine/Proton prefix, Proton version or hardware change can count as a new machine. Keep one prefix and one Proton version for development. Do not create a prefix per test.

### Online services

The game talks to Ubisoft services, for its co-op and its account. AvatarMP must never touch them. It runs on its own Framework server, with the game's built-in co-op left off.

### Linux

The Ubisoft Connect release runs under Proton Experimental or GE-Proton 9-20 and later, through Lutris, or Steam with Ubisoft Connect added as a non-Steam game. The Steam release needed a Proton Experimental fix in June 2024. AMD frame generation (FSR 3 / AFMF) has been reported broken or slow under Proton.

### Licence

The MafiaHub Framework is under the MafiaHub OSS licence. Clause 5 reads:

> The use of derivative work is permitted only with the intent to contribute to the original work. It is forbidden to use the original work for personal and/or commercial use without specific prior written permission.

MafiaHub's CONTRIBUTING.md also requires written permission for a custom launcher. AvatarMP builds on the Framework, so **written permission from MafiaHub is needed before this project is used or published**. No MafiaMP code is copied here, only the build setup.

## What exists

- **Build.** The CMake setup and container scripts come from MafiaMP. The server builds natively on Linux against the pinned Framework SDK, using `scripts/build_linux_server.sh`. The client builds in the MSVC/Wine container, using `scripts/build_windows_container.sh AvatarMPClient Release`. The prebuilt Windows SDK needs MSVC 19.51, which is newer than the container's 19.44, so the container builds the Framework from a checkout in `_external/framework`.
- **Server** (`code/server`). A Framework server instance on port 27015 that logs connections, plus the `resources/freeroam` script resource.
- **Client** (`code/client`). On load it probes D3D12 to find `IDXGISwapChain::Present` and `ID3D12CommandQueue::ExecuteCommandLists`, then hooks them. On the first frame it starts the Framework client on the game's device, swap chain and direct queue, using the D3D12 backend with ImGui.
- **Loader** (`code/proxy`). A `dinput8.dll` placed next to `afop.exe`. It forwards `DirectInput8Create` to the system DLL and loads `AvatarMPClient.dll` from the `AvatarMP` folder beside it, or from the folder named in `avatarmp_path.txt`. Raindrop, a Snowdrop mod loader, uses the same DLL, so the game is known to load it. The Framework launcher has no Ubisoft Connect platform, and a custom launcher needs MafiaHub's permission. The proxy works without either.

- **Reverse engineering** (`tools/re`). The client can dump the unpacked game image on its first frame, with `dump.flag` in its folder. There is a Ghidra headless import and decompile pair for the dump, and MafiaMP's Python PE helpers: strings, vtables, `.pdata`, callers, signatures.

### First runs in the game (2026-11-14, GE-Proton, Ubisoft Connect in Heroic)

- **Loading works.** The game loads `dinput8.dll`, and on its first `DirectInput8Create` the proxy loads the client. Loading it as the DLL attached kept the game from starting.
- **Proton's C++ runtime is Wine's reimplementation.** Its `MSVCP140` crashed the client, so the game folder gets Microsoft's runtime, with DLL overrides for `afop.exe` (`scripts/deploy_game.sh --registry`).
- **The game presents through Streamline** (`sl.interposer.dll`), from another thread than the one submitting its frames, on a single direct queue. The client starts on that queue and on the real swap chain (3440x1440, 3 buffers). It records the overlay on the back buffer (`D3D12Backend::Begin`, ImGui, `End`) just before `Present`. The overlay shows: the AvatarMP version in the corner.
- **The dump works.** `dump.flag` produced `afop_dump.exe` (350 MB) on the first frame.

### Remote players as characters (2026-11-14)

- **The game's server.** It runs in the process on its own thread (`WorldOwner::Tick`, hooked). Its spawn manager is caught when the game builds it at level load (its constructor is hooked). The path in `spawn.md` (server world +0x328) was empty in game.
- **NPC configs.** The database lists 1,809 configs, written to [docs/re/npc_configs.txt](re/npc_configs.txt). `navi_fake_player` has no head; `navi_rainforest_hunter_male1` is a full Na'vi (the default, set in the F8 window).
- **Remote players.** Each remote player gets a character spawned with `SpawnMgr::SpawnNPC` (create mode 3, reason 5), teleported every server tick to the replicated pose through the movement component's vtable `+0xC8`, and despawned through `DespawnGroup`. This works with the server's test bot: the character follows the bot and keeps its head.
- **No walking animation.** Teleporting bypasses locomotion, so the character slides in its idle pose. Locomotion orders are being looked for (`docs/re/locomotion.md`).
- **Performance.** Work on every server tick dropped the frame rate to about 10 fps, so the tick hook returns at once when it has nothing to do.
- **F9 does not reach the client** on this setup. F10 toggles a test NPC.

### Remote players as native player characters (2026-11-16)

- NPC characters cannot play the player's actions (crouch, jump, climb): their graph has no such states. Remote players are now shown with the game's own player character instead ([docs/re/remote_player.md](re/remote_player.md), `code/client/src/game/player_clone.cpp`).
- **Making one.** On the game's server thread, a `RServer_Client` is built from a create-info copied from the real client (GUID `AVATARPM` + index), its connection is registered with the net manager (`0x140E163E0`, without it the game's own sequence crashes), then `CreateClientAgent`, `InitClientAgent`, `AddClientAgentToWorld`. The client gets a real remote-player replica. Characters are never destroyed (the closing path writes progress into the shared login data); a player who leaves has theirs parked under the map for the next one.
- **Showing it.** No game client owns it, so nothing moves the replica: it is placed on the player's pose every frame from a hook of the per-agent animation update `0x1437D1930`, and found by its GUID.
- **Animating it.** The player variable object holds 504 named records (`+0x1C` value). Each client sends its own values (`AnimationState` RPC: changes 20 times a second, all twice a second); the server relays them; receivers apply them 100 ms late, with the pose. Crouch is the character state's stance (`+0xF8`). Confirmed in game with the bot (`/bot follow` replays the animation too).
- **Collision** works in game (2026-11-16). Our push-out never ran (the local proxy path from remote_collision.md read null), so the game itself keeps the local player out of the remote character.
- **Looks.** Each player's gender and 18 face sliders ride `PlayerEntity::look` and are set on their character's server customization component (`SetIsMale`, `SetFacialValue`, with the profile write `0x1410E1410` suppressed so the real save is untouched). Confirmed in game with `/bot look male|female`. Gear, hair and tattoos are not covered yet (docs/re/remote_appearance.md).

### State on 2026-11-18

Working in game (confirmed with the test bot):

- **FiveM-like start.** A full-screen AvatarMP loading screen from launch; the photosensitivity notice and
  the logo sequence are skipped (docs/re/boot_flow.md); the server (the launcher's pick, else the last
  one) is joined at once and the world started from the main menu; the screen fades once our player is
  in the world. A game build other than the one this build targets is reported plainly.
- **Remote players** as native player characters with all their animations; each gets a copy of our
  character with an empty inventory (docs/re/clone_character.md), so outfits change without freezes.
- **PvP.** Guns (damage scaled by the server's `pvp_shot_scale`) and bows (the arrow's path checked
  against characters, `pvp_arrow_damage`); health bars under names; death and respawn (one respawn in a
  row is fine, a second one crashes: see below).
- **Server-decided rules** (`server.json` "mod", sent as `GameRules`): PvP, damages, HUD, starting
  loadout, time of day (`/time <h>`), ambient NPCs.
- **Launcher**: a WebView2 server browser (`code/launcher/ui/index.html`) that updates the mod and
  itself from the published build and starts the game joined to the chosen server
  (`AvatarMP/connect.txt`). Not yet run on a real Windows PC (Wine has no WebView2).
- **F8 menu**: tabbed (server, character, weapons, mounts, players, experimental, debug).

Not working yet:

- **Respawn twice**: each respawn makes a new character and parks the dead one; the second one crashes
  in the game's pool allocator. Research: a native respawn of the same character (docs/re/respawn.md).
- **Remote riders** are shown idle on their mount (default), or not seated at all ("Native riding" test
  switch). Research: docs/re/mounts_v3.md.
- **Our ikran** does not come when called (likely the story unlock, stat 0xDD). Research: mounts_v3.md.
- **Play as a human**: on hold (a human NPC only animates with server move plans).
- **Props**: the spawn function is known (docs/re/world_control.md), its owner object is not.
- **Never tested with two real players**; publishing (R2, playit) is not set up yet.

## Next steps

1. Native respawn (no new character per death); then riders seated and the ikran.
2. Publish the beta (docs/BETA.md) and play with a second real player.
3. Gameplay rules in server scripts instead of C++ (the Framework's scripting), as FiveM resources.
4. World: props spawned by the server and owned by the nearest player; weather per area.
5. Server-side checks of reported damage and movement.

## Sources

- Denuvo and VMProtect: [VideoGamer](https://www.videogamer.com/guides/avatar-frontiers-of-pandora-denuvo/), [DSOGaming](https://dsogaming.com/news/avatar-frontiers-of-pandoras-denuvo-has-been-cracked/), [SteamDB](https://steamdb.info/app/2840770/subs)
- Linux: [ComputerBase](https://www.computerbase.de/2023-12/avatar-frontiers-pandora-eine-geduldsprobe-linux-spieler/), [Lutris forum](https://forums.lutris.net/t/avatar-frontiers-of-pandora-worked-for-a-while-then-stopped/21971/3), [GamingOnLinux](https://gamingonlinux.com/2024/06/avatar-frontiers-of-pandora-now-on-steam-broken-for-steam-deck-and-desktop-linux)
- Mod loaders: [Universal Snowdrop Modloader](https://www.nexusmods.com/avatarfrontiersofpandora/mods/20) ([old source](https://github.com/patrickmollohan/Universal-Snowdrop-Modloader-Old)), [avatar-modloader](https://github.com/dtzxporter/avatar-modloader), [Raindrop](https://dtzxporter.com/tools/raindrop)
