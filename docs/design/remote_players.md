# Remote players as native co-op guests

Status: design, 2026-11-19. Replaces the direct state writes of player_clone.cpp, appearance.cpp
and mounts.cpp for remote players. Research: docs/re/fake_client_v2.md, guest_requests_looks.md,
guest_requests_mounts.md, coop_live_gear.md, remote_gear_v2.md.

## Principle

Each client runs the game's server in process. A remote player is shown by a *clone*: a fake
`RServer_Client` with a player agent on our server. Until now we wrote that agent's state directly
(teleports every 200 ms, replica placed every frame, items made and worn, body rebuilt, mounts linked
by hand). Each write fought the game's own writers and some corrupted memory on observers.

From now on the clone is treated as a real co-op guest. Everything the guest's own game would send
to a host, our server receives from the network and hands to the game's own receivers on the server
thread. The game validates, applies, and replicates to our client exactly as in co-op.

| What the remote player does | What the guest's game sends in co-op | What we call for the clone |
|---|---|---|
| Moves on foot | movement block, every frame | on-foot receiver `0x141082D00` |
| Rides | riding block (mount matrix, riding state) | riding receiver `0x1410849E0` |
| Flies an ikran | flying block | flying receiver `0x1410825B0` |
| Swims | swimming block | swimming receiver `0x141081170` |
| Mounts up / dismounts | mounting-component events | `0x140B3EFE0(mc)` / `0x140B3E530(mc)` |
| Changes outfit, override, transmog | replicator requests | request handlers via the dispatcher (`0x142A73B80` path) |
| Changes hair, tattoo, warpaint | feature request | `0x140D0A010` handler |
| Equips gear | inventory equip request | `0x140B3CED0` handler |
| Changes face | facial value requests | `0x140D0CFB0` handler |
| Changes gender | (creator only) | only before the clone enters the world |

Items and unlocks are granted by our server first, as a co-op host does (`GrantItemOrUnlock
0x14114DC20`, `GrantOutfit 0x140D08BD0`, `GrantVanity 0x140D08D80`), then the request is injected.

## Rules

- Server thread only (the game's server tick, our WorldOwner::Tick hook). Handlers pick their realm
  from thread-local storage.
- Never write the clone's state ourselves when a receiver or a request exists for it: no Teleport,
  no PlaceEntity of the replica, no SeatRider, no items made directly once the clone is shown.
- Every injected request is pre-checked the way its handler would fail badly: the item is in the
  clone's inventory and fits the slot, the outfit/override/transmog is unlocked on the clone, the
  feature slot is selectable.
- Movement blocks are copied into our own zeroed buffer per call (never the clone's live block),
  with the moving-platform ID cleared (entity IDs differ between games).
- Fake clients are drained every tick (`0x1409D2250`, done 2026-11-19): owner-only replies of the
  handlers land there.
- A clone that fell back to sharing the real player's character data never gets requests.

## Network

The sender reads its active movement block on its own client each frame and sends the value fields
only (about 150 bytes on foot, 120 riding, 200 flying), at the pose rate (20 Hz now), unreliable
sequenced. Look changes and mount events are reliable and rare. At 16 players a client receives
about 15 × 20 × 150 B ≈ 45 KB/s of movement.

## Order of work

1. Movement: on-foot receiver replaces the 5 Hz Teleport and the per-frame replica placement.
   Animation-variable copy kept at first, then tested without.
2. Direhorse: owned mount slot (`AssignOwnedMount 0x140A8F810`), native mount-up, riding receiver
   every tick, native dismount. Client riding hack, SeatOnMount/SeatRider and puppet placement go.
3. Looks, state only: override, outfit, transmog requests.
4. Looks, items: feature requests, gear equip requests, facial requests. Gender stays a join-time
   setting.
5. Ikran: flying receiver, slot 0.

Each step ships with its trace points (the research docs' test sections) and one grouped test list.
