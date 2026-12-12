#pragma once

#include <networking/replication/network_entity.h>

#include <mafianet/string.h>

#include "player_data.h"

#include <cstdint>
#include <cstring>
#include <string>

// TODO: the namespace becomes AvatarMP::Shared::Features with the rest of the feature move; kept as
// Shared::Entities for now, because PlayerLook/PlayerWeapon/PlayerMount are named by about every file.
namespace AvatarMP::Shared::Entities {
    namespace Replication = Framework::Networking::Replication;

    // A connected player's avatar. The server creates one per connection and makes it the
    // connection's viewer; its transform is the player's character once the client drives it.
    class PlayerEntity : public Replication::NetworkEntity {
      public:
        static constexpr const char *kTypeName = "AvatarMP::Player";
        // How far (metres, on the ground plane) a player is streamed to the others, and how far a
        // player's own avatar sees them: a client shows exactly the players within it, each one
        // a native character that costs a spawn when it enters and a native leave when it goes.
        static constexpr float kStreamRange = 400.0f;
        // Hysteresis: a streamed player only goes past kStreamRange + this, so a player walking
        // along the edge does not spawn and despawn every few steps.
        static constexpr float kStreamOutMargin = 50.0f;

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
        PlayerWeapon weapon;
        PlayerMount mount;
        float health    = -1.0f; // as the owner's game has it; negative until known
        float maxHealth = 0.0f;
        PlayerForm form; // what the player plays instead of their Na'vi (empty: the Na'vi)
        PlayerHumanLook humanLook; // the clothes of their Human.play human (empty: none played)

        void SerializeFields(Replication::FieldSerializer &fields) override {
            fields.Field(crouched);
            fields.Field(airType);
            fields.Field(traversal);
            fields.Field(charged);
            fields.Field(jumps);
            fields.ServerField(look); // the server keeps it; the owner applies its own choice
            fields.Field(weapon);
            fields.Field(mount);
            fields.Field(health);
            fields.Field(maxHealth);
            fields.Field(form); // owner-written, 72 bytes, sent when it changes (docs/design/forms.md 4)
            fields.Field(humanLook); // owner-written, 388 bytes, sent when it changes (forms.md 13)
        }

        void SerializeForcedState(Replication::FieldSerializer &fields) override {
            NetworkEntity::SerializeForcedState(fields);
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
