#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace AvatarMP::Game {
    // Colours of customization features (docs/re/customization_colors.md). A colour feature (hair colour, eye
    // colour, skin colour...) is an item whose type carries its colours: itemType+0x1A8 -> customization data,
    // +0x40 -> four RGB colours, +0x48 -> four roughness values. A character reads them when it puts the item
    // on. The client realm has item type objects of its own: those are the ones characters draw with, and the
    // ones written here. Edits change the item type, so every character wearing that item on this game; the
    // game's colours are kept to restore them.
    struct SlotColors {
        float color[4][3] {};
        float roughness[4] {};
        bool hasRoughness = false;
    };

    // Equipment slots of the colour features (docs/re/item_catalog.md).
    constexpr uint32_t kSlotEyeColor   = 17;
    constexpr uint32_t kSlotHairColor  = 19;
    constexpr uint32_t kSlotSkinColor  = 21;
    constexpr uint32_t kSlotPaintColor = 24;

    // The colours of the item worn in that slot by the local character; its instance name in item. False when
    // nothing is worn there or it has no colours. Any thread (guarded reads).
    bool ReadSlotColors(uint32_t slot, SlotColors &out, std::string *item = nullptr);
    // Written over the worn item's.
    bool WriteSlotColors(uint32_t slot, const SlotColors &in);

    // By item type GUID (16 bytes): its colours now, or as the game made them (original). Any thread.
    bool ReadItemColors(const uint8_t *guid, SlotColors &out, bool original);
    // Its colours written (nullptr: the game's back), and on the characters wearing it (RefreshWorn). Any thread.
    bool WriteItemColors(const uint8_t *guid, const SlotColors *in);

    // The colours characters already wear (their own copies) set to the items' new ones: those found now,
    // and a memory scan asked for, its arrays patched when it ends (CustomizationFrame). Returns how many
    // entries changed now. Write*Colors call it. Any thread.
    int RefreshWorn();
    // The arrays the last scan found, one line each (slot and first colour of every entry).
    std::string DescribeColorArrays();
    // Main thread, every frame: a slice of the scan, when one is wanted.
    void CustomizationFrame();

    // Game's server thread, every tick, with our character's server agent: after a respawn, the colour
    // features we changed worn again.
    void CustomizationServerTick(uintptr_t localAgent);

    // The game's colours back on every item type changed here.
    void RestoreSlotColors();
    // The item worn in that slot by this server agent taken off and worn again: the character's replica
    // reads its colours again. Game's server thread.
    bool ReequipSlot(uintptr_t serverAgent, uint32_t slot);
    // Every one of these server agents wearing an item of that type (feature slots) wears it again. Returns
    // how many. Game's server thread.
    int ReequipWearers(const std::vector<uintptr_t> &serverAgents, const uint8_t *guid);
} // namespace AvatarMP::Game
