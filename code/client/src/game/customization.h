#pragma once

#include <cstdint>
#include <string>

namespace AvatarMP::Game {
    // Colours of the customization features the local character wears (docs/re/customization_colors.md).
    // A colour feature (hair colour, eye colour, skin colour...) is an item whose type carries its colours:
    // itemType+0x1A8 -> customization data, +0x40 -> four RGB colours, +0x48 -> four roughness values. The
    // character shaders read them through Blue:Customization:GetCustomizationSlotColorData. Edits change the
    // item type, so every character wearing that item on this game; RestoreSlotColors puts the game's back.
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
    // Written over the worn item's (the game's kept to restore them).
    bool WriteSlotColors(uint32_t slot, const SlotColors &in);
    // The game's colours back on every item type changed here.
    void RestoreSlotColors();
    // The item worn in that slot by this server agent taken off and worn again: the character's replica
    // reads its colours again (they are read at equip time). Game's server thread.
    bool ReequipSlot(uintptr_t serverAgent, uint32_t slot);
} // namespace AvatarMP::Game
