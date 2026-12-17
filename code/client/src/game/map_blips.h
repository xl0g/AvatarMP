#pragma once

#include <string>

// The other players on the game's world map and compass (docs/re/map_markers.md): one map reference
// per remote player this game shows, moved onto their character every frame, as the game does for its
// co-op partners. Off until switched on (`blips`): not yet checked in game.
namespace AvatarMP::Game {
    // "player": the game's Player blip (type 3); "custom": a custom marker (icon, color); "off".
    std::string SetMapBlips(const std::string &kind, int icon, int color);
    std::string MapBlipsInfo();
    // Client main thread, every frame (PollFrame).
    void MapBlipsFrame();
} // namespace AvatarMP::Game
