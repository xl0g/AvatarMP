# Session isolation: keeping a multiplayer session off the player's save (static analysis)

Same build and conventions as `remote_player.md` (`afop.exe` SHA-256 `98588da2…`, image base
`0x140000000`). **[code]** = read in the decompiled/disassembled code, **[inferred]** = deduced.
Nothing here was run in game.

## 1. The "connection" at `client+0x08` is the persistence component [code]

The 0x230-byte object that `remote_player.md` calls the client *connection* (ctor `0x1408B40F0`,
called by the `RServer_Client` ctor with `(…, 0, 300, 60, 600)`) is the **server persistence
component** (`RServer_PersistenceComponent2.cpp`). Its layout:

| off | what |
|---|---|
| +0x000 | int **state** (switch of the state machine `0x1409E7A50`) |
| +0x010 | u8 "store unlock" request (final save at close) |
| +0x014 | 16 B profile GUID (gpid, from `client+0x348`) |
| +0x078 | save blob object (ctor `0x1418D8CA0`) — the bytes handed to storage |
| +0x090..+0xCF | storage key (copy of `client+0x358..+0x397`) |
| +0x0E8.. | timers (`0x14345B690` ctor, `0x1434683E0` arm, `0x143461F10` expired) |
| +0x0FC | int (300) | +0x130 int `local_store_seconds` (60) | +0x158 int `remote_store_seconds` (600) |
| +0x138 | local-store timer | +0x160 remote-store timer |
| +0x1E8 / +0x1F8 / +0x200 | async tasks (deserialize / read / write) |
| +0x208 | owning `RServer_Client` |
| **+0x210** | holder `{L, allocator, 0, u8}` built by `0x140FC8150` — **`L` is created fresh by the ctor** (`new(0x418)`, memset, ctor `0x140FC8710`) |

Config names read by the state machine: `remote_store_seconds`, `local_store_seconds`,
`delete_characters_after_days` (strings at `0x1458F5618`, `0x1458F5630`, `0x1458F56F0`).

### 1.1 State machine `0x1409E7A50(pc)` [code]

| state | does |
|---|---|
| 0 | storage ready (`0x1416B5600`) → request read of the blob (`0x1416B4DB0`) → 1 |
| 1 | read done → `0x140998DD0` starts the deserialize task → 3 |
| 3 | deserialize done → find the character with gpid `pc+0x14` in `L`'s character list (`L+0x3D8`, 0x438-byte entries), drop characters older than `delete_characters_after_days`, select it (`0x141060410`) → **4**; not found → 0xB (error) |
| **4** | **running**: if `pc+0x10` (unlock) → serialize + store (`0x14114BF50`, `0x1416B5BD0`) → 10; else if remote timer expired → `0x14099A220` (serialize, offline no-op) → 9; else if local timer expired (60 s) and storage idle → **`0x140999400` local store** → 8 |
| 8 | wait for the write task, notify (`0x1409D6880`) → 4 |
| 9 | remote result → 4 |
| 10 | unlock store done → 0xC |
| 0xB | error → 0xC |
| 0xC (and 5, 6, 7) | nothing (terminal) |

Every write of the save leaves from **state 4**. `0x140999400` and `0x14099A220` have exactly one
caller each (this function). Serialize = `0x14114BF50(pc+0x210, blob+0x150)`; store =
`0x1416B5BD0(storage, &task, pc+0x78)` (storage singleton `0x140948FC0()`).

### 1.2 Who ticks it [code]

`0x140E163E0(map, pc)` (called "register connection" in `remote_player.md`; the map is
`*(rs+0x1D0)`) inserts a 0x28-byte entry `{…, +0x10 pc, +0x18 -2, +0x1C counter}` keyed by `pc`.
Every entry of that map is ticked: `0x140F5D9D0` (all entries, from `0x1409ECA08`), `0x140F5D9A0`
(one, from `OfflineClientManager::Update` `0x1409E8F80`), `0x140F5ED30` / `0x140F5FC80` (from the
server world update `0x14115A5F8`).

**Consequence for the clones (current `player_clone.cpp`): registering the fake client's
"connection" makes its persistence component run.** It reads the save file (same storage key as the
real one, copied from `R+0x358`), deserializes it into the `L` it points to — which `LinkToReal` has
replaced by the **real** `L` — and then autosaves that `L` every 60 s on its own. See §4 for the fix
(park the fake's component in state 0xC).

## 2. Where saves leave the process

```
persistence tick 0x1409E7A50 (state 4)
 ├─ local store  0x140999400  every local_store_seconds (60 s)      ─┐
 ├─ unlock store (inline, pc+0x10 set: final save at close)          ├─ serialize 0x14114BF50(pc+0x210, blob+0x150)
 └─ remote store 0x14099A220  every remote_store_seconds (600 s)     ┘   (remote: serialize only, offline no-op → state 9)
        └─ store enqueue 0x1416B5BD0(storage, &task, pc+0x78)   (storage = 0x140948FC0(), 0xA8 B, ctor 0x1416B4610)
              └─ worker → backend vtable (storage+0x90) → 0x1416B5370 / 0x1416B6410 → UPC_StorageFileWrite
                 (file name `platform_save_game_win64.%s`, 0x1416B56B0); delete 0x1416B6610 → UPC_StorageFileDelete
```

Other callers of the store enqueue `0x1416B5BD0` [code]:
- `0x14437C3B0` (client, frontend): reads two save slots (`0x1416B5160` / `0x1416B51C0` keys) and,
  if the second is newer (`+0x1180` timestamp), writes it over the first — a backup restore that
  runs before a world is loaded.
- `0x1453E35B2`, `0x1453E3D70`, `0x1453E43D0`, `0x1453E5440`, `0x1453E5AB0`, `0x1453E6030`: the
  profile manager (create/delete/restore profile, NG+, `savegame_sync` = Ubisoft cloud up-sync).
  They build their own holder (`0x140FC8150`), deserialize, change it, serialize and store.
  Only reached from frontend/profile actions [inferred from strings], not from gameplay.

So **during gameplay every write of the player's progression goes through state 4 of
`0x1409E7A50`** [code]. Checkpoints, quest completions etc. do not write the file themselves; they
change `L`/`C` (and the agent) in memory, which the next local store serializes.
`IsLoaded(pc)` `0x140967430` = state 4..9 (used by the closing path only).

Closing path (server client state 13, `0x14092AE20`): if `IsLoaded(pc)` it writes the agent's
progress into `*(pc+0x210)+0x3E0` with `0x140BF38D0(agent+0x780, C)` — in memory only — and the
final save follows through the unlock flag (`pc+0x10`).

## 3. Q1 — one gate: no save while a multiplayer session is active

**Hook `PersistenceTick` `0x1409E7A50` (pre, MinHook):**

```cpp
// pattern 40 56 48 83 EC 30 48 63 01 48 8B F1  (unique in afop.exe and afop_dump.exe)
void *__fastcall PersistenceTick(int *pc) {
    if (gNoSave && *pc == 4) {                       // 4 = running; every write starts here
        if (*((uint8_t *)pc + 0x10))                 // final save requested (close / quit)
            *pc = 0xC;                               // finished, nothing written (as state 10 → 0xC)
        return nullptr;                              // callers ignore the result
    }
    return gOrig(pc);
}
```

- Loading (states 0–3) is untouched, so the player still loads their own save; pending writes
  started before the gate (states 8/10) complete normally. **[code]** for the states; that
  setting 0xC on a close request lets the quit flow continue (the waiter for 0xC was not found;
  state 10 does exactly `→ 0xC` after the write, plus `0x1416B6270(storage)` which only clears
  `storage+0x98`) is **[inferred]**.
- Set `gNoSave = true` when the multiplayer session starts and **keep it on until the process
  exits**: everything the player does in the session lives in the in-memory `L`/`C`/agent, and the
  first save after re-opening the gate would write it. (If returning to single-player in the same
  process is wanted later: taint the `pc` pointers alive during the session and gate only those;
  a new single-player session builds a new client and `pc`, which re-reads the untouched file.)
- Belt and braces / verification: hook the exports `UPC_StorageFileWrite` and
  `UPC_StorageFileDelete` in `upc_r2_loader64.dll` (world.md §3a) and **log** every call while
  `gNoSave` is set; with the gate right there should be none. Blocking them as well is optional
  (they also carry settings files).
- Not touched: Ubisoft cloud sync (`savegame_sync.*`) uploads the local file, which stays as it
  was; nothing here contacts or fakes it.

## 4. The clones' persistence components (fix needed in `player_clone.cpp`)

Today `MakeAgent` → `LinkToReal` overwrites `*(fpc+0x210)` with the real `L`, then
`RegisterConnection` (`0x140E163E0`) adds `fpc` to the tick map. From then on, each clone's
persistence component [code for each step, combined effect inferred]:
1. state 0–1: reads the player's save file (its storage key at `fpc+0x90` is the real one, copied
   from `R+0x358`);
2. state 3: **deserializes it into the real `L`** (`0x14105E740(fpc+0x210, …)`, callback
   `0x140999020`) — rolling the real player's in-memory character back to the last autosave, and
   deleting characters older than `delete_characters_after_days`;
3. state 4: autosaves the real `L` every 60 s, independently of the real component.

Fix, right after `BuildClient` (before registering): `*(int *)fpc = 0xC;` — state 0xC does nothing,
and `IsLoaded` is only read by the closing path we never run. The fresh `L'` the ctor built (leaked
today) is then free to become the clone's private data (§5).

## 5. Q2 — a private `L'` per clone

### 5.1 Objects [code]

- Holder at `pc+0x210` (`0x140FC8150(holder, alloc=0)`): `+0x00 L`, `+0x08` refcounted allocator
  (0x30 B, vtable `0x145A732F8`), `+0x10 0`, `+0x18 u8`.
- **`L` = account save**, 0x418 B, ctor `0x140FC8710` (vtable `0x145A77560`; reflected base
  `0x140FCB220` registers the field `+0x3D8`): `+0x3D8` handle **character list** (array of 0x438-B
  `C`), **`+0x3E0` current `C*`**, `+0x3E8`/`+0x3F0` copies of `+0x408`/`+0x410`, `+0x3F8` 16-B
  **gpid** of the current character, `+0x408`/`+0x410` process-wide pointers (the real component
  copies them from global `0x1496A17A0 → +0x90 → +0x198 → +0x10/+0x18` in state 3, so every `L`
  of the process holds the same values).
- **`C` = character**, 0x438 B, ctor `0x140FB9D40` (vtable `0x1458E7208`), **copy ctor
  `0x140FB9830`** (deep: the reflected base copy `0x140FD6BF0` allocates the data block and calls
  each field type's copy (`vfunc+0x18`) — contrary to remote_appearance.md "no copy function").
  Profile `P` = field `C+0x430`; `P+0x38` handle = gpid.
- Character list functions:
  - `AddNewCharacter(L)` `0x14103B4A0` → index: appends a zeroed default `C` (ctor), sets
    `P.myIsNewCharacter (+0x54) = 1`, `P+0x50` = now, then `SelectCurrent(L)`.
  - `AddCharacterCopy(L, const C*)` `0x14103B6D0` → index or -1 (max 16): deep copy, then
    `SelectCurrent(L)`.
  - `ReplaceCharacter(L, idx, const C*)` `0x14103B7F0`.
  - `SelectCurrent(L)` `0x14108C5A0`: if gpid `L+0x3F8` is set and `L+0x408 != 0`:
    `L+0x3E0 = &list[FindByGpid(L, L+0x3F8)]`, `+0x3E8/+0x3F0 = +0x408/+0x410`. **No -1 check:**
    with a gpid that is not in the list it stores a wild pointer — always set the gpid first.
  - `FindByGpid(L, guid*)` `0x141060410` (compares `P+0x38`).
- Serialize `0x14114BF50(holder, buf)` / deserialize `0x14105E740(holder, buf)` (`buf` = the byte
  array at `blob+0x150`). The client uses the pair to deep-copy a whole `L` (`0x143CBAC10`:
  new holder → deserialize). Building a `buf` ourselves is not needed for the recipe below.

### 5.2 Recipe (server thread, replaces `LinkToReal`'s `+0x210` write)

```cpp
uintptr_t fpc = *(uintptr_t *)(fc + 0x08), Rpc = *(uintptr_t *)(R + 0x08);
*(int *)fpc = 0xC;                                           // §4: park the clone's persistence
uintptr_t Lp = *(uintptr_t *)(fpc + 0x210);                  // fresh L' from the ctor
uintptr_t L  = *(uintptr_t *)(Rpc + 0x210);
uintptr_t C  = *(uintptr_t *)(L + 0x3E0);                    // real current character
memcpy((void *)(Lp + 0x3F8), (void *)(L + 0x3F8), 16);       // gpid (= the copied C's P+0x38)
*(uint64_t *)(Lp + 0x408) = *(uint64_t *)(L + 0x408);        // process-wide, as the game does
*(uint64_t *)(Lp + 0x410) = *(uint64_t *)(L + 0x410);
int idx = AddCharacterCopy(Lp, C);                           // 0x14103B6D0, deep copy + select
// check: idx == 0 && *(uintptr_t *)(Lp + 0x3E0) == *(uintptr_t *)listData(Lp)  (non-null)
// then RegisterConnection + CreateClientAgent … as today, without touching +0x210 again
```

Every path that goes agent → client → `pc+0x210` (CreatePlayerAgent's character data `*(L'+0x3E0)`,
the loadout in CreateClientAgent, the 69 accessors, the profile writers of remote_appearance.md
§13, the closing path) then reads and writes the clone's own copy. With that, the customization
request handlers become safe to call on clones (no more profile-write suppression needed).
Status: functions **[code]**; that CreatePlayerAgent and the 69 readers are content with a copied
`C` in a private `L'` (nothing else in `L'` filled: other `L` fields stay default) **[inferred]**.

Neutral variant (no copy of the player): `idx = AddNewCharacter(Lp)` with `Lp+0x408` still 0 (so
its `SelectCurrent` does nothing), then fill the new `C`'s profile as the game's new-profile code
`0x1453E2AA0` does — `P+0x38` gpid (= `Lp+0x3F8`), `+0x5C` myIsMale, `+0x3C` = 1, `+0x40` = 0,
`+0x58` myIsCustomized, `+0x64` creation time — set `Lp+0x408/+0x410`, call `SelectCurrent(Lp)`.
Field access: `0x141075CC0(handleAddr - *(u16*)handleAddr, *(u16*)(handleAddr+2))`. This gives the
default (new-game) inventory/skills; `myIsNewCharacter = 1` may start new-character logic on the
agent [inferred] — clear `P+0x54` if it does.

## 6. Q3 — local player in a neutral state

- **Recommended:** don't reset; with the §3 gate on, whatever the player does in the session is
  thrown away when the game exits. The server then overrides what it owns (position, time, weather,
  look) through the existing direct writes.
- A default character for the local player is possible only **before the agent is built** (the
  agent copies its state from `C` and the client save data at `CreateClientAgent`, via
  `0x1410DF4A0`). Lead: after the real `pc` reaches state 4 the first time and before the server
  client enters state 5, `idx = AddNewCharacter(L)`, fill its profile as in §5.2, move the old
  character out of the way (change its `P+0x38` gpid in memory), give the new one the gpid, call
  `SelectCurrent(L)`. Needs the §3 gate active from process start (the swapped `L` must never be
  saved). World/quest state is not in `C` (likely the world save behind `L+0x408/+0x410`), so the
  world would still be the player's. **[inferred, not traced further]**

## 7. Q4 — progression systems (low priority, leads only)

No single gate found. With §3 in place they cannot reach the save. Leads: `-disable_dynamiccampaign`
(server world init `0x14103E1A0` skips `world+0x3E0`, world.md §3d), `Blue:DynamicCampaign:GiveReward`
(registration `0x14149AE70`), `mySkillPointCurrency` (`0x142825CC0`), quest state classes
(`Quest Brain` / `Quest State`, `0x140ED54A0`).

## 8. Patterns (unique in both `afop.exe` and `afop_dump.exe`)

| Function | VA | Pattern |
|---|---|---|
| `PersistenceTick(pc)` **(gate)** | `0x1409E7A50` | `40 56 48 83 EC 30 48 63 01 48 8B F1` |
| persistence ctor | `0x1408B40F0` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 41 54 41 55 41 56 41 57 48 81 EC 80 00 00 00 45` |
| `IsLoaded(pc)` | `0x140967430` | `48 63 01 83 F8 0C 77 16 48 8D 15 ?` |
| local store | `0x140999400` | `48 89 5C 24 18 55 56 57 48 81 EC 00 02 00 00 48` |
| remote store | `0x14099A220` | `48 89 5C 24 18 48 89 6C 24 20 56 48 81 EC 00 02` |
| store enqueue | `0x1416B5BD0` | `48 89 5C 24 10 48 89 74 24 18 57 48 83 EC 40 48 8B FA 48 8B D9 48 8B D1 49 8B F0 48 8D 4C 24 50 E8 ? ? ? ? 48 8B CF E8 ? ? ? ? 48 8B 07 0F 57 C0 C6 44 24 38 00 C7 44 24 20 01 00 00 00` |
| UPC write | `0x1416B5370` | `48 89 5C 24 18 48 89 74 24 20 48 89 54 24 10 57 48 83 EC 30` |
| tick-map add ("register connection") | `0x140E163E0` | `48 89 5C 24 10 48 89 74 24 18 57 48 83 EC 20 48 8B F1 48 8B FA B9 28 00` |
| holder ctor (new `L`) | `0x140FC8150` | `48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 33 F6 48 8B C2` |
| `L` ctor | `0x140FC8710` | `48 89 5C 24 08 57 48 83 EC 20 48 8B D9 E8 ? ? ? ? 33 FF 48 8D 05 ? ? ? ? 48 89 03 48 8D 8B F8 03 00` |
| `C` ctor | `0x140FB9D40` | `48 89 5C 24 10 48 89 6C 24 18 48 89 74 24 20 57 48 83 EC 20 48 8B D9 E8 ? ? ? ? 0F B7 AB 02` |
| `C` copy ctor | `0x140FB9830` | none unique (small wrapper; called by `AddCharacterCopy`) |
| `AddNewCharacter(L)` | `0x14103B4A0` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 41 56 41 57 48 83 EC 20 48 8D 99 D8` |
| `AddCharacterCopy(L, C*)` | `0x14103B6D0` | `40 55 56 48 83 EC 28 48 8B EA 48 8B F1 E8 ? ?` |
| `ReplaceCharacter(L, i, C*)` | `0x14103B7F0` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 41 54 41 55 41 56 41 57 48 83 EC 20 48 8D B9 D8` |
| `SelectCurrent(L)` | `0x14108C5A0` | `48 89 5C 24 18 57 48 83 EC 20 48 8B D9 48 81 C1` |
| `FindByGpid(L, guid*)` | `0x141060410` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 83 EC 20 4C 8B F2 48 8D B1` |
| deserialize `(holder, buf)` | `0x14105E740` | `40 55 48 8D AC 24 D0 BF FF FF B8 30` |
| serialize `(holder, buf)` | `0x14114BF50` | `48 89 54 24 10 55 48 8D AC 24 F0 BF` |
| new-profile character fill | `0x1453E2AA0` | `48 89 5C 24 10 48 89 6C 24 18 48 89 74 24 20 57 41 56 41 57 48 83 EC 30 48 8B E9 ? ? ? ? 48` |
| agent progress → `C` | `0x140BF38D0` | `48 89 5C 24 18 55 57 41 56 48 83 EC 60 4C 8B 02` |

## 9. First in-game test

1. Back up the save folder; note size/mtime of `platform_save_game_win64.*`.
2. Install the `0x1409E7A50` hook in **log-only** mode: log `pc` and state on every change. Single
   player: expect the real `pc` to go 4 → 8 → 4 about once a minute. Spawn one clone with the
   current code: expect a second `pc` going 0 → 1 → 3 → 4 and then saving (confirms §4).
3. Turn on `gNoSave` and the clone fix (`*(int*)fpc = 0xC`), connect, play 3+ minutes, pick up an
   item, quit to the main menu (check it does not hang), quit the game. The save files must be
   unchanged and the UPC write log empty; on reload the item is not there.
4. Then the private `L'` (§5.2) on one clone: log `idx`, `*(Lp+0x3E0)`, `*(Lp+0x3E0) != *(L+0x3E0)`;
   change the clone's hair through a customization request handler and check the local player is
   unaffected.
