#pragma once

namespace AvatarMP::Core::GameModule {
    // The game module (AvatarMPGame.dll, game/bridge/core_services.h) reloaded while the game runs:
    // scripts/deploy_game.sh drops AvatarMP/reload.flag after copying a new build, and the next frame
    // takes the old module's hooks out, waits for the game's server tick to leave it, unloads it,
    // loads the new one and runs its Init again. Remote characters stay (the core's PlayerService
    // keeps them); what the module only kept in memory starts afresh.

    // InitClient, before anything calls the game module: loads and attaches it.
    void Load();
    // PostInit, and after each reload: the game module's Init functions, its hooks enabled.
    void Init();
    // Main thread, every frame: the module's per-frame poll, and a reload when one is asked for.
    void Poll();
    // Called after each reload, once the new module runs (what it only kept in memory registered again).
    void SetReloadedListener(void (*listener)());

    // Held while the game's server tick runs our code (features/player/player_hooks.cpp): a reload
    // waits for none to be held before it unloads the module.
    class TickScope {
      public:
        TickScope();
        ~TickScope();
        TickScope(const TickScope &)            = delete;
        TickScope &operator=(const TickScope &) = delete;
    };
} // namespace AvatarMP::Core::GameModule
