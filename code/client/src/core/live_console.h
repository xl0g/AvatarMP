#pragma once

#include <cstdint>
#include <string>

namespace AvatarMP::Core::LiveConsole {
    // Testing a hypothesis on the running game without a build (docs/re/native/live_console.md): read
    // and write memory, call the game's functions, read and write replicated state blocks, on the
    // client's main thread or on the game's server thread. Commands come as files dropped in
    // AvatarMP/console/in/ (tools/live/console.sh); the output goes to AvatarMP/console.log.

    // Main thread, every frame: picks up new command files and runs the client-side commands due.
    void Poll();
    // The game's server thread, after each of its ticks: runs the server-side commands due ("s ").
    void ServerTick(uintptr_t worldOwner);
    // Commands queued as if dropped in a file (one per line): the in-game menus run the same
    // sequences as the tests (e.g. the human creator, docs/re/human_looks.md).
    void Submit(const std::string &script);
    // Everything queued and not run yet dropped, a pending awaitbuilt with it (game/human_look.cpp: a
    // new look replaces the attach of the one before).
    void ClearQueue();
} // namespace AvatarMP::Core::LiveConsole
