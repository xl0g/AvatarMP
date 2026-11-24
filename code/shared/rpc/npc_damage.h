#pragma once

#include <networking/rpc/rpc.h>

#include <cstdint>

namespace AvatarMP::Shared::RPC {
    // Health a server NPC (WorldNpcEntity) lost on a game that does not simulate it: client -> server,
    // then server -> its simulator, whose game takes it off the NPC. Nobody simulating it: the server
    // takes it off the entity's health itself.
    struct NpcDamage {
        static constexpr auto kIdentifier = FW_RPC_IDENTIFIER("AvatarMP::NpcDamage");

        uint64_t npcId = 0;
        float amount   = 0.0f;

        void Serialize(MafiaNet::BitStream *bs, bool write) {
            bs->Serialize(write, npcId);
            bs->Serialize(write, amount);
        }
    };
} // namespace AvatarMP::Shared::RPC
