#pragma once

#include <networking/replication/network_entity.h>

#include <mafianet/string.h>

#include <cstdint>
#include <string>

namespace AvatarMP::Shared::Entities {
    namespace Replication = Framework::Networking::Replication;

    // A connected player's avatar. The server creates one per connection and makes it the
    // connection's viewer; its transform is the player's character once the client drives it.
    // How a player's character looks, as their own game has it (docs/re/remote_appearance.md):
    // gender, the 18 face sliders, the gear as worn (one visual per gear slot) and the
    // customization features (hair, tattoos...: equipment slots 0x10..0x1F).
    struct PlayerGearPiece {
        uint32_t key = 0; // the visual slot, itemType+0x134
        uint8_t guid[16] {}; // the item type worn there
        bool operator==(const PlayerGearPiece &) const = default;
    };

    struct PlayerLook {
        static constexpr size_t kMaxGear = 16;
        uint8_t known  = 0;
        uint8_t isMale = 0;
        uint8_t gearCount = 0;
        uint8_t test      = 0; // server test (/bot look shuffle): show other features of the same slots
        float facial[18] {};
        PlayerGearPiece gear[kMaxGear] {};
        uint8_t features[16][16] {}; // item type GUID per slot 0x10 + i, zero for none

        bool operator==(const PlayerLook &) const = default;
    };

    class PlayerEntity : public Replication::NetworkEntity {
      public:
        static constexpr const char *kTypeName = "AvatarMP::Player";

        std::string nickname;
        uint16_t playerIndex = 0xFFFF;

        // What the character is doing besides moving, as its owner's game has it (measured in
        // game, see docs/re/player_state.md section 1).
        uint8_t crouched  = 0; // 1 while crouching
        uint8_t airType   = 0; // 0 on the ground, 1 in the air, 5 taking off
        uint8_t traversal = 0; // 0 none, 1 step up, 2 vault/climb
        uint8_t charged   = 0; // the last jump was a charged (power) jump
        uint16_t jumps    = 0; // counts the owner's jumps: a change is a new jump
        PlayerLook look;

        void SerializeFields(Replication::FieldSerializer &fields) override {
            fields.Field(crouched);
            fields.Field(airType);
            fields.Field(traversal);
            fields.Field(charged);
            fields.Field(jumps);
            fields.Field(look);
        }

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
