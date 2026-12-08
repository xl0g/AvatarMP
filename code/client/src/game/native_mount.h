#pragma once

#include <cstdint>

// The game's own mount steps for a remote player's character, as the host does them for a co-op
// guest (docs/re/guest_requests_mounts.md 2, 5.2; mounts.md 1.3, 2.2): an owned mount in the
// character's slot, the guest's mount-up and dismount requests, the slot released. Plus the reads
// the mount adapter checks its work with. Every call is guarded; no state but resolved addresses.
// Types: 0 ikran (banshee, slot 0), 1 direhorse (slot 1).
namespace AvatarMP::Game::NativeMount {
    // The functions' first bytes checked against this build, once. False: none of them is called.
    bool Resolve();

    // The NPC config an owned mount of a type is spawned from (a mount config: cfg+0x7A8 = type).
    const char *ConfigFor(int type);
    // That type's config made no mount: the next candidate from now on.
    void ConfigRefused(int type);

    // --- Game's server thread ---
    bool ReadGuid(uintptr_t agent, uint64_t guid[2]);
    // A mount NPC's own mount type (*(*(M+0x278)+0x34)): 0/1, -1 not a mount, -2 unreadable.
    int OwnType(uintptr_t mount);
    // IsMounted(mc) 0x1428F7CF0; the type ridden (mc+0x30) or -1.
    bool IsMounted(uintptr_t agent);
    int MountedType(uintptr_t agent);
    // The live mount in an owned-mount slot (mc+0x248+slot*0x50), or 0.
    uintptr_t SlotAgent(uintptr_t agent, int slot);
    // AgentToRecord 0x140D7A420.
    uintptr_t RecordOf(uintptr_t mount);
    // AssignOwnedMount(mc, record) 0x140A8F830: the mount becomes the character's own, in its slot.
    bool Assign(uintptr_t agent, uintptr_t record);
    // Release of a slot (0x140BD5DA0(mc, &slot)).
    enum class Release : uint8_t { Released, Empty, NoSpawnManager, Crashed };
    Release ReleaseSlot(uintptr_t agent, int slot);
    const char *ReleaseName(Release result);
    // The guest's mount-up request (MountUpRequest 0x140B3F000: slot 0, else slot 1, MountUp(&6)).
    bool RequestMountUp(uintptr_t agent);
    // MountUp(rider, mount, &upType) 0x140B7C290, when the request cannot pick our mount.
    bool MountUpDirect(uintptr_t agent, uintptr_t mount, int upType);
    // The guest's dismount request (DismountRequest 0x140B3E550: Dismount when mounted).
    bool RequestDismount(uintptr_t agent);

    // Checks (server or client agents).
    uintptr_t ContextRva(uintptr_t agent);       // *(*(agent+0x388)+0x1C0) vtable, RVA
    uintptr_t ControllerHandle(uintptr_t agent); // *(agent+0x488)
    bool ReadPosition(uintptr_t agent, float *position);

    // Server context vtables (clone_context_tick.md 6, mounts_v2.md 1.1).
    constexpr uintptr_t kServerOnFootContextRva = 0x5B75E70;
    constexpr uintptr_t kServerRidingContextRva = 0x5B761E0;
    // Client remote contexts on an observer (riding.md 1).
    constexpr uintptr_t kRemoteRidingContextRva = 0x6438CA8;
    constexpr uintptr_t kRemoteFlyingContextRva = 0x6437A58;

    // --- Client: a rider's replica on this client (the observer) ---
    struct ReplicaRiding {
        uintptr_t contextRva = 0;
        int flag             = -1;   // rs+4 (cs+0x50 ground, +0x48 flying): set by mode-2/3 snapshots
        uint64_t partner[2] {};      // its client MC's mount GUID (+0x18/+0x20)
        int type             = -1;   // MC +0x30
        bool mounted         = false;
        float position[3] {};
        float matrixAt[3] {};        // rs+0x90's translation row (+0xC0): where the riding context puts the mount
    };
    bool ReadReplica(uintptr_t replica, int type, ReplicaRiding &out);
} // namespace AvatarMP::Game::NativeMount
