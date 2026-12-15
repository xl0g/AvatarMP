# Remote player sync: one stream, one clock per body

Status: implemented 2026-12-15 (P0-P3 of `kcdc_study.md` section 12), **not yet measured live**.
The numbers to collect are in section 5. Client and server change together (the transform layout of
`AvatarMP::Player` changed).

## 1. Shape

```
OWNER client                         SERVER                          OBSERVER client
CaptureLocalMovement (anim thread)                                   Player::OnDeserialized (network pump)
  block changed -> QPC time            ServerPlayer::OnDeserialized     TakeReceivedMovement: takenAt =
SyncPlayers (present thread)             takenAt = transform time       transform time - wire age
  movement = {kind, seq+1, block}        - wire age (owner's time       ValidMovementBlock -> RemoteMovement
  movementTakenAt = now - age            on the server clock)           (SnapshotBuffer, 100 ms fixed)
  velocity = block displacement /        recorded as part 2 v4          _poses pushed at the same time
    its QPC times                      relays the transform to the    PlayerService::Update (server thread)
Framework transform tier (ch 0)  --->   connections streaming the  --->  FeedMovement: Sample(RenderTime)
  pose quantized + sample + age         player, 30/20/10 Hz bands        -> Game::SetMovementFeeds
                                        (age re-stamped per hop)        DriveMounted / DriveOnFoot: the feed's
                                                                         block (+0x30 = 0 but on a warp), and
                                                                         the feed's heading for PlaceEntity
```

- **One stream**: the movement block travels in the player's entity, on the Framework transform
  tier (`PlayerEntity::SerializeTransform`, `shared/features/player/player_entity.h`), with the pose.
  Unreliable, per-entity ordering by timestamp, memcmp-deduplicated, interest-culled (only
  connections that stream the player get it) and rate-banded (`PlayerModule::ConfigureStreaming`).
  AnimationState part 2 is no longer sent by clients; receivers still read it from recordings.
- **One clock**: the sample carries its age (ms from when the owner's game took it to the send). On
  every hop the receiver computes `takenAt = GetLastTransformTime() - age` (the transform time is
  already shifted to the local clock by MafiaNet), and the next hop re-stamps the age from it. The
  age is frozen per sample (`seq`), so an unchanged sample stays byte-identical and is not resent.
  The receiver's pose buffer is pushed at the same time, so position, heading and block are one
  sample.
- **One buffer per body**: `Features::Player::RemoteMovement` (a Framework `SnapshotBuffer` of
  `Shared::Sync::MovementSnapshot`, fixed 100 ms delay, 50 ms extrapolation cap, warp past
  8 m + 4 m per m/s) is owned by the `Player` replica and shared with the `PlayerService`
  (`shared_ptr`), which samples it once per server tick for on foot, riding and flying alike. A warp
  clears it, and the next feed carries `reset`, so the on-foot block goes with `+0x30 = 1` exactly
  once. Otherwise `+0x30` is forced to 0 (docs/re/native/replication.md 2.2).
- **Blend policy** (`shared/sync/movement_snapshot.h`): positions (rider or on-foot, mount), on-foot
  heading `+0x190` and look `+0x68`, mount euler `+0xE0`, the transform's velocity and yaw are
  interpolated (angles the short way). Every other field is held at the earlier sample. Across a
  kind change nothing is blended. Extrapolation moves the positions along the owner's velocity.
- The game's own receiver path is unchanged: the native character still gets movement blocks
  (`DriveBlock`, the on-foot forward copy). Only what is fed changed: a block sampled at the
  presentation time every tick, identical while the player stands, instead of the latest one
  re-handed as it arrived.

## 2. Wire (transform tier of `AvatarMP::Player`)

| Field | Encoding |
|---|---|
| epoch | u8 (Framework) |
| position x, z | `FloatBits` over ±32768 m, 24 bits (≈ 4 mm) |
| position y | `FloatBits` over [-4096, 12288] m, 23 bits (≈ 2 mm) |
| velocity | 3 × i16, cm/s (exactly 0 at rest) |
| yaw | `FloatBits` over ±π, 16 bits (rotation is rebuilt as a heading about +Y) |
| movement kind | u8, 0 = none (bot standing or playing a recording, a replay) |
| seq, age, size | u8, u16 ms, u8 (only with a kind) |
| block | `size` bytes, `shared/sync/movement_layout.h` (on foot 102, riding 145, flying 161) |

The server checks kind and size against the shared layout; receivers check the values
(`Game::ValidMovementBlock`: no NaN, no address, flags 0/1, positions in the world).

## 3. Transport (P1)

- AnimationState parts 0, 1, 3 (and 2 from recordings) go UnreliableSequenced on channels 8..11, one
  per part (`shared/net/channels.h`). `Channel::Presentation` (6) carries only the ReliableOrdered
  shots and arrows: a lost reliable message no longer holds back animation, and the parts no longer
  drop each other's sequence numbers.
- The server relays the parts only to connections that have the sender streamed in
  (`features/player/presentation_relay`, `ReplicationManager::StreamingPeers` cached 250 ms per player,
  `shared/sync/relay_audience.h`). The bot's and the replays' animation too.

## 4. Owner velocity (P3)

`Shared::Sync::OwnerVelocity`: the block's own position over the performance-counter times its game
wrote it, across at least 50 ms; exactly zero once the block has not changed for 250 ms. The EMA of
`GetTickCount64` differences is kept only until the first block. No physics velocity read was
reversed (the on-foot block carries none); the study's fallback is used.

## 5. Measuring (P0)

`Features::Player::SyncProbe` (core), maths in `shared/sync/sync_metrics.h`. Per remote player, every
frame on the present thread: the replica's position (`Game::ReplicaOfPlayer` +0x94) against the pose
stream (owner time). Output:

- trace, once a second per player, over the last 5 s:
  `sync: <nick> (<id>): N frames, M owner poses; lag L ms, rms A m at lag, B m (max C) vs target at -100 ms; speed S +- D m/s (cv P%, owner O) over K moving frames; stalls X; snaps Y (largest Z m)`
- console: `tools/live/console.sh 'sync stats 30'`
- checks: `sync.snaps` (pass: no snap in the window), `sync.stalls` (pass: < 5% of moving frames).
  Not must-pass yet: they become must-pass once a baseline is in `tests/baseline/`.

Definitions: **lag** = the delay that best fits drawn(t) to owner(t − lag) (least squares, 0-1500 ms,
10 ms steps). **rms at lag** = what a constant delay does not explain. **vs target** = error against the
stream 100 ms back, what the drive aims at. **stall** = a frame that moved < 1 mm while the owner moved
> 0.5 m/s. **snap** = a frame that moved > 1 m and > 3 × what the owner's speed explains + 0.5 m.

Procedure with one game: `/bot follow`, walk/run/turn/stop for a minute, `sync stats 60`; then the
same riding a direhorse and flying. Compare with the A/B switch `movement_feed 0` in
`AvatarMP/switches.txt` (falls back to the part 2 path; live players send none any more, so with it
off they are only placed on their pose: useful for recordings).

## 6. What stays

- `game/guest_movement.cpp` `gRemote` (part 2 history, timing, rebase offset): recordings only, and
  the rebase offset of a replay moved elsewhere (applied to the feed too).
- Native latency: the observer's `RemotePose` ring still plays ~300 ms deep (P8). The feed only makes
  its input even.
