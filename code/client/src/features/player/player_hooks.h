#pragma once

namespace AvatarMP::Features::Player {
    // The PlayerService run after each tick of the game's server (game/server_world.h). At start, and
    // again after each reload of the game module (core/game_module.h), which forgets it.
    void RegisterHooks();
} // namespace AvatarMP::Features::Player
