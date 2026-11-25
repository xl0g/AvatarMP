#pragma once

#include <networking/rpc/rpc.h>

#include <cstdint>
#include <vector>

namespace AvatarMP::Shared::RPC {
    // Entity-state changes of the world (docs/re/world.md 4: harvested plants, opened crates):
    // client -> server, those its game made; server -> clients, those others made, and on joining
    // every change the server keeps (server.json "share_entity_states", off by default).
    struct EntityStates {
        static constexpr auto kIdentifier = FW_RPC_IDENTIFIER("AvatarMP::EntityStates");
        static constexpr uint32_t kMax    = 8192;

        struct Change {
            uint32_t uid = 0;
            int32_t bit  = 0;
            uint8_t on   = 0;
        };
        std::vector<Change> changes;

        void Serialize(MafiaNet::BitStream *bs, bool write) {
            uint32_t count = static_cast<uint32_t>(changes.size());
            bs->Serialize(write, count);
            if (!write) {
                if (count > kMax) {
                    changes.clear();
                    return;
                }
                changes.resize(count);
            }
            for (auto &change : changes) {
                bs->Serialize(write, change.uid);
                bs->Serialize(write, change.bit);
                bs->Serialize(write, change.on);
            }
        }
    };
} // namespace AvatarMP::Shared::RPC
