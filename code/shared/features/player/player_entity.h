#pragma once

#include <networking/replication/network_entity.h>

#include <mafianet/string.h>

#include <cstdint>
#include <cstring>
#include <string>

// TODO: the namespace becomes AvatarMP::Shared::Features with the rest of the feature move; kept as
// Shared::Entities for now, because PlayerLook/PlayerWeapon/PlayerMount are named by about every file.
namespace AvatarMP::Shared::Entities {
    namespace Replication = Framework::Networking::Replication;

    // A connected player's avatar. The server creates one per connection and makes it the
    // connection's viewer; its transform is the player's character once the client drives it.
    // How a player's character looks (docs/re/remote_appearance.md, docs/re/item_catalog.md): gender,
    // the 18 face sliders and the items it wears (gear, hair, tattoos...), by item type GUID from the
    // game's catalog. Chosen by the player in the appearance editor, kept by the server, worn by the
    // player's character on every client, theirs included.
    struct PlayerLook {
        // A full look: 15 feature slots, 5 outfit pieces and the 5 gear bases under them (an outfit
        // piece is drawn only over gear of its slot, appearance.h BackOverrides), plus room. Was 24:
        // a full look had no room for the gear its outfit needed (test session 2026-11-21).
        static constexpr size_t kMaxItems       = 32;
        static constexpr size_t kLegacyMaxItems = 24; // recordings and look.bin written before
        uint8_t known     = 0;
        uint8_t isMale    = 0;
        uint8_t itemCount = 0;
        uint8_t reserved  = 0;
        float facial[18] {};
        uint8_t items[kMaxItems][16] {};

        bool operator==(const PlayerLook &) const = default;

        // From bytes of this struct or of the 24-item one before it (the items come last).
        static bool FromBytes(const void *data, size_t size, PlayerLook &out);
    };

    inline bool PlayerLook::FromBytes(const void *data, size_t size, PlayerLook &out) {
        constexpr size_t kLegacySize = sizeof(PlayerLook) - (kMaxItems - kLegacyMaxItems) * 16;
        if (size != sizeof(PlayerLook) && size != kLegacySize) {
            return false;
        }
        out = PlayerLook {};
        std::memcpy(&out, data, size);
        if (out.itemCount > (size == sizeof(PlayerLook) ? kMaxItems : kLegacyMaxItems)) {
            out.itemCount = 0;
        }
        return true;
    }

    // The weapon a player has (docs/re/weapons.md section 3): its item type and the types of its
    // parts, the loadout byte and whether it is in hand. Their character on other clients is given
    // the same weapon, drawn and held by the animation variables.
    // Per item description (the weapon and each part): its type, the three skin/camo GUIDs
    // (+0x08..+0x37) and the plain fields +0xA0..+0xCB (level, rarity, flags): without them the
    // weapon was drawn pink.
    struct PlayerWeaponItem {
        uint8_t type[16] {};
        uint8_t skins[48] {};
        uint8_t fields[0x2C] {};
        bool operator==(const PlayerWeaponItem &) const = default;
    };

    struct PlayerWeapon {
        static constexpr size_t kMaxParts = 8;
        uint8_t present   = 0;
        uint8_t loadout   = 0;
        uint8_t inHand    = 0;
        uint8_t partCount = 0;
        uint8_t type[16] {};
        uint8_t instance[16] {};
        uint8_t parts[kMaxParts][16] {};
        PlayerWeaponItem item;
        PlayerWeaponItem partItems[kMaxParts];

        bool operator==(const PlayerWeapon &) const = default;
    };

    // A player's mount (docs/re/mounts.md): whether they ride, which kind (0 ikran, 1 direhorse) and
    // where the mount is. Their character elsewhere rides the same kind of mount, placed there.
    struct PlayerMount {
        uint8_t mounted  = 0;
        uint8_t type     = 0;
        uint8_t ridingKnown = 0; // riding below is filled
        uint8_t reserved    = 0;
        float position[3] {};
        float euler[3] {};
        // The rider's riding state as its game has it (docs/re/mounts_v2.md 3.2): rs+0x80..+0xCF of
        // its locomotion object (a vector, then the mount's world matrix), copied into the
        // character's on every other game so the game itself seats it on its mount.
        float riding[20] {};

        bool operator==(const PlayerMount &) const = default;
    };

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
