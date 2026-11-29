#pragma once

#include <networking/rpc/rpc.h>

#include <cstdint>

namespace AvatarMP::Shared::RPC {
    // server -> client: open the character creator (ui/creator.html). Sent on joining to an account
    // the server keeps no look for (players.db): its first time on this server.
    struct OpenCreator {
        static constexpr auto kIdentifier = FW_RPC_IDENTIFIER("AvatarMP::OpenCreator");

        uint8_t firstJoin = 1;

        void Serialize(MafiaNet::BitStream *bs, bool write) {
            bs->Serialize(write, firstJoin);
        }
    };
} // namespace AvatarMP::Shared::RPC
