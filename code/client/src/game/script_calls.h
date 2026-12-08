#pragma once

#include <string>

namespace AvatarMP::Game {
    // Calls from resource scripts by name (the core's Native.call), each taking and giving text (JSON
    // mostly). They live in this module so that a new one needs a reload of it, not a game restart. An
    // unknown name or a failure gives "error: ...". Main thread.
    //
    //   paint.set {item, part: "body" | "head", png: base64 | null}: a warpaint mask of ours on that paint
    //     item, R and G of the PNG its two layers (game/warpaint.h); null: the game's back. -> "ok"
    //   paint.model <path of a characterart .mmb>: that mesh file, read by the game's loader, in base64
    std::string ScriptCall(const std::string &name, const std::string &arg);
} // namespace AvatarMP::Game
