#pragma once

#include <networking/rpc/rpc.h>

#include <cstdint>
#include <string>

namespace AvatarMP::Shared::RPC {
    // Client -> server: an edit of the server's world from the in-game editor (docs/design/
    // world_sync.md). Only players listed in server.json "editors" (or anyone while it is empty) are
    // heard; the server keeps the world in world.json beside it.
    struct WorldEdit {
        static constexpr auto kIdentifier  = FW_RPC_IDENTIFIER("AvatarMP::WorldEdit");
        static constexpr uint32_t kMaxText = 256;

        enum Action : uint8_t {
            AddNpc    = 1, // config at position, heading
            RemoveNpc = 2, // the WorldNpc entity `id`
            MoveNpc   = 3, // the WorldNpc entity `id` to position, heading
            AddProp    = 4, // the prop named `config` at position, heading
            RemoveProp = 5, // the WorldProp entity `id`
            MoveProp   = 6, // the WorldProp entity `id` to position, heading
        };

        uint8_t action = 0;
        uint64_t id    = 0;
        std::string config;
        float position[3] {};
        float heading = 0.0f;
        float scale   = 1.0f; // props only
        // Props: their full rotation, a quaternion (x, y, z, w); all zero: only `heading`.
        float rotation[4] {};

        void Serialize(MafiaNet::BitStream *bs, bool write) {
            bs->Serialize(write, action);
            bs->Serialize(write, id);
            for (float &value : position) {
                bs->Serialize(write, value);
            }
            bs->Serialize(write, heading);
            bs->Serialize(write, scale);
            for (float &value : rotation) {
                bs->Serialize(write, value);
            }
            uint32_t size = static_cast<uint32_t>(config.size());
            bs->Serialize(write, size);
            if (write) {
                bs->AlignWriteToByteBoundary();
                bs->WriteAlignedBytes(reinterpret_cast<const unsigned char *>(config.data()), size);
                return;
            }
            if (size > kMaxText) {
                config.clear();
                return;
            }
            config.resize(size);
            bs->AlignReadToByteBoundary();
            if (!bs->ReadAlignedBytes(reinterpret_cast<unsigned char *>(config.data()), size)) {
                config.clear();
            }
        }
    };
} // namespace AvatarMP::Shared::RPC
