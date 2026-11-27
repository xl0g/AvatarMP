#pragma once

#include <networking/rpc/rpc.h>

#include <cstdint>

namespace AvatarMP::Shared::RPC {
    // The world's time of day, one clock for everyone. The game runs its day in phases of different
    // speeds, so the server keeps no clock of its own: one player's game (the keeper, the first one
    // in the world) reports its time every few seconds, the server sends it to everyone (at once to a
    // player entering the world), and each game sets its own clock to it when it has drifted.
    //   server -> client: `hour` to follow (negative: none yet), `frozen`, `keeper` (report yours).
    //   client -> server: the keeper's own time (`hour`).
    struct WorldTime {
        static constexpr auto kIdentifier = FW_RPC_IDENTIFIER("AvatarMP::WorldTime");

        float hour     = -1.0f; // 0..24
        uint8_t frozen = 0;
        uint8_t keeper = 0;

        void Serialize(MafiaNet::BitStream *bs, bool write) {
            bs->Serialize(write, hour);
            bs->Serialize(write, frozen);
            bs->Serialize(write, keeper);
        }
    };
} // namespace AvatarMP::Shared::RPC
