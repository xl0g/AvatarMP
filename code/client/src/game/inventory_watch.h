#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace AvatarMP::Game {
    // Every item the game adds to an inventory, in the trace (name, kind, pouch, reason): to see what
    // harvesting, looting, cooking and crafting give (docs/re/item_catalog.md section 4).
    bool InitInventoryWatch();

    // Harvest capture: what harvesting gives (AddItem, reason 0x18) kept for the scripts instead of the
    // game's inventory. mode 0: the game keeps it (default); 1: skipped, the add reported done; 2: skipped,
    // the add reported failed. Any thread.
    struct HarvestedItem {
        std::string item;
        uint32_t count;
    };
    void SetHarvestCapture(int mode);
    int HarvestCapture();
    // What was harvested since the last call.
    std::vector<HarvestedItem> TakeHarvests();
    // Counts so far (console "invwatch").
    std::string DescribeInventoryWatch();
} // namespace AvatarMP::Game
