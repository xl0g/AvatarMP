#pragma once

#include <networking/channels.h>

#include <cstdint>

// AvatarMP's ordering channels, above the Framework's (networking/channels.h, 0..6). RakNet orders and
// sequences per channel: a sequenced message older than the newest one seen on its channel is
// dropped, and one arriving behind a lost ReliableOrdered message on its channel waits for the
// retransmission (head-of-line blocking, docs/design/kcdc_study.md finding 3). So:
//   - Framework::Networking::Channel::Presentation (6) carries only reliable ordered presentation
//     events (shots, arrows),
//   - each lossy high-rate stream has a channel of its own, with no reliable message on it, so a
//     loss in one never holds back or drops another.
// The movement sample itself travels on the Framework transform channel (0) inside the player's
// entity (docs/design/sync.md); AnimationState part 2 is kept for recordings made before it.
namespace AvatarMP::Shared::Net {
    using Framework::Networking::Channel;

    constexpr Channel kAnimationChannel      = static_cast<Channel>(8);  // AnimationState part 0
    constexpr Channel kMountAnimationChannel = static_cast<Channel>(9);  // part 1
    constexpr Channel kMovementChannel       = static_cast<Channel>(10); // part 2 (recordings)
    constexpr Channel kExtraBlocksChannel    = static_cast<Channel>(11); // part 3

    // The channel of an AnimationState part (0..3).
    constexpr Channel AnimationPartChannel(uint8_t part) {
        return part == 0 ? kAnimationChannel : part == 1 ? kMountAnimationChannel : part == 2 ? kMovementChannel : kExtraBlocksChannel;
    }

    static_assert(Framework::Networking::ToOrderingChannel(kAnimationChannel) > Framework::Networking::ToOrderingChannel(Channel::Presentation));
    static_assert(Framework::Networking::ToOrderingChannel(kExtraBlocksChannel) < 32, "RakNet has 32 ordering channels");
} // namespace AvatarMP::Shared::Net
