#pragma once

#include <v8.h>

#include <string>

namespace AvatarMP::Features::ScriptUi {
    // On-screen pieces for the resources' scripts (docs/design/scripting_api.md), as the global UI of the
    // client scripts, and run on this game when a server script asks (Shared::RPC::ScriptCommand, the
    // server's UI.<call>(target, ...)):
    //   UI.notify(text, {duration = 4, color}?)                  a toast, top right, stacked
    //   UI.centerMessage(text, {duration = 3, subtitle, color}?)  big, centred
    //   UI.showText(id, text, {x = 0.5, y = 0.1, size = 24, color, align = "center"}?) / UI.hideText(id)
    //                                                            x, y: 0..1 of the screen
    //   UI.timer(seconds | null, {label}?)                        a countdown, top centre (null: gone)
    //   UI.marker(id, [x, y, z], {text, color, range = 500}?) / UI.removeMarker(id)   a 3D world marker
    //   UI.scoreboard({title, columns: [...], rows: [[...]]} | null) / UI.showScoreboard(on)
    //   UI.clear()
    // Colours: "#rrggbb", "#rrggbbaa", [r, g, b, a?] (0..255) or 0xrrggbb.
    void Register(v8::Isolate *isolate, v8::Local<v8::Context> context);
    // Any thread: a ScriptCommand from the server ("ui.*" as above, "give": [[item name, count], ...]).
    void Apply(const std::string &op, const std::string &argsJson);
    // The overlay's frame (inside the ImGui widget), while our player is in the world.
    void Draw();
} // namespace AvatarMP::Features::ScriptUi
