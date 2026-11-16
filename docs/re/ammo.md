# Ammo: where it lives, why `AddItem` refuses it, how to give it (static analysis)

Same build and conventions as `item_catalog.md` / `weapons.md` / `gear_assembly.md` (`afop.exe`, image
base `0x140000000`). **[code]** = read in decompiled/disassembled code, **[inferred]** = deduced.
Nothing here was run in game. Every pattern in §6 has exactly one hit in the executable sections of
**both** `afop.exe` and `afop_dump.exe`, at the same VA.

Pointers (server thread, `A` = the player's server agent):

```
inv   = *(A + 0x210)   inventory
ammo  = *(A + 0x248)   ammo component      (vtable 0x1459E22B8, = playerComp + 0x10520, ctor 0x140DB7B30)
W     = *(A + 0x250)   weapon component    (vtable 0x1459E0B88, weapons.md)
store = *(A + 0x738)   currency store / "wallet" (vtable 0x14597B870, = playerComp + 0xBD18)
M     = *(R + 0x48)    currency registry,  R = *(base+0x98ADBC0) on the server realm (0x98ADBB8 on the client)
```

## 0. Summary

- **The reserve ammo count is not in the item and not in the weapon. It is a currency in the wallet
  `store = *(A+0x738)`**, keyed by a 16-byte currency key **[code]**. The ammo *item* (kind 3,
  pouch 13, equipment slot 6, e.g. `item_projectile_ammo_bow_default`) is only a marker that the
  player "has" that ammo type: one item per type, no quantity on it. Its type points to the key:
  `key = *(T + 0x1A8) + 0x18` (stackable data `+0x18`, 16 bytes; `+0x28` stack sub-kind) **[code]**.
- The reserve a weapon shows (`0x1427BEB30`) is `min(wallet[key], max)` **and only if the inventory
  holds an item of the ammo type** (`0x1428EC940(inv, ammoType)`), otherwise 0 **[code]**. `max` is a
  stat evaluated on the agent (`0x1427B5710`, `-1` = no limit).
- **The clip is in the weapon item**: `*(weaponItem + 0x148)` per ammo slot (`0x14239B250` get,
  `0x14268ADD0` set; `0x142828C20(ammo, weaponItem, n, slot)` = SetClip) **[code]**. `W+0x3FF0` is only
  the replicated copy (`+0x80` clip, `+0x98` reserve, refreshed by `0x140F5C620(W)`).
- **Why `AddItem` returns 0 for ammo:** ammo types are wallet-backed stackables, so `AddItem` never
  stacks a quantity: the first item of a type is put in pouch 13 and adds **1** to the wallet; every
  later one is discarded and adds **1** to the wallet — and is **refused** (code 6) when the wallet is
  "full" (`reserve + clip of the weapon using it >= max`, or `max <= 0`) **[code]** (§3). So
  `Give()` in a loop is at most +1 round per call and fails as soon as the wallet is at its cap.
- **Recipe (§4):** call the game's own ammo functions on the ammo component:
  `EnsureAmmoItem(ammo, key)` `0x140EBF4C0`, then `SetReserve(ammo, Get(ammo,key) + N, key)`
  (`0x1427BEAC0` / `0x14282BF70`, clamps to max). This is exactly the script node "add N ammo"
  (`0x140AE9A40`). To fill everything incl. clips: **`RefillAllWeaponAmmo(W, 1, 0, 0, 1.0f)`**
  `0x140F1F5D0` (script node `0x140AE9BA0`), or per weapon `GiveAmmo(W, weaponItem, 1, 0, 0, 1, 1.0f)`
  `0x140F1F580` (= `W` vfunc `+0x120`, script node `0x140AE9C40`).

## 1. Wallet / currency store (`A+0x738`) [code]

Vtable `0x14597B870`. Entries: `*(store+0x18)` → `+0x08` entry pointer array, `+0x10` count; entry
`+0x08/+0x10` key (16 bytes), `+0x18` amount (i64), `+0x28` byte. `store+0x08` = agent.

| vfunc | addr | meaning |
|---|---|---|
| `+0x38` | `0x142A674F0` | Get(store, key*) → i64 amount (0 if absent) |
| `+0x48` | `0x141144E10` | **Set**(store, rec*, ctx*): validates key (`0x141D1B140`), writes (`0x142BBC880`), if amount>0 and the key's item list says so → `0x141013400` (ensure the item; for ammo currencies `def+0x58 == 3` it tail-jumps to `0x140EBF4C0`), then `+0xA8` (save write) **unless `*(u8*)(store+0x20)`**, then `+0xB0` event |
| `+0x60` | `0x142A768E0` | Set + post-check wrapper |
| `+0x68` | `0x14105EE10` | **Add**(store, rec*, ctx*): `0x142A66220` (clamps to `max - cur`, refuses if `0x142BDD910` says full), `0x141013400` (ensure item), `+0xA8` unless `store+0x20`, `+0xB0` |
| `+0xA8` | `0x140D843A0` | **writes the amount into the save** (`C+0x3DC` → `0x141144A60`) |
| `+0xB0` | `0x140C8FCF0` | change event (event queue, `0x1409906C0`, per-currency callbacks) |

`rec` (0x20): `{vtable 0x1458DCB28, key[16], i64 amount}` built by `0x141ABCBC0(rec, key*, amount)`.
ctx: `0x141B616F0(ctx, &reason, &one)` (reason at `+0x60`, flag `+0xC0`) or `0x141B616A0(ctx, invCtx, &one)`.

Registry `M = *(R+0x48)`: `+0x20` array of 0x18 `{key, def*}`, count `+0x28`; `def+0x58` currency
kind (**3 = ammo**), `def+0x60` has-limit, `def+0x78` limit stat. `0x141D16D90(M, key*)` → ammo
item type (map `M+0xC0`); `0x141D16120(M, &list)` lists all ammo keys; `0x141D1B170(M, key*)` → def.

## 2. Ammo component (`A+0x248`) and the weapon side [code]

Ammo component vtable `0x1459E22B8`: `+0x30` `0x1427E9DB0` / `+0x38` `0x1427EB310` begin/end a batch of
clip changes (restores clips on end); `+0x40` `0x140E1AE10` = grant default ammo with a weapon:
`EnsureAmmoItem`, then if the item was new, `Set(cur + amount)` and auto-load into the clip
(`0x142808310`), then a saved-item write (`0x141159810`).

| function | addr | meaning |
|---|---|---|
| `EnsureAmmoItem(ammo, key*)` | `0x140EBF4C0` | type = `0x141D16D90(M,key)`; if `inv` has no item of it: `0x1412976E0(info,type,&0)`, `0x1412D35D0(0x140B26BF0(inv), info)`, `AddItem(inv, item, ctx reason 0x3C DefaultAmmo)`; returns 1 if it created one |
| `GetWallet(ammo, key*)` | `0x1427BEAC0` | `store->+0x38(key)` |
| `SetReserve(ammo, int n, key*)` | `0x14282BF70` | `n = clamp(n, 0, max)` then `store->+0x48(rec{key,n}, ctx{reason 7 Ammo})` |
| `MaxReserve(ammo, key*)` | `0x1427B5710` | stat `def+0x78` on the agent if `def+0x60`, else -1 |
| `ShownReserve(ammo, weaponItem, slot)` | `0x1427BEB30` | 0 unless `inv` holds the ammo type, else `min(max, wallet)` |
| `SetClip(ammo, weaponItem, n, slot)` | `0x142828C20` | writes `*(weaponItem+0x148)` clip `slot` |
| `ClipCapacity(ammo, weaponItem, slot)` | `0x1427A8A00` | |
| `WeaponData(item)` | `0x1423F44C0` | `+0x60` ammo slots (0x80 each, **`+0x10` currency key**), `+0x68` count, `+0x40` clips |
| `HasType(inv, type)` | `0x1428EC940` | pouch `type+0x12C` holds an item of `type` |

Weapon component (`W`):

- `GiveAmmo(W, weaponItem, u8 refillClip, u8 onlyWithFlag, u8 onlyFlagged, u8 refresh, float frac)`
  `0x140F1F580` (vfunc `+0x120`) → `0x142801960`: for each ammo slot of the weapon, if
  `ShownReserve < max*frac` → `SetReserve(max*frac)`; if `refillClip`, each clip to capacity; if
  `refresh`, `0x140F5C620(W)`. The script node passes `(…, refill, 0, 0, 1, 1.0f)` **[code]**.
- `RefillAllWeaponAmmo(W, u8 refillClip, u8, u8, float frac)` `0x140F1F5D0` → `0x142801BB0`: every
  item of equipment slot 4 (weapons) in pouch 13 → `W->+0x120(item, …)`, then `0x140F5C620(W)` **[code]**.
- `0x140F5C620(W)`: rewrites the replicated `W+0x3FF0` block (weapon GUID, `+0x50` W`+0x3E70`,
  `+0x68` slot, `+0x80` clip `0x1427A8D10`, `+0x98` reserve `0x1427BEAE0`), then `0x140EA6860`, then
  **a saved-item write** `0x141159810(C, weaponItem)` (no gate) **[code]**.

How the game adds ammo [code unless marked]: script "add N ammo" `0x140AE9A40` = `Get` + `SetReserve(cur+N)`;
weapon default ammo `0x140E1AE10`; checkpoint restore `0x140BF1910` (reason 0x31: clips with
`0x142828C20`, wallet with `0x14282BF70`); crafting `0x140ACA310` adds the crafted ammo items through
the pouch add + `0x140A88CE0` (+1 each) **[inferred for crafting amounts]**; any ammo `AddItem` = +1.

## 3. `AddItem` on an ammo item [code]

`AddItem 0x140A8A7F0` → `0x140A8B8E0` → route `0x1428D82B0(inv, &r, type, 1, 0)`: for a stackable whose
type vfunc `+0x28` is true, sub-kind (`*(T+0x1A8)+0x28`) not 1..3 (`0x142444CF0`) and key non-zero:
`r = 1` if the pouch already holds that type, else `2`.

- `r == 2` (first one): pouch add `0x14287D0B0` → `0x1428F54F0` (pouch 13 can-add `0x142444990`: 7
  first-party add-on, 4 unique, slot limit on `type+0x134` = 0 for ammo → passes; then, unless reason
  0x3F WalletDependency, `0x14288E4D0` → 0 since not held) → added; then `0x140A88CE0` → wallet
  **Add 1**. Returns true.
- `r == 1` (already held): `0x140A88CE0`: `0x14288E4D0` → **6 unless `0x142A0C580(store, key)`**, i.e.
  `0x142BDD910`: `wallet + clip of the current weapon using it (0x141D16B10) < max`; then wallet
  `+0x68` Add of **1** (`0x142A66220` again clamps); the item instance is thrown away
  (`0x1422057B0`). Returns the Add result.

So `AddItem` refuses an ammo item when the player already has that ammo type and the wallet is at its
cap — **or when the cap (`MaxReserve`) is 0/not computable for this agent**. Which one hits in game is
not proven statically: log `MaxReserve` and `GetWallet` (§5). There is no quantity field to set in
`ItemInfo` (`info+0xC` is not read on this path) and no stack-merge to call: use the wallet.

## 4. Recipe

```cpp
// Server thread (WorldOwner tick, realm 3), A = local player's server agent. Wrap in __try.
using Ensure_t   = bool   (*)(uintptr_t ammo, const void *key);              // 0x140EBF4C0
using Get_t      = int64_t(*)(uintptr_t ammo, const void *key);              // 0x1427BEAC0
using SetRes_t   = bool   (*)(uintptr_t ammo, int n, const void *key);       // 0x14282BF70
using Max_t      = int64_t(*)(uintptr_t ammo, const void *key);              // 0x1427B5710 (int in practice)
using RefillAll_t= void   (*)(uintptr_t W, uint8_t clip, uint8_t, uint8_t, float frac); // 0x140F1F5D0
using GiveAmmo_t = void   (*)(uintptr_t W, uintptr_t item, uint8_t clip, uint8_t, uint8_t, uint8_t refresh, float frac); // 0x140F1F580
using Refresh_t  = void   (*)(uintptr_t W);                                  // 0x140F5C620

uintptr_t inv = Field(A+0x210), ammo = Field(A+0x248), W = Field(A+0x250), store = Field(A+0x738);
// check vtables: ammo == base+0x59E22B8, store == base+0x597B870, W == base+0x59E0B88
SetNotificationsEnabled(inv, 0);            // the ammo item add below then skips the saved inventory
uint8_t keep = *(uint8_t*)(store + 0x20);
*(uint8_t*)(store + 0x20) = 1;              // skip the wallet's save write (+0xA8) [inferred meaning]

// a) N rounds of ammo type T (from the catalog GUID, as in Give())
uintptr_t sd = Field(T + 0x1A8);            // stackable data; 0 -> not an ammo type
const void* key = (const void*)(sd + 0x18); // 16-byte currency key; *(u64*)key must be != 0
ensure(ammo, key);                          // puts the ammo-type item in pouch 13 if missing (+1)
int cur = (int)get(ammo, key);
setRes(ammo, cur + N, key);                 // clamped to MaxReserve

// b) fill reserves to max and every weapon's clips
refillAll(W, 1, 0, 0, 1.0f);                // or giveAmmo(W, *(*(W+0x3E40)+0x28), 1,0,0,1, 1.0f) for the weapon in hand

*(uint8_t*)(store + 0x20) = keep;
```

- The weapon's own ammo keys (to give "ammo for what the player carries"): `d = 0x1423F44C0(weaponItem)`,
  `i < *(int*)(d+0x68)`: `key = *(u64*)(d+0x60) + i*0x80 + 0x10`. `ensure` maps it to the item type.
- `refresh`/`refillAll` end in `0x140F5C620`, which writes the weapon item into the save
  (`0x141159810`) without a gate — harmless while saving is blocked in sessions, but don't call it on
  a clone outside a session.
- `SetReserve` uses reason 7 (Ammo); `Ensure` uses `AddItem` reason 0x3C (DefaultAmmo) with a plain
  item from the inventory's factory (no `CreateItemForAgent`).

## 5. First in-game test

For `item_projectile_ammo_bow_default` (`4CE36DAC5FA2C2AD0001622171EC1464`) and
`item_projectile_ammo_assaultrifle_default` (`4CE36DAC5F3F91E4000372EDC91B38CB`), on the server tick,
log before and after:
`sd`, `*(u64*)key`, `HasType(inv,T)` `0x1428EC940`, `GetWallet` `0x1427BEAC0`, `MaxReserve` `0x1427B5710`,
and `route` from `0x1428D82B0(inv, &r, T, 1, 0)` (query only with arg4 = 1). Then run a) with N = 30.
Expect: `HasType` 1, wallet `min(cur+30, max)`, and after b) the bow/rifle shows a full clip and the
reserve. If `MaxReserve` is 0 the cap stat is missing on this agent: the wallet cannot hold anything
and only the clip (`SetClip`/`refillClip`) will work.

## 6. Patterns (unique in both executables, same VA)

| function | VA | pattern |
|---|---|---|
| EnsureAmmoItem | `0x140EBF4C0` | `48 89 5C 24 10 48 89 74 24 18 57 48 81 EC B0 00 00 00 48 8B 41 08` |
| GetWallet | `0x1427BEAC0` | `48 8B 41 08 48 8B 88 38 07 00 00` |
| SetReserve | `0x14282BF70` | `E9 ? ? ? ? 0F 8A ? ? ? ? 6D E9 ? ? ? ? 41 57` (thunk + junk; prefer the call-site pattern below) |
| add-N node (call site) | `0x140AE9AD7` | `48 8B 9B 48 02 00 00 48 8B D6 48 8B CB E8 ? ? ? ? 4C 8B C6 48 8B CB 8D 14 28 E8` → rel32 at +0x0E = GetWallet, at +0x1C = SetReserve |
| add-N node | `0x140AE9A40` | `48 89 5C 24 18 48 89 7C 24 20 41 56 48 83 EC 40 48 8B FA 4C 8B F1` |
| GiveAmmo (W +0x120) | `0x140F1F580` | `48 89 5C 24 08 57 48 83 EC 40 F3 0F 10 84 24 80 00 00 00` |
| RefillAllWeaponAmmo | `0x140F1F5D0` | `40 53 48 83 EC 30 F3 0F 10 44 24 60 48 8B D9` |
| refresh W+0x3FF0 | `0x140F5C620` | `40 53 48 83 EC 20 48 8B 91 40 3E 00 00` |
| MaxReserve | `0x1427B5710` | `48 89 5C 24 10 57 48 83 EC 20 48 8B 41 08 48 8B DA` |
| ShownReserve | `0x1427BEB30` | `48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 48 8B F1 41 8B E8` |
| HasType | `0x1428EC940` | `48 83 EC 28 8B 82 2C 01 00 00` |
| WeaponData | `0x1423F44C0` | `40 53 48 83 EC 20 48 8B D9 48 8B 49 08 48 8B 01 FF 50 30 84 C0 74 29` |
| SetClip | `0x142828C20` | `E9 ? ? ? ? 1C 0F 80 B0 A6 F0 01 56 39` (thunk + junk) |
| ClipCapacity | `0x1427A8A00` | `48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 40 48 8B F1 41 8B F8` |
