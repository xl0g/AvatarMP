# How the game swaps a live character's visual (instant outfit change) (static, 2026-12-17)

Follow-up of docs/re/human_clothes_inplace.md (§1, §3 B, §4): the protected rebuild `0x150EA2C10` had no
known caller and nobody knew what put its result into the live agent. This doc follows the whole chain,
from the request to the swapped graph instance. Static only, nothing was run. Addresses for build
**6afc9cd7** (`_external/re/new/afop_dump.exe`); old build in brackets where Ghidra was read. **[code]** =
read in the disassembly (new dump) or the decompilation (old build), **[live]** = already seen in a past
crash/trace, **[inferred]** = deduced.

## 0. Answer

- **The swap is a client-agent job, not a player-only path.** Every client agent (vtable `0x146193A80`,
  NPCs and players alike) has a **visual request field `agent+0xD84`**: 0 none, **1 = "parts changed,
  keep the animation"**, **2 = full rebuild** (body/character type). Its update (vtable `+0x150`,
  `0x1437C7960`) turns a request into a **`VisualJob`** (0xA0 bytes, vtable `0x146195470`) that snapshots
  the agent's rig `+0x980`, **part list `+0xAE8`**, a copy of its dresser `+0xA88` and its graph def, and
  submits it to the loader **[code]**.
- `VisualJob::Execute` (vtable `+0x58`) runs on a loader worker and calls the rebuild `0x150EA2C10` (its
  only caller, through thunk `0x14370A0B0`), which builds the new visual into `job+0x30` **[code]**.
- `VisualJob::Apply` (vtable `+0x60`) runs in the loader's completion pump and stores the result in the
  agent: **`agent+0x9D8 = visual`, `*(agent+0x9E0)+0x10 = visual+0x18`** (pending graph instance),
  **`agent+0xCEA = 1`** **[code]**.
- The agent's next post-update (vtable `+0x130`, `0x1437CC170`) sees `+0xCEA` and runs
  **`FinishVisualSwap`** (`0x14381FF50` → `0x15118DC80`): activates the pending instance (old one detached
  and released), moves the visual to `agent+0x9D0`, rebinds every component (animation variables
  included), releases the job **[code; seen live in the 11-21 crash stack, crash_animvars_after_equip.md]**.
- **The animation stays bound in mode 1**: the six animation instances of the old graph instance (the
  controller's `vf+0x158(i)`, what `retarget.cpp`'s `InstanceOf` reads) are put into the new graph
  instance, so the same objects keep playing; mode 2 makes new ones and resets the animation variables
  **[code]**.
- **Nothing in the chain needs the player's customization component or `agent+0xE8`** (the field whose
  absence makes `BuildVisual` fault): the job takes the graph def from `agent+0xD8` and has optional
  branches for `agent+0x1F8`. So for our human: **rewrite `agent+0xAE8` (as `WriteLookList` does) and set
  `agent+0xD84 = 1`**, from a pre-hook of the agent's update `0x1437C7960` so the job's snapshot cannot
  race our write **[inferred; the game itself only requests it for players, §4]**.
- Two gaps for an NPC: the job's descriptor has **no NPC tint colours** (`BuildVisual` adds them for
  non-players with `0x1441E6850`), and the **per-GUID visual cache** keeps the old visual (a re-stream
  under the same GUID shows the old look). Both have a small fix (§5).

## 1. The chain [code]

### 1.1 Request: `agent+0xD84`

Set by (`if (agent+0xD84 != 2) agent+0xD84 = 1`, or `= 2` unconditionally):

| site | function (new) [old] | value | what |
|---|---|---|---|
| `0x1436A40EE` | client agent ctor `0x1436A3D50` [`0x1436A3D70`] | `createInfo+0x2C != 1` | 1 for players (`+0x514 = createInfo+0x2C`, 2 = player, 1 = NPC), 0 for NPCs |
| `0x143804D09` | **`SetRig(agent, &rig, request)`** `0x143804CD0` [`0x143804CF0`] | 1 | `agent+0x980 = rig; if (request) request 1` |
| `0x143819F8F` | **`SetCharacterType(agent, &type)`** `0x143819ED0` [`0x143819EF0`] | 2 | `agent+0x200 = type`, `+0xFF1 = 1`, rig from the type's entry (`0x142A68F60(0x142A6E260(db, isMale, &type))`), body rebuild by type |
| `0x143798384`, `0x1437983AA` | gear-override state callback `0x143797A10` [`0x143797A30`] (remote_appearance.md §3) | 1 | after re-dressing the dresser |
| `0x14379AB7B` | state `0x1499A2118` callback `0x143799C90` [`0x143799CB0`] | 1 | |
| `0x143798CBF` | chunk `0x143798C00` (gender callback) | 2 | |
| `0x1437098CE` | `0x143708440` [`0x143708460`] | 2 | under `0x143E1D5F0()` |
| `0x1437C0A3E`, `0x143806FC1` | (no pdata) | 1 / value | |
| `0x151028467`, `0x15116CDFA`, `0x1521F856A`, `0x152311BE9` | protected copies | 2 / value | |

Read only by the client agent update below (`0x1437C7A30`) and the writers' own checks.

### 1.2 Job creation and submission: client agent update, vtable `+0x150` = `0x1437C7960` [`0x1437C7980`]

```
if (agent+0xD84) {
    if (!agent+0xA80) agent+0xA80 = new(0xA0) VisualJob(agent, keepAnim = (agent+0xD84 == 1))  // 0x1436A8210
    st = job->vf[+0x10]()                                   // = byte job+0x20
    if (st == 1 || st == 2) {                               // queued / running: cancel it
        0x1432A6190(0x1432C6500(), job, 0); release agent+0xA80; agent+0xA80 = 0   // recreated next frame
    } else {                                                // 0 new, 3 applied, 4 failed
        0x143838AA0(agent+0xA88)
        0x1432EEA40(0x1432C6500(), job, float @0x1457C4088) // submit
        agent+0xD84 = 0
    }
}
```
The rest of the function is the usual per-frame visual upkeep (render instance flags/transform at
`*(agent+0x9E0)+0x08`, LOD, component callbacks).

Note **[code]**: a job left at `agent+0xA80` in state 3/4 (Apply failed or found the instance not ready,
§1.5) is **resubmitted as is** by the next request, with its old snapshot of the parts.

### 1.3 `VisualJob(job, agent, keepAnim)` = `0x1436A8210` [`0x1436A8230`]

| job | from |
|---|---|
| `+0x00` | vtable `0x146195470` (refcounted, `+0x08` count) |
| `+0x18` | queue handle (set by the submit) |
| `+0x20` / `+0x21` | state (0 new, 1 queued, 2 running, 3 applied, 4 failed) / thread kind at submit |
| `+0x28` | `agent+0x28` (the entity; `entity+0x28` = the client agent again) |
| `+0x30` | result visual |
| `+0x38..+0x60` | if `keepAnim`: `controller->vf[+0x158](&i)`, i = 0..5, controller = `agent+0x388`: the six animation instances |
| `+0x68` | graph def `0x141D1AFC0(*(*(agent->vf[+0x108]() = agent+0xD8)+0xD0)+0x18)` = `*(... +0x18)+0x08` |
| `+0x70` | dresser (below) |
| `+0x78` | **copy of `agent+0xAE8`** (`0x1400C8A70`) |
| `+0x88` | rig `agent+0x980` |
| `+0x99` | `agent+0x514 == 2 && agent+0x200 == 2` (a player of type 2) |
| `+0x9A` | `agent+0x204` (isMale) |
| `+0x9B` | keepAnim |

Dresser, in order:
1. `+0x99` set: fresh dresser `0x1436A80F0(new 0x6B0, isMale, 2)`.
2. else if `x = 0x1428E1460(agent+0x278)` (returns 0 for a player, else `x->vf[+0x80]()`) has a
   customization component (`+0x1F8`) with `*(cc+0x250)+0x30`: fresh dresser of type `agent+0x200`,
   filled with the graph strings of `0x143C8D780(&list, agent, b)`.
3. else (**the NPC case**): **copy of the agent's dresser** `0x1436A7ED0(new 0x6B0, agent+0xA88)` (lists
   `+0x10..+0x70`, `+0xA0`, 33 slot records `+0xC0`, `+0x5E8` type, `+0x5EC` isMale; not the nine strings
   at `+0x5F0`), then the nine strings `+0x5F0..+0x680` from the type's entry
   `e = 0x142A6E260(db, isMale, &type)` (never null: `db+8+type*0x280`, or `db+0xC88` for a female of
   type 1): `0x1436C1F90(D+0x5F0, cc ? 0x142A6E7D0(e, *(cc+0x58)) : e+0x1C0)`, `0x143817C60(D, e+0x1C0)`
   (fills the empty ones); `cc = agent+0x1F8`, null on an NPC.

### 1.4 `Execute` = vtable `+0x58` = thunk `0x1436F98B0` → `0x150E819E0` [code]

```
if (!job+0x68) return 0
if (!Rebuild(job)) return 0                    // thunk 0x14370A0B0 -> 0x150EA2C10
if (!job+0x99) { D = job+0x70; D+0x5EC = job+0x9A; 0x14381B6C0(D) }   // colour/texture maps of the copy
return 1
```

`Rebuild(job)` = `0x150EA2C10` (old `0x1512BF130`):
```
list = entity components of job+0x28 (0x140A1AA30), with an entry of type 0x148DB6670 = the entity
desc (same layout as BuildVisual's): rig = job+0x88, dresser = job+0x70, parts = copy of job+0x78,
      colour lists +0x30/+0x40 empty, +0xC0 = 0 (no tints), +0xC1 = 0 (no id list)
res = 0x14378FDD0(&res, &ok, &desc)            // resource key + global cache
V = new(0x20) visual {vtable 0x146195458, +0x10 res, +0x18 0}
ok = 0x143707800(V, graphDef job+0x68, keepAnim ? job+0x38 : 0, &desc, agent 0, 0x1435A4B10(), &list)
job+0x30 = ok ? V : 0;  return job+0x30 != 0
```
`0x143707800` [`0x143707820`]: makes the graph instance `V+0x18` (`0x142D12220`), sets its components
(type `0x148DBCDE8` = 6th argument; agent 0 → default entries `0x14981EA78` / `0x1496AD758`; the list
merged), creates the six-ref component `0x148DB6830` and, **when the third argument is set, puts the six
given refs in it**; instantiates the resource (`0x142DC6AB0`); drops the instance if `inst+0x84 & 0x40`
is clear; dresser variable component `0x148E222A8` (`0x1437FF2B0`); id list only if `desc+0xC1`.

### 1.5 `Apply` = vtable `+0x60` = thunk `0x143736920` → `0x150FC2590` [code]

```
agent = *(*(job+0x28)+0x28); if (!agent || !agent+0x368) return 0          // -> state 4
V = job+0x30
if (V && V+0x18) { 0x144188D70(V+0x18, agent, job+0x70, 1)                 // dresser into the instance
                   ok = 0x142D5E760(V+0x18, 0) != 0 }                      // animation instance 0 present
if (ok) {
    if (!job+0x9B) { A = 0x143DEDAC0(agent+0x1A8) /* +0x508 */; if (A) 0x143D85E00(A, *0x148E21390) }
    agent+0x9D8 = V;  agent+0xCEA = 1;  *(agent+0x9E0)+0x10 = V+0x18        // refcounted swaps
    if (agent+0xCE9) *(V+0x18)+0x11 |= 0x10
    return 1                                                                 // -> state 3
}
0x143780300(agent+0xA88, &names) and drop them; return 1                    // -> state 3, nothing swapped
```

`0x142D5E760(graphInstance, i)` = ref `i` (0..5) of the instance's `0x148DB6830` component when
`inst+0x84 & 0x40`, else 0. The controller's `vf+0x158` (`0x14377A920` → `vf+0x150` `0x14377A950`) is
`0x142D5E760(vf+0x160(), i)`, `vf+0x160` = `*(*(controller+0x18)+0x850)->vf[0]()` (the active graph
instance): **the animation instance the retarget uses is ref 0 of the active graph instance.**

### 1.6 `FinishVisualSwap` = thunk `0x14381FF50` → `0x15118DC80` [code]

Called by `0x1437CC170` (client agent vtable `+0x130`): `0x141E28630(agent); if (agent+0xCEA)
FinishVisualSwap(agent); ...`.
```
R = agent+0x9E0; agent+0xCEA = 0
old = 0x142D5E760(R+0x08, 0); new = 0x142D5E760(R+0x10, 0)
if (old && new) 0x1417E3380(new, old)          // pose/state copy; returns at once when old == new (mode 1)
ActivatePending(R)                             // 0x143818B20 -> 0x151166180, below
if (agent+0x380) agent+0x380->vf[+0x18](&R+0x08)                 // hitboxes get the new instance
agent+0x9D0 = agent+0x9D8; agent+0x9D8 = 0                       // current visual
scene registration of R+0x08 (0x1435B7120, 0x14051C450, 0x142CF3B80)
for (c : agent+0x390 [count +0x398]) { 0x1437D1910(c, 0); c->vf[+0x140]() }   // rebind (variables: PlayerVars/NPCVars::Bind)
if (agent+0xDD8) 0x143DE98D0(agent+0xDD8)
agent+0xC3C = 1; 0x1436F70A0(R, R+0x08)
if (agent+0x1F8) 0x14381B4F0(agent)            // player only: customization body rebuild
agent+0xFF1 = 0; release agent+0xA80
```
`ActivatePending(R)`: `0x143735480(R)`; if an old instance: transform copied old → new
(`0x142E021C0(new, old+0x160)`), visibility (`0x142D23890`), old detached (`0x142E017F0(old, 0)`);
`R+0x08 = R+0x10` (old released), `R+0x10 = 0`; new attached (`0x142E017F0(new, R+0x00)`),
`0x1436F70A0`, `0x1438094C0`, then the instance's owner components set from `R+0x00`.
**`R+0x00` is the owner agent** (`[[R]]->vf+0x108`, `[R]+0x28`), not a vtable: `C_RenderHolder` in
`sdk/components.h` names it `m_pVftable` (to fix when the class is next touched).

## 2. Threads [code unless marked]

| step | runs in | thread |
|---|---|---|
| request `+0xD84` | callbacks / our code | any (one int) |
| job ctor + submit (`0x1437C7960`, vtable `+0x150`) | per-agent job `0x1439123C0` (`if (agent->vf[+0x10]() == 3) agent->vf[+0x150](); agent+0x870 = 0`), set up in `0x143960xxx` | job-system worker |
| Execute | loader worker `0x1432DB970` (task started by the dispatch `0x1432FEF10` of the global manager `0x149A83270`; TLS byte `+0x3E0` set to `job+0x21` while it runs) | loader worker |
| queue | the visual job goes to the **"Level Loader"** channel `*0x149A83288` (`0x1432C6500`); "Default Loader" is `*0x149A83278`; both on the "ioworkers" manager (init `0x1502F3450`) | |
| Apply | completion pump `0x143309910` (5 ms budget: `0x1433208B0` → `0x14330AAD0(5)`, stored in the function pointer `0x149A831A8`, called by `0x1432CCF10` from the frame function `0x143336710`) | frame thread **[inferred: main]** |
| Finish (`0x1437CC170`, vtable `+0x130`) | per-agent job `0x143916E70` (`if (agent->vf[+0x10]() == 3) { vf[+0x130](); vf[+0x138](); }`) | job-system worker **[live: 11-21 crash stack]** |

Safety:
- The old graph instance is detached in Finish and released by refcount; the old visual at `+0x9D0` too.
  Anything of ours that caches `*(agent+0x9E0)+0x08` (render instance: props, hitbox reads, bone
  matrices) or `agent+0x9D0` must re-read it every frame. In mode 1 the animation instances are the same
  objects; in mode 2 they change (`retarget.cpp` already re-sets itself when `InstanceOf` changes).
- Finish rebinds the animation variable objects: the 11-21 crash came from our corrupted string headers
  in them, not from the swap (crash_animvars_after_equip.md). Keep writes to those records value-only.
- Write `agent+0xAE8` only on the agent's own update thread (§5): the job ctor copies it there.
- Request only when `agent+0xA80 == 0 && agent+0xCEA == 0` (otherwise an in-flight job is cancelled, or a
  stale one resubmitted, §1.2).

## 3. What the game swaps for the Na'vi [code + inferred]

The gear-override and transmog callbacks re-dress the dresser (`0x143823230`, `0x1438173F0`,
`0x1436F0CE0`, remote_appearance.md §3) and request mode 1; the dresser's graph names are part of the
resource key (`0x143780B20`), so the copy in the job draws the new gear. Gender / character type request
mode 2. Equips of visible gear take the same path: the 11-21 crash stack is Finish on a remote player's
replica after a look change **[live]**. That is the "instant" change: one loader job (resource found in the
global cache when the look was worn before) + one frame for Finish.

## 4. Does it accept an NPC (our human)?

- Nothing reads the player's customization component except optional branches: dresser branch 1 needs
  `agent+0x514 == 2`; branch 2 a linked customization through `agent+0x278`; Finish's body rebuild needs
  `agent+0x1F8`. Our human (`+0x514 == 1`, `+0x1F8 == 0`) takes the **dresser-copy branch** **[code]**.
- What it needs from the agent: `agent+0xD8` with `*(*(+0xD0)+0x18)+0x08` = graph def (Execute fails
  without it), `agent+0x28` entity with `entity+0x28 == agent`, `agent+0x368 != 0`, `agent+0x388`
  controller (mode 1), `agent+0xA88` dresser, `agent+0x9E0` render holder **[code; values to read live]**.
- The game never requests it for an NPC itself (ctor: 0 for kind 1; the callbacks are customization
  state callbacks), so it is **untested on NPCs by the game** **[code]**.
- **Gap 1, tints**: for a non-player, `BuildVisual` fills the descriptor's colours with
  `0x1441E6850(&desc+0x30, agent)` (= `0x1441E5F10(desc+0x30, cfg+0x158, *(u32*)(entityGuid+0x08))`,
  `cfg = *(*(agent+0x690)+0x20)`, the NPC config) and sets `desc+0xC0`, `desc+0xC1 = (agent+0xAF0 != 0)`.
  The job sets neither: the rebuilt resource key has no tints, so tinted parts would come back untinted
  **[code; effect inferred]**. (`desc+0xC1`'s id-list step is done by Apply's `0x144188D70` instead.)
- **Gap 2, colours of the dresser copy**: Execute runs `0x14381B6C0` on the copy (with the type entry's
  nine default strings) and Apply applies the copy to the instance; `BuildVisual` does that for an NPC only
  when `*(agent+0x540)+0x288/+0x289`. Could change skin/material colours on the human **[inferred]**.
- **Gap 3, per-GUID cache**: neither Apply nor Finish calls `0x143671EE0`; a re-stream under the same GUID
  takes the old visual from `0x143594810` **[code]**.

## 5. Implementation plan (in-place human look change)

1. **SDK** (`sdk/agent.h` client agent part, `sdk/components.h`): typed members `+0x200` character type,
   `+0x204` isMale, `+0x368` ready byte, `+0x980` rig (engine string), `+0x9D0` current visual, `+0x9D8`
   pending visual, `+0x9E0` render holder (`+0x00` owner agent, `+0x08` active instance, `+0x10` pending),
   `+0xA80` visual job, `+0xA88` dresser, `+0xAE8` parts, `+0xCEA` swap pending, `+0xD84` visual request;
   `C_VisualJob` (§1.3 layout, size 0xA0). Registry (`sdk/addresses.inl`):
   - `CODE(ClientAgent_UpdateVisual, 0x37C7960, "48 8B C4 48 81 EC A8 00 00 00 48 89 58 F8")` (vtable `+0x150`)
   - `CODE(ClientAgent_SetRig, 0x3804CD0, "48 89 5C 24 08 57 48 83 EC 20 48 8B D9 41 0F B6")`
   - `CODE(VisualJob_Ctor, 0x36A8210, "40 55 53 56 57 41 54 41 55 41 56 41 57 48 8B EC")`
   - `CODE(VisualResource_Build, 0x378FDD0, "48 8B C4 48 89 50 10 55 56 41 57 48 8D A8 78 FD")`
   - `CODE(NpcTints, 0x41E6850, "48 8B 82 90 06 00 00 48 85 C0 74 2F 4C 8B 40 20")`
   - `VTABLE(VisualJob_Vtable, 0x6195470)`; trace-only: `0x1437CC170` (`40 53 48 83 EC 20 48 8B D9 E8`),
     thunks `0x14381FF50` / `0x143736920` / `0x1436F98B0` / `0x14370A0B0` (E9 + rel32, mask the rel32).
2. **`human_look.cpp`: `RequestInPlaceLook(agent GUID, parts)`** queues the parts and updates the GUID →
   look table (so later builds agree).
3. **Pre-hook `ClientAgent_UpdateVisual`** (runs per agent on a worker): for a queued agent with
   `+0xA80 == 0`, `+0xCEA == 0`, `+0x368 != 0`, `+0xD84 == 0`: `WriteLookList(agent+0xAE8, parts)` (the
   existing in-place rewrite; list never grown, as today), then `agent+0xD84 = 1`; call the original. The
   job is created and its snapshot taken right after, on the same thread. Optional rig change:
   `SetRig(agent, &rig, 1)` there instead of the plain write.
4. **Tints (gap 1)**: post-hook `VisualJob_Ctor`: if `agent` is a human we drive, record `job+0x70`
   (dresser copy) → agent. Pre-hook `VisualResource_Build(&res, &ok, desc)`: if `*(desc+0x10)` is a
   recorded dresser and `desc+0xC0 == 0`: `desc+0xC0 = NpcTints(desc+0x30, agent)` (what `BuildVisual`
   does), then forget the entry. Do it only if check 5.4 shows a colour loss.
5. **Gap 2**, if check 5.4 shows wrong skin/material colours: in the ctor post-hook set `job+0x99 = 1`
   (skips Execute's colour rebuild; the dresser branch has already run, nothing else reads `+0x99`).
6. **Completion**: our per-frame code sees `agent+0x9D0` change and `+0xA80` back to 0: trace
   `human look: swapped in place (<ms>)`; if `+0xA80` stays in state 3/4 with `+0xCEA == 0` for > 2 s, release
   it in the pre-hook (`RefCounted_Release`, set 0) and fall back to the respawn.
7. **Cache (gap 3)**: after the swap, store the new visual for the GUID (`0x143671EE0(owner, guid,
   &agent+0x9D0)`, owner as in `BuildVisual`) or keep re-streams on a new GUID (today's respawn) — pick
   after check 5.6.
8. Check + test phase (`core/checks.h`, `MUST_PASS`): after an in-place change, the replica's part list
   equals the request, `+0x9D0` changed, `InstanceOf` unchanged, no respawn happened.

## 6. Live checks for the main session (read first, then one write each)

1. **Na'vi re-dress (read only)**: `loop 60 50 p [local+0xA80]` with `ri local+0xD84`, `rb local+0xCEA`,
   `rq local+0x9D0`, `rq [local+0x9E0]+0x08` while changing the top in the inventory. Expect: `+0xD84` 1
   for a frame, `[local+0xA80]` set with `[[local+0xA80]] == base+0x6195470`, `rb [local+0xA80]+0x9B` = 1,
   `rb [local+0xA80]+0x20` 1 → 2 → 3, `+0xCEA` 1 then 0, `+0x9D0` and `[local+0x9E0]+0x08` new, `+0xA80`
   back to 0; `InstanceOf(local)` unchanged.
2. **Human prerequisites (read only)** on the played human's client agent `H`: `rb H+0x368` (1),
   `ri H+0x514` (1), `rq H+0x1F8` (0), `rq H+0xD8` (≠0), `rq [[[H+0xD8]+0xD0]+0x18]+0x08` (≠0),
   `rq [H+0x28]+0x28` (== H), `ri H+0x200`, `ri [H+0xA88]+0x5E8` (same small value), `rq H+0x278`,
   `rq H+0xA80` (0), `rb H+0xCEA` (0), `ri H+0xD84` (0).
3. **Same-look rebuild** (no list change): `wi H+0xD84 1` (benign race: one int read by the update).
   Watch as in 1 on `H`; expect a swap within a few frames, the retarget keeps running (no "animation
   instances replaced" trace), no crash for 30 s.
4. **Colours**: screenshot before/after 3; same skin, same cloth colours? Differences → steps 5.4 / 5.5.
5. **Look change**: `look set H <parts>` then `wi H+0xD84 1` (test only: the hook of step 5.3 makes it
   race-free). Measure write → `+0x9D0` change; expect a few hundred ms for a look already worn this
   session, more for new meshes (pop-in after the swap) **[inferred]**.
6. **Cache**: after 5, move away until the human streams out and back (or `human off/on` with the same
   GUID if possible): old or new look?
7. Mode 2 (`wi H+0xD84 2`) only after 3–5 pass: the animation variables are reset and new animation
   instances made; the retarget must re-set itself.

## 7. Addresses (build 6afc9cd7)

| what | new | old |
|---|---|---|
| client agent update, vtable `+0x150` (job ctor + submit) | `0x1437C7960` | `0x1437C7980` |
| client agent post-update, vtable `+0x130` (calls Finish on `+0xCEA`) | `0x1437CC170` | `0x1437CC190` |
| per-agent jobs calling `+0x150` / `+0x130` | `0x1439123C0` / `0x143916E70` | |
| `VisualJob` ctor `(job, agent, keepAnim)` / vtable | `0x1436A8210` / `0x146195470` | `0x1436A8230` / same |
| Execute (vtable `+0x58`): thunk / body | `0x1436F98B0` / `0x150E819E0` | `0x1436F98D0` |
| Rebuild: thunk / body | `0x14370A0B0` / `0x150EA2C10` | `0x14370A0D0` / `0x1512BF130` |
| Apply (vtable `+0x60`): thunk / body | `0x143736920` / `0x150FC2590` | `0x143736940` |
| FinishVisualSwap: thunk / body | `0x14381FF50` / `0x15118DC80` | `0x14381FF70` |
| ActivatePending(render holder): thunk / body | `0x143818B20` / `0x151166180` | |
| graph instance setup / six-ref getter `(inst, i)` | `0x143707800` / `0x142D5E760` | `0x143707820` / |
| anim state copy `(new, old)` | `0x1417E3380` | `0x1417E3360` |
| `SetRig(agent, &rig, request)` / `SetCharacterType(agent, &type)` | `0x143804CD0` / `0x143819ED0` | `0x143804CF0` / `0x143819EF0` |
| dresser copy ctor / type entry `(db, isMale, &type)` | `0x1436A7ED0` / `0x142A6E260` (→ `0x14F142360`) | `0x1436A7EF0` / `0x142A6E240` |
| NPC tints `(colours, agent)` | `0x1441E6850` | |
| loader: submit `(handle, job, prio)` / cancel / "Level Loader" handle getter | `0x1432EEA40` / `0x1432A6190` / `0x1432C6500` | `0x1432EEA20` / `0x1432A6170` / |
| loader: worker / completion pump / 5 ms pump | `0x1432DB970` / `0x143309910` / `0x1433208B0` | |
| data: manager / "Default Loader" / "Level Loader" handles | `0x149A83270` / `0x149A83278` / `0x149A83288` | same |
| data: six-ref component type / visual vtable / client agent vtable | `0x148DB6830` / `0x146195458` / `0x146193A80` | same |
