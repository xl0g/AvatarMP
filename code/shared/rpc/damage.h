#pragma once

#include <networking/rpc/rpc.h>

#include <cstdint>

namespace AvatarMP::Shared::RPC {
    // PvP, decided on the shooter's game (docs/re/weapons.md section 6.2): health its character of
    // the victim lost there. Client -> server: targetId names the victim's PlayerEntity; server ->
    // the victim's client: targetId is theirs, sourceId the shooter's.
    struct Damage {
        static constexpr auto kIdentifier = FW_RPC_IDENTIFIER("AvatarMP::Damage");

        uint64_t targetId = 0;
        uint64_t sourceId = 0;
        float amount      = 0.0f;

        void Serialize(MafiaNet::BitStream *bs, bool write) {
            bs->Serialize(write, targetId);
            bs->Serialize(write, sourceId);
            bs->Serialize(write, amount);
        }
    };
} // namespace AvatarMP::Shared::RPC
