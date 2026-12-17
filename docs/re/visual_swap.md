# How the game swaps a live character's visual (instant outfit change) (static, 2026-12-17)

Follow-up of docs/re/human_clothes_inplace.md (§1, §3 B, §4): the protected rebuild `0x150EA2C10`
had no known caller and nobody knew what put its result into the live agent. This doc follows the
whole chain. Static only, nothing was run. Addresses for build **6afc9cd7** (`_external/re/new/afop_dump.exe`);
old build in brackets where Ghidra was read. **[code]** = read in the disassembly/decompilation,
**[inferred]** = deduced.

## 0. Answer (draft, refined below)

- The swap is a **client-agent job**, not a player-only path: the client agent has a request field
  **`agent+0xD84`** (0 none, 1 = "gear changed", 2 = "full rebuild"). Its per-frame update builds a
  **visual rebuild job** (0xA0 bytes, vtable `0x146195470`) from the agent's own rig `+0x980`, part
  list `+0xAE8`, a copy of its dresser `+0xA88`, and submits it to the job manager **[code]**.
- The job's `Execute` (vtable `+0x58`, thunk `0x1436F98B0` → `0x150E819E0`) calls the rebuild
  `0x150EA2C10` (via thunk `0x14370A0B0`, the only caller) which builds the new visual into
  `job+0x30` **[code]**.
- The job's `Apply` (vtable `+0x60`, thunk `0x143736920` → `0x150FC2590`) puts it in the agent:
  `agent+0x9D8 = visual`, `*(agent+0x9E0)+0x10 = visual+0x18` (pending graph instance),
  `agent+0xCEA = 1` **[code]**.
- The agent's next update (`0x1437CC170`) sees `+0xCEA` and runs **`FinishVisualSwap`**
  (thunk `0x14381FF50` → `0x15118DC80`): copies state from the old instance to the new one,
  activates the pending instance, rebinds every component of `agent+0x390`, moves the visual to
  `agent+0x9D0`, releases the job **[code]**.
- Nothing in that chain reads the player's customization component except optional branches
  (`agent+0x1F8` null for an NPC). So the minimal drive for our human is: **rewrite `agent+0xAE8`
  (as `WriteLookList` does) then set `agent+0xD84 = 1`** on the client agent **[inferred; to verify live]**.

## 1. The chain [code]

### 1.1 Request: `agent+0xD84`

Writers (all `if (agent+0xD84 != 2) agent+0xD84 = 1`, or `= 2` unconditionally):

| site | function | value |
|---|---|---|
| `0x143798384`, `0x1437983AA` | `0x143797A10` [old `0x143797A30`] gear-override state callback (remote_appearance.md §3) | 1 |
| `0x14379AB7B` | `0x143799C90` [old `0x143799CB0`] state `0x1499A2118` callback | 1 |
| `0x143798CBF` | chunk `0x143798C00` (gender callback) | 2 |
| `0x1437098CE` | `0x143708440` | 2 |
| `0x143804D09` | `0x143804CD0` | 1 |
| `0x143819F8F` | `0x143819ED0` | 2 |
| `0x1437C0A3E`, `0x143806FC1`, `0x1436A40EE` | (no pdata / `0x1436A3D50`) | 1 / value |
| `0x151028467`, `0x15116CDFA`, `0x1521F856A`, `0x152311BE9` | protected copies | 2 / value |

### 1.2 Job creation and submission (client agent update, around `0x1437C7A30`) [code]

```
mode = agent+0xD84
if (mode) {
    if (!agent+0xA80) agent+0xA80 = new(0xA0) VisualJob(agent, mode == 1)     // 0x1436A8210
    st = agent+0xA80->vf[+0x10]()                                             // byte job+0x20
    if (st != 1 && st != 2) {                                                 // idle or finished
        mgr = 0x1432C6500(); 0x1432EEA40(mgr, agent+0xA80, prio(0x143838AA0(agent+0xA88)))  // submit
        agent+0xD84 = 0
    } else {                                                                  // queued/running
        0x1432A6190(0x1432C6500(), agent+0xA80, 0)                            // cancel
        release agent+0xA80; agent+0xA80 = 0                                  // recreated next frame
    }
}
```

### 1.3 `VisualJob` ctor `0x1436A8210(job, agent, keepAnim)` [code]

| job | from |
|---|---|
| `+0x00` | vtable `0x146195470` |
| `+0x20` | state byte (vf `+0x10` returns it) |
| `+0x28` | `agent+0x28` (the entity, refcounted) |
| `+0x30` | result visual (0 until built) |
| `+0x38..+0x60` | if `keepAnim`: 6 refs `agent+0x388 ->vf[+0x158](i)`, i = 0..5 |
| `+0x68` | graph def `0x141D1AFC0(*(*(agent->vf[+0x108]())+0xD0)+0x18)` (not `agent+0xE8`) |
| `+0x70` | dresser: fresh (`0x1436A80F0(0x6B0, isMale, 2)`) if `agent+0x514 == 2 && agent+0x200 == 2`; else from `agent+0x278`'s graph strings when it has some; else **copy of `agent+0xA88`** (`0x1436A7ED0`) |
| `+0x78` | **copy of `agent+0xAE8`** (part list) |
| `+0x88` | rig = `agent+0x980` |
| `+0x99` | `agent+0x514 == 2 && agent+0x200 == 2` |
| `+0x9A` | `agent+0x204` (isMale) |
| `+0x9B` | `keepAnim` (mode 1) |

### 1.4 Execute `0x150E819E0` (vtable `+0x58`) [code]

```
if (!job+0x68) return 0
if (!Rebuild(job)) return 0          // 0x14370A0B0 -> 0x150EA2C10: visual into job+0x30
if (!job+0x99) { dresser(job+0x70)+0x5EC = job+0x9A; 0x14381B6C0(dresser) }   // colour/texture maps
return 1
```

### 1.5 Apply `0x150FC2590` (vtable `+0x60`) [code]

```
agent = *(job+0x28)+0x28; if (!agent || !agent+0x368) return 0
V = job+0x30
if (V && V+0x18) { 0x144188D70(V+0x18, agent, job+0x70, 1); ok = 0x142D5E760(V+0x18, 0) != 0 }
if (ok) {
    if (!job+0x9B) { a = 0x143DEDAC0(agent+0x1A8); if (a) 0x143D85E00(a, global) }   // full rebuild only
    agent+0x9D8 = V                     // refcounted swap
    agent+0xCEA = 1
    *(agent+0x9E0)+0x10 = V+0x18        // pending instance
    if (agent+0xCE9) (V+0x18)+0x11 |= 0x10
    return 1
}
fail: dresser graph names listed and dropped (0x143780300), return 1
```

### 1.6 FinishVisualSwap `0x15118DC80` (thunk `0x14381FF50`, called by `0x1437CC170` when `agent+0xCEA`) [code]

```
R = agent+0x9E0; agent+0xCEA = 0
old = 0x142D5E760(R+0x08, 0); new = 0x142D5E760(R+0x10, 0)
if (old && new) 0x1417E3380(new, old)                 // state copied old -> new
0x143818B20(R)                                         // pending -> active
if (agent+0x380) agent+0x380->vf[+0x18](&R+0x08)       // notify
agent+0x9D0 = agent+0x9D8; agent+0x9D8 = 0             // current visual
register R+0x08 in the scene (0x1435B7120, 0x14051C450, 0x142CF3B80)
for (c : agent+0x390, count +0x398) { 0x1437D1910(c, 0); c->vf[+0x140]() }
if (agent+0xDD8) 0x143DE98D0(agent+0xDD8)
agent+0xC3C = 1
0x1436F70A0(R, R+0x08)
if (agent+0x1F8) 0x14381B4F0(agent)                    // customization body rebuild (player only)
agent+0xFF1 = 0; release agent+0xA80
```

(Work in progress: threading, NPC applicability, live checks follow.)
