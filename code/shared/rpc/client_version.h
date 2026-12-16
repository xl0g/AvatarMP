#pragma once

#include <networking/rpc/rpc.h>

#include <cstdint>
#include <string>

namespace AvatarMP::Shared::RPC {
    // Client -> server, every few seconds once the build check passed and once in the world: the
    // client's AvatarMP protocol and release. The server kicks a client of another protocol, or one
    // that never sends it (shared/version_policy.h). Append fields only: an older server must still
    // read the first two.
    struct ClientVersion {
        static constexpr auto kIdentifier     = FW_RPC_IDENTIFIER("AvatarMP::ClientVersion");
        static constexpr uint32_t kMaxRelease = 64;

        uint32_t protocol = 0;
        std::string release;

        void Serialize(MafiaNet::BitStream *bs, bool write) {
            bs->Serialize(write, protocol);
            uint32_t size = static_cast<uint32_t>(release.size());
            bs->Serialize(write, size);
            if (write) {
                bs->AlignWriteToByteBoundary();
                bs->WriteAlignedBytes(reinterpret_cast<const unsigned char *>(release.data()), size);
                return;
            }
            if (size > kMaxRelease) {
                release.clear();
                return;
            }
            release.resize(size);
            bs->AlignReadToByteBoundary();
            if (!bs->ReadAlignedBytes(reinterpret_cast<unsigned char *>(release.data()), size)) {
                release.clear();
            }
        }
    };
} // namespace AvatarMP::Shared::RPC
