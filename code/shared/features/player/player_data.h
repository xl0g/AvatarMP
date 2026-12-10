#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

// A player's look, weapon and mount as plain data, free of the Framework: the game module
// (code/client/src/game, AvatarMPGame.dll) links none of it. player_entity.h replicates them.
namespace AvatarMP::Shared::Entities {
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

    // The form a player plays instead of their Na'vi (docs/design/forms.md): an NPC config of the game
    // (a creature, an AMP suit, an aircraft, a human...), empty for the Na'vi. Written by the owner's
    // game (console `form`, Character.setForm, or the server's Players.setForm through a ScriptCommand);
    // every other game spawns that config and lays it over the player's (hidden) character. Receivers
    // check the name (game/forms.cpp SanitizeForm): characters [a-z0-9_'], terminated, a known config.
    struct PlayerForm {
        static constexpr size_t kMaxConfig = 63;
        static constexpr uint8_t kFlying   = 1 << 0; // shown flying (hovering where the player is when on foot)
        char config[kMaxConfig + 1] {};
        uint8_t flags = 0;
        uint8_t reserved[3] {};
        float scale = 0.0f; // the owner's capsule scale (0: the form's default); informative for others

        bool operator==(const PlayerForm &) const = default;
    };
} // namespace AvatarMP::Shared::Entities
