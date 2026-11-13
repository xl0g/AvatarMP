#pragma once

#include <networking/replication/network_entity.h>

#include <mafianet/string.h>

#include <cstdint>
#include <string>

namespace AvatarMP::Shared::Entities {
    namespace Replication = Framework::Networking::Replication;

    // A connected player's avatar. The server creates one per connection and makes it the
    // connection's viewer; its transform is the player's character once the client drives it.
    class PlayerEntity : public Replication::NetworkEntity {
      public:
        static constexpr const char *kTypeName = "AvatarMP::Player";

        std::string nickname;
        uint16_t playerIndex = 0xFFFF;

        void OnSerializeConstruction(Replication::FieldSerializer &fields) override {
            MafiaNet::RakString name(nickname.c_str());
            fields.Field(name);
            fields.Field(playerIndex);
            if (!fields.Writing()) {
                nickname = name.C_String();
            }
        }
    };
} // namespace AvatarMP::Shared::Entities
