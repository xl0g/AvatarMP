#pragma once

#include <string>

namespace AvatarMP::Features::Assets {
    // The server's asset paks put to use (docs/design/streamed_assets.md): each pak's entries copied to
    // AvatarMP/streamed/<resource>/<lane>/, then
    //   mods/  every file served in the place of the game's of the same name;
    //   props/ every prop.txt read as data (its asset mappings and prop registrations only, checked): the
    //          props of our own registered.
    // Main thread, whenever the paks change (Application::OnResourceAssetPaksChanged).
    void Install();
    // The same registrations again: a game module reload forgot them.
    void Reapply();
    // The game's server thread, after its tick: submits the registrations waiting for it.
    void OnServerTick();
    // What Install did, for the log and the console.
    const std::string &Summary();
} // namespace AvatarMP::Features::Assets
