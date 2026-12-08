# Game server tick stalls (issue #1) [logs + static, 2026-12-08]

Every `server_stall_*.log` in `AvatarMP/` (27 files, 2026-12-04 to 2026-12-08) and the three 2026-11-30
freezes named in the issue, matched with `trace.log` and `logs/AvatarMP.log`. Tags: **[verified]** read
in the logs, the code or a decompile; **[inferred]** a reading that fits them but was not measured.

## 1. How the stall files are made

- `core/watchdog.cpp`: once per stall, when the main loop beat is under 5 s old and the server beat is
  8 s old or more, it suspends every thread, walks 24 frames of each and writes `server_stall_<hhmmss>.log`
  [verified].
- The server beat is `ProfileAdd(ServerTick)` (`core/profile.cpp`), sent when the `ProfileScope` in our
  `WorldOwnerTick` hook (`game/server_world.cpp`) ends, so **after** the game's tick **and** our
  `OnServerTick` work [verified]. A stall in either looks the same.
- The file does **not** say which thread is the server's [verified]. It is in `trace.log`: our hook
  writes `server tick: thread <id>` every 10 s. Dates come from the file times: `trace.log` has hours only.
- The game server thread: thread loop `0x1409CF920` (new `0x1409CF940`) calls `WorldOwner::Tick`
  `0x141153B20` (new `0x141153B40`), which we hook [verified].

## 2. Every stall file

Old build (before the 2026-12-08 update) unless said. Server thread id from the trace of that boot.

| File (date) | Server thread | Human? | What the server thread does | Class |
|---|---|---|---|---|
| `184541` (12-04) | 3152 | **yes**: `test on` / `follow on` 18:45:31, silent from 18:45:33 | `0x143E04B5E` in `0x143E04AE0` (key map walk) < `0x143DC1471` < our `DisablePhantoms` (AvatarMPGame) < our `WorldOwnerTick` | A |
| `004814` (12-05) | 2776 | no (human set up only at 00:48:15, after it) | IO wait (§4) in `LoadFile` < our LoadFile hook < `0x1433EF010`, under `WorldOwner::Tick`; 35 s after the world started | C |
| `004923`, `005123`, `005402`, `005709`, `005933`, `010028`, `011719`, `012340` (12-05) | 2776 | no (`human look` at 00:48 never reached `test on` in this boot) | each 1 s after a game module reload: in AvatarMPGame/AvatarMPClient code, kernel waits, under our hook | B |
| `013328` (12-05) | 2776 | no | IO wait (§4) in `LoadFile` < `0x1432452F0` (resource file reader), no frame of ours in the 24 taken; **never ended** (no server tick until the game was closed, 01:40) | D |
| `015502` (12-05) | 2832 | human 01:41:31 to 01:44:48, stall at 01:54:54 | module reload at 01:54:53, in AvatarMPGame code | B |
| `231504` (12-06) | 3436 | no | module reload at 23:14:55 | B |
| `171002`, `224856`, `230401`, `231907` (12-07), `000827` (12-08) | 2876, 2964, 3084, 2824, 2796 | no | 25 to 40 s after the world starts: IO wait (§4) in `LoadFile` or `Read` (`0x1432EF730`), through our LoadFile hook or our tick code | C |
| `194651` (12-07) | 2664 | no | module reload at 19:46:31; in `ucrtbase` file calls from our modules (main loop also stopped 17 s) | B |
| `183628`, `183744`, `183925`, `184008`, `184206`, `185336`, `185832`, `190435` (12-08, **new build**) | 2824 | no | each starts at a module reload; in AvatarMPGame code under our hook | B |

The only stall file taken in a human session is `184541` [verified]. The 2026-11-30 human stalls of the issue
had no stall file, but the freeze files hold the server thread [verified]:

- `freeze_013819` (human at 01:37:28, whole game frozen): server thread 2868 at `0x143E04B5E` <
  `0x143DC14A8` < our `DisablePhantoms` (AvatarMPGame+676ec) < our `WorldOwnerTick`.
- `freeze_014819` (second stall, from 01:48): server thread 2760 at `0x143E04B5E` < `0x143DC1471` < the game
  module (frames past it unreadable).
- `freeze_014608` was taken while the tick ran again (01:45:04 to 01:47:58): thread 2760 idles in its loop.

## 3. A: the human's stall (the cause of issue #1)

- Our `RetargetServerTick` (`game/retarget.cpp`) places the human (`PlaceAgent` / `PlaceEntity`) and calls
  `DisablePhantoms(target)` on every server tick [verified]. Before commit 1e58e2a that called
  `0x143DC1430(physics, false)` (new `0x143DC1410`), which looks the active key up in the physics component's
  key map with `0x143E04AE0` (new `0x143E04AC0`) [verified].
- The game fills or rehashes that map on its own threads after the NPC spawns. A walk that meets the chain
  while it changes follows a loop for ever: the server thread **runs** (no wait, no lock), so its tick never
  returns [verified for the stack: the thread is in the walk in 3 dumps; inferred for the loop itself].
- In `184541`, the AV at `0x143E04B5A` was caught every tick from 18:45:31.415 (the walk read a bad index)
  before it stopped returning [verified, `trace.log`].
- Whole-game freeze (11-30 01:38): the main thread and the workers wait in the job system
  (`0x1432D3F04`) while the server thread spins; the frame most likely waits on work that needs the server's
  tick to end [inferred].
- Fix in place: 1e58e2a (2026-12-04 18:49) walks the map in our own code, bounded to 256 steps, under
  `__try` [verified, code]. Since then: human play 12-04 18:53 to 19:20 (about 30 set-ups) and 12-05
  01:41 to 01:44, with no stall [verified, trace]. No human session in the logs after 12-05 [verified].

Remaining risk [inferred]: `DisablePhantoms` still reads a map another thread may be changing, each tick,
and takes bodies out from what it read. It no longer hangs, but a torn read can still pick the wrong
entry. Safer: run it only when the key at `physics+0xA0` changes and the map's count is stable over two
ticks, or take bodies out once after the replica is built and then on stance change only.

## 4. The IO wait (C, D)

Return addresses in the old build, functions from `.pdata`, decompiled:

```
kernelbase SleepEx
0x14330B380  wait for ticket: while counter(+0x48) < ticket: poll queue (+0x38 vf+0x18), else Sleep(1)
0x14330B480  job's IO fence: queue = *0x149A83138 + 0x88 + (ticket >> 60) * 0x60
0x1432D46A0  IO job body
0x14330AFD0  run-or-wait a job: state 0 -> run it inline here (vf+8); else wait on its event
0x1432EE6C0  a stream's pending read requests, each through 0x14330AFD0
0x1432F0680  stream read
0x1432C36D0
0x1432E7410  LoadFile (new 0x1432E7430)
```

So the server thread runs a file read job itself and then waits, with `Sleep(1)`, until the IO queue says
the request is done [verified, decompile]. Callers seen: `0x1433EF010` (a path-keyed file cache: open or
reuse, else `LoadFile`), `0x1432452F0` (a resource file reader: `LoadFile` then `Read` of its header).

- **C** (boot): the same wait during the first 40 s of a world, ending after 8 to 13 s; the game's own
  loading on its server thread, through our LoadFile hook (pass-through unless a path is mapped) [verified
  stacks; inferred: not caused by us].
- **D** (`013328`, the only stall that never ended): at 01:32:29, right after a module reload, the
  render thread took an access violation **inside DirectStorage** (`DStorageCore.dll+1158e`, called from
  AvatarMPGame+7a084), caught by our guard [verified, trace]. That build was the DirectStorage experiment
  committed at 01:38 as 5657232, whose note says "creating a queue of our own ... crashes" [verified, git].
  In `013328` the DirectStorage worker thread waits in a critical section (`ntdll+1925c` <
  `DStorageCore+c37a` < `+116cf`), while in every other dump that thread idles in its normal wait
  [verified]. Reading: the AV left a DirectStorage lock held by the render thread, DirectStorage stopped
  completing reads, and the server's next synchronous read waited for ever [inferred]. Not human related;
  the current code only hooks `EnqueueRequest` and creates nothing [verified, code]. Rule from it: never
  swallow an exception raised inside a third-party library that holds locks.

## 5. B: module reloads

Every B file starts within 1 s of `game module: reloading`; the tick is back about 10 s later (next
`server tick` line) [verified]. The hook is gone for the 4 to 5 s of the reload, then the first tick of
the new module runs its one-off work on the server thread: `npc_configs.txt` (1809 configs), the wallet
scan, the look catalog (`item_catalog.txt`, 4716 items), `props.txt` [verified, trace order]. Harmless,
but it fills the folder with false stall files.

## 6. Conclusion

- The human's stall of issue #1 is the endless key map walk in `0x143E04AE0` called every server tick by
  our `DisablePhantoms` (A). It is in every dump taken during a human stall (3 of 3) [verified].
- 1e58e2a removed that call; about 30 min of human play since then shows no stall [verified]. Every later
  stall file is a reload (B), the boot (C) or the DirectStorage experiment (D), none from a human.

## 7. Next steps

1. Live check of the fix (the only open question): play as a human for 10 min or more, with clothes changes
   and back to the Na'vi; expect no `watchdog: the game server's tick stopped` line apart from reloads.
2. Make the watchdog say what it means:
   - store the server thread id in the hook (`GetCurrentThreadId` into an atomic) and write it in the file
     header, its stack first;
   - mark a stall that starts within 10 s of a module reload as `reload` (or do not write it);
   - beat once before `OnServerTick` too, so the file says whether the game's tick or ours is stuck;
   - take 48 frames for the server thread (`013328` was cut at 24).
3. Move the first-tick dumps (`npc_configs.txt`, `item_catalog.txt`, `props.txt`) off the server thread
   or behind a switch: they cost 4 to 5 s of server time after each reload.
