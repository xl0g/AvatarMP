#pragma once

#include <networking/rpc/rpc.h>

#include <cstdint>

namespace AvatarMP::Shared::RPC {
    // Server -> one player's client: something done to their own character, from chat commands
    // (/tp, /heal, /revive).
    struct PlayerAction {
        static constexpr auto kIdentifier = FW_RPC_IDENTIFIER("AvatarMP::PlayerAction");

        enum Kind : uint8_t {
            Teleport = 1, // to position/heading
            Heal     = 2, // health back to full
            Revive   = 3, // back to life where it is (or healed when alive)
        };

        uint8_t kind = 0;
        float position[3] {};
        float heading = 0.0f;

        void Serialize(MafiaNet::BitStream *bs, bool write) {
            bs->Serialize(write, kind);
            bs->Serialize(write, position[0]);
            bs->Serialize(write, position[1]);
            bs->Serialize(write, position[2]);
            bs->Serialize(write, heading);
        }
    };
} // namespace AvatarMP::Shared::RPC
