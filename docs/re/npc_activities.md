# NPC activities: making a spawned NPC sit, work, idle or play a CAP script in a loop (static analysis)

Same build as `spawn.md` / `world_control.md` / `actions.md` (image base `0x140000000`). Analysed on
`_external/re/afop_dump.exe` with capstone (no Ghidra). Names are ours. **Nothing here has been run
in game.** Tags: **[code]** = read in the disassembly, **[inferred]** = deduced, check in game.
All of it is **server realm** (realm byte 3, the `WorldOwner::Tick` thread, console lines starting
with `s `) unless a row says otherwise.

Patterns come from `tools/re/sigmaker.py` on the dump. *(rel)* = the pattern ends in raw call/RIP
displacement bytes, *(fragile)* = contains a raw RIP displacement; re-check both on `afop.exe`.

---

## 0. The big picture (read first)

The game has four layers that make an NPC "do something", from the most direct to the most
data-driven. All four exist for spawned NPCs because a spawned NPC is a normal spawn record + agent.

| Layer | What it is | Loops by itself? | Needs |
|---|---|---|---|
| **A. Order on the virtual agent** | The quest/script system gives a *virtual agent* an **order**: `PlayCAP`, `SetAnimationState`, `DoNothing`, `HoldPosition`, `Guard`, move orders… An order replaces the behaviour tree until it ends or is cleared. **The virtual agent is the spawn record** (0x238 B, `spawn.md` §3c). | PlayCAP: yes, until cleared (no timeout by default). SetAnimationState: as long as the animation state lasts [inferred]. | Record pointer, an order object, `SetOrder` |
| **B. Action on the agent** | `ActionCtl` actions (`actions.md`): a kind-1 `MoveRequest` with the hash of an **animation state name** = "play this state". | Depends on the state in the NPC anim graph [inferred] | Agent, state name |
| **C. Activity schedule / static activities** | Data-driven ambient life: each NPC behaviour module has an **activity schedule** (`myActivities`, time frames…) that the behaviour tree runs; static activities are bound to props (`AssignStaticActivity`). | Yes, the schedule repeats [inferred] | BT with the activity branch (default order), schedule name / prop |
| **D. Motion pattern** | Per-NPC idle/locomotion style (`RShared_NPCMotionPatternGroup`), set on the movement component. | Yes (it is the idle) | Motion pattern handle from the NPC config profile |

What an activity *is* in data: the dynamic-activity definitions in `NPCActivityConstantData`
(`R+0x710`, §3) carry **`myAnimationStateName`** (anim state, for B / `SetAnimationState` order),
**`myCAPScript`** (CAP script path, for `PlayCAP`) and **`myMovePatternGroup`** (motion pattern, D).
So enumerating that database gives the names the game itself uses for "sit / work / drink" style
activities, and each name can be played through A/B.

**Recommended for the world editor:** layer A.
- Simple and robust: a **`SetAnimationState` order** (state name + optional motion-pattern group)
  on the record (§1.3). One call, the game ticks it, clearing it gives the NPC back to its BT.
- Full fidelity (props, sitting on a log, sequences with breakouts): a **`PlayCAP` order** on a CAP
  script entity spawned at the chosen transform (§2).
- Start our NPCs with spawn **`reqType = 2`** (`SpawnNPC` arg 11, `spawn.md` §3a) = the **DoNothing**
  order, so the BT does not walk them away between orders (§1.5).

---

## 1. Orders on the virtual agent (= spawn record)

### 1a. Evidence that the "virtual agent" is the spawn record [code]

- Every order keeps the VA at `order+0x08`; the order code reads `VA+0x08` (agent `EntityHandle*`,
  `+0x28` = agent), `VA+0x104` (record state, ≠0 when the agent exists), `VA+0x60` (current order),
  `VA+0x80` (world: `*(world+0x328)` = spawn manager), `VA+0xB8` (`NPCConfig*`), `VA+0x10` (own
  handle, GUID at `+0x18`) — the record layout of `spawn.md` §3c.
- The record ctor `0x14117C2E0` creates the **initial order** from request `+0x48` (`reqType`):

| `reqType` | Order created | Size / vtable |
|---|---|---|
| 0 | none → default order (`0x1411B3F90`, BT driven) | — |
| 1 | none (sets `record+0x110 = 0`) → default | — |
| **2** | **DoNothing** (same vtable as `Script:VADoNothingOrderNode`'s builder `0x1411C5CD0`) | 0x38 B, `0x1459E1D40` |
| 3 | ? | 0x30 B, `0x145ABA390` |
| 4 | ? | 0x30 B, `0x145ABA410` |
| 5 | ? (reads `npc+0x58`→`+0x160`, record `+0xF8` faction) | 0x118 B, `0x145ABA138` |
| 6 | ? | 0x148 B, ctor `0x14117CFF0` |

So: **record pointer = order target.** From an agent: `rec = *(*(agent+0xAC0)+0x28)` (`spawn.md`).

### 1b. Functions

| Function | VA | Pattern | Conf. |
|---|---|---|---|
| **`VA::SetOrder(rec, u32* outStatus, Order** pOrder, const int* reason, bool allowPromote, bool force)`** | `0x14126A310` | `40 53 56 57 41 56 48 83 EC 28 49` | High [code] |
| `VA::MakeDefaultOrder(rec, Order** out)` (BT-driven default; null if `rec+0x1D9`) | `0x1411B3F90` | `40 53 56 57 48 83 EC 20 80 B9 D9` | High [code] |
| Generic order-node issue `(node, u32* out, ctx, nodeState)` | `0x141275250` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 41 56 41 57 48 83 EC 60 4C 8B F9 4D` | High [code] |
| Generic order-node Execute (shared by all `VA*OrderNode`) | `0x1411F5BA0` | — | High [code] |
| `Script:VAClearOrderNode` Execute | `0x1411F4320` | `40 53 56 57 41 54 41 56 41 57 48 83 EC 38 48` | High [code] |
| `SetAnimationStateOrder` builder (node vfunc `+0x288`) | `0x1411CAF70` | `48 89 5C 24 18 55 56 57 48 83 EC 60 B9` | High [code] |
| `SetAnimationStateOrder::Update` (order vtable slot 10) | `0x141238920` | `48 89 5C 24 10 48 89 74 24 18 57 B8 70 25 00 00 E8 6B` *(rel)* | High [code] |
| `PlayCAPOrder` builder (node vfunc `+0x288`) | `0x1411C8580` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 83 EC 20 48 8B FA 49 8B C9` | High [code] |
| `PlayCAPOrder::Start` (slot 9) / `Update` (10) / `Stop` (11) / `Timeout` (8) | `0x141233320` / `0x1412387C0` / `0x1412352E0` / `0x14126FB10` | — | High [code] |

Script nodes (descriptor → node vtable; Execute is the shared `0x1411F5BA0`, the per-order part is
the node vfunc `+0x288` "build order") [code]:

| Node | Descriptor | Node vtable | Builder (`+0x288`) | Order vtable |
|---|---|---|---|---|
| `Script:VAPlayCAPOrderNode` | `0x149875560` | `0x145ACA120` | `0x1411C8580` | `0x145ABAB58` (0x58 B) |
| `Script:SetAnimationStateOrderNode` | `0x149876150` | `0x145ACDEF8` | `0x1411CAF70` | `0x145ABABD8` (0x50 B) |
| `Script:VADoNothingOrderNode` | `0x149875680` | `0x145ACA9A8` | `0x1411C5CD0` | `0x1459E1D40` (0x38 B) |
| `Script:VAHoldingPositionOrderNode` | `0x149875800` | `0x145ACB290` | `0x1411C6800` | `0x145ABA490` (0x30 B) |
| `Script:VAQuestMovePlayCAPNode` (move there, then play CAP) | `0x1498760F0` | `0x145ACD730` | — | — |
| `Script:VAClearOrderNode` | `0x1498755C0` | `0x145ACB588` | Execute `0x1411F4320` | — |

Other order nodes seen (not followed): `VAGuardOrderNode`, `VATurnOrderNode`, `VAMoveOrderNode`,
`VANavigatingMoveOrderNode`, `VAEscortOrderNode`, `VAAttackTargetsOrderNode`, `VASoftInterruptOrderNode`,
`VAUnlockLoopOrderNode`, `VACloverFlyLoopOrderNode` (strings `0x145ACF400…0x145ACFF00`).

### 1c. `SetOrder` semantics [code]

```cpp
// 0x14126A310. Returns outStatus. Takes ownership of *pOrder (sets it to 0).
u32* SetOrder(Record* rec, u32* outStatus, Order** pOrder, const int* reason,
              bool allowPromote /*stack +0x28*/, bool force /*stack +0x30*/);
```
1. Same order already set → returns its status.
2. Current order `rec+0x60`: if `vfunc+0x20` (uninterruptible) and `!force` → status 0, nothing
   changes. Else the old order gets `+0x20 = *reason` and `vfunc+0x58` (Stop), then is deleted
   (`vfunc+0x00(order, 1)`).
3. `*pOrder == nullptr` → `MakeDefaultOrder` (the BT default). **This is "clear".**
4. `rec+0x60 = new`; if `allowPromote` and `vfunc+0x18()` ≥ const `0x1457C41B8` →
   `0x140F626D0(smgr, rec)` (very likely "make sure the agent is spawned") [inferred].
5. `vfunc+0x48` (Start) → status at `order+0x20`. Status ≠ 0 → the order is deleted at once and
   `rec+0x60 = 0`. If the "controls agent" flag (`vfunc+0x28`) changed, it calls
   `0x140C24A90(*(npc+0x2848))` (BT on/off) [inferred].

Order base layout [code]: `+0x00` vtable, `+0x08` record, `+0x10` 0, `+0x18` deadline (ms timestamp,
`0x7FFFFFFFFFFFFFFF` = none; the node sets `now + pin1 * 1000`), `+0x20` status (0 = running), `+0x24`
int (node pin 2, default 1), `+0x28` byte.

The issuing node first clears a running order with `SetOrder(rec, &st, &null, &5, 1, 0)`, then sets
the new one with `SetOrder(rec, &st, &order, &5, 1, 0)`. `VAClearOrderNode` uses
`SetOrder(rec, &st, &null, &reason /*1 or 6*/, 1, 0)` for each VA whose order is interruptible.

### 1d. `SetAnimationState` order (0x50 B) [code]

Builder `0x1411CAF70(node, Order** out, rec, ctx)`:

| Off | Value |
|---|---|
| `+0x00` | vtable `0x145ABABD8` |
| `+0x08` | record |
| `+0x18` | `0x7FFFFFFFFFFFFFFF` |
| `+0x24` | 1 |
| `+0x30` | motion-pattern handle (refcounted). Default `*(0x14981EC00)`; with a motion-pattern-group pin: `0x141D3EEF0(*(cfg+0x1F0), &out, &group)` with `cfg = *(rec+0xB8)` |
| `+0x38` | running action (filled by Update) |
| `+0x40` | engine string (16 B) = **animation state name** (node pin 3) |

`Update` (`0x141238920`), first call with an agent present:
```cpp
agent = *(*(rec+0x08)+0x28); npc = *(agent+0x690);
if (mp && mp->+0x28) SetMotionPatternOverride(*(npc+0x27F8), &mp);   // 0x14133A6C0, §4
MoveRequest req; MoveRequest_ctor(&req, 1);                         // 0x1408A8490, kind 1 = anim
HashName(&req.hash /*+0x04*/, stateName);                            // 0x143301640
order->action = ActionCtl_PushAnimRequest(*(npc+0x2890), &req, 0, 0); // 0x1409C1FD0 (actions.md §2.3)
MoveRequest_dtor(&req);                                              // 0x1408C1490
```
Next calls map the action state `+0x24`: 0 → status 1, 1 → status 2, else 0 (running). `Stop`
(`0x1412353F0`) calls the action's `vfunc+0x18` (cancel) when its state > 1 and releases it.
So the order lives exactly as long as the anim action; a looping graph state keeps it alive
[inferred], a one-shot state ends it and the record falls back to the default order.

### 1e. `PlayCAP` order (0x58 B) [code]

Builder `0x1411C8580`: needs node pin 3 = CAP script entity handle (`h+0x28 != 0`) and pin 4 = an
**enter node** (non-null). Layout: `+0x00` vtable `0x145ABAB58`, `+0x08` record, `+0x18` and `+0x48`
`INT64_MAX`, `+0x24` 1, `+0x30` CAP entity `EntityHandle*` (refcounted), `+0x38` enter node,
`+0x40` 2, `+0x50` 1.

- `Start` (`0x141233320`): `cap = *(order+0x30)+0x28`; `ch = *(enter+0x1E0)` (channel index);
  checks the channel with `0x141433F30(cap, &ch, recGuid)`; if the agent is not already in that
  channel, enters with **`CAP::Enter(cap, enter, &req{handle = rec+0x10, kind 3})`**
  (`0x14143A110`, §2b); on failure releases with `0x1413AAD60`. On success it also calls
  `0x141339130(*(npc+0x27F8), cap, &ch, 1)` (movement component follows the CAP) and moves the
  deadline `+0x18 → +0x48`.
- `Update` (`0x1412387C0`): only ends when the deadline `+0x48` passes (INT64_MAX = never) or when
  the CAP channel stops; **so a PlayCAP order loops until cleared** [code + inferred: the CAP
  sequence itself loops, see §2c].
- `Stop` (`0x1412352E0`): `0x141337DC0(moveComp, 0)` then `CAP::RequestChannelExit(cap, &ch, &mode)`
  (`0x141436EE0`, mode 1) / `0x141404010` (mode 2).

### 1f. Stop / loop control

- **Stop:** `SetOrder(rec, &st, &nullOrder, &6, 1, 0)` (what `VAClearOrderNode` does) → default BT
  order; or set a DoNothing order to freeze the NPC.
- **Loop:** PlayCAP never ends on its own. For SetAnimationState, poll `rec+0x60` (0 or a different
  vtable = ended) on the server tick and re-issue [inferred].
- The DoNothing order (`reqType = 2` at spawn) is the neutral state between activities.

---

## 2. CAP scripts ("Character Action Performance" sequences)

CAP scripts are the game's sit/work/talk/vendor sequences: graphs of `CAPScript:Enter`,
`Sequence State`, `SequenceLooper`, `Idle and Breakout Selector`, `Exit` nodes with channels (one
per participant). Asset type `ASSETTYPE_CAPSCRIPT`, folder `mcapscript`, type id stored at
`*(u32*)0x14987D528` (registered at `0x141E12FA6`) [code]. Server instance class
`BServer_CAPScriptInstance`, client `BClient_CAPScriptInstance` (replicated) [strings].

### 2a. Catalogue of all CAP scripts: `CAPScriptConstantData` = `*(R+0x6C8)` [code]

`R = *(realm==3 ? 0x1498ADBC0 : 0x1498ADBB8)` is the shared-data object (0x780 B, ctor `0x1408AD8A0`,
vtable `0x1458E1240`) owned by `WorldOwner+0x38`; its loader `0x14091F3E0` fills it
(`my…ConstantData->LoadThreaded()` strings). Offsets in `R`:

| Off | Object | Evidence |
|---|---|---|
| `+0x58` | prop DB | `world_control.md` §2c |
| `+0x98` | NPC config DB | `spawn.md` §2 |
| **`+0x6C8`** | **CAPScriptConstantData** (0x70 B, ctor `0x141379BA0`, vtable `0x145B0BA18`) | ctor store `0x1408AE962`, lambda `0x1408A2E90` |
| **`+0x710`** | **NPCActivityConstantData** (0x28 B, vtable `0x1458EA038`) | store `0x1408AF25C`, lambda `0x1408A3590` |
| `+0x718` | NPCBehaviorModuleConstantData (0x18 B, vtable `0x1458EA058`) | store `0x1408AF289` |

CAPScriptConstantData load (`0x141408B50`): enumerates **every asset of the CAP script type** through
the asset catalogue `0x142ED1C00(0x149840D50, &typeId, 1, &paths)` (paths are 0x104-byte strings),
loads them (`0x14134CE70`) and stores:

| Off | Meaning |
|---|---|
| `C+0x30` | `CAPScript**` array, `C+0x38` u32 count — **all CAP scripts** |
| `C+0x10` | hash map UID → entry `{u64 uid[2]; CAPScript*}` (0x18 B) |
| `C+0x20` | hash map u32 key → entry `{u32 key; CAPScript*}` (0x10 B) |
| element `+0x00` | u64[2] UID; `+0x10` u32 key (probably the path hash) |

Where the element keeps its name/path is **not known** (open question). Dump `C+0x30` elements on the
server and look for a string pointer near the start.

### 2b. Functions

| Function | VA | Pattern | Conf. |
|---|---|---|---|
| **`SpawnCAPScriptEntity(u32* outEntityId, World* w, CAPScriptRef* asset, const SpawnCAPParams* p)`** | `0x141554C20` | `48 89 5C 24 18 55 56 57 41 54 41 55 48 8D AC 24 10` | High (what), medium (asset arg type) [code] |
| `World::GetEntityHandle(world, const u32* id)` → `EntityHandle*` | `0x1414E0340` | `48 89 5C 24 08 57 48 81 EC 80 00 00 00 48 8D 44 24 38 C7 44 24 2C` | High [code] |
| `World::DespawnEntity(world, const u32* id)` (used by the node on stop) | `0x1414C5220` | `8B 05 62 61 93 07 4C 8B` *(fragile)* | High [code] |
| **`CAP::Enter(CAPEntity* cap, EnterNode* enter, const EnterRequest* who)`** → bool | `0x14143A110` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 81 EC 80 01` | High [code] |
| `CAP::FindFreeEnterNode(cap, const EnterRequest* who)` → `EnterNode*` | `0x1414E01F0` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 83 EC 30 48 8B FA 48 8B D9 48` | High [code] |
| `CAP::EnterNodes(cap)` → `{EnterNode** p; u32 n}` (= `*(*(cap+0x78)+0x48)+0x50`) | `0x1413F90B0` | — | High [code] |
| **`CAP::RequestChannelExit(cap, const u32* channel, const int* mode /*1*/)`** | `0x141436EE0` | `48 89 5C 24 10 48 89 74 24 18 57 48 83 EC 30 48 8B 81 B0` | High [code] |
| `CAP::GetChannelOf(cap, u32* out, const EnterRequest* who)` | `0x1413EB9D0` | — | High [code] |
| `EnterRequest` from a script pin (`(out, ctx, pin)`) | `0x14143A550` | `48 89 5C 24 18 57 48 83 EC 30 41 8B C0` | High [code] |
| `CAPScript:SpawnCAPScript` Execute | `0x1413E3BB0` | `4C 8B DC 49 89 4B 08 55 53 57 41 55 41` | High [code] |
| `CAPScript:EnterCAPScript` Execute (aliases `EnterEntityCAPScript`, `EnterAgentCAPScript2`…) | `0x1413DEF00` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 83 EC 50 48 8B FA 48` | High [code] |
| `CAPScript:ExitCAPScript` Execute | `0x1413DF7C0` | — | High [code] |
| `CAPScript:GetCAPScriptThatEntityIsBoundTo` Execute (walks the world's CAP list) | `0x1413E0270` | — | High [code] |

Node descriptors (descriptor vtable → node vtable): SpawnCAPScript `0x149884810` (`0x145B54518` →
`0x145B54288`), EnterCAPScript `0x149884870` (`0x145B54808` → `0x145B54578`), ExitCAPScript
`0x1498848D0` (`0x145B54AF8` → `0x145B54868`), AssignStaticActivity `0x1498847B0` (`0x145B53EF0` →
`0x145B53C60`) [code].

**`EnterRequest`** (0x30 B) [code]: `+0x00` refcounted `EntityHandle*`, `+0x18` type info, `+0x20`
kind: 0 none (`0x14137DD80`), 1 (`0x14137DCE0`, compared with global `0x14981EA78` = local player?),
2 (`0x14137DD30`), **3 = virtual agent / record handle** (type info `0x148DCB040`, init `0x140A057D0`).
For our NPC: `{ h = *(rec+0x10) (lock inc [h+8]), …, +0x18 = 0x148DCB040, +0x20 = 3 }`.

**`SpawnCAPParams`** (as the node builds it at `rsp+0x60`) [code; minimal-use inferred]: `+0x00`
float4x4 transform (rows; position in row 3), `+0x40` vector (ptr, `+0x48` count, `+0x4C` cap) of
pre-bound entities from pin 2, `+0x50` vector from pin 3 (0x18-byte elements), `+0x60` vector of
0x20-byte functors from pin 4. For a bare spawn: transform + all vectors zero (0x70 B).

`World*` = the server world (`SW`, `spawn.md` §1: `*(rs+0x10)`): the function calls `*(w+0x178)`
(registry) and `*(w+0x400)` [code]. The asset argument is the CAP-script **resource reference**
the node gets from pin 0 (`r14 = *pinData`, requires `r14+0x18 != 0`); whether the
`CAPScriptConstantData` elements (§2a) can be passed directly is **not verified** (open question).
CAP list of a world: `mgr = *(SW+0x90)`, `mgr+0x18` = `CAPEntity**`, `mgr+0x20` u32 count
[code via `0x141060160`, world from the node context type `0x148DBCDE8`]. A CAP entity: `+0xB0`
→ instance, `+0x78` → template (enter nodes at `*(+0x48)+0x50`), enter node `+0x1E0` = channel,
`+0x1D8` = channel mask, `+0x1B0` = compatibility filter [code].

### 2c. Loop and stop [code + inferred]

The CAP graph decides: `CAPScript/Idle and Breakout Selector`, `SequenceLooper`, `Execute With
Duration` nodes exist; ambient-life CAPs loop idles until an exit is requested. `PlayCAP` order
never times out (deadline INT64_MAX) [code]. Stop with `RequestChannelExit(cap, &ch, &1)` or by
clearing the order (its `Stop` does exactly that) [code]; despawn a CAP we spawned with
`World::DespawnEntity(SW, &id)` after the agent has left [inferred].

---

## 3. Activity data: `NPCActivityConstantData` = `*(R+0x710)` (enumeration) [code]

Two string-keyed hash maps (keys are **inline C strings**, entries 0x110 B: `char name[0x108]` at
`+0x00`, value pointer at `+0x108`; lookup `0x1412F6560`):

| Map | entries / count / cap | Lookup | Value |
|---|---|---|---|
| **Schedules** | `A+0x08` / `A+0x10` / `A+0x14` | `0x1412F5560(A, const String* name)` → `*(*V)+0x10` | `V` = vector of schedules |
| **Activity sets** | `A+0x18` / `A+0x20` / `A+0x24` | `0x1412F5F80(A, const String* name)` → `*(*V)+0x10` | `V` = vector of `{…; Vector<ActivityDef> @+0x10}` |

```cpp
A = *(void**)(R + 0x710);
for (u32 i = 0; i < *(u32*)(A+0x20); ++i) {
    char* e = *(char**)(A+0x18) + i*0x110;        // name = e (inline string)
    void* V = *(void**)(e+0x108); if (!V || !*(u32*)((char*)V+8)) continue;
    char* Y = *(char**)V;                           // first element
    char* defs = *(char**)(Y+0x10); u32 n = *(u32*)(Y+0x18);   // ActivityDef[n], 0xD0 B each
}
```

**`ActivityDef`** (dynamic activity, 0xD0 B; deserializer `0x140B6DDA0`, base `0x140B6C8D0`) [code]:

| Off | Field |
|---|---|
| `+0x38` | u8 `myShouldPlayAnimationState` |
| **`+0x40`** | **String `myAnimationStateName`** |
| **`+0x50`** | **String `myCAPScript`** (asset path) |
| `+0x6C` / `+0x70` | float `myOverrideCAPRadius` / u8 set |
| **`+0x78`** | EnumValue `myMovePatternGroup` (`RShared_NPCMotionPatternGroup`) |
| `+0x90` | u8 `myShouldOverrideClaimRadiusByCAPRadius` |
| `+0x94` / `+0x98` | float `myMinDuration` / `myMaxDuration` |
| `+0x9C` | u8 `myShouldFailIfClampedTooClose` |
| `+0xA0` / `+0xA4` | float `myMin/MaxDistanceToAgent` |
| `+0xA8` | vector `myPreConditions` (0x18-byte refs) |
| `+0xC8` / `+0xCC` | int `myPosSpawnType` / float `myFacingAngle` |
| base | `myCooldown`, `myProbability`, `myPriority` (offsets not read) |

String = 16-byte engine string: if `byte [s+0x0F] != 0` the first qword is a `char*`, else the
characters are inline [code: same test everywhere]. The 0xD0 size match with the map elements
(`0x14154DCA0` strides 0xD0) is how the sets were tied to this struct [inferred].

Static-activity definitions (deserializer `0x140B6E470`): `+0x08` float `myDuration`, `+0x50`
String `myCAPScript`, `+0x78` `myMovePatternGroup`, `+0xD0` int `myActivitySpawnType`,
`myObjectDescriptors` [code]. Schedules: `myActivities`, `isDefaultActivitySchedule`,
`myTimeFrames` (`myHourStart`/`myHourStop`), conditions (time of day, weather, rain) [strings].

**Enumeration recipe for the editor:** walk the activity sets, list each `ActivityDef` with
`myAnimationStateName` (non-empty → playable with the `SetAnimationState` order / anim push) and
`myCAPScript` (non-empty → `PlayCAP`), plus the motion-pattern group. Group by set name.

---

## 4. Other knobs

### 4a. Activity schedule and static activities (BT-driven ambient life)

`mgr = *(agent+0xC30)` (behaviour-module manager, `spawn.md` §5); `sched = mgr+0xB0`; static list
`mgr+0x58` [code].

| Function | VA | Pattern | Conf. |
|---|---|---|---|
| **`Schedule::Change(mgr+0xB0, const String* scheduleName)`** (looks up `A+0x08`, replaces `sched+0x80`, key at `+0x88`) | `0x141267C70` | `48 89 5C 24 10 48 89 6C 24 18 48 89 74 24 20 57 48 83 EC 20 65 48 8B 04 25 58 00 00 00 48 8B F2` | High [code] |
| `Schedule::SetDefault(mgr+0xB0)` (name from `*(agent+0x540)+0x320`) | `0x141269580` | — | High [code] |
| `StaticActivities::Load(mgr+0x58, const String* setName, bool)` (from `A+0x18`, builds 0x70-byte slots: transform, def, target) | `0x14154DCA0` | — | High [code] |
| `ApplyBehaviorModuleActivities(mgr, const String* name)` (by `R+0x718` entry type: static set or schedule) | `0x140A8CFF0` | — | Medium [code] |
| **`Schedule::AssignStaticActivity(mgr+0xB0, const u32* propEntityId, bool, bool)`** (`CAPScript:AssignStaticActivity`; needs `sched+0x80 != 0`; sets pending `+0x159 = 1`) | `0x1411A42D0` | `48 89 5C 24 18 55 56 41 56 48 83 EC 20 48 83 B9 80` | High [code] |
| `CAPScript:AssignStaticActivity` Execute (inputs: prop entity id, agent, 2 bools) | `0x1413DDFE0` | `48 89 5C 24 20 56 48 83 EC 50 66` | High [code] |
| BT `HasPendingStaticActivity` = `byte [mgr+0x209]`; `StaticActivityPrepare` → `0x141241400(sched, out)`; `GetStaticActivity` → `0x141209800(sched)` (record: `+0x78` motion group, `+0xA0` u8, `+0x14` int) | `0x140AF7B20` / `0x140AF7BB0` / `0x140AF7780` | — | High [code] |

These only act through the NPC's behaviour tree (default order), so they need an NPC config whose
BT has the "AI Activities" branch (villagers). The BT nodes for `Change/SetDefaultActivitySchedule`
have an empty Execute in this build (`0x143014320`) — the C++ helpers above are the real entry
points [code].

### 4b. Motion pattern (idle / locomotion style)

| Function | VA | Pattern | Conf. |
|---|---|---|---|
| **`MoveComp::SetMotionPatternOverride(moveComp, MPHandle* const* mp)`** (`moveComp+0x520 = mp` if `mp->+0x28`, else back to the default `+0x510`) | `0x14133A6C0` | `48 8B 02 4C 8B C1 48 85` | High [code] |
| `MotionPatternProfile::Get(profile, MPHandle** out, EnumValue* group)` (`profile+0x20` array of 0x18 B, handle at `+0x10`; invalid group → `*(0x14981EC00)`) | `0x141D3EEF0` | — | High [code] |

`moveComp = *(npc+0x27F8)` (= `*(agent+0x388)`, `locomotion.md`), profile = `*(cfg+0x1F0)`. Group
values are a data enum (`RShared_NPCMotionPatternGroup`, enum def `0x14981F890` via `0x140943B70`;
name → index with `EnumValue::SetByName` `0x1431C5280`, `world_control.md` §1b). Script nodes:
`Script:ChangeAIInteractionMotionPattern`, `BT:SetMotionPatternGroup`.

### 4c. Plain anim push (no order) — `actions.md` §2.3

`ActionCtl::PushAnimRequest(act, MoveRequest* req, bool, bool)` `0x1409C1FD0` with a kind-1
`MoveRequest` (`0x1408A8490(req, 1)`, hash at `req+4` by `HashName` `0x143301640`, dtor
`0x1408C1490`; the request is < 0x2550 B, allocate 0x2600). `act = *(npc+0x2890)`. Our puppet's
MoveTo lock (`+0x37`) blocks it; a world-editor NPC has no lock.

---

## 5. Thread / object summary

| Goal | Thread | Object | Call |
|---|---|---|---|
| Play anim state, managed | server | record | `SetOrder(rec, &st, &SetAnimStateOrder, &5, 1, 0)` |
| Play CAP script | server | record + CAP entity | `SpawnCAPScriptEntity` → `FindFreeEnterNode` → `SetOrder(…PlayCAPOrder…)` |
| Stop | server | record | `SetOrder(rec, &st, &null, &6, 1, 0)` |
| Freeze between activities | server | record | spawn with `reqType = 2` (DoNothing) |
| Ambient schedule | server | `*(agent+0xC30)+0xB0` | `Schedule::Change(…, &name)` |
| Idle style | server | `*(agent+0x388)` | `SetMotionPatternOverride` |
| List activities | server (data is realm-shared) | `*(R+0x710)` | walk §3 |

---

## First experiment (live console)

Server-thread lines start with `s `. `call` prints rax; copy printed addresses into `let`. Use any
server NPC agent `a` (a spawned test NPC, or `c0`). `ALLOC = 0x14007C270` (`operator new(size)`).

**Step 1 — list some activity names and their anim states (no side effects).**
```
s let R [0x1498ADBC0]
s let A [R+0x710]
s ri A+0x20                      # number of activity sets
s let E [A+0x18]
s r E 0x40                       # set 0 name (inline chars)
s let V [E+0x108]
s let Y [V]
s let D [Y+0x10]
s ri Y+0x18                      # defs in set 0
s rb D+0x4F                      # !=0 → name at [D+0x40] is a char*; 0 → inline at D+0x40
s r [D+0x40] 0x40                # (or: s r D+0x40 0x10) → myAnimationStateName of def 0
s r [D+0x50] 0x60                # myCAPScript path of def 0
```
Repeat with `E+0x110*i` and `D+0xD0*j` (or put the lines in `console/<name>.txt` and `run` it)
until a set looks like "sit"/"work"/"drink". Note one non-empty state name `NAME`.

**Step 2 — play that state through the order system.**
```
s let rec [[a+0xAC0]+0x28]
s rq rec+0x60                    # current order (note the vtable)
s call 0x14007C270 0x50          # → O  (order)
s call 0x14007C270 0x40          # → T  (scratch: [T]=order ptr, [T+8]=status, [T+0x10]=reason)
s let O <printed>
s let T <printed>
s wq O 0x145ABABD8               # vtable (rebased literal)
s wq O+8 rec
s wq O+0x10 0
s wq O+0x18 0x7FFFFFFFFFFFFFFF
s wq O+0x20 0x100000000          # status 0, +0x24 = 1
s wq O+0x28 0
s wq O+0x30 0                    # no motion pattern
s wq O+0x38 0
s w  O+0x40 <NAME as hex bytes, ≤ 14 chars, NUL-padded; byte O+0x4F stays 0 = inline>
s wq T O
s wi T+0x10 5
s call 0x14126A310 rec T+8 T T+0x10 1 0
s ri T+8                          # status: 0 = running
s rq rec+0x60                     # == O while it runs
```
Watch the NPC (and its replica on the client). Poll `rec+0x60` every second; when it changes the
state ended (re-issue = loop). If the name is longer than 14 chars, build the string with
`0x143290750(O+0x40)` then `0x143299560(O+0x40, charPtr)` instead of writing it inline.

**Step 3 — stop.**
```
s wq T 0
s wi T+0x10 6
s call 0x14126A310 rec T+8 T T+0x10 1 0     # back to the BT default order
```

**Fallback (no order):** `s call 0x14007C270 0x2600` → `Q`; `s call 0x1408A8490 Q 1`;
write `NAME` + NUL into `T+0x20`; `s call 0x143301640 Q+4 T+0x20`;
`s call 0x1409C1FD0 [[a+0x690]+0x2890] Q 0 0`; `s call 0x1408C1490 Q`.

**Then (CAP):** read `[R+0x6C8]+0x30` / `+0x38` (all CAP scripts) and `[[SW+0x90]+0x18]` / `+0x20`
(CAP entities alive in the world) to find the asset reference type `SpawnCAPScriptEntity` wants
(compare with what a quest passes: hook `0x141554C20` once and log `r8` and `*(r8)`).

---

## Open questions

1. Which `ActivityDef` names map to sit / drink / work for Na'vi — data only; enumerate (§3).
2. Whether a state from `myAnimationStateName` loops while played through `SetAnimationState` (graph
   data); if not, re-issue on `rec+0x60` change or use the CAP path.
3. The exact asset argument of `SpawnCAPScriptEntity` (`0x141554C20`, `r8`): resource handle vs the
   `CAPScriptConstantData` element; and how to get from a `myCAPScript` path string to it (a
   lookup in `C+0x20` keyed by a path hash is likely; hash function not identified).
4. Where a CAP script element / CAP entity keeps its name (for a readable catalogue).
5. Names of the initial orders for `reqType` 3–6 and what `0x140F626D0` (promote) and
   `0x140C24A90` (BT toggle) do exactly.
6. Whether order ticking (`vfunc+0x50`) needs the record to be "active" (near a player / not
   virtualized) — test with the NPC in view first.
7. `GetStaticActivity` record layout beyond `+0x14/+0x78/+0xA0`, and which props carry static
   activities (`blue:AICAPScriptInteraction`) for an editor that also places furniture.
