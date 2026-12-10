#pragma once

#include "shared/features/player/player_data.h"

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
    // The game's item type for a 16-byte item type GUID (0 if unknown). Server thread.
    uintptr_t FindItemType(const uint8_t *guid);
    // The same item type in the client realm's database (its own objects: what replicas draw with). Any thread.
    uintptr_t FindClientItemType(const uint8_t *guid);
    // A gear piece assembled from a gear base and put in the character's inventory, not worn, with a
    // reason observers are not told of (0x0B): for the equip request that follows. Its instance
    // GUID in iid. 0 if it failed (error: -1 unknown, -11 no assembled type, -21/-22 not built,
    // -23 refused by the pouch, -3 crashed). Server thread.
    uintptr_t MakeGearPiece(uintptr_t agent, const uint8_t *baseGuid, uint8_t *iid, int *error);
    // True for a gear base of the catalog (the editor's "Gear:" slots).
    bool IsGearBase(const uint8_t *guid);
    // The piece worn in the slot a gear base's pieces go to: its instance GUID (false if none).
    bool WornForGearBase(uintptr_t agent, const uint8_t *baseGuid, uint8_t *iid);
    // An item of this type in the character's inventory, made (reason 0x0B, not told to observers)
    // if it has none, not worn by this call. Its instance GUID in iid; worn: whether it is worn now.
    // 0 if it failed. Server thread.
    uintptr_t OwnItem(uintptr_t agent, const uint8_t *typeGuid, uint8_t *iid, bool *worn);
    // Inventory sync (inventory_watch.cpp): `count` items of an item type (from the server realm's item
    // database) made and added to / taken out of the character's inventory with the given add/remove
    // reason (docs/re/item_catalog.md 2.3), the inventory's notifications off meanwhile (no save write,
    // quest counter, codex or profile bit). A wallet type's first add makes its marker item and every add
    // +1 in the wallet. Worn items are never taken. How many were done, -1 unusable. Server thread.
    int AddItemsOfType(uintptr_t agent, uintptr_t type, int count, int reason);
    int RemoveItemsOfType(uintptr_t agent, uintptr_t type, int count, int reason);
    // Whether the character's inventory holds an item of that type (a wallet type's marker). Server thread.
    bool HasItemOfType(uintptr_t agent, uintptr_t type);
    // Catalog kind of an item type GUID (0 unknown): 11 customization feature, 12 outfit piece...
    uint32_t CatalogKind(const uint8_t *guid);
    // Whether this item of the character's inventory is worn (false if it cannot tell).
    bool IsItemWorn(uintptr_t agent, uintptr_t item);
    // What an agent wears, slot by slot (0..0x1F): the worn item type GUIDs. Works on a server agent
    // and on a client replica (both keep their inventory at +0x210). False if unreadable.
    bool ReadWorn(uintptr_t agent, uint64_t worn[32][2]);
    // Its outfit pieces as the game holds them: the overrides map *(S+0x60) (visual slot key -> item
    // type GUID; S = agent+0x1F8), as "key:GUID" items, server agent or replica alike.
    std::string ReadOverrides(uintptr_t agent);
    // The same read from the agent's replicated state block (server agents and client replicas alike).
    std::string ReadReplicatedOverrides(uintptr_t agent);
    // Calibration: the component's block and the replicated state block, and whether they are one.
    std::string DescribeOverrideBlocks(uintptr_t agent);
    // The outfit keys set in the agent's replicated override state, as bits.
    uint32_t ReplicatedOverrideKeys(uintptr_t agent);
    // The visual slot key the game gives an outfit piece (vanity +0x10), and ours (catalog), for a look item.
    std::string OverrideKeysOf(const uint8_t *guid);
    // The worn gear piece of a base's slot replaced in place by a new one built from the base, as the
    // crafting bench modifies worn gear (unequip, ReplaceItem reason 0x3D, equip: observers get the
    // pair). 0 done, negative as WearGearBase. Server thread.
    int ReplaceWornGear(uintptr_t agent, const uint8_t *baseGuid);
    // Items the game refused to our own character (unique quest pieces, items the save lacks): left
    // out of the editor and of Random.
    bool IsRefusedItem(const uint8_t *guid);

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


    // shared: a remote character still sharing the local player's character data (body and outfit
    // pieces only: items there froze the game). clone: any remote character with data of its own:
    // its items are added with a reason the game does not replicate (loadout) and its gear swapped
    // as the crafting bench does, so its replica only sees equips (docs/re/remote_gear.md).
    // An outfit piece (vanity override, key 1..5) is drawn only over an assembled gear piece worn in
    // its visual slot (the observer's override callback 0x143799C90 skips a key without one; only
    // item_gear_assembled_* carry visual keys 1..5). A look with outfit pieces for slots without a
    // gear base gets the first gear base of those slots added. Any thread (the catalog is read).
    Look BackOverrides(const Look &look);
    // The visual keys (type+0x134) of what the agent wears, as bits. Server thread.
    uint32_t WornVisualKeys(uintptr_t agent);
    // What the agent wears, slot by slot ("02:item_gear_assembled_leg (vis 5)"), and its outfit set
    // (server agents). Server thread.
    std::string DescribeWorn(uintptr_t agent);

    std::string ApplyLook(uintptr_t agent, const Look &look, bool shared, bool clone, bool items = true);
    // A character going for good (native leave): what was made for it forgotten. Server thread.
    void ForgetDressed(uintptr_t agent);
} // namespace AvatarMP::Game
