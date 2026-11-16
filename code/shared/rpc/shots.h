#pragma once

#include <networking/rpc/rpc.h>

#include <cstdint>
#include <string>

namespace AvatarMP::Shared::RPC {
    // Gun shots a player fired (docs/re/weapons.md section 4): the game's shot entries (0x120 bytes
    // each, origin relative to the shooter), replayed as effects by their character elsewhere.
    // Client -> server: the sender's (playerId ignored); server -> clients: someone else's.
    struct Shots {
        static constexpr auto kIdentifier  = FW_RPC_IDENTIFIER("AvatarMP::Shots");
        static constexpr uint32_t kMaxSize = 16 * 0x120;

        uint64_t playerId = 0;
        std::string entries;

        void Serialize(MafiaNet::BitStream *bs, bool write) {
            bs->Serialize(write, playerId);
            uint32_t size = static_cast<uint32_t>(entries.size());
            bs->Serialize(write, size);
            if (write) {
                bs->AlignWriteToByteBoundary();
                bs->WriteAlignedBytes(reinterpret_cast<const unsigned char *>(entries.data()), size);
                return;
            }
            if (size > kMaxSize || size % 0x120 != 0) {
                entries.clear();
                return;
            }
            entries.resize(size);
            bs->AlignReadToByteBoundary();
            if (!bs->ReadAlignedBytes(reinterpret_cast<unsigned char *>(entries.data()), size)) {
                entries.clear();
            }
        }
    };
} // namespace AvatarMP::Shared::RPC
