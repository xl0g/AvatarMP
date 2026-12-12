# Security audit, 2026-12-10

Read-only review of `main-work` (b5f6aab): client, game module, server, shared RPCs, launcher, resources.
No code was run. Line numbers are from that commit. Ranked by severity; within a rank, by how easily
it is hit.

Threat model: a **modified client** (cheats, griefing, attacks on other players through the server's
relay), a **malicious or compromised server** (attacks on every player who joins it), a **network
attacker** (LAN, Wi-Fi, ISP), and a **local process** on the player's machine.

Overall: the server relays almost everything a client sends as-is, and trusts it. Several of those relays
end in raw writes into game memory on other clients, so the server works as a channel for memory
corruption between players. Before PvP, the server has to own health, damage and movement, and the
client has to treat every remote byte as hostile.

---

## Critical

### C1. A server-sent `prop.txt` runs live-console commands (arbitrary memory write and call) on every client
`code/client/src/features/assets/streamed_assets.cpp:131-142, 152-164` takes each `props/**/prop.txt`
from a downloaded pak and submits its lines as is to `Core::LiveConsole::Submit`. The console executes
`w/wq/wi/wf` (raw memory writes), `alloc`, `call/callf` (calls any address with arguments),
`assets save` (writes a game file to any path), and more
(`code/client/src/core/live_console.cpp:848, 865, 925-960, 962-989, 1522-1540`).
The pak policy (`code/shared/streamed_assets_policy.h:44`) accepts `.txt` in the props lane and never
looks at the content.
- **Attack:** any server operator, or anyone who can change a resource on a server, ships a `prop.txt`
  containing `alloc` + `w` + `call` lines. Every player who joins runs native code. That is remote code
  execution in the game process.
- **Fix:** never pass remote text to the console. Parse `prop.txt` as data. Accept only
  `assets map <name> {dir}\<file>` and `s propnew <fixed args>`, where `<name>` and `<file>` match the
  policy's charset and the file is an entry of the same pak. Then call `Game::SetAssetOverride` and the
  prop-registration function directly. Keep the console's dangerous verbs out of release builds entirely
  (see M6).
- **Status: Fixed (client), 2026-12-10.** `streamed_assets.cpp` parses `prop.txt` as data: only
  `assets map <name> {dir}\<file>` (name through the policy, `<file>` an entry of the same folder of the
  same pak) and `s propnew AMP_<ID> <template> blue/graph objects/prop/AMP_<ID>.mgraphobject`; any other
  line refuses the whole file (traced). It calls `Game::SetAssetOverride` and `Game::RegisterCustomProp`
  (on the server tick) directly; nothing from a pak reaches `LiveConsole::Submit`. Dangerous verbs: M6.

### C2. Unclamped `weapon.partCount` makes the game read fake descriptors built from attacker bytes (remote code execution primitive)
`PlayerEntity::weapon` is an owner-authored replicated field (`code/shared/features/player/player_entity.h:54`).
The server never validates it, and every client passes it to `Game::SetNativeWeapons`
(`code/client/src/core/application.cpp:867, 925`). In `code/client/src/game/weapons.cpp:200` the parts
loop clamps to `kMaxParts` (8), but line 207 passes the **raw** `weapon.partCount` (up to 255) to
`FillDesc`. At lines 103-106 that count goes into the game descriptor (`desc+0x40/+0x44`), pointing at
`shown->parts`, which has room for 8 entries of 0xF0 bytes. The game then walks up to 255 "descriptors".
Entry 8 onwards overlays `Shown::weapon`, the attacker's own bytes, so a descriptor's vtable qword is
under the attacker's control.
- **Attack:** a modified client sets `partCount = 255` and fills `type`/`parts`/`item` with a fake
  vtable pointer. Every client that streams that player in makes a virtual call through attacker data.
  At minimum this crashes everyone within 400 m. Given an address leak, it executes code. Recordings
  keep the weapon (`recording_service.cpp:407-411`), so `/rec play` replays the attack later.
- **Fix:** `const uint32_t parts = std::min<uint32_t>(weapon.partCount, Weapon::kMaxParts);` and use
  it at both line 200 and line 207. Also validate on the server: an `OnDeserialized` override on
  `PlayerEntity` that clamps `partCount` and rejects unknown weapon type GUIDs.
- **Status: server part fixed.** `ServerPlayer::OnDeserialized` (`code/server/src/features/security/server_player.cpp`) clamps `weapon.partCount` to `kMaxParts` before the server relays it. Not done: weapon type GUIDs against a catalog (the server has none). The client clamp is the client's.
- **Status: Fixed (client), 2026-12-10.** `ShowWeapon` clamps the part count once and uses it for the
  loop and `FillDesc`; `SetNativeWeapons` clamps too (`game/remote_checks.h`). The weapon type and each
  part type must resolve in the client item database (`FindClientItemType`), else the weapon is not given
  (traced).

### C3. Remote shot and arrow records go raw into the game's network handlers
`Shots` entries (0x120 bytes each) and `Arrows` records (0xD0 bytes each) are relayed by the server
unchanged (`code/server/src/features/combat/combat_module.cpp:23-36, 81-94`). The receiving client
hands them to the game: `PlayShots` at `code/client/src/game/weapons.cpp:599-617` passes the buffer
as is, and `PlayArrows` at lines 494-540 rewrites only the vtables, the shooter, the target and +0xB8.
Every other byte, including any embedded pointers, indices or counts, reaches game code that expects
server-built data. The SEH wrapper ("CRASHED (caught)") catches access violations, but not silent heap
corruption, and it can leave game locks held.
- **Attack:** a modified client sends crafted records. Every nearby client crashes, or its heap is
  corrupted with attacker-chosen values.
- **Fix:** stop forwarding game structs. Define a small wire format: origin, direction, weapon id,
  hit flag, as floats checked with `isfinite` and range-checked. The receiver builds the game record
  itself from a zeroed template. Rate-limit both RPCs on the server (for example 20 messages per second,
  at most 16 entries each) and drop anything from a player who is dead or not holding a weapon.
- **Status: server part fixed.** Per-connection budgets (Shots 20/s, Arrows 10/s), at most 16 entries (`Shots`/`Arrows::Serialize`), nothing relayed from a dead player. Still open (client): the wire format still carries game structs; the receiver must rebuild them.
- **Status: Fixed (client), 2026-12-10.** Receivers rebuild every shot entry and arrow record from zero
  (`weapons.cpp` `BuildShot`/`BuildArrow`): only the fields the handlers read are copied, floats checked
  with `isfinite` and ranges (positions within 100 km, relative offsets within 1 km), flags made 0/1, at
  most 16 entries a message, the rest dropped. The shot entry's two objects get this game's vtables
  (`+0x60` entity reference `0x145F6C7E8`, `+0xF0` damage realization type `0x1458DC7D8`, read from the
  handler 0x143C928C0); a remote vtable that is neither those nor the ones our own shots carry (traced
  once) drops the entry. Copied as plain values with meanings unknown: shot `+0x108`, arrow
  `+0xC0/+0xC4/+0xC8/+0xCC`, the GUIDs (game lookups). The wire format itself still carries the game's
  layout (the receiver rebuilds it).

### C4. Launcher self-update and game-file update over plain HTTP, no signature
`code/launcher/update_url.txt` is `http://192.168.1.46:8090`. `UpdateThread`/`UpdateLauncher`
(`code/launcher/src/main.cpp:642-660, 678-760`) download `manifest.txt` and check each file **against the
hash in that same manifest**. Paths are checked (`:358`, `..` and `:` are refused), but nothing
authenticates the manifest. The launcher replaces itself (`:654-670`) and DLLs in the game folder
(`AvatarMPClient.dll`, `dinput8.dll` proxy).
- **Attack:** anyone on the path (café Wi-Fi, LAN ARP spoofing, a hostile DNS resolver) serves a manifest
  with their own `launcher` hash and binary. The tester runs it with their rights the next time the
  launcher starts. The same applies if the update host is compromised.
- **Fix:** HTTPS with certificate validation, and an Ed25519 signature over `manifest.txt`. The public
  key is compiled into the launcher; verify before parsing. Refuse to downgrade the version.
- **Status: fixed (2026-12-10).** `scripts/publish_beta.sh` signs `manifest.txt` with an ECDSA P-256
  key (SHA-256, openssl, private key outside the repo: `~/.config/avatarmp/update_signing.pem` or
  `AVATARMP_SIGNING_KEY`) into `manifest.sig`, and adds a `serial` line (publish time). The launcher
  (`FetchManifest`/`VerifyManifest` in `code/launcher/src/main.cpp`, public key in
  `code/launcher/src/update_key.h`, BCrypt) verifies before parsing, both for the update and for the
  "newer build" check, and refuses an unsigned or altered manifest (nothing updated, a message says why)
  and any serial lower than the last accepted (`manifest_serial` in `launcher.ini`). Plain HTTP stays
  allowed for the LAN host; `https://` URLs go through WinHTTP's certificate check. Key setup:
  `docs/BETA.md`, "The update signing key". Checked under Wine: a signed manifest is accepted; a
  tampered, an unsigned and a lower-serial one are refused.

---

## High

### H1. Damage, kills and health are client-decided; the server only forwards them (one-shot kill, god mode)
- `Damage` (`combat_module.cpp:39-79`): any client can send any `targetId` with an amount in (0, 10000].
  Nothing checks the server's `pvp` rule (it is enforced only on the shooter's client,
  `code/client/src/game/pvp.cpp:73, 710`), distance, line of sight, the weapon held, fire rate, or
  whether either player is alive. The victim's client subtracts it unconditionally
  (`pvp.cpp:814-817, 599-608`).
  **Attack:** a loop that sends `Damage{everyone, 10000}` kills the whole server, even with `pvp: false`.
- `health`/`maxHealth` are owner fields (`player_entity.h:56-57`). The victim's own game applies damage,
  so a modified client ignores the `Damage` RPC, or keeps reporting full health: **god mode**.
- **Fix:** put health on the server (a `ServerField`, ForceState on change). Damage then becomes a *hit
  claim*: the server checks `pvp`, that both players are alive, distance against the weapon's range,
  the shooter's fire rate against the weapon's RPM, and that the weapon is in hand. Then the server
  computes the amount (its own damage table times `pvp_shot_scale`), subtracts it, and tells the victim.
  Use `std::isfinite` everywhere. As written, `amount <= 0 || amount > 10000` lets NaN through.
- **Status: partly fixed.** `CombatModule` refuses a `Damage` unless: `pvp` is on (self-damage aside), the amount is finite and in (0, `pvp_max_hit` = 200], both players are alive (health > 0 as the server has it), they are within `pvp_max_distance` (600 m), and the shooter is within 30 hits/s. `ServerPlayer` tracks each player's health: a rise faster than `health_regen` (15/s) without a server `/heal`/`/revive` or a respawn (dead at least 2 s) is logged (`health_check: log`, the default) or held back in the server's copy (`enforce`).
- **Why not more, and the next step:** health is an owner field, and the victim's own game applies damage. The server can hold back its copy (what the others and the damage checks see), but it cannot make the owner's game take a hit or lose a heal: `SerializeForcedState` carries the pose and the look only, and the owner overwrites its health from its game every frame. Healing items and the game's own regen also raise health with no server action, so `enforce` can show a healed player lower than they are. The real fix is the redesign above: health a `ServerField` pushed with `ForceState`, the client applying the server's value to its game (`SetHealth`), `Damage` a hit claim the server turns into damage from its own table (weapon in hand, RPM), and the server deciding deaths and respawns.
- **Server-owned health, 2026-12-12 (docs/design/health.md):** the server keeps its own health of each player (`HealthAuthority`): reports going down taken, rises up to a regen credit, validated PvP and script damage taken off first, deaths decided at zero, respawns only after a death the game reported. `health_check: enforce` publishes it to everyone (a god-mode client is dead and held down for the others, its shots and hits refused) and puts the player's game back to it with the existing `Damage` RPC; no client or wire change. Default still `log` until measured live. Left: the damage amount from a server table per weapon.

### H2. Position, velocity, rotation and movement are unvalidated (teleport, speed hack, fly hack)
`PlayerEntity` adds no check to the Framework's owner-authoritative transform
(`builds/framework-sdk/.../networking/replication/network_entity.h:232`: "Deserialize accepts state only
from the current owner"). It does not override `OnDeserialized` (`network_entity.h:349`). The movement
block (`AnimationState` part 2) is relayed as is (`player_module.cpp:37-53`).
- **Attack:** teleport to the flag, run at any speed, fly while on foot. Positions of NaN or 1e38 go to
  everyone and into the server's interest grid (whether the grid tolerates NaN is unverified).
- **Fix:** override `PlayerEntity::OnDeserialized` on the server. Reject non-finite values. Cap the
  horizontal speed per movement kind (on foot, riding, flying) with some slack, and rubber-band with
  `ForceState` to the last good pose. Allow larger jumps only right after a server-issued
  `PlayerAction::Teleport` or a respawn. Keep the last valid pose for the CTF/DM rules.
- **Status: fixed (log by default).** `ServerPlayer` (registered over `PlayerEntity` on the server) checks every transform update: non-finite pose replaced by the last good one, velocity capped, position clamped to |x|,|z| <= 30 km, y in [-2, 10] km; speed over a 1 s window per movement kind (on foot 50 m/s, direhorse 80, ikran 200; up 40/40/200, down 150/150/250; the faster kind's caps for 5 s after a change; slack half a second of the cap + 20 m). A jump is let through within a grant: `/tp`, the test `tp`, the spawn of server.json `spawn` (15 s), a respawn, `/revive`, or while dead. `movement_check`: `off`, `log` (default, one warning per 5 s), `enforce` (last good pose, `ForceState`). Known false positives in `enforce`: the game's own fast travel and freeroam's `/tpm`. Not checked: the movement block (part 2) contents, which stay H3 (client).

### H3. Remote movement and extra-state blocks are written raw into game structs
- `DriveBlock` (`code/client/src/game/guest_movement.cpp:529-553`) copies each remote field into the
  replica's movement block, then calls the game's own receive (`recv`) on it. Enums, indices, states and
  floats are not range-checked.
- `WriteSlots` (`guest_movement.cpp:927-937`) skips a slot only when **our** value looks like an address
  (`LooksLikeAddress(mine)`). If our slot is null and the remote qword is a pointer, the pointer is
  written. The comment says "the sender's were zeroed": that trusts the sender.
- Animation variables (`player_clone.cpp:938-961`, `mounts.cpp:330`) go through `AnimRecords::WriteValue`.
  It refuses pointer-looking qwords on either side, but its test (`anim_records.h:15-17`: high half
  non-zero, 8-aligned, ≤ 0x7FFF'FFFF'FFFF) lets misaligned or low addresses through, and record spans
  that were null at scan time.
- **Attack:** crafted `AnimationState` messages (parts 0, 1, 2, 3) corrupt or crash every observer, and
  could plant a pointer in game memory.
- **Fix:** in `WriteSlots`, also skip when `LooksLikeAddress(theirs)`, and never write a qword where
  either side is non-zero and not a plain float. Better: list the fields each block may carry, with type
  (float, int range, enum set), and validate each one. Check every float with `isfinite`, and clamp
  positions to the world bounds. Do the same in `DriveBlock` before calling `recv`.
- **Status: Fixed (client), 2026-12-10.** `AnimRecords::LooksLikePointer`: any value in
  0x10000..0x7FFF'FFFF'FFFF is an address whatever its alignment, unless (below 4 GB) its low half is a
  small integer or a float of everyday size; `WriteValue` also skips a qword of theirs with a NaN/Inf half
  (not a small integer). The check stays at the qwords' natural alignment: run at every 4 bytes over the
  three recordings in tests/recordings it flagged 20 genuine integer records. Spans null at scan time are
  covered by the per-write check of both sides. `WriteSlots` skips when either side looks like an address
  or theirs is not plain. Movement blocks are checked on arrival (`PlainBlock`): no NaN/Inf 4-byte value
  (small integers allowed), no address in 8-byte fields, rider/mount positions within 100 km, single bytes
  0/1 except riding `+0x188` (gait, 2..6 seen, up to 15); a failing block is dropped (traced with the
  field). Enum and index fields of unknown meaning are not range-checked.

### H4. Chat commands have no privilege check
`CommandsModule::HandleCommand` (`code/server/src/features/commands/commands_module.cpp:130-221`): every
player can `/tp <anyone>`, `/heal` and `/revive` themselves or anyone (a free respawn in PvP),
`/setspawn` (moves everyone's spawn), `/time`, `/weather`, `/rec play ...` (spawns replay entities),
and `/bot ...`.
- **Fix:** give each command a permission. Admins are listed by **accountId** (as
  `resources/inventory/server/main.js:56` already does). In a match, `/tp`, `/heal` and `/revive` are
  off for players; `/rec` and `/bot` are admin-only, or compiled into dev builds only.
- **Status: fixed.** server.json `admins`: accountIds (the log shows one on join: `Player <nick> joined (account <id>)`). Admin only: `/tp`, `/heal` and `/revive` of anyone else, `/setspawn`, `/time`, `/weather`, `/population`, `/rec`, `/bot`. Own `/heal`/`/revive`: admins, or everyone with `player_heal: true` (default false). Others get "You are not allowed to use /x." (to them only). The server console (stdin) runs any command with every right (`time 12`, `tp <who> <name>`, `heal <name>`). Not done: turning commands off "in a match" (no match mode yet).

### H5. The world editor trusts the nickname and is open to everyone by default
`WorldEdit` (`code/server/src/features/world/world_module.cpp:133-146`) allows an edit when `editors` is
empty, which is the default (`code/server/src/main.cpp:49`), or when the sender's **nickname** is in the
list. The nickname is chosen by the client; only `accountId` is proven (Framework
`integrations/server/instance.h:224`). Each edit spawns, moves or removes NPCs and props, and rewrites
`world.json` (`:189`), with no rate limit, position check, or check that the config/prop name exists.
`SetLook` is also keyed by nickname (`player_module.cpp:64, 91`): joining under someone's name takes
their look.
- **Attack:** spam `AddNpc` with hostile configs on the spawn or the flag, or fill `world.json` with
  thousands of props. Or join as `Admin` when `editors` names `Admin`.
- **Fix:** identify editors by `accountId`, with an empty list meaning nobody. Rate-limit edits, cap
  the number of saved entities, and check names against an allowlist (the NPC config names and
  `props/` of the resources). Turn the editor off during a match.
- **Status: fixed.** `editors` lists accountIds; empty means admins only (admins always may). Edits: 5/s per connection, finite values, positions within the world bounds, names of `[A-Za-z0-9_.-/]` up to 128 characters, at most 2000 saved NPCs and props. `SetLook` is kept by accountId. Not done: names checked against the actual NPC configs and `props/` (the server has no list of the configs).

### H6. Unbounded relay of large messages (bandwidth amplification, and the client's apply cost)
`AnimationState` (up to 32 KB) and `Shots`/`Arrows` are broadcast to every other connection per message,
with no rate or size budget (`player_module.cpp:46`, `combat_module.cpp:31, 89`). `SetLook` does a
`ForceState` per message (`player_module.cpp:55-68`), and on every client that means a full character
rebuild. `NpcDamage` (`world_module.cpp:111-131`) has no rate limit and no distance check.
- **Attack:** one client makes the server push N × 32 KB per tick to everyone, or spams `SetLook` so
  every client rebuilds its character continuously (lag or crash).
- **Fix:** per-connection token buckets per RPC (for example animation parts at 30 per second and
  4 KB per second each, `SetLook` once every 2 s, shots at 20 per second). Expected sizes per part
  (the movement block is a fixed size per kind), checked on the server. Kick on sustained abuse.
- **Status: fixed.** `SecurityModule` (`code/server/src/features/security/security_module.cpp`) keeps a token bucket per connection and message kind: AnimationState 40/s per part and 160 KB/s overall, Shots 20/s, Arrows 10/s, Damage 30/s, NpcDamage 30/s, SetLook 5/s (applied at most once a second, the latest wins), WorldEdit 5/s, EntityStates 10/s, WorldTime 2/s, chat 3/s, commands 2/s. AnimationState is parsed before relaying (parts 0/1: record structure, index < 1024, value <= 0x4950; part 2: kind 2/7/8, <= 518 bytes; part 3: version 1, <= 8 blocks of <= 0x400); part > 3 dropped. Drops are logged per connection every 5 s; `abuse_kick` (600) drops or malformed messages within 10 s kick the connection (0: never).

---

## Medium

### M1. The client's own ZIP parser for paks: out-of-bounds reads, and no second policy check
`ReadEntries` (`streamed_assets.cpp:44-86`):
- `:68` reads the name (`nameLength`) without checking `at + 46 + nameLength <= d.size()`, an
  out-of-bounds read.
- `:74` computes `local + 30` in 32 bits, which wraps.
- `:117` uses `e.path` from this parser, not the Framework-validated entry. If the two ZIP readers
  disagree (several EOCD records, a central directory and local headers that differ), unvalidated names
  are written to disk (`root / resource / lane / e.path`).

`pak.resource` comes from the server; check that the Framework restricts it to a safe charset.
- **Fix:** use the entries returned by `PakArchive::Validate`, or call `policy.NormalizeEntry` again here
  and check that the final canonical path is under `root`. Bounds-check every read, using 64-bit sums.
- **Status: Fixed, 2026-12-10.** `ReadEntries` checks every read with 64-bit sums. Each pak is also run
  through `PakArchive::Validate` with the policy; an entry is written only if it is one of the validated
  entries (same path and size), normalizes to itself, and its weakly canonical path lies under
  `AvatarMP/streamed`. The resource name must match the policy charset. Also found: the client set
  `assetPakPolicy` only under `#ifdef AVATARMP_RPC_IDENTIFIER_SALT`, so builds without a salt announced
  paks unchecked; it is now set in every build.

### M2. Inventory gains are client-declared
`resources/inventory/server/main.js:110-125` (`judge`) accepts any "other" gain the client reports,
up to 30 per minute. The first `inv:hello` per account imports whatever stock the client claims
(`:127-143`, up to `MAX_STACK` per item). Accounts cost nothing (a fresh account key), so items can be
farmed. This matters once inventory affects PvP (ammo, weapon mods).
- **Fix:** gains come from server-known sources only (server NPC loot tables, harvest nodes the server
  tracks with cooldowns). Drop the first-join import, or cap it at a fixed starter kit.
- **Status: fixed server-side (2026-12-10), not yet tested in game.** `resources/inventory/server/main.js`:
  "other" gains (any reason but harvest `0x18`) are logged `unverified gain … not credited`; harvests keep
  their checks (harvestable kind, ≤10 per event, ≤20 per 10 s) until shared harvest nodes exist (inventory
  plan step 3: they are still client-declared, so a modified client can still claim harvests at that rate).
  The first-visit import is gone: a new account gets the starter kit (`inventory.json` `"starterKit"`, default
  6 kinds, 28 items); stored accounts keep their items. `/give`: server.json `admins` (`Security.isAdmin`,
  new script global) or `inventory.json` `admins`, tracked items only. The server's counts are written back
  into the game (`Inventory.call("sync")`), so refused gains and dropped items leave the game too.

### M3. Server NPCs: the simulating client is authoritative; `NpcDamage` is unverified
Any client can damage any `WorldNpcEntity` from anywhere. NaN amounts pass the server's check and kill
the NPC (`std::max(0, NaN)` returns 0, `world_module.cpp:112, 129`). The simulator client owns the NPC's
pose and health.
- **Fix:** `isfinite` checks, a distance check, and a damage cap by weapon. In objective modes, keep NPCs
  that are objectives server-owned.
- **Status: fixed.** `NpcDamage`: finite, in (0, `npc_max_hit` = 2000], the sender within `pvp_max_distance` of the NPC, 30/s. Not done: a cap per weapon; objective NPCs server-owned.

### M4. Crash and session traces are sent automatically to whatever server you last joined, over HTTP
`SendReport` (`code/launcher/src/main.cpp:854-970`) posts the last 1.5 MB of `trace.log`, 64 KB of
`launcher.log`, and crash `.txt` files to `http://<server api>/avatarmp/report` without asking. The
header holds the game folder path, which often contains the Windows user name, and the traces hold
`%TEMP%` paths, nicknames, entity GUIDs and positions. The default nickname is the **Windows user name**
(`:1471-1475`). It goes into every server's chat, the public `GET /avatarmp` name list
(`code/server/src/features/api/api_module.cpp:25-36`) and the report file names.

On the server side, `/avatarmp/report` accepts uploads from anyone, unauthenticated (`api_module.cpp:62-110`).
It holds 200 × 2 MB and rotates, so spam evicts genuine reports.
- **Fix:** ask the player once (opt-in), and send only to the official report endpoint over HTTPS,
  never to third-party servers. Strip user paths (replace `C:\Users\<name>` with `%USERPROFILE%`).
  Default nickname: `Player####`. Server: a per-IP rate limit, and accept reports only from connected
  players' IPs.
- **Status: fixed (2026-12-10), except the connected-IP check.** Automatic reports are opt-in
  (launcher Settings, "Crash reports", `reports=on` in `launcher.ini`, off by default; "Send logs"
  sends once on demand). Every report goes to one URL built into the launcher (`AVATARMP_REPORT_URL`
  through `code/launcher/report_url.txt`, else the `http://` update host's game API), never to a listed
  server; it is HTTPS when that URL is. `ScrubUserPaths` replaces `X:\Users\<name>` (and
  `%USERPROFILE%` itself) with `%USERPROFILE%`, `Z:\home\<name>` and `/home/<name>` with `~`, and
  the Windows user name with `<user>`, in all that is sent. The default nickname is `Player####`
  (random, kept); a nickname equal to the Windows user name that the player did not type is replaced
  once. Server (`api_module.cpp`): 3 reports per IP per 10 minutes and 60 an hour in all, 429 beyond
  (2 MB cap kept). Not done: accepting only connected players' IPs. The API module has no peer
  addresses, and behind the playit tunnels the UDP and TCP source addresses differ anyway.

### M5. Malformed values reach the game unchecked
`SetLook.facial[18]` (NaN or huge values reach the face sliders on everyone), `PlayerMount.riding[20]`
(copied into the replica's locomotion matrix), and `mount.type`/`loadout`/`inHand` bytes. Nothing checks
them on the server (`player_module.cpp:55-68`) or on the client.
- **Fix:** sanitize on the server (`OnDeserialized` / the `SetLook` handler): finite values, facial in
  [0, 1] (or the game's range), mount type in {0, 1}, item GUIDs in the catalog. Also clamp on the
  client before writing to game memory.
- **Status: server part fixed.** `SetLook`: facial values finite and clamped to [0, 1] (the editor's range), gender 0/1, item count <= `kMaxItems`. `ServerPlayer`: mount type in {0, 1} (else not mounted), mount position/euler/riding finite (riding also |v| <= 1e6, else cleared), weapon `present`/`inHand` 0/1. Not done: item GUIDs against the catalog.
- **Status: Fixed (client), 2026-12-10.** Remote looks and mounts are sanitized when they arrive
  (`PlayerService::NotifyStreamedIn/NotifyState`, `SetNativeMounts`): facial sliders clamped to [0, 1]
  (non-finite: 0.5), mount type in {0, 1} with a finite in-world position (else not mounted), riding state
  dropped (`ridingKnown = 0`) unless every value is finite and within 100 km.

### M6. Release builds include the developer surfaces
The live console polls `<game>\AvatarMP\console\in\*.cmd` every poll in every build
(`live_console.cpp:2336-2385`). It has raw read, write, call and alloc commands. `reload.flag` reloads
`AvatarMPGame.dll` from the project folder (`code/client/src/core/game_module.cpp:226-238`). Any local
process that can write the game folder gets an in-process memory editor and DLL loader. Cheaters do not
need these, but the same surfaces sit behind C1, and they make in-process malware trivial.
- **Fix:** compile the console's file pickup, `w*`, `call*`, `alloc`, `watch` and `assets save`, and the
  reload flag, behind a `AVATARMP_DEV` define that is off in published builds. An anti-cheat later can
  then flag their presence.
- **Status: Fixed, 2026-12-10.** CMake option `AVATARMP_DEV` (default ON), given on every configure by
  `builds/build.bat` from the `AVATARMP_DEV` environment variable (forwarded by
  `scripts/build_windows_container.sh`); `scripts/publish_beta.sh` builds with `AVATARMP_DEV=OFF`. Off,
  the live console has no `console/in/*.cmd` pickup and refuses `w wq wi wf ws blockw alloc call callf
  watch` and `assets save`; `reload.flag` is not polled. The console itself stays: the game module drives
  it internally (the human player, the material studio); F8 is the connection menu, not a console.

### M7. Committed key material
`.packages/package.key` (64 bytes, committed in daabab4) sits beside `.packages/freeroam.fwpak`. If it is
the resource package key (`packageSecret`/`DerivePackageKey`, Framework `integrations/server/instance.h:164-217`),
anyone with the repo can decrypt or forge packages signed with it.
- **Fix:** remove it from the repo and from history if the repo is or will be public. Rotate
  (`packageSecret` in server.json, not committed). Add `.packages/` to `.gitignore`.

---

## Low

- **L1. `/avatarmp/test` is localhost-only by `remote_addr`** (`api_module.cpp:46`). It is safe as long
  as no reverse proxy sits in front of the server (a proxy would make every request look local). Prefer a
  token from an environment variable, and compile it out of release servers.
  **Status: fixed (2026-12-10).** With `AVATARMP_TEST_TOKEN` set in the server's environment, the
  request must also carry it in `X-AvatarMP-Test-Token` (compared in constant time); without it, the
  localhost check alone stays, so dev tools keep working. `scripts/test_session.sh` (and so
  `scripts/bisect_step.sh`) sends the header when the variable is set. Not compiled out of release
  servers yet.
- **L2. Entity states**: the client has `kShare = false` (`code/client/src/game/entity_states.cpp:28`),
  so this path is dormant. If it is turned on, `bit` (int32) and `uid` go raw to the game's `SetBit`
  (`:85-90`, an out-of-bounds bit write risk), and the server keeps whatever clients send
  (`world_module.cpp:84-108`). Validate `bit` ranges, and accept only states near the sender. **Status: server part fixed**: `bit` in [0, 31] and `on` in {0, 1}, else the message is dropped; 10/s per connection. Not done: states near the sender.
- **L3. The time keeper is the first player** (`rules_module.cpp:34-44`, `:136-142`): they can freeze or
  skip the clock for everyone (the value is range-checked). Make the server own the clock in matches.
- **L4. RPC identifier salt**: empty by default (`CMakeLists.txt:28`), so identifiers use the public
  default salt. The salt is not a secret anyway (it is in every client binary). It is fine as a
  build-mismatch guard; do not count it as protection.
- **L5. No download consent or size limit**: `assetConsentThreshold` is left at `~0`, and paks are
  written to the game folder with no prompt. A hostile server can fill the disk. Set a threshold
  (for example 500 MB) and show the consent prompt.
  **Status: Fixed, 2026-12-10.** `assetConsentThreshold` = 500 MB; a held download shows on the loading
  screen and the menu's Server tab (F8) gets a "Download them" button (`GrantAssetConsent`).
- **L6. Launcher WebView `NewWindowRequested` → `ShellExecuteW(uri)`** (`main.cpp:1362-1368`) opens any
  URI scheme. Today the page escapes all server-supplied text (`ui/index.html:497`), so this needs an XSS
  first. Still, allow only `https:` URLs.
  **Status: fixed (2026-12-10).** `OpenableLink` lets through `https://` URLs, and `http://` only to
  the update host (the LAN server has no certificate); anything else is logged and not opened.
- **L7. Format strings**: none found. Remote strings reach ImGui through `TextUnformatted`/`Selectable`
  or `%s` (`application.cpp:1396, 1480, 2324`). The roleplay JS natives are bounded (WIC PNG decode,
  paint, inventory queries). The `Native.call` names are a fixed list (`code/client/src/game/script_calls.cpp:236-252`).

---

## Before PvP: server-side checklist (in this order)

Done on the server 2026-12-10 (see the Status lines): 4, 5, most of 6, the checks of 3 (log by default), the claim checks of 2. Left: the damage table of 2 (server-owned health and death: docs/design/health.md, `health_check` log by default), match-scoped rules (7), ship hygiene (8). The client items of 1
(C1-C3, H3) and the client parts of M1, M5, M6 and L5 are done (their Status lines).

1. **Fix C1-C3 and H3 on the client**: these let one malicious player or server compromise everyone.
   Clamp `partCount`, take the console out of the pak path, rebuild shot and arrow records locally,
   and check pointers on both sides plus `isfinite` on every remote float.
2. **Server-owned health and death**: `health` becomes a `ServerField`. Damage is a hit claim that the
   server validates (pvp rule, both alive, range, fire rate, weapon in hand) and turns into damage from
   its own table. The server decides kills, scores and respawns.
3. **Movement validation** in `PlayerEntity::OnDeserialized`: finite values, a speed cap per movement
   kind, a teleport allowance only after server actions, rubber-banding with `ForceState`.
4. **Permissions by accountId** for every chat command, the world editor and the bot/rec tools, with
   all of these off during a match.
5. **Per-connection rate and size budgets** on every client→server RPC, with a kick on abuse.
6. **Sanitize replicated fields** (weapon, look, mount) on the server before they go out: a weapon
   allowlist from the match loadout, part counts, finite values.
7. **Match-scoped rules on the server**: the loadout, ammo and spawn come from the server. Ignore
   client inventory and pickups in DM/CTF. The server keeps flag state and decides captures by
   validated position.
8. **Ship hygiene**: signed HTTPS updates (C4, signing done), dev surfaces compiled out (M6), opt-in
   reports (M4, done), remove `.packages/package.key` (M7).
