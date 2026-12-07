#pragma once

#include <string>

namespace AvatarMP::Game {
    // Every item the game adds to an inventory, in the trace (name, kind, pouch, reason): to see what
    // harvesting, looting, cooking and crafting give (docs/re/item_catalog.md section 4).
    bool InitInventoryWatch();
    // Counts so far (console "invwatch").
    std::string DescribeInventoryWatch();
} // namespace AvatarMP::Game
