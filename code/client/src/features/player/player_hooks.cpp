#include <utils/safe_win32.h>

#include "player_service.h"

#include "core/application.h"
#include "game/server_world.h"

#include <utils/hooking/hook_function.h>

namespace AvatarMP::Features::Player {
    namespace {
        // After each tick of the game's server (WorldOwner::Tick, game/server_world.cpp): forwards to
        // the service, nothing else. The Application may not exist yet (menus) or any more.
        void ServerTick_Hook(uintptr_t worldOwner) {
            if (Core::gApplication && Core::gApplication->IsInitialized()) {
                Core::gApplication->GetPlayerService().Update(worldOwner);
            }
        }
    } // namespace
} // namespace AvatarMP::Features::Player

static InitFunction init(
    [] {
        AvatarMP::Game::SetServerTickListener(&AvatarMP::Features::Player::ServerTick_Hook);
    },
    "PlayerHooks");
