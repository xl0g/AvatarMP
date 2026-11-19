#include <utils/safe_win32.h>

#include "guest_movement.h"

#include "core/trace.h"
#include "toggles.h"

#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <unordered_map>

namespace AvatarMP::Game {
    namespace {
        uintptr_t gBase = 0;

        // The on-foot block's value fields (docs/re/guest_requests_mounts.md 1.3,
        // docs/re/clone_context_tick.md 2), in this order on the network. Left out: the moving
        // platform (+0x3A8..: ids differ between games).
        struct Field {
            uint16_t offset;
            uint16_t size;
        };
        constexpr Field kOnFoot[] = {{0x48, 12}, {0x68, 8}, {0x80, 4}, {0x98, 1}, {0xB0, 1}, {0xC8, 1}, {0xE0, 1}, {0xF8, 4}, {0x110, 4}, {0x128, 4},
            {0x160, 8}, {0x178, 4}, {0x190, 4}, {0x1A8, 4}, {0x220, 4}, {0x238, 1}, {0x250, 1}, {0x268, 1}, {0x280, 1}, {0x390, 1},
            {0x298, 4}, {0x2B0, 4}, {0x2C8, 4}, {0x2E0, 8}, {0x2F8, 4}, {0x310, 4}, {0x328, 4}, {0x30, 1}};
        constexpr size_t kPacked = [] {
            size_t total = 0;
            for (const auto &field : kOnFoot) {
                total += field.size;
            }
            return total;
        }();
        constexpr uint8_t kVersion   = 2;
        constexpr uint8_t kKindOnFoot = 2;
        constexpr size_t kBlockSize  = 0x400;

        constexpr uintptr_t kOnFootDescRva   = 0x99A12B0; // block type descriptor (u16 id at +0xD4)
        constexpr uintptr_t kServerClockRva  = 0x99A1590;
        constexpr uintptr_t kGetBlockRva     = 0x94D4E0;
        constexpr uintptr_t kOnFootRecvRva   = 0x1082D00;

        using GetBlock_t = uintptr_t(__fastcall *)(uintptr_t, uint16_t);
        using MarkDirty_t = void(__fastcall *)(uintptr_t);
        using SelectContext_t = void(__fastcall *)(uintptr_t);
        MarkDirty_t gMarkDirty = nullptr;
        using Recv_t     = void(__fastcall *)(uintptr_t, const void *, const void *);
        GetBlock_t gGetBlock = nullptr;
        Recv_t gOnFootRecv   = nullptr;
        bool gResolved       = false;
        bool gUsable         = false;

        bool Resolve() {
            if (gResolved) {
                return gUsable;
            }
            gResolved = true;
            gBase     = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
            // Fixed addresses of this game build (the build is checked at start, application.cpp).
            const uintptr_t getBlock = gBase + kGetBlockRva;
            const uintptr_t recv     = gBase + kOnFootRecvRva;
            gGetBlock   = reinterpret_cast<GetBlock_t>(getBlock);
            gMarkDirty  = reinterpret_cast<MarkDirty_t>(gBase + 0x90A9B0);
            gOnFootRecv = reinterpret_cast<Recv_t>(recv);
            gUsable     = true;
            Core::Trace("move: on-foot receiver %p, GetBlock %p", reinterpret_cast<void *>(recv), reinterpret_cast<void *>(getBlock));
            return gUsable;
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

        uintptr_t OnFootBlock(uintptr_t agent) {
            __try {
                const uintptr_t container = *reinterpret_cast<const uintptr_t *>(agent + 0x7A8);
                const uint16_t id         = BlockId(kOnFootDescRva);
                return container && id ? gGetBlock(container, id) : 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return 0;
            }
        }

        bool Pack(uintptr_t block, uint8_t *out) {
            __try {
                size_t at = 0;
                for (const auto &field : kOnFoot) {
                    std::memcpy(out + at, reinterpret_cast<const void *>(block + field.offset), field.size);
                    at += field.size;
                }
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        // Local, as last read.
        std::mutex gLocalMutex;
        uint8_t gLocal[kPacked] {};
        bool gLocalNew = false;

        // Remote, latest per player.
        struct Remote {
            uint8_t packed[kPacked] {};
            ULONGLONG at        = 0;
            ULONGLONG drivenAt  = 0;
        };
        std::mutex gRemoteMutex;
        std::unordered_map<uint64_t, Remote> gRemote;

        bool CallReceiver(uintptr_t recv, const uint8_t *hdr, const uint8_t *block) {
            __try {
                gOnFootRecv(recv, hdr, block);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        bool ReadAgent(uintptr_t agent, uintptr_t *recv, float *position, int64_t *clock) {
            __try {
                *recv = *reinterpret_cast<const uintptr_t *>(agent + 0xBC8);
                if (!*recv || *reinterpret_cast<const uintptr_t *>(*recv + 8) != agent) {
                    return false;
                }
                std::memcpy(position, reinterpret_cast<const void *>(agent + 0x94), 12);
                const auto *clockPtr = *reinterpret_cast<const int64_t *const *>(gBase + kServerClockRva);
                *clock               = clockPtr ? *clockPtr : 0;
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        void ReadDiagnostics(uintptr_t agent, int *control, int *mode, uintptr_t *context, uintptr_t *vtable) {
            __try {
                *control              = *reinterpret_cast<const int *>(agent + 0x510);
                *mode                 = *reinterpret_cast<const int *>(agent + 0x514);
                const uintptr_t holder = *reinterpret_cast<const uintptr_t *>(agent + 0x388);
                *context              = holder ? *reinterpret_cast<const uintptr_t *>(holder + 0x1C0) : 0;
                *vtable               = *context ? *reinterpret_cast<const uintptr_t *>(*context) : 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
            }
        }

        // The sender's values into the character's own block, each changed one marked dirty as the
        // game's writers do (so the server relays the block to observers), then the receiver called
        // with that block, as the network layer does; then the movement context's update.
        struct Drive {
            int teleportState = -1;
            float entity[3] {};
        };

        bool DriveBlock(uintptr_t agent, uintptr_t recv, const uint8_t *values, const uint8_t *hdr, Drive *drive) {
            __try {
                const uintptr_t block = OnFootBlock(agent);
                if (!block) {
                    return false;
                }
                // A teleport nobody acknowledges (our characters have no game client): answered as the
                // client's "teleport done" would.
                if (const uintptr_t tp = *reinterpret_cast<const uintptr_t *>(agent + 0x6A8)) {
                    const int state      = *reinterpret_cast<const int *>(tp + 0xC8);
                    drive->teleportState = state;
                    if (state == 5) {
                        *reinterpret_cast<uint8_t *>(tp + 0xD4) = 1;
                    }
                    if (state == 6 && *reinterpret_cast<const int *>(tp + 0xD0) == 6) {
                        *reinterpret_cast<int *>(tp + 0xD0) = 0;
                    }
                }
                size_t at = 0;
                for (const auto &field : kOnFoot) {
                    const void *source = values + at;
                    at += field.size;
                    void *target = reinterpret_cast<void *>(block + field.offset);
                    if (std::memcmp(target, source, field.size) == 0) {
                        continue;
                    }
                    std::memcpy(target, source, field.size);
                    *reinterpret_cast<uint8_t *>(block + field.offset - 8) = 1;
                    if (const uintptr_t node = *reinterpret_cast<const uintptr_t *>(block + field.offset - 0x10)) {
                        gMarkDirty(node);
                    }
                }
                // No moving platform: ids differ between games.
                std::memset(reinterpret_cast<void *>(block + 0x3A8), 0, 16);
                gOnFootRecv(recv, hdr, reinterpret_cast<const void *>(block));
                // The context update the server's agent pass would run (harmless if it runs too).
                if (const uintptr_t comp = *reinterpret_cast<const uintptr_t *>(agent + 0x388)) {
                    reinterpret_cast<SelectContext_t>((*reinterpret_cast<void ***>(comp))[0xA8 / sizeof(void *)])(comp);
                }
                std::memcpy(drive->entity, reinterpret_cast<const void *>(agent + 0x94), 12);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }
    } // namespace

    void CaptureLocalMovement(uintptr_t localAgent, bool mounted) {
        if (!localAgent || mounted || !Resolve()) {
            return;
        }
        const uintptr_t block = OnFootBlock(localAgent);
        uint8_t packed[kPacked];
        if (!block || !Pack(block, packed)) {
            return;
        }
        std::lock_guard lock(gLocalMutex);
        if (std::memcmp(packed, gLocal, kPacked) != 0) {
            std::memcpy(gLocal, packed, kPacked);
            gLocalNew = true;
        }
    }

    std::string TakeLocalMovement() {
        std::lock_guard lock(gLocalMutex);
        if (!gLocalNew) {
            return {};
        }
        gLocalNew = false;
        std::string out;
        out.push_back(static_cast<char>(kVersion));
        out.push_back(static_cast<char>(kKindOnFoot));
        out.append(reinterpret_cast<const char *>(gLocal), kPacked);
        return out;
    }

    void ApplyRemoteMovement(uint64_t playerId, const std::string &data) {
        if (data.size() != 2 + kPacked || static_cast<uint8_t>(data[0]) != kVersion || static_cast<uint8_t>(data[1]) != kKindOnFoot) {
            return;
        }
        std::lock_guard lock(gRemoteMutex);
        auto &remote = gRemote[playerId];
        std::memcpy(remote.packed, data.data() + 2, kPacked);
        remote.at = GetTickCount64();
    }

    void ForgetRemoteMovement(uint64_t playerId) {
        std::lock_guard lock(gRemoteMutex);
        gRemote.erase(playerId);
    }

    bool DriveOnFoot(uintptr_t agent, uint64_t playerId, float *placed) {
        if (!gToggleNativeMove.load() || !agent || !Resolve()) {
            return false;
        }
        const ULONGLONG now = GetTickCount64();
        uint8_t values[kPacked];
        {
            std::lock_guard lock(gRemoteMutex);
            const auto it = gRemote.find(playerId);
            if (it == gRemote.end() || now - it->second.at > 500) {
                return false;
            }
            std::memcpy(values, it->second.packed, kPacked);
        }
        uintptr_t recv = 0;
        float position[3] {};
        int64_t clock = 0;
        if (!ReadAgent(agent, &recv, position, &clock)) {
            return false;
        }
        // Far from where it is (a respawn, a teleport, the first block): moved there the old way.
        float target[3];
        std::memcpy(target, values, 12); // +0x48 comes first
        const float dx = target[0] - position[0], dy = target[1] - position[1], dz = target[2] - position[2];
        if (!std::isfinite(dx + dy + dz) || dx * dx + dy * dy + dz * dz > 20.0f * 20.0f) {
            return false;
        }
        alignas(16) uint8_t hdr[0x50] {};
        std::memcpy(hdr + 0x20, &clock, 8);
        std::memcpy(hdr + 0x28, &clock, 8);
        hdr[0x44] = 1;
        Drive drive;
        const bool ok = DriveBlock(agent, recv, values, hdr, &drive);
        static ULONGLONG lastTrace = 0;
        if (!ok || now - lastTrace >= 5000) {
            lastTrace = now;
            const float ex = drive.entity[0] - target[0], ez = drive.entity[2] - target[2];
            Core::Trace("move: player %llu's block given to %p: %s (teleport state %d, entity %.2f m from the block)", static_cast<unsigned long long>(playerId), reinterpret_cast<void *>(agent),
                ok ? "done" : "CRASHED (caught)", drive.teleportState, std::sqrt(ex * ex + ez * ez));
        }
        if (!ok) {
            gToggleNativeMove = false; // the old way from now on
            return false;
        }
        std::memcpy(placed, target, 12);
        std::lock_guard lock(gRemoteMutex);
        gRemote[playerId].drivenAt = now;
        return true;
    }

    bool IsNativelyMoved(uint64_t playerId) {
        std::lock_guard lock(gRemoteMutex);
        const auto it = gRemote.find(playerId);
        return it != gRemote.end() && GetTickCount64() - it->second.drivenAt < 300;
    }
} // namespace AvatarMP::Game
