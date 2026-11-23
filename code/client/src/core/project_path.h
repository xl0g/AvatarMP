#pragma once

#include <string>

namespace AvatarMP::Core {
    // The AvatarMP folder beside the game (InitClient's argument). Set in the game module by
    // Game::Attach (game/bridge/core_services.h).
    extern std::string gProjectPath;
} // namespace AvatarMP::Core
