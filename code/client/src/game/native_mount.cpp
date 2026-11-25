#include <utils/safe_win32.h>

#include "native_mount.h"

#include "server_world.h"

#include "core/crash.h"
#include "core/trace.h"

#include <atomic>
#include <cstring>
#include <mutex>
#include <string>
#include <iterator>

namespace AvatarMP::Game::NativeMount {
    namespace {
        uintptr_t gBase = 0;
        bool gResolved  = false;
        bool gUsable    = false;

        // RVAs of this build (docs/re/guest_requests_mounts.md 6, mounts.md 8) and their first bytes
        // (read in afop_dump.exe).
        constexpr uintptr_t kMountUpRequestRva = 0xB3EFE0;
        constexpr uintptr_t kDismountRequestRva = 0xB3E530;
        constexpr uintptr_t kAssignRva          = 0xA8F810;
        constexpr uintptr_t kReleaseRva         = 0xBD5D80;
        constexpr uintptr_t kAgentToRecordRva   = 0xD7A400;
        constexpr uintptr_t kIsMountedRva       = 0x28F7CD0;
        constexpr uintptr_t kMountUpRva         = 0xB7C270;
        constexpr uintptr_t kRidingRecvRva      = 0x10849E0;
        constexpr uintptr_t kFlyingRecvRva      = 0x10825B0;

        struct Prologue {
            const char *name;
            uintptr_t rva;
            const char *bytes;
            size_t size;
        };
        const Prologue kPrologues[] = {
            {"MountUpRequest", kMountUpRequestRva, "\x40\x57\x48\x83\xEC\x20\x48\x8B\xF9\x48\x8B\x49\x08", 13},
            {"DismountRequest", kDismountRequestRva, "\x40\x53\x48\x83\xEC\x20\x48\x8B\xD9\x48\x8B\x49\x08", 13},
            {"AssignOwnedMount", kAssignRva, "\x40\x53\x55\x41\x56\x48\x83\xEC\x40\x4C\x8B\xF2", 12},
            {"ReleaseSlot", kReleaseRva, "\x40\x56\x57\x41\x56\x48\x83\xEC\x30\x48\x8B\xF9\x4C\x8B\xF2", 15},
            {"AgentToRecord", kAgentToRecordRva, "\x48\x8B\x81\xC0\x0A\x00\x00\x48\x85\xC0", 10},
            {"IsMounted", kIsMountedRva, "\x48\x8B\x41\x18\x48\x39\x05", 7},
            {"MountUp", kMountUpRva, "\x40\x53\x55\x56\x57\x41\x56\x41\x57\x48\x83\xEC\x58\x41", 14},
            {"RidingRecv", kRidingRecvRva, "\x48\x8B\xC4\x48\x89\x58\x18\x48\x89\x68\x20\x56\x57\x41\x55", 15},
            {"FlyingRecv", kFlyingRecvRva, "\x4C\x8B\xDC\x49\x89\x5B\x18\x49\x89\x6B\x20\x56\x57\x41\x54", 15},
        };

        bool PrologueIs(uintptr_t address, const char *bytes, size_t size) {
            __try {
                return std::memcmp(reinterpret_cast<const void *>(address), bytes, size) == 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        using ByMc_t       = void(__fastcall *)(uintptr_t);
        using IsMounted_t  = bool(__fastcall *)(uintptr_t);
        using Assign_t     = void(__fastcall *)(uintptr_t, uintptr_t);
        using Release_t    = void(__fastcall *)(uintptr_t, const int *);
        using ToRecord_t   = uintptr_t(__fastcall *)(uintptr_t);
        using MountUp_t    = void(__fastcall *)(uintptr_t, uintptr_t, const int *);

        template <typename T>
        T Fn(uintptr_t rva) {
            return reinterpret_cast<T>(gBase + rva);
        }

        // The agent's server (or client) mounting component, checked against its agent.
        uintptr_t McOf(uintptr_t agent) {
            __try {
                const uintptr_t mc = *reinterpret_cast<const uintptr_t *>(agent + 0x278);
                return mc && *reinterpret_cast<const uintptr_t *>(mc + 8) == agent ? mc : 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return 0;
            }
        }
    } // namespace

    bool Resolve() {
        if (gResolved) {
            return gUsable;
        }
        gResolved = true;
        gBase     = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        gUsable   = true;
        for (const auto &prologue : kPrologues) {
            if (!PrologueIs(gBase + prologue.rva, prologue.bytes, prologue.size)) {
                Core::Trace("ride: %s at %p does not have its expected first bytes: native mounts off", prologue.name, reinterpret_cast<void *>(gBase + prologue.rva));
                gUsable = false;
            }
        }
        Core::Trace("ride: native mount steps %s", gUsable ? "resolved" : "NOT usable");
        return gUsable;
    }

    namespace {
        // The mount config of each type, as the game's config database says (server_world.h
        // MountConfigOf); a name of ours only until the database is read. ("wildlife_banshee_friendly"
        // and "..._friendly_mounted" are wild ikrans: own mount type -1, refused, 2026-11-21.)
        std::string gConfigs[2] {"wildlife_banshee_mount", "wildlife_direhorse_friendly_mounted"};
        std::mutex gConfigsMutex;
    } // namespace

    const char *ConfigFor(int type) {
        const int t = type == 0 ? 0 : 1;
        std::lock_guard lock(gConfigsMutex);
        if (const std::string found = MountConfigOf(t); !found.empty() && found != gConfigs[t]) {
            Core::Trace("ride: %s mounts from the config database: %s", t == 0 ? "ikran" : "direhorse", found.c_str());
            gConfigs[t] = found;
        }
        return gConfigs[t].c_str();
    }

    void ConfigRefused(int type) {
        Core::Trace("ride: the %s config %s made no mount", type == 0 ? "ikran" : "direhorse", ConfigFor(type));
    }

    bool ReadGuid(uintptr_t agent, uint64_t guid[2]) {
        __try {
            const uintptr_t id = *reinterpret_cast<const uintptr_t *>(agent + 0x28);
            if (!id) {
                return false;
            }
            guid[0] = *reinterpret_cast<const uint64_t *>(id + 0x18);
            guid[1] = *reinterpret_cast<const uint64_t *>(id + 0x20);
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }

    int OwnType(uintptr_t mount) {
        __try {
            const uintptr_t mc = *reinterpret_cast<const uintptr_t *>(mount + 0x278);
            return mc ? *reinterpret_cast<const int *>(mc + 0x34) : -2;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {
            return -2;
        }
    }

    namespace {
        bool IsMountedMc(uintptr_t mc) {
            if (!mc || !gUsable) {
                return false;
            }
            __try {
                return Fn<IsMounted_t>(kIsMountedRva)(mc);
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        uintptr_t ReadMc(uintptr_t agent) {
            __try {
                return *reinterpret_cast<const uintptr_t *>(agent + 0x278);
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return 0;
            }
        }
    } // namespace

    bool IsMounted(uintptr_t agent) {
        return IsMountedMc(McOf(agent));
    }

    int MountedType(uintptr_t agent) {
        if (!IsMounted(agent)) {
            return -1;
        }
        __try {
            return *reinterpret_cast<const int *>(McOf(agent) + 0x30);
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {
            return -1;
        }
    }

    uintptr_t SlotAgent(uintptr_t agent, int slot) {
        const uintptr_t mc = McOf(agent);
        if (!mc || slot < 0 || slot > 1) {
            return 0;
        }
        __try {
            const uintptr_t handle = *reinterpret_cast<const uintptr_t *>(mc + 0x248 + static_cast<uintptr_t>(slot) * 0x50);
            const uintptr_t record = handle ? *reinterpret_cast<const uintptr_t *>(handle + 0x28) : 0;
            const uintptr_t entity = record ? *reinterpret_cast<const uintptr_t *>(record + 0x08) : 0;
            return entity ? *reinterpret_cast<const uintptr_t *>(entity + 0x28) : 0;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {
            return 0;
        }
    }

    uintptr_t RecordOf(uintptr_t mount) {
        if (!gUsable || !mount) {
            return 0;
        }
        __try {
            return Fn<ToRecord_t>(kAgentToRecordRva)(mount);
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {
            return 0;
        }
    }

    bool Assign(uintptr_t agent, uintptr_t record) {
        const uintptr_t mc = McOf(agent);
        if (!mc || !record || !gUsable) {
            return false;
        }
        __try {
            Fn<Assign_t>(kAssignRva)(mc, record);
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }

    Release ReleaseSlot(uintptr_t agent, int slot) {
        const uintptr_t mc = McOf(agent);
        if (!mc || !gUsable || slot < 0 || slot > 1) {
            return Release::Crashed;
        }
        __try {
            const uintptr_t handle = *reinterpret_cast<const uintptr_t *>(mc + 0x248 + static_cast<uintptr_t>(slot) * 0x50);
            if (!handle || !*reinterpret_cast<const uintptr_t *>(handle + 0x28)) {
                return Release::Empty;
            }
            // The release looks the mount up in the MC's own spawn manager (0x140EBEF90(*(mc+0x210), ..)
            // reads it unchecked): never set for a character, it is not called (riding.md 5).
            if (!*reinterpret_cast<const uintptr_t *>(mc + 0x210)) {
                return Release::NoSpawnManager;
            }
            const int which = slot;
            Fn<Release_t>(kReleaseRva)(mc, &which);
            return Release::Released;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {
            return Release::Crashed;
        }
    }

    const char *ReleaseName(Release result) {
        switch (result) {
        case Release::Released: return "released";
        case Release::Empty: return "empty";
        case Release::NoSpawnManager: return "not released (no spawn manager on the MC)";
        case Release::Crashed: return "CRASHED (caught)";
        }
        return "?";
    }

    bool RequestMountUp(uintptr_t agent) {
        const uintptr_t mc = McOf(agent);
        if (!mc || !gUsable) {
            return false;
        }
        __try {
            Fn<ByMc_t>(kMountUpRequestRva)(mc);
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }

    bool MountUpDirect(uintptr_t agent, uintptr_t mount, int upType) {
        if (!gUsable || !McOf(agent) || !mount) {
            return false;
        }
        Core::Crumb("native mount up", agent, mount);
        __try {
            Fn<MountUp_t>(kMountUpRva)(agent, mount, &upType);
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }

    bool RequestDismount(uintptr_t agent) {
        const uintptr_t mc = McOf(agent);
        if (!mc || !gUsable) {
            return false;
        }
        Core::Crumb("native dismount", agent, mc);
        __try {
            Fn<ByMc_t>(kDismountRequestRva)(mc);
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }

    uintptr_t ContextRva(uintptr_t agent) {
        __try {
            const uintptr_t ctrl = *reinterpret_cast<const uintptr_t *>(agent + 0x388);
            const uintptr_t ctx  = ctrl ? *reinterpret_cast<const uintptr_t *>(ctrl + 0x1C0) : 0;
            return ctx ? *reinterpret_cast<const uintptr_t *>(ctx) - gBase : 0;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {
            return 0;
        }
    }

    uintptr_t ControllerHandle(uintptr_t agent) {
        __try {
            return *reinterpret_cast<const uintptr_t *>(agent + 0x488);
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {
            return 0;
        }
    }

    bool ReadPosition(uintptr_t agent, float *position) {
        __try {
            std::memcpy(position, reinterpret_cast<const void *>(agent + 0x94), sizeof(float) * 3);
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }

    bool ReadReplica(uintptr_t replica, int type, ReplicaRiding &out) {
        Resolve();
        out.contextRva = ContextRva(replica);
        // (A client MC does not point back at its agent: read as it is.)
        out.mounted = IsMountedMc(ReadMc(replica));
        __try {
            std::memcpy(out.position, reinterpret_cast<const void *>(replica + 0x94), sizeof(out.position));
            const uintptr_t cs = *reinterpret_cast<const uintptr_t *>(replica + 0x1A8);
            const uintptr_t rs = cs ? *reinterpret_cast<const uintptr_t *>(cs + (type == 0 ? 0x48 : 0x50)) : 0;
            out.flag           = rs ? *reinterpret_cast<const uint8_t *>(rs + 4) : -1;
            if (rs) {
                std::memcpy(out.matrixAt, reinterpret_cast<const void *>(rs + 0xC0), sizeof(out.matrixAt));
            }
            const uintptr_t mc = *reinterpret_cast<const uintptr_t *>(replica + 0x278);
            if (mc) {
                out.partner[0] = *reinterpret_cast<const uint64_t *>(mc + 0x18);
                out.partner[1] = *reinterpret_cast<const uint64_t *>(mc + 0x20);
                out.type       = *reinterpret_cast<const int *>(mc + 0x30);
            }
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }
} // namespace AvatarMP::Game::NativeMount
