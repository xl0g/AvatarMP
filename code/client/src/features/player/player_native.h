#pragma once

#include <cstdint>
#include <string>

// The native leave of a remote player's character: the game's own guest-leave path for a co-op
// client, run on our fake RServer_Client (docs/re/guest_disconnect.md, R1). Game's server thread
// only, from PlayerService::Update. Every call is guarded; nothing here keeps state across calls
// except the resolved addresses.
namespace AvatarMP::Features::Player::Native {
    // Patterns of the leave path, checked against their expected addresses once; false if any is
    // off (the leave then forgets the character without native calls, R2 without the close).
    bool Resolve();

    // The game's own flush of a client's packet list (0x1409D2250), the result released: our fake
    // clients are in the world's client list, nobody else drains them (docs/re/fake_client_v2.md 1).
    bool Drain(uintptr_t client);
    // Packets waiting on that client (client+0x670), -1 unreadable.
    int PacketsWaiting(uintptr_t client);

    enum class Gate : uint8_t {
        Ready,       // enter 13 may run now
        Wait,        // the game itself would wait (alive with pending profile operations)
        NoAgent,     // the client has no agent: nothing in the world, only the client to free
        Impossible,  // not a client we can close (unreadable, never added to a world)
    };
    // Step b of R1, with the T1 line in `trace`. Parks the persistence at 0xC if it is not.
    Gate CheckLeave(uintptr_t client, std::string &trace);
    // Step c: client+0x80 = 13 and enter 13 (0x14092AE20), which takes the agent out of the world
    // and releases the client's reference. T2: whether client+0xA0 is 0 afterwards.
    bool Close(uintptr_t client, std::string &trace);
    // T6: the character's GUID {kCharacterGuidTag, index} in the RogueServer's agent map (rs+0x3F0):
    // its index there, -1 once gone, -2 unreadable or not resolved.
    int FindAgentGuid(uintptr_t worldOwner, uint64_t index);
    // Steps g-i. The client's persistence component must still own the login data it was made
    // with (ownLogin); otherwise nothing is freed (R2). trace: T7 and the outcome.
    enum class FreeResult : uint8_t { Freed, Kept, Crashed };
    FreeResult Free(uintptr_t worldOwner, uintptr_t client, uintptr_t ownLogin, std::string &trace);
} // namespace AvatarMP::Features::Player::Native
