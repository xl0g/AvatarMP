#pragma once

#include <networking/rpc/rpc.h>

#include <cstdint>
#include <string>

namespace AvatarMP::Shared::RPC {
    // Server -> one player's client: something a resource's server script asked of that player's game
    // (docs/design/scripting_api.md): an on-screen piece ("ui.notify", "ui.center", "ui.text", "ui.hideText",
    // "ui.timer", "ui.marker", "ui.removeMarker", "ui.scoreboard", "ui.showScoreboard", "ui.clear") or items
    // given ("give"). `args` is a JSON array, the arguments of the client's UI call of the same name. The
    // server never handles it: a client cannot send one to anybody.
    struct ScriptCommand {
        static constexpr auto kIdentifier  = FW_RPC_IDENTIFIER("AvatarMP::ScriptCommand");
        static constexpr uint32_t kMaxOp   = 32;
        static constexpr uint32_t kMaxArgs = 16384;

        std::string op;
        std::string args; // JSON array

        void Serialize(MafiaNet::BitStream *bs, bool write) {
            Text(bs, write, op, kMaxOp);
            Text(bs, write, args, kMaxArgs);
        }

      private:
        static void Text(MafiaNet::BitStream *bs, bool write, std::string &text, uint32_t max) {
            uint32_t size = static_cast<uint32_t>(text.size());
            bs->Serialize(write, size);
            if (write) {
                bs->AlignWriteToByteBoundary();
                bs->WriteAlignedBytes(reinterpret_cast<const unsigned char *>(text.data()), size);
                return;
            }
            if (size > max) {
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
