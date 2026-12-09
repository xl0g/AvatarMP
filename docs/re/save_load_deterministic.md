# Deterministic save load and spawn on connect (static analysis)

Addresses are of the **current build** (`kGameVersion 6afc9cd7`, `_external/re/new/afop_dump.exe`); the
older Ghidra build's address is in brackets (most of this code moved by +0x20). Ported with
`tools/re/port.py` or checked with `disasm.py`/`callers.py` on the new dump; entries marked *(+0x20)*
were not ported one by one (the neighbours all moved +0x20; check the prologue before hooking).
**[code]** = read in the decompiled/disassembled code, **[inferred]** = deduced. Nothing here was run.
Related: `session_isolation.md` (persistence component `pc`, its states), `session_start.md`,
`freeroam_start.md` §1, `boot_flow.md`.

## 0. Summary

- The world is loaded from bytes read **at session start**, not at boot: the real client's persistence
  component (`pc`, `RServer_PersistenceComponent2`) issues its own storage read in state 0, after
  `SelectProfile` [code]. The profile manager's boot reads only build the profile list (entries).
- Every storage read, boot and session alike, is parsed by one function,
  **`StoredBlob::FromBuffer(blob, stream)` `0x1418D7B40`** [`0x1418D7B20`], whose single caller is the
  storage poll `0x1416B62E0` [`0x1416B62C0`] (call at `0x1416B6393`) [code]. A pre-hook on it can swap the
  bytes the game got from Ubisoft Connect's storage for ours. This is the game's own parse, and no UPC function is
  hooked or called.
- The two hangs explained: persistence **state 12** (0xC) = the read reported failure ("failed to get save
  game": UPC read error or `FromBuffer` failure); **state 11** (0xB) = "failed to deserialize save game"
  or "failed to find character" [code]. Both follow from the slot file changing on disk between UPC's
  view/the boot read and the session read [inferred]. Substituting in memory leaves the disk alone, so it
  removes the cause. Stop copying files over the slots.
- Spawn: for a normal load (`moveType` 1) the resolver does **not** use the saved exact position (it uses
  a respawn point); writing `X`'s location data (freeroam_start.md §2.2) is therefore not exact. Pre-hook
  the resolver `0x14105FB20` [`0x14105FB00`] and fill its output with the server point through the
  game's own setter `0x141129AA0` [`0x141129A80`] (§3).

## 1. Read path, from session start to `L` [code]

```
SelectProfileByIndex → SelectProfile 0x143CB9960 (ownership check, untouched) → local server, RServer_Client
PersistenceTick(pc) 0x1409E7A70 [0x1409E7A50]   (server thread)
 state 0: storage ready → ReadEnqueue(storage, &task, pc+0x78 /*blob*/) 0x1416B4DD0 [0x1416B4DB0]
          blob key := Key(pc+0x90) 0x1416B5180 [0x1416B5160] → 1          (call 0x1409997C6 (+0x20))
   storage worker: backend vf[4] Read 0x1416B4F30 [0x1416B4F10]
          UPC_StorageFileOpen(ctx, name, 1 /*read*/, &h); reserve 0x100040;
          UPC_StorageFileRead(ctx, h, 0x100040, 0, req+0x68 data, req+0x480 &bytesRead, cb 0x1416B6260, req)
   cb 0x1416B6260 [0x1416B6240]: req+0x488 = UPC result, req+0x484 = 1, close
   poll vf[2] 0x1416B62E0 [0x1416B62C0]: result == 0 → stream.size = bytesRead;
          FromBuffer(req+0x50 /*blob*/, req+0x68 /*stream*/)  → task+0x1C = 1 ok / 6 FromBuffer failed;
          result != 0 → task+0x1C = 7;  then task+0x08 = 1 (done)
 state 1: task done: +0x1C != 1 → "failed to get save game" → **0xC**; else DeserializeStart 0x140998DF0 → 3
   task body 0x140999040 [0x140999020]: ok = Deserialize(pc+0x210 /*holder → L*/, *(pc+0x78)+0x150)
 state 3: !ok → "failed to deserialize save game" → **0xB**; else per character: gpid == pc+0x14 →
          L+0x3F8 = gpid, SelectCurrent; others marked for deletion and older than delete_characters_after_days deleted (§6.2);
          FindByGpid(L, L+0x3F8) == -1 → "failed to find character" → **0xB**;
          blob key := Key_temp(pc+0x90) 0x1416B51E0 [0x1416B51C0] ("%s_%s", "temp") → **4**
```

- Read request (0x498 B, ctor `0x1416B4590` old): `+0x00` name (inline string, from `*(blob+0x100)`),
  `+0x50` blob, `+0x58` task, `+0x60` UPC handle, **`+0x68` stream**, `+0x480` bytes read, `+0x484`
  done, `+0x488` UPC result, `+0x490` UPC context.
- **Stream** (byte array): `+0x00` u8* data, `+0x08` u32 size, `+0x0C` u32 capacity, `+0x14` u32 read
  cursor. Length-prefixed read = `0x143467130` [`0x143467150`] (u32 n, then n bytes).
- Task/result object: `+0x08` done, `+0x1C` status (1 ok, 2 read call failed, 5 too large, 6 FromBuffer
  failed, 7 UPC read error).
- Writes go to `<key>_temp` after a load; the frontend restore `0x14437C390` [`0x14437C3B0`] reads `<key>`
  and `<key>_temp` and, if the temp's timestamp (`blob+0x1180`) is newer, stores it over `<key>` at boot.
  This is the game's own boot write [code], which makes it another way a slot changes.

### 1.1 Save container [code for the game part, inferred for the UPC prefix]

On disk (`data/baseline.save`, 52009 B):

| off | bytes | what |
|---|---|---|
| 0x00 | `24 00 00 00 00 00 00 00` + 32 hex chars | **40-byte prefix, not seen by the game** (Ubisoft storage header [inferred]: the rest parses exactly to EOF without it; the hex is identical in different saves of one account, so not a content hash) |
| 0x28 | u32 `n` (0xCAE9) | `FromBuffer` start: length of the payload → `blob+0x150` |
| 0x2C | `n` bytes `28 B5 2F FD …` | **zstd frame** (content size in the frame header, 0x1941C here) |
| 0x2C+n | u32 `0x0003_0094` | hi16 = count of extra fields (→ `blob+0x1188`), lo16 = version 0x94 (→ `+0x118C`) |
| | u32, u32, u64 | `blob+0x1178`, `+0x117C`, **`+0x1180` save timestamp** (unix) |

`Deserialize(holder, buf)` `0x14105E760` [`0x14105E740`]: zstd decompress (`0x14103E7C0`
[`0x14103E7A0`] = `ZSTD_getFrameContentSize` + `ZSTD_decompressDCtx`; option `inflate_save_to_size`
picks a variant), then a header (magic `-1` → header struct, else previous global version) and the
reflected load `0x140FA3EE0` into `L` (character list `L+0x3D8`, current `L+0x3E0`, gpid `L+0x3F8`).
What the game sees therefore = **file bytes from 0x28 to the end**. Check this first in game (§4 step 1).

## 2. Boot reads, caching, and when the bytes are consumed

- Boot: the profile manager tasks (`0x1453E2E60…0x1453E6563` old, frontend/profile actions: list,
  restore, NG+, `savegame_sync`) and the restore `0x14437C390` read slots through the same
  `ReadEnqueue` (12 call sites) and the same `FromBuffer` [code]. They build the profile **entries**
  (`pm+0x20`, count `+0x28`; gpid, last-used `+0xE0`, instance type). `SelectProfile` copies an entry
  into `pm+0xD8…`; it does not keep the save bytes [code: copy; that no blob is kept: inferred].
- Session: `pc` re-reads the slot in state 0 and consumes it in state 1→3 (deserialize task). This
  is the only read the world is built from [code]. AutoselectProfiles (boot job 22) only calls
  `SelectProfileByIndex(pm, 0, 0)` under `-autologin`.
- Substituting in `FromBuffer` hands identical bytes to every reader whatever is on disk, so the profile
  entry and the world agree (same gpid, same timestamp, so the restore does not fire). With no
  file write of ours, UPC's view of the slot never changes under a read, which removes the
  12/11 hangs [inferred]. A UPC-level failure (status 7, `FromBuffer` not reached) still needs the state-1
  fallback in §4.

## 3. Deterministic spawn [code unless marked]

Server-thread order: `pc` 0→1→3→**4** (client state 1 waits for it) → `RServer_Client` state 5
`CreateClientAgent` `0x14092B160` [`0x14092B140`] → `0x1410DF4C0` [`0x1410DF4A0`] → `0x1410DC630`
*(+0x20)* → **resolver `0x14105FB20(ctx, out, req)`** [`0x14105FB00`] → placement by `moveType`.

- `req`: `+0x00` moveType (`0x1410DF4C0`: joined-existing-phase byte → 0; else transfer string → 2; else
  **1**, after copying the restore-point location `LDr`→`LD` with `0x14114E3F0`), `+0x04` location
  kind from `0x14107CB30` (2/1/0, see below), `+0x08` party.
- `out`: `+0x00` float pos[3], `+0x0C` heading, `+0x10` int spawn type, `+0x14` u8, **`+0x15` resolved**.
  Both setters (`0x141129AA0` position, `0x141129B80` respawn point) write only while `+0x15 == 0`
  (first writer wins); the respawn-point setter also stores the point in the agent's respawn component
  (`+0x78`).
- Resolver: moveType 0 (no party) or 5 with `HasSavedPos(X)` (`X+0xB0` LD `+0x38` bit 0) →
  `SavedPos`/`SavedHeading` (LD `+0x3C`/`+0x40`). **moveType 1** returns at once if `out+0x15` is set;
  otherwise it uses a respawn point active for the agent (`0x14120E0B0` old), else the intro point if
  `ShouldPlayIntroCinematic`, else the fallback `0x14107C860` (old): location kind 1 → respawn point by id
  (LD `+0x4C`) near LD `+0x44`; kind 0 → `0x14114D430` (nearest respawn point to LD `+0x44` if LD `+0x38`
  bit 2, else the world's first respawn point). **The exact saved position is not used for moveType 1.**
  This corrects freeroam_start.md §2.2, which assumed it is.
- **Earliest exact lever: pre-hook the resolver** and call `0x141129AA0(out, &pos, heading, &type1, 1)`
  before the original. For moveType 1 the original then returns at its first check. For 0/5 its own
  setter call is ignored. Nothing about streaming changes: placement and the loading screen use `out`
  [inferred]. Filter on `req->moveType ∈ {0,1}`, not 3 (Respawn, respawn.md), and not for our clones'
  agents (set a thread-local flag around the clones' `CreateClientAgent`).

## 4. Recipe

1. **Probe (log only)**: pre-hook `FromBuffer` `0x1418D7B40` (pattern `48 89 5C 24 10 57 48 83 EC 20 48 8B FA
   48 8B D9 48 8D 91 50 01 00 00 41 B8 FF FF FF FF 48 8B CF E8`, then check the call goes to `0x143467130`,
   or resolve it from the `E8` at `0x1416B6393`). Log the request name `*(char**)(stream-0x68)`,
   `stream.size`, the first 8 bytes, `blob`, and whether `blob == *(realPc+0x78)`. Expect sizes = slot
   file size − 0x28, and bytes 4..7 = `28 B5 2F FD`.
2. **Substitute**: load `baseline.save` once at client start and keep `B = file[0x28:]` (validate it: u32 n,
   zstd magic, `0x2C+n+20 == size`). In the hook, for a **save read** (`stream.size ≥ 8` and
   `*(u32*)(data+4) == 0xFD2FB528`, and the name is the profile key or `<key>_temp`): if
   `B.size ≤ stream.cap` (≥ 0x100040, reserved before the read) do `memcpy(data, B)`, `size = B.size`,
   `cursor(+0x14) = 0`, then call the original. **Superseded by §6: only the real `pc`'s session read, never boot reads.**
3. **State-1 fallback** (existing `PersistenceTick` hook, real `pc` only): when `*pc == 1`, task
   `t = *(pc+0x1F8)`, `*(t+0x08) == 1` and `*(t+0x1C) != 1`: build a stack stream `{B.data, B.size,
   B.size, 0, cursor 0}`, call `FromBuffer(*(pc+0x78), &s)`; if it returns 1 set `*(t+0x1C) = 1`, then
   call the original. Log both.
4. **Spawn**: pre-hook resolver `0x14105FB20` (pattern `48 89 5C 24 10 48 89 6C 24 18 48 89 74 24 20 57 41
   54 41 55 41 56 41 57 48 83 EC 50 4C 8B 61`): if the server point is set, not a clone, and moveType 0/1,
   call `SetOutPos 0x141129AA0` (`48 8B C4 48 89 58 08 48 89 68 10 48 89 70 18 57 48 81 EC 50 01`) with
   `type = 1`, `flag = 1`. Log `out` after the original. Keep the post-load teleport as a fallback until
   this is seen working.
5. Remove the slot copy and watch from `core/baseline_save` (keep the backups already made). Keep
   `session_guard` blocking stores during the session.

## 5. Risks

- Boot-time readers that store again (frontend restore, profile manager restore/NG+, `savegame_sync`)
  would store the baseline (stores before the world are let through by `session_guard`, see its
  comment). The slot then holds the baseline, as with today's file copy, and the cloud may receive it. To keep
  the player's own slot untouched, substitute only the profile-list and `pc` reads (filter by caller or
  blob) and check the gpid: state 3 selects the character whose gpid equals `pc+0x14` (from the entry);
  with no match it falls back to the save's own `L+0x3F8` [code], so a mismatch is not fatal by itself, **(wrong: `L+0x3F8` is not
  in the save and stays zero, so a mismatch ends in state 0xB; see §6.2)**
  but `SelectCurrent` is then not called there [inferred risk].
- The 40-byte prefix is inferred. Step 1 confirms it before step 2 is enabled.
- No slot at all (fresh install): nothing is read, and New Game creates and stores a profile. Not covered.
- `FromBuffer`'s pattern relies on the call bytes. Re-check on every game update (`tools/re/port.py`).
- The ownership check (`SelectProfile` `0x143CB9960`) still runs on the entry, which with step 2 comes
  from the baseline (a base-game save). Nothing is bypassed. Never feed a save that needs DLC content.
- The resolver hook skips the respawn-point setter, so the agent's respawn component (`+0x78`) is not
  set from the save. Respawn stays with respawn.md's server logic [inferred: harmless].

## 6. Player save safety

Plan checked here: substitute `baseline.save[0x28:]` in `FromBuffer` **only** for the real `pc`'s
session read, so that the player's own slot (disk and cloud) is never replaced. Current-build
addresses; old Ghidra build in brackets.

### 6.1 The 40-byte prefix

- The game never sees it [code + inferred]. `FromBuffer` `0x1418D7B40` reads `u32 n`, n bytes
  (`0x143467130`), then the trailer. If the stream were the whole file, it would take `n = 0x24`
  (the 36 bytes `00000000` + hex), parse the trailer from file `+0x28`, and **succeed**, and then
  `Deserialize` would fail on a non-zstd payload (state 0xB) on every normal load. Normal loads work,
  so the stream is `file[0x28:]`.
- The game does not write it [code]: the only `UPC_StorageFileWrite` call (thunk `0x145306205`, call
  at `0x1416B5493` in backend write `0x1416B5390`) writes the request stream (blob payload + trailer).
  There is no other caller of the write thunk, and the delete thunk `0x1453061E1` is called only from
  `0x1416B6630`.
- So it is Ubisoft Connect's local storage header [inferred]: the slot file has `2be92c7a…`, the
  `_temp` file (written by the same game code) has zeros, and an older backup of the same account
  (`_external/save-backups/20261121-175308`, 7722 B) has `fa0d3594…`. It changes over time and per
  file, so it is not an account id. It looks like a UPC sync/revision hash. Only UPC reads it. Substituting
  in memory never shows it to UPC, so the dev's value in `baseline.save` is irrelevant for other accounts.
- The slot name is the key `Key(pc+0x90)` `0x1416B5180` [`0x1416B5160`] (`0x141A26390` formats a 0x40 B
  id); on disk it is `<Ubisoft user id>.save` in `savegames/<user id>/4740/` [inferred: same id], and the
  temp one is `Key_temp` `0x1416B51E0` = `"%s_%s"`(key, `"temp"`). The blob's current key string is
  `*(char **)(blob+0x100)` [code: `ReadEnqueue` copies it into the request name; state 0 passes it to
  the busy check `0x1416B5530`].

### 6.2 State 3 with another account's `pc` [code unless marked]

- `pc+0x14` = the selected profile entry's gpid (16 B). Boot reads are not substituted, so it is
  **the player's own character gpid**, while the substituted `L` holds the dev's character.
- `L` is fresh per `pc` (ctor `0x140FC8730` [`0x140FC8710`]): `L+0x3F8` = zero GUID (`0x14345B740`
  [`0x14345B760`] = `xorps; movups`), `+0x3E0..0x3F0`, `+0x408/+0x410` = 0. `L+0x3F8` is a plain member,
  not in the reflected data, so **deserializing does not set it**.
- Loop over `L`'s characters: gpid (`Field(P+0x38)`, compare `0x14345C7C0`) `== pc+0x14` → `L+0x3F8` =
  gpid, `SelectCurrent` `0x14108C5C0`, `0x1411473C0(P, now)` (two time fields). Otherwise the character is
  **deleted from `L` only if `P+0x44` myDeleteTimestamp ≠ 0 and `ts + days·86400 < now`**
  (`delete_characters_after_days`, default 14). Live characters (timestamp 0) are kept. This is in memory
  only. It reaches disk only through a store.
- Then `FindByGpid(L, L+0x3F8)` `0x141060430`. With no match `L+0x3F8` is still zero → -1 →
  "Could not find character with gpid…" / "failed to find character" → **state 0xB** → 0xC. The
  client then waits forever in state 1. **So for any account whose gpid is not the baseline character's, the
  plan fails as is.** With a match: success branch sets `L+0x408/+0x410` from global `0x1496A17A0`,
  `SelectCurrent` again, blob key → `<key>_temp`, state 4.
- Nothing on disk or cloud is deleted or changed by state 3. The only disk deletes are
  `DeleteEnqueue(storage, &res, name)` `0x1416B64D0` (op 2): callers `0x1443176DD`,
  `0x14437D180`/`0x14437D216` (frontend: deletes `<key>` and `<key>_temp`, the `wipe_database`
  job), `0x1453E4CA1`, `0x1453E682D`, `0x1453E6891` (profile manager). None from `pc`.
- **Fix: give the baseline's character the player's gpid**, in memory, after deserialize and before
  state 3. Post-hook the deserialize task body `0x140999040(pc, &res)` [`0x140999020`] (runs on a
  task thread, and state 3 waits for it): if `pc` is the armed session `pc` and `*(u8*)(res+0x0C) == 1`:
  `L = *(pc+0x210)`, `list = *(uintptr_t*)Field(L+0x3D8)`, `count = *(int*)(Field(L+0x3D8)+8)`.
  Require `count == 1` (else log and leave it, so state 0xB, never a guess). Then
  `memcpy(Field(Field(list+0x430)+0x38), pc+0x14, 16)` and zero that `P+0x44` (`Field(P+0x44)`, 8 B) so
  it is never a deletion candidate. `Field(h) = 0x141075CE0(h - *(u16*)h, *(u16*)(h+2))` (current build;
  `0x141075CC0` in other docs is the old address). State 3 then matches, selects and proceeds as for the
  player's own save. Do **not** instead change `pc+0x14`: the client entry `pm+0xD8+0x04` and the server
  `client+0x348` carry the player's gpid [session_start.md §2.3], so they would disagree [inferred risk].
- Also from the entry, not the save: the instance type (`*(pm+0xD8+0x28)` → `-map`,
  session_start.md §1.1). A player whose own slot is in a DLC zone would load that map with the base-game
  baseline [inferred]. Check that it is `default_start_zone` or force it before starting.

### 6.3 Stores of the session save [code]

`Enqueue(storage, &res, &blob)` `0x1416B5BF0` [`0x1416B5BD0`] queues `{op 1, res, blob}` (push
`0x1416B4B90`). Its **only** callers: `pc` local store `0x140999727` (in `0x140999420`), `pc` unlock store
`0x14099AA0A` (state 4 chunk), frontend restore `0x14437C694`, profile manager `0x1453E3B77`, `…4204`,
`…4829`, `…58B2`, `…5E2C`, `…6390`.

| store | trigger | key | earliest |
|---|---|---|---|
| `pc` local `0x140999420` [`0x140999400`] | state 4, `pc+0x10 == 0`, local timer expired (armed in state 1 = `local_store_seconds`, 60 s), throttle `0x140ED0260(pc+0x1F0)`, storage ready, key not busy → state 8 | `<key>_temp` | ~60 s after the read |
| `pc` unlock (inline, state 4) | `pc+0x10` set (quit / leave) → state 10 | `<key>_temp` | on leaving |
| `pc` remote `0x14099A240` | remote timer (600 s) | none: serializes, sets `pc+0x178/+0x180` itself → state 9 → 4 | no store |
| frontend restore `0x14437C390` | boot job (before the main menu): reads `<key>` and `<key>_temp` into its own blobs, and if temp `+0x1180` > slot's it rekeys the temp blob to `<key>` and stores it | `<key>` | boot only |
| profile manager (6) | boot/profile actions, own holders | own blobs | boot / menu |

- There is no store at the 3→4 transition or at a checkpoint: every `pc` write is one of the two
  rows above. The restore job and the profile manager never use `pc`'s blob, and their reads are not
  substituted, so they only move the player's own bytes.
- Timing: `pc` exists only after the local game stage `0x1464C9F18` has started `Rogue.Server`
  (StartingLocalServer, session_start.md §1.1), and `WorldStarted()` turns true on that stage. So the
  current guard already covers `pc` stores [inferred: relies on the per-frame poll seeing the stage
  before the server's first local store, 60 s later].
- **Narrow rule (recommended, in addition to the current one):** from the moment a session read is
  substituted, skip-and-complete every `Enqueue` whose `*request` (= blob) is that session blob, or
  whose `*(char**)(blob+0x100)` is `<key>`/`<key>_temp` of that session. This does not depend on
  `WorldStarted`, and the boot's profile stores (other blobs, before any substitution) still pass, so the
  AutoselectProfiles hang cannot come back. Keep it active until process exit (`_temp` must never get baseline bytes:
  the next boot's restore would copy it over the slot).

### 6.4 Identifying the session read [code for the fields; arming: recommendation]

1. `PersistenceTick` hook, **before** the original: if `pc` is not silenced and `*pc == 0`, arm
   `gSessionPc = pc`, `gSessionBlob = *(pc+0x78)` (state 0 passes `pc+0x78` to `ReadEnqueue`
   `0x1416B4DD0`, call at `0x1409997C6`; the request's `+0x50` = that blob).
2. `FromBuffer(blob, stream)` hook: substitute only if `blob == gSessionBlob != 0`, `req = stream - 0x68`
   has `*(uintptr_t*)(req+0x50) == blob`, name `*(char**)req` equals `*(char**)(blob+0x100)` and does
   not end in `_temp`, `*(u32*)(data+4) == 0xFD2FB528`, `B.size ≤ capacity`, and this `pc` has not been
   substituted yet (one shot). The thread does not matter. Boot readers (profile manager, restore
   `0x14437C390`, `0x143953740`) use their own blobs, so they never match.
3. Probe bug in `session_guard.cpp`: `PrintableName(stream - 0x68)` and `DescribeStore` print the
   first bytes of the request/blob, i.e. a pointer, not a name. The name is `*(char**)(stream-0x68)`,
   and a store's key is `*(char**)(*request + 0x100)`.

### 6.5 Other ways the baseline could reach disk or cloud

- Game side: none besides `Enqueue` (single UPC write call site, §6.1). The cloud (`savegame_sync`,
  UPC uploads with `.upload`/`.delete` markers) uploads the local files. If those never receive baseline bytes,
  the cloud does not either [inferred: UPC behaviour].
- Residual: `_temp` written by an earlier run with the old file-copy method (or any unblocked store) is restored over the
  slot by `0x14437C390` at the next boot if newer. Keep the narrow rule for the whole process.

### 6.6 Safety rules for the implementation

1. Substitute only per §6.4. Never in boot/profile/restore reads.
2. After deserialize, rewrite the single baseline character's gpid to `pc+0x14` and zero its
   `myDeleteTimestamp` (§6.2). If the count is not 1 or `pc+0x14` is zero, do not substitute (or let it fail).
3. Block stores of the session blob/keys from the substitution on (§6.3), plus the current
   `WorldStarted` rule. Never block before a substitution.
4. Do not hook or call UPC, and do not bypass `SelectProfile` `0x143CB9960`. Deletes (`0x1416B64D0`) are not
   touched (none come from `pc`).
5. Check the entry's instance type before starting (§6.2).
