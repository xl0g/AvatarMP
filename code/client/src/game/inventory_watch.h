#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace AvatarMP::Game {
    // Every item the game adds to an inventory, in the trace (name, kind, pouch, reason): to see what
    // harvesting, looting, cooking and crafting give (docs/re/item_catalog.md section 4).
    bool InitInventoryWatch();

    // Harvest reports: what harvesting gives (AddItem, reason 0x18) handed to the scripts too, for the
    // server to check and keep. mode 0: off (default); 1: the game keeps it as well (Inventory.captureHarvest);
    // 2: the game's add skipped (test). Any thread.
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
