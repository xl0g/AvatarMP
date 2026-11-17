#pragma once

#include "shared/entities/player_entity.h"

#include <cstdint>
#include <string>
#include <utility>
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
    // Weapons and ammo of the catalog (kind 2 weapons, kind 8 weapon bases, kind 3 ammo), for the
    // editor's weapons tab.
    std::vector<CatalogItem> GetArmory();
    // Server thread: puts items in a character's inventory (not worn; never saved). Returns a
    // short report.
    std::string GiveItems(uintptr_t agent, const std::vector<std::pair<std::string, int>> &guidsAndCounts);

    // Server thread: every ammo type owned and its reserve raised by `rounds`, then every weapon
    // refilled (reserve and clips) as the game's own script node does (docs/re/ammo.md).
    std::string RefillAmmo(uintptr_t agent, const std::vector<std::string> &ammoGuids, int rounds);

    // Client game thread: dresses a remote player's replica with the items of its look (hair,
    // tattoos, gear) made on this client only, never in any server inventory (docs/re/remote_gear.md
    // F2). Re-applied when the game re-dresses a slot. Call about four times a second.
    void DressReplica(uintptr_t replica, uint64_t playerId, const Look &look);

    // shared: a remote character still sharing the local player's character data (body and outfit
    // pieces only: items there froze the game). clone: any remote character with data of its own:
    // its items are added with a reason the game does not replicate (loadout) and its gear swapped
    // as the crafting bench does, so its replica only sees equips (docs/re/remote_gear.md).
    std::string ApplyLook(uintptr_t agent, const Look &look, bool shared, bool clone);
} // namespace AvatarMP::Game
