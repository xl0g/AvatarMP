#include <utils/safe_win32.h>

#include "guest_movement.h"

#include "anim_records.h"
#include "remote_checks.h"

#include "core/test_switches.h"
#include "shared/sync/movement_layout.h"
#include "core/crash.h"
#include "core/trace.h"
#include "toggles.h"

#include <MinHook.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <iterator>
#include <limits>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace AvatarMP::Game {
    namespace {
        uintptr_t gBase = 0;

        // A block's value fields, in this order on the network: the layout every side shares
        // (shared/sync/movement_layout.h, with what each field is).
        using Field = Shared::Sync::BlockField;
        using Shared::Sync::kNoField;
        using Shared::Sync::PackedAt;
        using Shared::Sync::PackedSize;
        constexpr const auto &kOnFoot = Shared::Sync::kOnFootFields;
        constexpr const auto &kRiding = Shared::Sync::kRidingFields;
        constexpr const auto &kFlying = Shared::Sync::kFlyingFields;
        constexpr size_t kMaxPacked   = Shared::Sync::kMaxPackedMovement;

        struct KindInfo {
            MovementKind kind;
            const Field *fields;
            size_t fieldCount;
            size_t packed;
            uintptr_t descRva; // block type descriptor (u16 id at +0xD4)
            uintptr_t recvRva; // the server's receiver (recv, hdr, block)
            size_t riderAt;    // packed offsets of the positions rebased for a replay
            size_t mountAt;
        };
        const KindInfo kKinds[] = {
            {MovementKind::OnFoot, kOnFoot, std::size(kOnFoot), PackedSize(kOnFoot), 0x99A12B0, 0x1082D20, PackedAt(kOnFoot, 0x48), kNoField},
            {MovementKind::Riding, kRiding, std::size(kRiding), PackedSize(kRiding), 0x99A13C8, 0x1084A00, PackedAt(kRiding, 0x80), PackedAt(kRiding, 0xC0)},
            {MovementKind::Flying, kFlying, std::size(kFlying), PackedSize(kFlying), 0x99A13A0, 0x10825D0, PackedAt(kFlying, 0x80), PackedAt(kFlying, 0xC0)},
        };
        constexpr size_t kKindCount = std::size(kKinds);

        const KindInfo *InfoOf(MovementKind kind) {
            for (const auto &info : kKinds) {
                if (info.kind == kind) {
                    return &info;
                }
            }
            return nullptr;
        }

        size_t IndexOf(MovementKind kind) {
            for (size_t i = 0; i < kKindCount; ++i) {
                if (kKinds[i].kind == kind) {
                    return i;
                }
            }
            return kKindCount;
        }

        // A remote block that is plain values only (security_audit_2026-12-10.md H3), as every recording
        // of tests/recordings is: no 4-byte value a NaN or an infinity (but small integers such as -1),
        // no 8-byte one an address, the rider's and the mount's positions inside the world, and the
        // single bytes flags (0 or 1) but riding +0x188 (the gait, 2..6 seen: up to 15 taken). The other
        // fields' meanings (enums, indices) are not known; their ranges are not checked.
        bool PlainBlock(const KindInfo &info, const uint8_t *values, uint32_t *badField) {
            size_t at = 0;
            for (size_t i = 0; i < info.fieldCount; ++i) {
                const Field &field   = info.fields[i];
                const uint8_t *value = values + at;
                at += field.size;
                *badField = field.offset;
                if (field.size == 1) {
                    const uint8_t limit = info.kind == MovementKind::Riding && field.offset == 0x188 ? 15 : 1;
                    if (*value > limit) {
                        return false;
                    }
                    continue;
                }
                if (!RemoteChecks::PlainBytes(value, field.size)) {
                    return false;
                }
                if (field.size == 8) {
                    uint64_t qword = 0;
                    std::memcpy(&qword, value, 8);
                    if (AnimRecords::LooksLikePointer(qword)) {
                        return false;
                    }
                }
            }
            for (const size_t position : {info.riderAt, info.mountAt}) {
                if (position == kNoField) {
                    continue;
                }
                float p[3];
                std::memcpy(p, values + position, sizeof(p));
                *badField = 0xFFFF;
                if (!RemoteChecks::InWorld(p)) {
                    return false;
                }
            }
            return true;
        }

        // Version 3: the kind byte names one of kKinds. Version 2 (on foot only, same layout) is read too.
        // Version 4: the kind byte, then the time (ms, u32 of the sender's performance counter) its
        // game took the block, then the block. Version 3: the same without the time. Version 2 (on
        // foot only, same layout) is read too.
        constexpr uint8_t kVersion   = 4;
        constexpr uint8_t kVersionV3 = 3;
        constexpr uint8_t kVersionV2 = 2;

        // The server's time (ms), set every tick (SetServerClock). 0x99A1590, used before, held a
        // pointer that never changed: every block went over with the same time.
        std::atomic<int64_t> gServerClockMs {0};
        constexpr uintptr_t kGetBlockRva    = 0x94D500;
        constexpr uintptr_t kMarkDirtyRva   = 0x90A9D0;
        // A rider's blocks this far (m) from its shown pose: from a replay moved elsewhere (the server
        // moves the replayed pose, not the blocks); a new offset is measured over kRebaseMs.
        constexpr float kRebaseDistance = 8.0f;
        constexpr float kRebaseSpread   = 5.0f;
        constexpr ULONGLONG kRebaseMs   = 1000;
        constexpr ULONGLONG kFreshMs    = 500;

        using GetBlock_t      = uintptr_t(__fastcall *)(uintptr_t, uint16_t);
        using MarkDirty_t     = void(__fastcall *)(uintptr_t);
        using SelectContext_t = void(__fastcall *)(uintptr_t);
        using Recv_t          = void(__fastcall *)(uintptr_t, const void *, const void *);
        using ContextType_t   = uint8_t(__fastcall *)(uintptr_t); // returns in al; the rest of eax is garbage
        GetBlock_t gGetBlock   = nullptr;
        // Fields whose node is not the block's own: left unmarked (traced, the first few).
        std::atomic<uint32_t> gForeignNodes {0};
        MarkDirty_t gMarkDirty = nullptr;
        bool gResolved         = false;

        bool Resolve() {
            if (gResolved) {
                return true;
            }
            gResolved = true;
            gBase     = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
            // Fixed addresses of this game build (the build is checked at start, application.cpp).
            gGetBlock  = reinterpret_cast<GetBlock_t>(gBase + kGetBlockRva);
            gMarkDirty = reinterpret_cast<MarkDirty_t>(gBase + kMarkDirtyRva);
            Core::Trace("move: receivers on foot %p, riding %p, flying %p; GetBlock %p", reinterpret_cast<void *>(gBase + kKinds[0].recvRva), reinterpret_cast<void *>(gBase + kKinds[1].recvRva),
                reinterpret_cast<void *>(gBase + kKinds[2].recvRva), reinterpret_cast<void *>(gGetBlock));
            return true;
        }

        uint16_t BlockId(uintptr_t descRva) {
            __try {
                const uintptr_t desc = *reinterpret_cast<const uintptr_t *>(gBase + descRva);
                return desc ? *reinterpret_cast<const uint16_t *>(desc + 0xD4) : 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return 0;
            }
        }

        // The game's image (afop.exe): a block or a node in it is a static default object, never one
        // of an agent's own (GetBlock answers one for a block the agent does not have, e.g. on foot
        // while swimming): writing or dirty-marking it corrupts what every agent shares.
        bool InGameImage(uintptr_t address) {
            static const uintptr_t size = [] {
                const auto *dos = reinterpret_cast<const IMAGE_DOS_HEADER *>(gBase);
                const auto *nt  = reinterpret_cast<const IMAGE_NT_HEADERS64 *>(gBase + dos->e_lfanew);
                return static_cast<uintptr_t>(nt->OptionalHeader.SizeOfImage);
            }();
            return address >= gBase && address < gBase + size;
        }

        // A node the dirty mark may walk: an agent's own (on the heap).
        bool IsOwnNode(uintptr_t node) {
            return node > 0x10000 && node < 0x7FFFFFFFFFFFull && !InGameImage(node);
        }

        uintptr_t BlockOf(uintptr_t agent, uintptr_t descRva) {
            __try {
                const uintptr_t container = *reinterpret_cast<const uintptr_t *>(agent + 0x7A8);
                const uint16_t id         = BlockId(descRva);
                const uintptr_t block     = container && id ? gGetBlock(container, id) : 0;
                // The agent's own block of that type: on the heap, and its descriptor (+0x18) the
                // type's (docs/re/native/state_blocks.md).
                const uintptr_t desc = *reinterpret_cast<const uintptr_t *>(gBase + descRva);
                if (!block || InGameImage(block) || *reinterpret_cast<const uintptr_t *>(block + 0x18) != desc) {
                    return 0;
                }
                return block;
            }
            __except (AVATARMP_EXCEPT) {
                return 0;
            }
        }

        // The type of the agent's active movement context (riding.md 1: ctx vfunc +0x10: 2 on foot,
        // 7 flying, 8 riding, 9 swimming), or -1.
        int ActiveContextType(uintptr_t agent) {
            __try {
                const uintptr_t ctrl = *reinterpret_cast<const uintptr_t *>(agent + 0x388);
                const uintptr_t ctx  = ctrl ? *reinterpret_cast<const uintptr_t *>(ctrl + 0x1C0) : 0;
                if (!ctx) {
                    return -1;
                }
                return reinterpret_cast<ContextType_t>((*reinterpret_cast<void ***>(ctx))[0x10 / sizeof(void *)])(ctx);
            }
            __except (AVATARMP_EXCEPT) {
                return -1;
            }
        }

        bool Pack(uintptr_t block, const KindInfo &info, uint8_t *out) {
            __try {
                size_t at = 0;
                for (size_t i = 0; i < info.fieldCount; ++i) {
                    std::memcpy(out + at, reinterpret_cast<const void *>(block + info.fields[i].offset), info.fields[i].size);
                    at += info.fields[i].size;
                }
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        // Local, as last read.
        std::mutex gLocalMutex;
        uint8_t gLocal[kMaxPacked] {};
        MovementKind gLocalKind = MovementKind::None;
        bool gLocalNew          = false;
        bool gLocalSampleNew    = false; // TakeLocalMovementSample's own (TakeLocalMovement is for part 2)
        double gLocalTakenAt    = 0; // PreciseMs when gLocal last changed

        // Remote: the latest block of each kind per player, and the replay offset.
        struct Latest {
            uint8_t packed[kMaxPacked] {};
            ULONGLONG at = 0;
            uint32_t seq = 0; // one more per block received
        };
        // The blocks received lately, by arrival time: a mounted character's block is built from them
        // every server tick, kRenderDelayMs in the past (SampleValues).
        // Milliseconds of the performance counter: GetTickCount64 steps by ~16 ms, half a server
        // tick, which moved the interpolated time (and the block) unevenly (measured live).
        double PreciseMs() {
            static const double perMs = [] {
                LARGE_INTEGER f;
                QueryPerformanceFrequency(&f);
                return static_cast<double>(f.QuadPart) / 1000.0;
            }();
            LARGE_INTEGER c;
            QueryPerformanceCounter(&c);
            return static_cast<double>(c.QuadPart) / perMs;
        }

        struct Sample {
            double at      = 0; // when the sender's game took it, estimated (PreciseMs): see ApplyRemoteMovement
            double arrival = 0; // PreciseMs at its arrival
            uint8_t packed[kMaxPacked] {};
        };
        constexpr size_t kHistory          = 16;
        constexpr ULONGLONG kRenderDelayMs = 100;
        struct Remote {
            Latest latest[kKindCount];
            std::deque<Sample> history[kKindCount];
            // Version 4: the sender's clock against ours, per kind.
            struct Timing {
                bool known     = false;
                double sender  = 0; // the last block's time, unwrapped (ms)
                double arrival = 0;
                double offset  = 0; // smallest transit seen (arrival - sender time)
            } timing[kKindCount];
            uint32_t fedSeq[kKindCount] {}; // the last block of each kind handed to the receiver
            MovementKind lastKind = MovementKind::None;
            ULONGLONG lastAt      = 0;
            ULONGLONG drivenAt    = 0;
            float offset[3] {};
            // A new offset being measured: the mean of the samples so far.
            float candidate[3] {};
            uint32_t candidateCount = 0;
            ULONGLONG candidateSince = 0;
        };
        std::mutex gRemoteMutex;
        std::unordered_map<uint64_t, Remote> gRemote;

        float Distance(const float *a, const float *b) {
            const float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
            return std::sqrt(dx * dx + dy * dy + dz * dz);
        }

        // The offset that puts the player's blocks on their shown pose (zero but for a replay moved
        // elsewhere), under gRemoteMutex. False while one is being measured (the block is not used).
        bool Rebase(uint64_t playerId, Remote &remote, const float *block, const float *shown, ULONGLONG now) {
            if (!shown) {
                return true;
            }
            const float placed[3] {block[0] + remote.offset[0], block[1] + remote.offset[1], block[2] + remote.offset[2]};
            if (!std::isfinite(placed[0] + placed[1] + placed[2]) || Distance(placed, shown) <= kRebaseDistance) {
                remote.candidateCount = 0;
                return true;
            }
            const float sample[3] {shown[0] - block[0], shown[1] - block[1], shown[2] - block[2]};
            if (remote.candidateCount && Distance(sample, remote.candidate) > kRebaseSpread) {
                remote.candidateCount = 0;
            }
            if (!remote.candidateCount) {
                std::memcpy(remote.candidate, sample, sizeof(sample));
                remote.candidateCount = 1;
                remote.candidateSince = now;
                return false;
            }
            const float n = static_cast<float>(++remote.candidateCount);
            for (int i = 0; i < 3; ++i) {
                remote.candidate[i] += (sample[i] - remote.candidate[i]) / n;
            }
            if (now - remote.candidateSince < kRebaseMs) {
                return false;
            }
            Core::Trace("move: player %llu's blocks rebased by %.1f %.1f %.1f (was %.1f %.1f %.1f): a replay moved elsewhere, or a jump (%u samples)", static_cast<unsigned long long>(playerId),
                remote.candidate[0], remote.candidate[1], remote.candidate[2], remote.offset[0], remote.offset[1], remote.offset[2], remote.candidateCount);
            std::memcpy(remote.offset, remote.candidate, sizeof(remote.offset));
            remote.candidateCount = 0;
            return true;
        }

        // The latest fresh block of a kind, rebased, copied out. False when there is none or while
        // rebasing (rebasing true then).
        // already (optional): set when this block was handed over before; it is then not marked again.
        bool TakeValues(uint64_t playerId, const KindInfo &info, const float *shown, ULONGLONG now, uint8_t *values, bool *rebasing, bool *already = nullptr) {
            *rebasing = false;
            std::lock_guard lock(gRemoteMutex);
            const auto it = gRemote.find(playerId);
            if (it == gRemote.end()) {
                return false;
            }
            Remote &remote       = it->second;
            const Latest &latest = remote.latest[IndexOf(info.kind)];
            if (!latest.at || now - latest.at > kFreshMs) {
                return false;
            }
            if (already) {
                *already = latest.seq == remote.fedSeq[IndexOf(info.kind)];
                remote.fedSeq[IndexOf(info.kind)] = latest.seq;
            }
            std::memcpy(values, latest.packed, info.packed);
            float rider[3];
            std::memcpy(rider, values + info.riderAt, sizeof(rider));
            if (!Rebase(playerId, remote, rider, shown, now)) {
                *rebasing = true;
                return false;
            }
            for (const size_t at : {info.riderAt, info.mountAt}) {
                if (at == kNoField) {
                    continue;
                }
                float position[3];
                std::memcpy(position, values + at, sizeof(position));
                for (int i = 0; i < 3; ++i) {
                    position[i] += remote.offset[i];
                }
                std::memcpy(values + at, position, sizeof(position));
            }
            return true;
        }

        // A block for this server tick: the received ones, played kRenderDelayMs behind their
        // arrival, the positions (rider, mount) and the mount's angles interpolated between the two
        // around that time, every other value the earlier one's. The block then moves evenly every
        // tick: handed over as it arrived (every 50-66 ms, on 33 ms ticks), it moved 0 then 1-2 m
        // in a tick, and the server's 100 ms relay gave observers a speed changing in steps of
        // +-30% (measured live, 2026-11-23), which the mount's gait and the rider on its saddle
        // showed as bouncing. False when there is none fresh or while rebasing.
        bool SampleValues(uint64_t playerId, const KindInfo &info, const float *shown, ULONGLONG now, uint8_t *values, bool *rebasing) {
            *rebasing = false;
            std::lock_guard lock(gRemoteMutex);
            const auto it = gRemote.find(playerId);
            if (it == gRemote.end()) {
                return false;
            }
            Remote &remote     = it->second;
            const auto &history = remote.history[IndexOf(info.kind)];
            const double preciseNow = PreciseMs();
            if (history.empty() || preciseNow - history.back().arrival > kFreshMs) {
                return false;
            }
            const double renderAt = preciseNow - kRenderDelayMs;
            size_t later             = 0;
            while (later < history.size() && history[later].at <= renderAt) {
                ++later;
            }
            if (later == 0 || later == history.size()) {
                // Before the first (a stretch starting) or past the last (late blocks): that one.
                std::memcpy(values, history[later == 0 ? 0 : history.size() - 1].packed, info.packed);
            }
            else {
                const Sample &a = history[later - 1];
                const Sample &b = history[later];
                const float t   = static_cast<float>(renderAt - a.at) / static_cast<float>(b.at - a.at);
                std::memcpy(values, a.packed, info.packed);
                for (const size_t at : {info.riderAt, info.mountAt}) {
                    if (at == kNoField) {
                        continue;
                    }
                    float pa[3], pb[3];
                    std::memcpy(pa, a.packed + at, sizeof(pa));
                    std::memcpy(pb, b.packed + at, sizeof(pb));
                    for (int i = 0; i < 3; ++i) {
                        pa[i] += (pb[i] - pa[i]) * t;
                    }
                    std::memcpy(values + at, pa, sizeof(pa));
                }
                // The mount's angles (+0xE0, radians), the shorter way round.
                if (const size_t at = info.kind == MovementKind::Riding ? PackedAt(kRiding, 0xE0) : PackedAt(kFlying, 0xE0); at != kNoField) {
                    float ea[3], eb[3];
                    std::memcpy(ea, a.packed + at, sizeof(ea));
                    std::memcpy(eb, b.packed + at, sizeof(eb));
                    for (int i = 0; i < 3; ++i) {
                        float d = eb[i] - ea[i];
                        d -= 6.2831853f * std::floor((d + 3.14159265f) / 6.2831853f);
                        ea[i] += d * t;
                    }
                    std::memcpy(values + at, ea, sizeof(ea));
                }
            }
            float rider[3];
            std::memcpy(rider, values + info.riderAt, sizeof(rider));
            if (!Rebase(playerId, remote, rider, shown, now)) {
                *rebasing = true;
                return false;
            }
            for (const size_t at : {info.riderAt, info.mountAt}) {
                if (at == kNoField) {
                    continue;
                }
                float position[3];
                std::memcpy(position, values + at, sizeof(position));
                for (int i = 0; i < 3; ++i) {
                    position[i] += remote.offset[i];
                }
                std::memcpy(values + at, position, sizeof(position));
            }
            return true;
        }

        // The movement feed of this server tick (SetMovementFeeds), by player.
        std::mutex gFeedMutex;
        std::unordered_map<uint64_t, MovementFeed> gFeeds;
        ULONGLONG gFeedsAt = 0;

        // The player's feed for this tick; false without one (no samples: a replay, the bot standing,
        // the switch off), and then the latest part 2 block is used as before.
        bool FeedOf(uint64_t playerId, MovementFeed *feed) {
            if (!Core::TestSwitches::gMovementFeed.load(std::memory_order_relaxed)) {
                return false;
            }
            std::lock_guard lock(gFeedMutex);
            if (GetTickCount64() - gFeedsAt > 250) {
                return false;
            }
            const auto it = gFeeds.find(playerId);
            if (it == gFeeds.end()) {
                return false;
            }
            *feed = it->second;
            return true;
        }

        // The feed's block, rebased like TakeValues' (a replay moved elsewhere). False while rebasing.
        bool FeedValues(uint64_t playerId, const KindInfo &info, const MovementFeed &feed, const float *shown, ULONGLONG now, uint8_t *values, bool *rebasing) {
            *rebasing = false;
            if (feed.size != info.packed) {
                return false;
            }
            std::memcpy(values, feed.packed, info.packed);
            std::lock_guard lock(gRemoteMutex);
            Remote &remote = gRemote[playerId];
            float rider[3];
            std::memcpy(rider, values + info.riderAt, sizeof(rider));
            if (!Rebase(playerId, remote, rider, shown, now)) {
                *rebasing = true;
                return false;
            }
            for (const size_t at : {info.riderAt, info.mountAt}) {
                if (at == kNoField) {
                    continue;
                }
                float position[3];
                std::memcpy(position, values + at, sizeof(position));
                for (int i = 0; i < 3; ++i) {
                    position[i] += remote.offset[i];
                }
                std::memcpy(values + at, position, sizeof(position));
            }
            return true;
        }

        bool ReadAgent(uintptr_t agent, uintptr_t *recv, float *position, int64_t *clock) {
            __try {
                *recv = *reinterpret_cast<const uintptr_t *>(agent + 0xBC8);
                if (!*recv || *reinterpret_cast<const uintptr_t *>(*recv + 8) != agent) {
                    return false;
                }
                std::memcpy(position, reinterpret_cast<const void *>(agent + 0x94), 12);
                // The agent's own container clock; without one, our own agent's (SetServerClock).
                if (!ReadContainerClock(agent, clock)) {
                    *clock = gServerClockMs.load(std::memory_order_relaxed);
                }
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        bool ReadPosition(uintptr_t agent, float *position) {
            __try {
                std::memcpy(position, reinterpret_cast<const void *>(agent + 0x94), 12);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        // A teleport nobody acknowledges (our characters have no game client): answered as the
        // client's "teleport done" would. Returns the teleport state, -1 without a teleport controller.
        int AcknowledgeTeleport(uintptr_t agent) {
            __try {
                const uintptr_t tp = *reinterpret_cast<const uintptr_t *>(agent + 0x6A8);
                if (!tp) {
                    return -1;
                }
                const int state = *reinterpret_cast<const int *>(tp + 0xC8);
                // Instant: before state 2 runs, the controller skips the client round trip (states 3
                // and 5) and goes 2 -> 6 -> 0 by itself; the controller never clears the flag
                // (0x140D7BAB0, docs/re/teleport_controller.md 4).
                if (state <= 2 && Core::TestSwitches::gInstantTeleport.load(std::memory_order_relaxed)) {
                    *reinterpret_cast<uint8_t *>(tp + 0xD5) = 1;
                }
                if (state == 5) {
                    *reinterpret_cast<uint8_t *>(tp + 0xD4) = 1;
                }
                if (state == 6 && *reinterpret_cast<const int *>(tp + 0xD0) == 6) {
                    *reinterpret_cast<int *>(tp + 0xD0) = 0;
                }
                return state;
            }
            __except (AVATARMP_EXCEPT) {
                return -1;
            }
        }

        bool UpdateContext(uintptr_t agent) {
            __try {
                if (const uintptr_t comp = *reinterpret_cast<const uintptr_t *>(agent + 0x388)) {
                    reinterpret_cast<SelectContext_t>((*reinterpret_cast<void ***>(comp))[0xA8 / sizeof(void *)])(comp);
                }
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        // The sender's values into the character's own block, each changed one marked dirty as the
        // game's writers do (so the server relays the block to observers), then the receiver called
        // with that block, as the network layer does; then the movement context's update
        // (clone_context_tick.md 4).
        bool DriveBlock(uintptr_t agent, uintptr_t recv, const KindInfo &info, const uint8_t *values, const uint8_t *hdr, int *teleportState) {
            __try {
                const uintptr_t block = BlockOf(agent, info.descRva);
                if (!block) {
                    return false;
                }
                *teleportState = AcknowledgeTeleport(agent);
                uintptr_t extent = 0;
                for (size_t i = 0; i < info.fieldCount; ++i) {
                    extent = std::max<uintptr_t>(extent, info.fields[i].offset + info.fields[i].size);
                }
                size_t at = 0;
                for (size_t i = 0; i < info.fieldCount; ++i) {
                    const Field &field = info.fields[i];
                    const void *source = values + at;
                    at += field.size;
                    void *target = reinterpret_cast<void *>(block + field.offset);
                    if (std::memcmp(target, source, field.size) == 0) {
                        continue;
                    }
                    std::memcpy(target, source, field.size);
                    *reinterpret_cast<uint8_t *>(block + field.offset - 8) = 1;
                    // Only a node of the block (a pointer into it, see WriteSlots): never one of another kind.
                    if (const uintptr_t node = *reinterpret_cast<const uintptr_t *>(block + field.offset - 0x10); node >= block && node < block + extent && IsOwnNode(node)) {
                        gMarkDirty(node);
                    }
                    else if (gForeignNodes.fetch_add(1) < 5) {
                        Core::Trace("move: movement block %p field +%x: node %p is not the block's own, not marked", reinterpret_cast<void *>(block), static_cast<unsigned>(field.offset),
                            reinterpret_cast<void *>(*reinterpret_cast<const uintptr_t *>(block + field.offset - 0x10)));
                    }
                }
                if (info.kind == MovementKind::OnFoot) {
                    // No moving platform: ids differ between games.
                    std::memset(reinterpret_cast<void *>(block + 0x3A8), 0, 16);
                }
                reinterpret_cast<Recv_t>(gBase + info.recvRva)(recv, hdr, reinterpret_cast<const void *>(block));
                // The context update the server's agent pass would run (harmless if it runs too).
                if (const uintptr_t comp = *reinterpret_cast<const uintptr_t *>(agent + 0x388)) {
                    reinterpret_cast<SelectContext_t>((*reinterpret_cast<void ***>(comp))[0xA8 / sizeof(void *)])(comp);
                }
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        // On-foot blocks reach observers only as forwarded copies of what their owner sent the server
        // (desc+0xCC == 1, docs/re/native/replication.md 6.4): the dirty block we write is applied to
        // the server's agent but never relayed, and every replica stood idle. So a copy of the block
        // is put in the agent's record forward list, as the server's receive 0x142A74870 does with a
        // peer's message; the record's full-state collect 0x142A91FF0 sends it, and 0x142A4B2E0 frees
        // it. The list is emptied before that collect in the same tick, so the copies wait in
        // gPendingForward and go in right before the collect (CollectStateHook).
        constexpr uintptr_t kNewOnFootBlockRva = 0xF06E550; // (bool) -> a block 9 instance, 0x3F0 bytes
        constexpr uintptr_t kGrowForwardRva    = 0x2A90F70; // (list, capacity)
        constexpr uintptr_t kRecordForward     = 0x150;     // entries (0x50 bytes), +8 count, +0xC capacity
        constexpr uintptr_t kRecordHasForward  = 0x2C9;
        constexpr size_t kForwardEntry         = 0x50;
        using NewBlock_t                       = uintptr_t(__fastcall *)(char);
        using GrowList_t                       = void(__fastcall *)(uintptr_t, uint32_t);
        // Live switches (console: w at the addresses traced by Forward's first call).
        uint32_t gForwardOnFoot = 1;
        uint32_t gForwardTag    = 0; // entry +0x48 (0x10568 in our own player's payloads: unknown)

        constexpr uintptr_t kCollectStateRva = 0x2A91FF0; // (replication, record)
        constexpr uint8_t kCollectStateStart[] = {0x40, 0x53, 0x41, 0x56, 0x48, 0x83, 0xEC, 0x38, 0x48, 0x8B, 0x59, 0x08};
        using CollectState_t                 = void(__fastcall *)(uintptr_t, uintptr_t);
        using DeleteBlock_t                  = void(__fastcall *)(uintptr_t, int);
        CollectState_t CollectState_original = nullptr;
        struct PendingForward {
            uintptr_t copy;
            ULONGLONG at;
        };
        std::mutex gForwardMutex;
        std::unordered_map<uintptr_t, std::vector<PendingForward>> gPendingForward; // by record
        std::atomic<uint32_t> gForwardsSent {0};

        void DeleteBlock(uintptr_t copy) {
            __try {
                (*reinterpret_cast<DeleteBlock_t *const *>(copy))[0](copy, 1);
            }
            __except (AVATARMP_EXCEPT) {
            }
        }

        bool PushForward(uintptr_t record, uintptr_t copy) {
            __try {
                uint32_t &count         = *reinterpret_cast<uint32_t *>(record + kRecordForward + 8);
                const uint32_t capacity = *reinterpret_cast<const uint32_t *>(record + kRecordForward + 0xC) & 0x7FFFFFFF;
                if (capacity < count + 1) {
                    reinterpret_cast<GrowList_t>(gBase + kGrowForwardRva)(record + kRecordForward, std::max<uint32_t>(count + 1, count + (count + 1) / 2));
                }
                uint8_t *entry = reinterpret_cast<uint8_t *>(*reinterpret_cast<const uintptr_t *>(record + kRecordForward)) + count * kForwardEntry;
                std::memset(entry, 0, kForwardEntry);
                std::memcpy(entry + 0x40, &copy, 8);
                std::memcpy(entry + 0x48, &gForwardTag, 4);
                ++count;
                *reinterpret_cast<uint8_t *>(record + kRecordHasForward) = 1;
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        void __fastcall CollectStateHook(uintptr_t replication, uintptr_t record) {
            std::vector<PendingForward> pending;
            {
                std::lock_guard lock(gForwardMutex);
                if (const auto it = gPendingForward.find(record); it != gPendingForward.end()) {
                    pending.swap(it->second);
                    gPendingForward.erase(it);
                }
                // Copies of records that went away (their agent despawned): freed, not pushed.
                const ULONGLONG now = GetTickCount64();
                for (auto it = gPendingForward.begin(); it != gPendingForward.end();) {
                    auto &list = it->second;
                    while (!list.empty() && now - list.front().at > 2000) {
                        DeleteBlock(list.front().copy);
                        list.erase(list.begin());
                    }
                    it = list.empty() ? gPendingForward.erase(it) : std::next(it);
                }
            }
            for (const auto &forward : pending) {
                if (PushForward(record, forward.copy)) {
                    gForwardsSent.fetch_add(1);
                }
                else {
                    DeleteBlock(forward.copy);
                }
            }
            CollectState_original(replication, record);
        }

        uintptr_t CopyOnFootBlock(uintptr_t block, const KindInfo &info) {
            __try {
                const uintptr_t copy = reinterpret_cast<NewBlock_t>(gBase + kNewOnFootBlockRva)(0);
                if (!copy) {
                    return 0;
                }
                for (size_t i = 0; i < info.fieldCount; ++i) {
                    const Field &field = info.fields[i];
                    std::memcpy(reinterpret_cast<void *>(copy + field.offset), reinterpret_cast<const void *>(block + field.offset), field.size);
                    *reinterpret_cast<uint8_t *>(copy + field.offset - 8) = 1;
                }
                return copy;
            }
            __except (AVATARMP_EXCEPT) {
                return 0;
            }
        }

        bool ReadRecord(uintptr_t agent, uintptr_t descRva, uintptr_t *block, uintptr_t *record) {
            __try {
                *block  = BlockOf(agent, descRva);
                *record = *reinterpret_cast<const uintptr_t *>(agent + 0x7A8);
                return *block && *record;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        bool ForwardOnFoot(uintptr_t agent, const KindInfo &info) {
            static bool traced = false;
            if (!traced) {
                traced = true;
                Core::Trace("move: on-foot forward switch at %p, entry tag at %p", static_cast<void *>(&gForwardOnFoot), static_cast<void *>(&gForwardTag));
            }
            if (!gForwardOnFoot || !CollectState_original) {
                return false;
            }
            uintptr_t block = 0, record = 0;
            if (!ReadRecord(agent, info.descRva, &block, &record)) {
                return false;
            }
            const uintptr_t copy = CopyOnFootBlock(block, info);
            if (!copy) {
                return false;
            }
            std::lock_guard lock(gForwardMutex);
            auto &list = gPendingForward[record];
            if (list.size() >= 8) { // not collected: drop the oldest
                DeleteBlock(list.front().copy);
                list.erase(list.begin());
            }
            list.push_back({copy, GetTickCount64()});
            return true;
        }

        void MakeHeader(uint8_t *hdr, int64_t clock) {
            std::memset(hdr, 0, 0x50);
            std::memcpy(hdr + 0x20, &clock, 8);
            std::memcpy(hdr + 0x28, &clock, 8);
            hdr[0x44] = 1;
        }

        void MarkDriven(uint64_t playerId, ULONGLONG now) {
            std::lock_guard lock(gRemoteMutex);
            gRemote[playerId].drivenAt = now; // fed players have no part 2 entry otherwise
        }
    } // namespace

    namespace {
        void ReadReplicationState(uintptr_t serverAgent, uintptr_t server, uintptr_t replica, int *listening, uint64_t *listeners, uint8_t *dirty, float *replicaAt) {
            __try {
                const uintptr_t container = *reinterpret_cast<const uintptr_t *>(serverAgent + 0x7A8);
                *listening                = *reinterpret_cast<const int *>(container + 0x308);
                *listeners                = *reinterpret_cast<const uint64_t *>(container + 0xC8);
                *dirty                    = server ? *reinterpret_cast<const uint8_t *>(server + 0x10) : 0xFF;
                if (replica) {
                    std::memcpy(replicaAt, reinterpret_cast<const void *>(replica + 0x94), 12);
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
            }
        }
    } // namespace

    std::string DescribeReplication(uintptr_t serverAgent, uintptr_t replica, MovementKind kind) {
        char line[512];
        const KindInfo *info = InfoOf(kind);
        if (!info || !Resolve()) {
            return "no block kind";
        }
        const uintptr_t server = BlockOf(serverAgent, info->descRva);
        const uintptr_t client = replica ? BlockOf(replica, info->descRva) : 0;
        uint8_t a[kMaxPacked] {}, b[kMaxPacked] {};
        const bool haveA = server && Pack(server, *info, a);
        const bool haveB = client && Pack(client, *info, b);
        size_t differ = 0;
        if (haveA && haveB) {
            size_t at = 0;
            for (size_t i = 0; i < info->fieldCount; ++i) {
                differ += std::memcmp(a + at, b + at, info->fields[i].size) != 0;
                at += info->fields[i].size;
            }
        }
        int listening = -1;
        uint8_t dirty = 0xFF;
        uint64_t listeners = 0;
        float riderServer[3] {}, riderClient[3] {}, replicaAt[3] {};
        ReadReplicationState(serverAgent, server, replica, &listening, &listeners, &dirty, replicaAt);
        if (haveA && info->riderAt != kNoField) {
            std::memcpy(riderServer, a + info->riderAt, 12);
        }
        if (haveB && info->riderAt != kNoField) {
            std::memcpy(riderClient, b + info->riderAt, 12);
        }
        std::snprintf(line, sizeof(line),
            "%s block: server %p, replica %p (%s); %zu of %zu fields differ; server rider %.1f %.1f %.1f, replica's block rider %.1f %.1f %.1f, replica at %.1f %.1f %.1f; server container +0x308 %d, "
            "+0xC8 %llx, block dirty %u",
            MovementKindName(kind), reinterpret_cast<void *>(server), reinterpret_cast<void *>(client), replica ? "found" : "none", differ, info->fieldCount, riderServer[0], riderServer[1], riderServer[2],
            riderClient[0], riderClient[1], riderClient[2], replicaAt[0], replicaAt[1], replicaAt[2], listening, static_cast<unsigned long long>(listeners), dirty);
        return line;
    }

    int SettleTeleport(uintptr_t agent) {
        if (!agent || !Resolve()) {
            return -1;
        }
        const int state = AcknowledgeTeleport(agent);
        UpdateContext(agent);
        return state;
    }

    int TeleportState(uintptr_t agent) {
        __try {
            const uintptr_t tp = agent ? *reinterpret_cast<const uintptr_t *>(agent + 0x6A8) : 0;
            return tp ? *reinterpret_cast<const int *>(tp + 0xC8) : -1;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {
            return -1;
        }
    }

    void SetServerClock(int64_t ms) {
        gServerClockMs.store(ms, std::memory_order_relaxed);
    }

    bool ReadContainerClock(uintptr_t agent, int64_t *ms) {
        // The container's clock, as the server stamps what it sends (replication.md 6.1:
        // (*(C+0x50))(*(C+0x58), *(C+0x10)), 0x140FA50A0 here; measured live: +500 per 500 ms,
        // while C+0x320, used before, is the last receipt and stood still).
        using Clock_t = int64_t(__fastcall *)(uintptr_t, uintptr_t);
        __try {
            const uintptr_t container = agent ? *reinterpret_cast<const uintptr_t *>(agent + 0x7A8) : 0;
            const auto clockFn        = container ? *reinterpret_cast<const Clock_t *>(container + 0x50) : nullptr;
            if (!clockFn) {
                return false;
            }
            *ms = clockFn(*reinterpret_cast<const uintptr_t *>(container + 0x58), *reinterpret_cast<const uintptr_t *>(container + 0x10));
            return true;
        }
        __except (AVATARMP_EXCEPT) {
            return false;
        }
    }

    uintptr_t StateBlockOf(uintptr_t agent, uintptr_t descRva) {
        return agent && Resolve() ? BlockOf(agent, descRva) : 0;
    }

    // --- Extra state blocks (docs/re/native/state_blocks.md): written by the owner's game for its
    // own agent, never by us before. 14: where the player looks or aims (a world point); 82: its
    // movement input intensity (0 still, ~1.1 running, ~1.3 galloping). Sent as they are, field by
    // field, and written into the character's own blocks once per new message, dirty-marked. ---
    namespace {
        struct ExtraBlock {
            uint8_t tag;
            uintptr_t descRva;
        };
        constexpr ExtraBlock kExtraBlocks[] = {{14, 0x99A12B8}, {82, 0x99A1768}};
        constexpr size_t kMaxExtraBytes = 0x400;

        bool LooksLikeAddress(uint64_t value) {
            return value > 0x10000 && value < 0x7FFFFFFFFFFFull;
        }

        // The block's field slots ([block+0x18+offset, +slot size): node, dirty byte, value), from
        // its type descriptor (count +0xA0, metas *(+0x98), 0xC0 each, word +0xB0).
        int SlotsOf(uintptr_t descRva, uint32_t *offsets, uint32_t *sizes, int max) {
            __try {
                const uintptr_t desc  = *reinterpret_cast<const uintptr_t *>(gBase + descRva);
                const int count       = desc ? *reinterpret_cast<const int *>(desc + 0xA0) : 0;
                const uintptr_t metas = desc ? *reinterpret_cast<const uintptr_t *>(desc + 0x98) : 0;
                int n                 = 0;
                for (int f = 0; f < count && n < max && metas; ++f) {
                    const uint32_t word = *reinterpret_cast<const uint32_t *>(metas + f * 0xC0 + 0xB0);
                    offsets[n]          = word & 0xFFFF;
                    sizes[n]            = word >> 16;
                    ++n;
                }
                return n;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return 0;
            }
        }

        // The block's slots, copied out with addresses zeroed (they are this game's).
        size_t ReadSlots(uintptr_t block, const uint32_t *offsets, const uint32_t *sizes, int n, uint8_t *out) {
            __try {
                size_t at = 0;
                for (int f = 0; f < n; ++f) {
                    if (at + sizes[f] > kMaxExtraBytes) {
                        return 0;
                    }
                    std::memcpy(out + at, reinterpret_cast<const void *>(block + 0x18 + offsets[f]), sizes[f]);
                    for (uint32_t q = 0; q + 8 <= sizes[f]; q += 8) {
                        uint64_t value;
                        std::memcpy(&value, out + at + q, 8);
                        if (LooksLikeAddress(value)) {
                            std::memset(out + at + q, 0, 8);
                        }
                    }
                    at += sizes[f];
                }
                return at;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return 0;
            }
        }

        // Into the character's block, field by field, as the game's writers do: the value, then the
        // dirty byte after each of the field's nodes, then the nodes marked. A node is a pointer into
        // the block itself: block+8 for a plain field, deeper for a nested one (block 14's aim
        // target: block+0x40), both measured live (core/live_console.h). Any other pointer is a
        // value of ours (an entity, a string), kept and never marked: marking one wrote into it and
        // walked garbage (heap corruption, then a freeze or a crash). A field without a node is not
        // the block's (block 82's second field reads another object's "New Pin"): left alone and
        // counted in *foreign.
        bool WriteSlots(uintptr_t block, const uint32_t *offsets, const uint32_t *sizes, int n, const uint8_t *in, size_t length, int *foreign) {
            __try {
                uintptr_t extent = 0;
                for (int f = 0; f < n; ++f) {
                    extent = std::max<uintptr_t>(extent, 0x18 + offsets[f] + sizes[f]);
                }
                const auto isNode = [block, extent](uint64_t v) {
                    return v >= block && v < block + extent;
                };
                size_t at = 0;
                for (int f = 0; f < n; ++f) {
                    if (at + sizes[f] > length) {
                        return false;
                    }
                    const uintptr_t slot = block + 0x18 + offsets[f];
                    uintptr_t nodes[8] {};
                    uint32_t nodeAt[8] {};
                    int nodeCount = 0;
                    for (uint32_t q = 0; q + 8 <= sizes[f] && nodeCount < 8; q += 8) {
                        const uint64_t v = *reinterpret_cast<const uint64_t *>(slot + q);
                        if (isNode(v)) {
                            nodes[nodeCount]    = v;
                            nodeAt[nodeCount++] = q;
                            q += 8; // its dirty byte's qword
                        }
                    }
                    if (!nodeCount) {
                        ++*foreign;
                        at += sizes[f];
                        continue;
                    }
                    bool changed = false;
                    for (uint32_t q = 0; q + 8 <= sizes[f]; q += 8) {
                        bool skip = false;
                        for (int k = 0; k < nodeCount && !skip; ++k) {
                            skip = q == nodeAt[k] || q == nodeAt[k] + 8; // a node and its dirty byte
                        }
                        const uint64_t mine = *reinterpret_cast<const uint64_t *>(slot + q);
                        uint64_t theirs     = 0;
                        std::memcpy(&theirs, in + at + q, 8);
                        // A pointer of ours, one of theirs (a sender's are zeroed, unless it is not one
                        // of ours: security_audit_2026-12-10.md H3), a NaN, or unchanged.
                        if (skip || LooksLikeAddress(mine) || LooksLikeAddress(theirs) || !AnimRecords::PlainQword(theirs) || mine == theirs) {
                            continue;
                        }
                        std::memcpy(reinterpret_cast<void *>(slot + q), in + at + q, 8);
                        changed = true;
                    }
                    if (changed) {
                        for (int k = 0; k < nodeCount; ++k) {
                            *reinterpret_cast<uint8_t *>(slot + nodeAt[k] + 8) = 1;
                            gMarkDirty(nodes[k]);
                        }
                    }
                    at += sizes[f];
                }
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        std::mutex gExtraMutex;
        std::string gLocalExtra[std::size(kExtraBlocks)];
        bool gLocalExtraNew = false;
        struct RemoteExtra {
            std::string data;
            uint32_t seq = 0, fedSeq = 0;
        };
        std::unordered_map<uint64_t, RemoteExtra> gRemoteExtra;
    } // namespace

    void CaptureLocalExtraBlocks(uintptr_t localAgent) {
        if (!localAgent || !Resolve()) {
            return;
        }
        for (size_t i = 0; i < std::size(kExtraBlocks); ++i) {
            uint32_t offsets[64], sizes[64];
            const int n = SlotsOf(kExtraBlocks[i].descRva, offsets, sizes, 64);
            const uintptr_t block = n ? BlockOf(localAgent, kExtraBlocks[i].descRva) : 0;
            uint8_t bytes[kMaxExtraBytes];
            const size_t length = block ? ReadSlots(block, offsets, sizes, n, bytes) : 0;
            if (!length) {
                continue;
            }
            std::string value(reinterpret_cast<const char *>(bytes), length);
            std::lock_guard lock(gExtraMutex);
            if (value != gLocalExtra[i]) {
                gLocalExtra[i]  = std::move(value);
                gLocalExtraNew  = true;
            }
        }
    }

    std::string TakeLocalExtraBlocks() {
        std::lock_guard lock(gExtraMutex);
        if (!gLocalExtraNew) {
            return {};
        }
        gLocalExtraNew = false;
        // u8 version 1, then per block: u8 tag, u16 length, bytes.
        std::string out(1, '\x01');
        for (size_t i = 0; i < std::size(kExtraBlocks); ++i) {
            if (gLocalExtra[i].empty()) {
                continue;
            }
            const uint16_t length = static_cast<uint16_t>(gLocalExtra[i].size());
            out.push_back(static_cast<char>(kExtraBlocks[i].tag));
            out.append(reinterpret_cast<const char *>(&length), 2);
            out.append(gLocalExtra[i]);
        }
        return out;
    }

    void ApplyRemoteExtraBlocks(uint64_t playerId, const std::string &data) {
        if (data.size() < 1 || data[0] != 1) {
            return;
        }
        std::lock_guard lock(gExtraMutex);
        auto &remote = gRemoteExtra[playerId];
        remote.data  = data;
        ++remote.seq;
    }

    bool DriveExtraBlocks(uintptr_t agent, uint64_t playerId) {
        if (!agent || !Resolve()) {
            return false;
        }
        std::string data;
        {
            std::lock_guard lock(gExtraMutex);
            const auto it = gRemoteExtra.find(playerId);
            if (it == gRemoteExtra.end() || it->second.seq == it->second.fedSeq) {
                return false;
            }
            it->second.fedSeq = it->second.seq;
            data              = it->second.data;
        }
        size_t at = 1;
        bool wrote = false;
        while (at + 3 <= data.size()) {
            const uint8_t tag = static_cast<uint8_t>(data[at]);
            uint16_t length   = 0;
            std::memcpy(&length, data.data() + at + 1, 2);
            at += 3;
            if (at + length > data.size()) {
                break;
            }
            for (const auto &extra : kExtraBlocks) {
                if (extra.tag != tag) {
                    continue;
                }
                uint32_t offsets[64], sizes[64];
                const int n           = SlotsOf(extra.descRva, offsets, sizes, 64);
                const uintptr_t block = n ? BlockOf(agent, extra.descRva) : 0;
                int foreign = 0;
                if (block && WriteSlots(block, offsets, sizes, n, reinterpret_cast<const uint8_t *>(data.data() + at), length, &foreign)) {
                    wrote = true;
                }
                if (foreign && gForeignNodes.fetch_add(1) < 5) {
                    Core::Trace("move: block %u of %p: %d fields without the block's own node, left alone", tag, reinterpret_cast<void *>(agent), foreign);
                }
            }
            at += length;
        }
        return wrote;
    }

    void ForgetRemoteExtraBlocks(uint64_t playerId) {
        std::lock_guard lock(gExtraMutex);
        gRemoteExtra.erase(playerId);
    }

    const char *MovementKindName(MovementKind kind) {
        switch (kind) {
        case MovementKind::OnFoot: return "on foot";
        case MovementKind::Riding: return "riding";
        case MovementKind::Flying: return "flying";
        default: return "none";
        }
    }

    void CaptureLocalMovement(uintptr_t localAgent) {
        if (!localAgent || !Resolve()) {
            return;
        }
        // The active context's block (its writer only runs for that one); on foot otherwise, as before.
        const int type          = ActiveContextType(localAgent);
        const MovementKind kind = type == 8 ? MovementKind::Riding : (type == 7 ? MovementKind::Flying : MovementKind::OnFoot);
        const KindInfo &info    = *InfoOf(kind);
        const uintptr_t block   = BlockOf(localAgent, info.descRva);
        uint8_t packed[kMaxPacked] {};
        if (!block || !Pack(block, info, packed)) {
            return;
        }
        std::lock_guard lock(gLocalMutex);
        if (kind != gLocalKind) {
            Core::Trace("move: our movement block is now %s (context type %d)", MovementKindName(kind), type);
            gLocalKind      = kind;
            gLocalNew       = true;
            gLocalSampleNew = true;
            gLocalTakenAt   = PreciseMs();
        }
        if (std::memcmp(packed, gLocal, info.packed) != 0) {
            std::memcpy(gLocal, packed, info.packed);
            gLocalNew       = true;
            gLocalSampleNew = true;
            gLocalTakenAt   = PreciseMs();
        }
    }

    std::string TakeLocalMovement() {
        std::lock_guard lock(gLocalMutex);
        const KindInfo *info = InfoOf(gLocalKind);
        if (!gLocalNew || !info) {
            return {};
        }
        gLocalNew = false;
        std::string out;
        out.push_back(static_cast<char>(kVersion));
        out.push_back(static_cast<char>(gLocalKind));
        const uint32_t taken = static_cast<uint32_t>(static_cast<uint64_t>(gLocalTakenAt));
        out.append(reinterpret_cast<const char *>(&taken), sizeof(taken));
        out.append(reinterpret_cast<const char *>(gLocal), info->packed);
        return out;
    }

    bool TakeLocalMovementSample(LocalMovementSample &out) {
        std::lock_guard lock(gLocalMutex);
        const KindInfo *info = InfoOf(gLocalKind);
        if (!gLocalSampleNew || !info || info->packed > sizeof(out.packed)) {
            return false;
        }
        gLocalSampleNew = false;
        out.kind        = static_cast<uint8_t>(gLocalKind);
        out.size        = static_cast<uint8_t>(info->packed);
        out.takenMs     = gLocalTakenAt;
        out.ageMs       = std::max(0.0, PreciseMs() - gLocalTakenAt);
        std::memcpy(out.packed, gLocal, info->packed);
        std::memcpy(out.position, gLocal + info->riderAt, sizeof(out.position));
        return true;
    }

    bool ValidMovementBlock(uint8_t kind, const uint8_t *packed, size_t size) {
        const KindInfo *info = InfoOf(static_cast<MovementKind>(kind));
        uint32_t badField    = 0;
        if (!info || !packed || size != info->packed) {
            return false;
        }
        if (!PlainBlock(*info, packed, &badField)) {
            static std::atomic<int> traces {0};
            if (traces.fetch_add(1) < 20) {
                Core::Trace("move: %s movement sample dropped: field +0x%x holds a value no game writes (NaN, an address, a byte out of range; 0xffff: a position outside the world)",
                    MovementKindName(static_cast<MovementKind>(kind)), badField);
            }
            return false;
        }
        return true;
    }

    void SetMovementFeeds(const MovementFeed *feeds, size_t count) {
        std::lock_guard lock(gFeedMutex);
        gFeeds.clear();
        for (size_t i = 0; i < count; ++i) {
            gFeeds[feeds[i].playerId] = feeds[i];
        }
        gFeedsAt = GetTickCount64();
    }

    void ApplyRemoteMovement(uint64_t playerId, const std::string &data) {
        if (data.size() < 2) {
            return;
        }
        const uint8_t version   = static_cast<uint8_t>(data[0]);
        const MovementKind kind = static_cast<MovementKind>(static_cast<uint8_t>(data[1]));
        const KindInfo *info    = InfoOf(kind);
        const size_t header     = version == kVersion ? 6 : 2;
        if (!info || data.size() != header + info->packed || (version != kVersion && version != kVersionV3 && !(version == kVersionV2 && kind == MovementKind::OnFoot))) {
            return;
        }
        const uint8_t *payload = reinterpret_cast<const uint8_t *>(data.data()) + header;
        if (uint32_t badField = 0; !PlainBlock(*info, payload, &badField)) {
            static std::atomic<int> traces {0};
            if (traces.fetch_add(1) < 20) {
                Core::Trace("move: %s block of player %llu dropped: field +0x%x holds a value no game writes (NaN, an address, a byte out of range; 0xffff: a position outside the world)",
                    MovementKindName(kind), static_cast<unsigned long long>(playerId), badField);
            }
            return;
        }
        uint32_t taken32       = 0;
        if (version == kVersion) {
            std::memcpy(&taken32, data.data() + 2, sizeof(taken32));
        }
        const ULONGLONG now = GetTickCount64();
        std::lock_guard lock(gRemoteMutex);
        auto &remote  = gRemote[playerId];
        auto &latest  = remote.latest[IndexOf(kind)];
        std::memcpy(latest.packed, payload, info->packed);
        latest.at       = now;
        auto &history        = remote.history[IndexOf(kind)];
        const double arrival = PreciseMs();
        if (!history.empty() && arrival - history.back().arrival > kFreshMs) {
            history.clear(); // a new stretch of this kind: nothing to interpolate from before it
        }
        double at = arrival;
        auto &timing = remote.timing[IndexOf(kind)];
        if (version == kVersion) {
            // When the sender's game took it, on our clock: its time (unwrapped) plus the smallest
            // transit seen, which may creep up 0.1% of the elapsed time (the clocks drift apart). Sent
            // blocks are then played at the pace they were taken, whatever the network and the
            // server's 10 ms tick did to their arrivals.
            const double sender = timing.known ? timing.sender + static_cast<int32_t>(taken32 - static_cast<uint32_t>(static_cast<uint64_t>(timing.sender))) : static_cast<double>(taken32);
            const double transit = arrival - sender;
            timing.offset        = timing.known ? std::min(timing.offset + 0.001 * (arrival - timing.arrival), transit) : transit;
            timing.sender        = sender;
            timing.arrival       = arrival;
            timing.known         = true;
            at                   = sender + timing.offset;
        }
        else if (!history.empty() && kind == MovementKind::Riding) {
            // Version 3 (recordings before 2026-11-23), riding: when the sender's game took the
            // block, from the distance since the last one over its own speed (+0x1B8, m/s): timed by
            // their arrivals (quantized by the server's 10 ms tick) a steady 12.7 m/s gallop read
            // 10.8-15.3 m/s. That speed is smoothed (6.7 m/s read while the horse slowed to 3), so
            // the estimate is kept within 25 ms of the arrival: left free, it fell 110 ms behind and
            // caught up at once when the horse stopped, which stood the replica still for 1.5 s.
            const Sample &last = history.back();
            const size_t speedAt = PackedAt(kRiding, 0x1B8);
            float s0 = 0, s1 = 0, p0[3], p1[3];
            std::memcpy(&s0, last.packed + speedAt, 4);
            std::memcpy(&s1, payload + speedAt, 4);
            std::memcpy(p0, last.packed + info->riderAt, sizeof(p0));
            std::memcpy(p1, payload + info->riderAt, sizeof(p1));
            const float speed = 0.5f * (std::fabs(s0) + std::fabs(s1));
            if (speed > 2.0f) {
                const double taken = std::clamp(static_cast<double>(Distance(p0, p1) / speed) * 1000.0, 15.0, 250.0);
                at                 = std::clamp(last.at + taken, arrival - 25.0, arrival + 25.0);
            }
        }
        if (!history.empty()) {
            at = std::max(at, history.back().at + 1.0);
        }
        if (history.empty() || history.back().arrival < arrival) {
            history.emplace_back();
            if (history.size() > kHistory) {
                history.pop_front();
            }
        }
        history.back().at      = at;
        history.back().arrival = arrival;
        std::memcpy(history.back().packed, payload, info->packed);
        ++latest.seq;
        remote.lastKind = kind;
        remote.lastAt   = now;
    }

    void ForgetRemoteMovement(uint64_t playerId) {
        std::lock_guard lock(gRemoteMutex);
        gRemote.erase(playerId);
    }

    bool LatestRemoteMovement(uint64_t playerId, MovementKind *kind, uint64_t *ageMs) {
        if (MovementFeed feed; FeedOf(playerId, &feed) && feed.latestKind) {
            *kind  = static_cast<MovementKind>(feed.latestKind);
            *ageMs = feed.latestAgeMs;
            return true;
        }
        std::lock_guard lock(gRemoteMutex);
        const auto it = gRemote.find(playerId);
        if (it == gRemote.end() || !it->second.lastAt) {
            return false;
        }
        *kind  = it->second.lastKind;
        *ageMs = GetTickCount64() - it->second.lastAt;
        return true;
    }

    bool ReadOnFootBlockPosition(uintptr_t agent, float *position) {
        if (!agent || !Resolve()) {
            return false;
        }
        const uintptr_t block = BlockOf(agent, InfoOf(MovementKind::OnFoot)->descRva);
        if (!block) {
            return false;
        }
        __try {
            std::memcpy(position, reinterpret_cast<const void *>(block + 0x48), 12);
            return true;
        }
        __except (AVATARMP_EXCEPT) {
            return false;
        }
    }

    bool InitOnFootForward() {
        const auto base   = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        const auto target = base + kCollectStateRva;
        if (std::memcmp(reinterpret_cast<const void *>(target), kCollectStateStart, sizeof(kCollectStateStart)) != 0) {
            Core::Trace("move: record collect %p does not start as expected: on-foot blocks not forwarded", reinterpret_cast<void *>(target));
            return false;
        }
        const MH_STATUS status = MH_CreateHook(reinterpret_cast<void *>(target), reinterpret_cast<void *>(&CollectStateHook), reinterpret_cast<void **>(&CollectState_original));
        if (status == MH_OK) {
            MH_EnableHook(reinterpret_cast<void *>(target));
        }
        Core::Trace("move: record collect at %p hooked: %s", reinterpret_cast<void *>(target), status == MH_OK ? "yes" : "no");
        return status == MH_OK;
    }

    bool DriveOnFoot(uintptr_t agent, uint64_t playerId, const float *shown, float *placed) {
        float heading = 0.0f;
        return DriveOnFoot(agent, playerId, shown, placed, &heading);
    }

    bool DriveOnFoot(uintptr_t agent, uint64_t playerId, const float *shown, float *placed, float *heading) {
        *heading = std::numeric_limits<float>::quiet_NaN();
        if (!gToggleNativeMove.load() || !agent || !Resolve()) {
            return false;
        }
        const KindInfo &info = *InfoOf(MovementKind::OnFoot);
        const ULONGLONG now  = GetTickCount64();
        uint8_t values[kMaxPacked];
        bool rebasing = false;
        // The feed: this tick's sample of the player's stream at the presentation time, block and
        // heading from one sample (docs/design/sync.md). A new block every tick, identical while the
        // player stands (the observers' RemotePose then keeps getting even snapshots, no long
        // segment to crawl over when they move again).
        MovementFeed feed;
        const bool fed = FeedOf(playerId, &feed);
        if (fed) {
            if (feed.kind != static_cast<uint8_t>(MovementKind::OnFoot) || !FeedValues(playerId, info, feed, shown, now, values, &rebasing)) {
                return false;
            }
            // The reset flag only on a real warp: the owner's game sets it after any pause over
            // 100 ms, and the observers' RemotePose then snaps instead of interpolating
            // (docs/re/native/replication.md 2.2); our feed has no pauses.
            values[Shared::Sync::LayoutOf(Shared::Sync::MoveKind::OnFoot)->resetAt] = feed.reset ? 1 : 0;
            *heading = feed.heading;
        }
        else if (!TakeValues(playerId, info, shown, now, values, &rebasing)) {
            return false;
        }
        uintptr_t recv = 0;
        float position[3] {};
        int64_t clock = 0;
        if (!ReadAgent(agent, &recv, position, &clock)) {
            return false;
        }
        // Far from where it is (a respawn, a teleport, the first block): moved there the old way.
        float target[3];
        std::memcpy(target, values + info.riderAt, 12);
        const float gap = Distance(target, position);
        if (!std::isfinite(gap) || gap > 20.0f) {
            return false;
        }
        alignas(16) uint8_t hdr[0x50];
        MakeHeader(hdr, clock);
        int teleportState = -1;
        const bool ok     = DriveBlock(agent, recv, info, values, hdr, &teleportState);
        float entity[3] {};
        if (ok) {
            ReadPosition(agent, entity);
        }
        static ULONGLONG lastTrace = 0;
        if (!ok || now - lastTrace >= 5000) {
            lastTrace       = now;
            const float ex = entity[0] - target[0], ez = entity[2] - target[2];
            Core::Trace("move: player %llu's block given to %p: %s (teleport state %d, entity %.2f m from the block; %s)", static_cast<unsigned long long>(playerId), reinterpret_cast<void *>(agent),
                ok ? "done" : "CRASHED (caught)", teleportState, std::sqrt(ex * ex + ez * ez),
                fed ? (feed.held ? "feed, held past the newest sample" : "feed, sampled at the presentation time") : "latest part 2 block");
        }
        if (!ok) {
            gToggleNativeMove = false; // the old way from now on
            return false;
        }
        const bool forwarded = ForwardOnFoot(agent, info);
        static ULONGLONG lastForwardTrace = 0;
        if (now - lastForwardTrace >= 5000) {
            lastForwardTrace = now;
            Core::Trace("move: player %llu's on-foot block forwarded to observers: %s (%u put in records so far)", static_cast<unsigned long long>(playerId), forwarded ? "yes" : "no", gForwardsSent.load());
        }
        std::memcpy(placed, target, 12);
        MarkDriven(playerId, now);
        return true;
    }

    DriveResult DriveMounted(uintptr_t agent, uint64_t playerId, MovementKind kind, const float *shown, MountedDrive *drive) {
        const KindInfo *info = InfoOf(kind);
        if (!agent || !info || kind == MovementKind::OnFoot || !Resolve()) {
            return DriveResult::Failed;
        }
        const ULONGLONG now = GetTickCount64();
        uint8_t values[kMaxPacked];
        bool rebasing = false, already = false;
        // Resampled: a new block every tick (SampleValues). Else (switch off, for A/B) the latest
        // as it arrived, once.
        // The feed first (one stream, one clock: the same buffer and delay as on foot); without one,
        // the part 2 blocks as before (recordings).
        if (MovementFeed feed; FeedOf(playerId, &feed)) {
            if (feed.kind != static_cast<uint8_t>(kind) || !FeedValues(playerId, *info, feed, shown, now, values, &rebasing)) {
                return rebasing ? DriveResult::Rebasing : DriveResult::Stale;
            }
        }
        else if (const bool resample = Core::TestSwitches::gRideResample.load();
                 !(resample ? SampleValues(playerId, *info, shown, now, values, &rebasing) : TakeValues(playerId, *info, shown, now, values, &rebasing, &already))) {
            return rebasing ? DriveResult::Rebasing : DriveResult::Stale;
        }
        // A block is handed to the receiver once, when it arrives, as the guest's own game sends it:
        // handed again every tick with a new time, the rider stood still for a tick then jumped to
        // the next block, which observers' interpolation showed as a back-and-forth (2026-11-21).
        // Between blocks only the movement context runs.
        if (already) {
            UpdateContext(agent);
            return DriveResult::Held;
        }
        std::memcpy(drive->riderBlock, values + info->riderAt, sizeof(drive->riderBlock));
        std::memcpy(drive->mountBlock, values + info->mountAt, sizeof(drive->mountBlock));
        uintptr_t recv = 0;
        float position[3] {};
        int64_t clock = 0;
        if (!ReadAgent(agent, &recv, position, &clock)) {
            return DriveResult::Failed;
        }
        alignas(16) uint8_t hdr[0x50];
        MakeHeader(hdr, clock);
        if (!DriveBlock(agent, recv, *info, values, hdr, &drive->teleportState)) {
            Core::Trace("move: player %llu's %s block to %p CRASHED (caught)", static_cast<unsigned long long>(playerId), MovementKindName(kind), reinterpret_cast<void *>(agent));
            return DriveResult::Failed;
        }
        MarkDriven(playerId, now);
        return DriveResult::Driven;
    }

    bool IsNativelyMoved(uint64_t playerId) {
        std::lock_guard lock(gRemoteMutex);
        const auto it = gRemote.find(playerId);
        return it != gRemote.end() && GetTickCount64() - it->second.drivenAt < 300;
    }
} // namespace AvatarMP::Game
