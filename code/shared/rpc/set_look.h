#pragma once

#include "shared/features/player/player_entity.h"

#include <networking/rpc/rpc.h>

namespace AvatarMP::Shared::RPC {
    // Client -> server: the look the player chose in the appearance editor. The server keeps it on
    // their PlayerEntity (and for their nickname, for the next time they join).
    struct SetLook {
        static constexpr auto kIdentifier = FW_RPC_IDENTIFIER("AvatarMP::SetLook");

        Entities::PlayerLook look;

        void Serialize(MafiaNet::BitStream *bs, bool write) {
            bs->Serialize(write, look.known);
            bs->Serialize(write, look.isMale);
            bs->Serialize(write, look.itemCount);
            for (auto &value : look.facial) {
                bs->Serialize(write, value);
            }
            if (!write && look.itemCount > Entities::PlayerLook::kMaxItems) {
                look.itemCount = 0;
            }
            for (uint8_t i = 0; i < look.itemCount; ++i) {
                for (auto &byte : look.items[i]) {
                    bs->Serialize(write, byte);
                }
            }
        }
    };
} // namespace AvatarMP::Shared::RPC
