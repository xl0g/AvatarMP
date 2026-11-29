#pragma once

#include <networking/rpc/rpc.h>

#include <cstdint>
#include <string>

namespace AvatarMP::Shared::RPC {
    // Who a character is (the character creator's identity step), kept for the account (players.db).
    //   client -> server: ours, as chosen; server -> client: the one kept, on joining.
    struct SetIdentity {
        static constexpr auto kIdentifier = FW_RPC_IDENTIFIER("AvatarMP::SetIdentity");
        static constexpr uint32_t kMaxText = 64;

        std::string firstName;
        std::string lastName;
        uint8_t age = 0;  // 0: none chosen yet
        std::string clan; // a Na'vi's clan (sarentu, aranahe, zeswa, other); empty for a human

        void Serialize(MafiaNet::BitStream *bs, bool write) {
            Text(bs, write, firstName);
            Text(bs, write, lastName);
            bs->Serialize(write, age);
            Text(bs, write, clan);
        }

      private:
        static void Text(MafiaNet::BitStream *bs, bool write, std::string &text) {
            uint32_t size = static_cast<uint32_t>(text.size());
            bs->Serialize(write, size);
            if (write) {
                bs->AlignWriteToByteBoundary();
                bs->WriteAlignedBytes(reinterpret_cast<const unsigned char *>(text.data()), size);
                return;
            }
            if (size > kMaxText) {
                text.clear();
                return;
            }
            text.resize(size);
            bs->AlignReadToByteBoundary();
            if (!bs->ReadAlignedBytes(reinterpret_cast<unsigned char *>(text.data()), size)) {
                text.clear();
            }
        }
    };
} // namespace AvatarMP::Shared::RPC
