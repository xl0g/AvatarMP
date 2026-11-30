#pragma once

namespace Framework::GUI {
    class Manager;
} // namespace Framework::GUI

// CEF kept alive. The Framework pumps CEF under a __except, and the first fault in a pump latches it
// off for the rest of the process (CEF cannot be started twice). Here:
//   - every exception raised inside libcef, or on the thread that pumps it while it does, is traced
//     with its module and offset (first chance: what the Framework's handler then swallows);
//   - a latched pump is re-armed, at most kMaxRearms times a minute, so one bad message does not
//     take the web UI down for the whole session.
namespace AvatarMP::Core::WebGuard {
    void Install();
    // Around the client's update, which pumps CEF (hooks/swap_chain.cpp).
    void EnterPump();
    void LeavePump();
    // Once a frame, after the update: re-arms a latched pump. True when it did.
    bool Rearm(Framework::GUI::Manager *manager);
} // namespace AvatarMP::Core::WebGuard
