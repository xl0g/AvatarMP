# HUD popups a server must be able to hide (issue #2) — static analysis

Build **6afc9cd7** (`_external/re/new/afop_dump.exe`, image base `0x140000000`); every address
below is for that build unless marked *old* (69bc83b2, the Ghidra project). In the
`0x1439…`–`0x1444…` range old = new + 0x20. Nothing here has been run in game.
Tags: **[code]** read in the disassembly/decompiler, **[inferred]** deduced, check live.

With `Hud.setVisible(false)` (UI stack `HideHUD`, `world_control.md` §1c) and the pieces
`Tutorials`/`NearbyDiscoveries`/`QuestTracker` off, the popups that remain are not HUD pieces:
they are entries of the game's **client notification system** ("Blue Notification"), read by
the UI graphs through `Notification:*` nodes. One C++ manager holds them; every popup is
created by a typed constructor and pushed by one Add function. That gives one clean switch per
popup type.

---

## 1. The notification system

### 1.1 Manager [code]

- `CW = GetClientWorld()` **`0x1435A4B10`** = `*(*(*(0x149ADB058)+0x128)+0x28)` (client world,
  `world.md`); returns 0 before the world exists.
- **`mgr = *(CW + 0x5F8)`**, getter `0x1438E6F60` (`mov rax,[rcx+0x5F8]; ret`, a folded copy at
  `0x1438E6F70`). Every `Notification:*` UI node and every post function goes through it.
- Per bucket `b` (0 = Event, 1 = Critical, 2 = Log; enum string "Event, Critical, Log",
  `Blue Notification Bucket Type`):
  - `mgr + b*0x28 + 0x00/0x08`: array/count of notification handles (handle `+0x08` refcount,
    `+0x28` the notification); `mgr + b*0x28 + 0x10/0x18`: a second array/count (the
    post functions search both for a mergeable entry: one is pending, one displayed
    **[inferred]**).
  - **`mgr + 0x78 + b*0x10`: per-type settings pointer array, `mgr + 0x80 + b*0x10`: its
    count** [code: `ApplySettings` below].
- `Mgr::ApplySettings(mgr, notif)` `0x143B7D4A0`: `notif->vfunc[1](notif, settings[b][type])`
  when `type < count && type != 0` [code].
- **`Mgr::Add(mgr, Handle* out, Notification* n)` `0x1439E6970`**: a 5-byte `jmp` into
  VMProtect code (`0x151AA9BA0`); takes ownership of `n`, writes a ref-counted handle into `out`
  (the caller releases it with `0x1432611B0`) [code].

### 1.2 Notification object [code]

Base vtable `0x146278218`, built inline or in a per-type ctor:

| Off | Meaning |
|---|---|
| `+0x00` | vtable (derived, see §2) |
| `+0x18/+0x20` | source GUID, copied from the context when `ctx+0x58 == 2` |
| `+0x28` | settings of this type (set by `ApplySettings`) |
| `+0x30` | u32 bucket (0 Event, 1 Critical, 2 Log) |
| `+0x34` | u32 type (enum of the bucket, §1.4) |
| `+0x3C/+0x40` | floats, -1 |
| `+0x4C` | u8 "merge with an existing one of the same type" |
| `+0x50…` | payload of the derived class |

### 1.3 How a popup is posted (one template, ~50 instances) [code]

Every post function does (e.g. `0x1443828B0`, decompiled *old* `0x1443828D0`):

```c
mgr = *(GetClientWorld() + 0x5F8);
n   = new (alloc(size)) DerivedNotification(args);     // sets bucket/type
ApplySettings(mgr, n);                                  // n+0x28 = settings[bucket][type]
if (!n->settings || !n->settings[+0x10] || n->type == 0) { n->vfunc0(n, 1); return NULL; }
if (n->merge && existing same-type entry && it accepts n) { existing->vfunc[5](existing, n); delete n; return NULL; }
Add(mgr, &h, n); release(h); return n;
```

So **`settings[bucket][type] + 0x10` (u8) is the game's own per-type enable flag**: when it is 0
the notification is destroyed before it reaches the manager and the post function returns NULL,
which every caller already handles. Writing 0 there turns a popup type off without a hook.
Where the settings come from (a data asset loaded into `mgr+0x78`) is not traced
**[inferred: per-type UI notification settings data]**.

### 1.4 Type enums (strings in `.rdata`, enum table `0x14990AE28`…) [code]

- Event (bucket 0), 53 values, string `0x145D68290`: … 14 = **RecipeUnlocked** … 36 =
  HealthIncrease, 37 = **SkillPointIncrease** …
- Critical (bucket 1), 75 values, string `0x145D686D0` (group/clan/remnants messages).
- Log (bucket 2) = `BShared_ServerNotificationType`, 14 values, string `0x145D68E50`:
  0 Default, 1 SimpleMessage, 2 ServerPoorConnection, 3 ServerShutdown, 4 **ItemReceived**,
  5 ItemRemoved, 6 GroupLeaderChanged, 7 EnteredSafeZone, 8 CurrencyObtained,
  9 AmmunitionObtained, 10 CurrencyMax, 11 FestivalWeeklyRewardReady, 12 VanityItemGranted,
  13 PouchFull.

(Full lists in §5.)

---

## 2. The popups of issue #2

| Popup | Bucket/type | Ctor (derived vtable) | Post function |
|---|---|---|---|
| "Nouvelle recette apprise" | Event 14 RecipeUnlocked | `0x1439A4CD0` (`0x1462785A8`) | `0x143D09B30` |
| item pickup ("Ceinturon de …") | Log 4 ItemReceived (5 = ItemRemoved) | `0x143993F80` → `0x15157F7B0` (`0x146278D48`) | `0x1443828B0` |
| HealthIncrease (same family as skill points) | Event 36 | `0x1439923B0` (`0x146278FF8`) | `0x14383AE90` |

(Work in progress: skill points, weapon widget, piece list.)
