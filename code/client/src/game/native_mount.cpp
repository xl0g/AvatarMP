#include <utils/safe_win32.h>

#include "native_mount.h"

#include "server_world.h"

#include "core/crash.h"
#include "core/trace.h"
#include "sdk/agent.h"
#include "sdk/call.h"
#include "sdk/patterns.h"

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

        using ByMc_t       = void(__fastcall *)(uintptr_t);
        using IsMounted_t  = bool(__fastcall *)(uintptr_t);
        using Assign_t     = void(__fastcall *)(uintptr_t, uintptr_t);
        using Release_t    = void(__fastcall *)(uintptr_t, const int *);
        using ToRecord_t   = uintptr_t(__fastcall *)(uintptr_t);
        using MountUp_t    = void(__fastcall *)(uintptr_t, uintptr_t, const int *);

        template <typename T>
        T Fn(uintptr_t address) {
            return reinterpret_cast<T>(address);
        }

        // The agent's server (or client) mounting component, checked against its agent.
        uintptr_t McOf(uintptr_t agent) {
            __try {
                const SDK::C_MountComponent *mc = SDK::C_Agent::From(agent)->GetMount();
                return mc && mc->GetAgent() == agent ? SDK::AddressOf(mc) : 0;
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
        gBase     = SDK::GameBase();
        gUsable   = true;
        const SDK::Patterns &addresses = SDK::Addresses();
        const std::pair<const char *, uintptr_t> steps[] = {{"MountUpRequest", addresses.Mount_UpRequest}, {"DismountRequest", addresses.Mount_DismountRequest},
            {"AssignOwnedMount", addresses.Mount_AssignOwned}, {"ReleaseSlot", addresses.Mount_ReleaseSlot}, {"AgentToRecord", addresses.Agent_ToSpawnRecord},
            {"IsMounted", addresses.Mount_IsMounted}, {"MountUp", addresses.Mount_Up}, {"RidingRecv", addresses.Block_RidingReceive},
            {"FlyingRecv", addresses.Block_FlyingReceive}};
        for (const auto &[name, address] : steps) {
            if (!address) {
                Core::Trace("ride: %s not found (sdk.addresses): native mounts off", name);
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
            const SDK::C_Entity *id = SDK::C_Agent::From(agent)->GetEntity();
            if (!id) {
                return false;
            }
            guid[0] = id->GetGuid().low;
            guid[1] = id->GetGuid().high;
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }

    int OwnType(uintptr_t mount) {
        __try {
            const SDK::C_MountComponent *mc = SDK::C_Agent::From(mount)->GetMount();
            return mc ? mc->GetOwnType() : -2;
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
                return Fn<IsMounted_t>(SDK::Addresses().Mount_IsMounted)(mc);
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        uintptr_t ReadMc(uintptr_t agent) {
            __try {
                return SDK::AddressOf(SDK::C_Agent::From(agent)->GetMount());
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
            return SDK::At<SDK::C_MountComponent>(McOf(agent))->GetType();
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
            const SDK::C_MountHandle *handle = SDK::At<SDK::C_MountComponent>(mc)->GetOwned(slot)->handle;
            const SDK::C_SpawnRecord *record = handle ? handle->GetRecord() : nullptr;
            const SDK::C_Entity *entity      = record ? record->GetHandle() : nullptr;
            return entity ? SDK::AddressOf(entity->GetAgent()) : 0;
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
            return Fn<ToRecord_t>(SDK::Addresses().Agent_ToSpawnRecord)(mount);
        }
        __except (AVATARMP_EXCEPT) {
            return 0;
        }
    }

    bool Assign(uintptr_t agent, uintptr_t record) {
        const uintptr_t mc = McOf(agent);
        if (!mc || !record || !gUsable) {
            return false;
        }
        __try {
            Fn<Assign_t>(SDK::Addresses().Mount_AssignOwned)(mc, record);
            return true;
        }
        __except (AVATARMP_EXCEPT) {
            return false;
        }
    }

    Release ReleaseSlot(uintptr_t agent, int slot) {
        const uintptr_t mc = McOf(agent);
        if (!mc || !gUsable || slot < 0 || slot > 1) {
            return Release::Crashed;
        }
        __try {
            const SDK::C_MountHandle *handle = SDK::At<SDK::C_MountComponent>(mc)->GetOwned(slot)->handle;
            if (!handle || !handle->GetRecord()) {
                return Release::Empty;
            }
            // The release looks the mount up in the MC's own spawn manager (0x140EBEFB0(*(mc+0x210), ..)
            // reads it unchecked): never set for a character, it is not called (riding.md 5).
            if (!SDK::At<SDK::C_MountComponent>(mc)->GetSpawnManager()) {
                return Release::NoSpawnManager;
            }
            const int which = slot;
            Fn<Release_t>(SDK::Addresses().Mount_ReleaseSlot)(mc, &which);
            return Release::Released;
        }
        __except (AVATARMP_EXCEPT) {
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
            Fn<ByMc_t>(SDK::Addresses().Mount_UpRequest)(mc);
            return true;
        }
        __except (AVATARMP_EXCEPT) {
            return false;
        }
    }

    bool MountUpDirect(uintptr_t agent, uintptr_t mount, int upType) {
        if (!gUsable || !McOf(agent) || !mount) {
            return false;
        }
        Core::Crumb("native mount up", agent, mount);
        __try {
            Fn<MountUp_t>(SDK::Addresses().Mount_Up)(agent, mount, &upType);
            return true;
        }
        __except (AVATARMP_EXCEPT) {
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
            Fn<ByMc_t>(SDK::Addresses().Mount_DismountRequest)(mc);
            return true;
        }
        __except (AVATARMP_EXCEPT) {
            return false;
        }
    }

    uintptr_t ContextRva(uintptr_t agent) {
        __try {
            const SDK::C_AgentController *ctrl = SDK::C_Agent::From(agent)->GetController();
            const uintptr_t ctx                = ctrl ? ctrl->GetContext() : 0;
            return ctx ? SDK::VtableOf(ctx) - gBase : 0;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {
            return 0;
        }
    }

    uintptr_t ControllerHandle(uintptr_t agent) {
        __try {
            return SDK::AddressOf(SDK::C_Agent::From(agent)->GetFaction());
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {
            return 0;
        }
    }

    bool ReadPosition(uintptr_t agent, float *position) {
        __try {
            std::memcpy(position, &SDK::C_Agent::From(agent)->GetPosition(), sizeof(float) * 3);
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
            const SDK::C_Agent *agent = SDK::C_Agent::From(replica);
            std::memcpy(out.position, &agent->GetPosition(), sizeof(out.position));
            const SDK::C_CharacterState *cs = agent->GetCharacterState();
            const SDK::C_RidingState *rs    = cs ? cs->GetRidingState(type) : nullptr;
            out.flag                        = rs ? rs->GetRiding() : -1;
            if (rs) {
                std::memcpy(out.matrixAt, &rs->GetMountMatrix().m[12], sizeof(out.matrixAt));
            }
            if (const SDK::C_MountComponent *mc = agent->GetMount()) {
                out.partner[0] = mc->GetPartnerGuid().low;
                out.partner[1] = mc->GetPartnerGuid().high;
                out.type       = mc->GetType();
            }
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }
} // namespace AvatarMP::Game::NativeMount
