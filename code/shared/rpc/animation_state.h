#pragma once

#include <networking/rpc/rpc.h>

#include <cstdint>
#include <string>

namespace AvatarMP::Shared::RPC {
    // A player's animation variables (docs/re/remote_player.md section 3), as changed since the
    // last message, or all of them. Client -> server: the sender's own (playerId ignored); server ->
    // clients: someone else's, playerId naming their PlayerEntity.
    //
    // data: int32 stance, uint16 count, then count records of {uint16 index, uint16 size, bytes}.
    // Indices are those of the game's player variable records, the same on every client.
    struct AnimationState {
        static constexpr auto kIdentifier = FW_RPC_IDENTIFIER("AvatarMP::AnimationState");
        static constexpr uint32_t kMaxSize = 32 * 1024;

        uint64_t playerId = 0;
        uint8_t part      = 0; // 0 the player's character, 1 their mount, 2 movement block, 3 extra state blocks
        std::string data;

        void Serialize(MafiaNet::BitStream *bs, bool write) {
            bs->Serialize(write, playerId);
            bs->Serialize(write, part);
            uint32_t size = static_cast<uint32_t>(data.size());
            bs->Serialize(write, size);
            if (write) {
                bs->AlignWriteToByteBoundary();
                bs->WriteAlignedBytes(reinterpret_cast<const unsigned char *>(data.data()), size);
                return;
            }
            if (size > kMaxSize) {
                data.clear();
                return;
            }
            data.resize(size);
            bs->AlignReadToByteBoundary();
            if (!bs->ReadAlignedBytes(reinterpret_cast<unsigned char *>(data.data()), size)) {
                data.clear();
            }
        }
    };
} // namespace AvatarMP::Shared::RPC
