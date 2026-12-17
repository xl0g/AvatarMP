#pragma once

#include <string>

// Every outfit the game's human NPCs can wear (docs/re/human_clothes_catalog.md 2): each human NPC
// config's look graph loaded with the game's own tree loader, walked, and written to
// AvatarMP/human_catalog.json. Main thread: one root graph per frame.
namespace AvatarMP::Game {
    // Console `clothes`: starts the walk (world loaded); a line saying what happens.
    std::string StartClothesCatalog();
    // Progress, or the result of the last walk.
    std::string ClothesCatalogStatus();
    // PollFrame: the next root, while a walk runs.
    void ClothesCatalogFrame();
} // namespace AvatarMP::Game
