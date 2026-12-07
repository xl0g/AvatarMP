#include <utils/safe_win32.h>

#include "player_hooks.h"
#include "player_service.h"

#include "core/application.h"
#include "core/game_module.h"
#include "features/assets/streamed_assets.h"
#include "game/server_world.h"


namespace AvatarMP::Features::Player {
    namespace {
        // After each tick of the game's server (WorldOwner::Tick, game/server_world.cpp): forwards to
        // the service, nothing else. The Application may not exist yet (menus) or any more.
        void ServerTick_Hook(uintptr_t worldOwner) {
            // Called from the game module's tick hook: a reload waits for this to return.
            Core::GameModule::TickScope inModule;
            if (Core::gApplication && Core::gApplication->IsInitialized()) {
                Core::gApplication->GetPlayerService().Update(worldOwner);
                Core::gApplication->GetWorldService().Update(worldOwner);
                Assets::OnServerTick();
            }
        }
    } // namespace

    void RegisterHooks() {
        Game::SetServerTickListener(&ServerTick_Hook);
    }
} // namespace AvatarMP::Features::Player
