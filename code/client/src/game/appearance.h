#pragma once

#include "shared/entities/player_entity.h"

#include <cstdint>
#include <string>
#include <vector>

namespace AvatarMP::Game {
    // Looks of player characters (docs/re/remote_appearance.md, docs/re/item_catalog.md): gender and
    // face on the character's customization component, and items (gear, hair, tattoos...) made in
    // its own inventory and worn. Nothing reaches the save: the profile write of the face is
    // skipped, and inventories are kept from mirroring into the character data.
    using Look = Shared::Entities::PlayerLook;

    // An item of the game's catalog that a character can wear.
    struct CatalogItem {
        uint8_t guid[16];
        std::string name;    // instance name
        std::string uiName;  // display name, may be empty
        uint32_t kind;       // 1 gear, 11 customization feature, 12 vanity...
        uint32_t slot;       // equipment slot: below 0x10 gear, 0x10..0x1F features; outfits 0x100 + key
        int overrideKey = -1; // an outfit piece: drawn over the gear worn in this visual slot
        bool gearBase   = false; // a gear base: assembled into the gear worn in its slot
        std::string group;    // what the editor calls its slot
    };

    // The catalog, read once on the game's server thread when the world is up (and written to
    // item_catalog.txt). Empty until then.
    std::vector<CatalogItem> GetCatalog();

    // Game's server thread only.
    void LoadCatalog();
    // The gender and face a character has now, for the editor.
    bool ReadBody(uintptr_t agent, Look &look);
    // Gives a character a look; returns a short report for the trace.
    // remote: another player's character: body and outfit pieces only. Items made and worn in its
    // inventory (hair, tattoos...) froze the game (2026-11-16): it shares the local player's data.
    std::string ApplyLook(uintptr_t agent, const Look &look, bool remote);
} // namespace AvatarMP::Game
