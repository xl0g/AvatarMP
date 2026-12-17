#pragma once

#include <cstdint>

namespace AvatarMP::Shared {
    // The AvatarMP wire protocol. Raise it with every change an older peer would misread: the sync
    // stream's layout, an RPC's payload, a replicated field. The server refuses a client of another
    // protocol when it connects (shared/version_policy.h, Features::Security::SecurityModule), with a
    // message telling the player to update.
    //
    // The Framework's build token does not catch it: it compares only the major component of the mod
    // version (AvatarMP::Version::rel), which is 0 for every 0.x release.
    //
    // 1  the clients before this number existed: they send no version at all.
    // 2  one movement stream on the owner's clock (ff5fb6b), animation on its own channels (3f34f3c).
    // 3  PlayerEntity::emote, the game emote a player plays.
    constexpr uint32_t kProtocolVersion = 3;
} // namespace AvatarMP::Shared
