#include "application.h"

#include <cstring>
#include <fstream>
#include <algorithm>
#include <MinHook.h>

#include "features/player/player.h"
#include "call_trace.h"
#include "game_module.h"
#include "features/assets/streamed_assets.h"
#include "live_console.h"
#include "project_path.h"
#include "checks.h"
#include "crash.h"
#include "watchdog.h"
#include "trace.h"
#include "script_natives.h"

#include "game/guest_movement.h"
#include "game/native_mount.h"
#include "game/player_clone.h"
#include "game/retarget.h"
#include "game/session_guard.h"
#include "game/session_start.h"
#include "shared/net/channels.h"
#include "shared/protocol_version.h"
#include "shared/rpc/animation_state.h"
#include "shared/rpc/client_version.h"
#include "shared/rpc/set_look.h"
#include "shared/rpc/world_edit.h"
#include "shared/rpc/world_time.h"
#include "shared/rpc/world_weather.h"
#include "shared/rpc/shots.h"
#include "shared/rpc/arrows.h"
#include "shared/rpc/damage.h"
#include "shared/rpc/npc_damage.h"
#include "shared/rpc/entity_states.h"
#include "shared/rpc/game_rules.h"
#include "shared/rpc/player_action.h"
#include "shared/rpc/script_command.h"
#include "features/script_ui/script_ui.h"
#include "shared/constants.h"
#include "game/pvp.h"

#include <external/imgui/widgets/nametag.h>
#include <networking/replication/nametag_state.h>
#include "game/weapons.h"
#include "game/mounts.h"
#include "game/toggles.h"
#include "game/appearance.h"
#include "core/test_switches.h"
#include "game/camera.h"
#include "game/local_player.h"
#include "game/customization.h"
#include "game/human_camera.h"
#include "game/emotes.h"
#include "game/forms.h"
#include "game/puppet_animation.h"
#include "game/state_probe.h"
#include "game/server_world.h"
#include "game/entity_states.h"

#include "shared/features/player/player_entity.h"
#include "shared/register_entities.h"
#include "shared/version.h"

#include <cmath>
#include <mafianet/get_time.h>
#include <cstdio>
#include <map>
#include <random>
#include <external/imgui/widgets/corner_text.h>
#include <external/imgui/wrapper.h>
#include <logging/logger.h>
#include <core_modules.h>
#include <networking/network_client.h>
#include <networking/replication/client_entities.h>
#include <networking/replication/replication_manager.h>

#include <glm/gtc/quaternion.hpp>
#define GLM_ENABLE_EXPERIMENTAL
#include <glm/gtx/euler_angles.hpp>

#include <fmt/format.h>
#include <imgui.h>
#include <filesystem>
#include <ImGuizmo.h>

namespace AvatarMP::Core {
    std::unique_ptr<Application> gApplication;
    std::string gProjectPath;

    namespace {
        // The F6 panel unless AvatarMP/switches.txt says "web_ui 0". Read here: the switches the game
        // module parses (core/test_switches.h) are its own copies, never this DLL's. It crashed
        // under Proton while Wine's d3dcompiler was used (deploy_game.sh --registry prefers the game's).
        bool WebUiAllowed();
        // Read once (the preload asks every frame until it starts).
        bool WebUiAllowedOnce() {
            static const bool allowed = WebUiAllowed();
            return allowed;
        }
        bool WebUiAllowed() {
            std::ifstream in(gProjectPath + "\\switches.txt");
            for (std::string name, value; in >> name >> value;) {
                if (name == "web_ui") {
                    return value != "0";
                }
            }
            return true;
        }
    } // namespace

    namespace {
        WNDPROC gGameWindowProc = nullptr;

        LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
            if (auto *app = gApplication.get(); app && app->IsInitialized() && app->OnWindowMessage(window, message, wParam, lParam)) {
                return 0;
            }
            return CallWindowProcW(gGameWindowProc, window, message, wParam, lParam);
        }

        bool IsInputMessage(UINT message) {
            return (message >= WM_KEYFIRST && message <= WM_KEYLAST) || (message >= WM_MOUSEFIRST && message <= WM_MOUSELAST) || message == WM_INPUT;
        }
    } // namespace

    void Application::PostInit() {
        // Proximity voice: the player's settings (AvatarMP/voice.json, features/voice).
        _voiceService.Load();
        // The server the launcher was told about (AvatarMP/server.txt: "host port").
        if (FILE *file = std::fopen((gProjectPath + "\\server.txt").c_str(), "r")) {
            char host[128] {};
            int port = 0;
            if (std::fscanf(file, "%127s %d", host, &port) == 2 && port > 0) {
                std::snprintf(_host, sizeof(_host), "%s", host);
                _port = port;
            }
            std::fclose(file);
        }
        // The server picked in the launcher (AvatarMP/connect.txt: "host port nickname"): joined
        // at once, as FiveM does; the file is used once.
        {
            const std::string connectFile = gProjectPath + "\\connect.txt";
            if (FILE *file = std::fopen(connectFile.c_str(), "r")) {
                char line[512] {};
                if (std::fgets(line, sizeof(line), file)) {
                    char host[128] {};
                    int port = 0, used = 0;
                    if (std::sscanf(line, "%127s %d %n", host, &port, &used) >= 2 && port > 0) {
                        std::snprintf(_host, sizeof(_host), "%s", host);
                        _port = port;
                        std::string nickname = line + used;
                        while (!nickname.empty() && (nickname.back() == '\n' || nickname.back() == '\r' || nickname.back() == ' ')) {
                            nickname.pop_back();
                        }
                        if (!nickname.empty()) {
                            std::snprintf(_nickname, sizeof(_nickname), "%s", nickname.c_str());
                        }
                        _autoConnect          = true;
                        _connectWindowVisible = false;
                        _loading              = true;
                        _loadingAt            = GetTickCount64();
                    }
                }
                std::fclose(file);
                std::remove(connectFile.c_str());
            }
        }
        // From the very start, as FiveM: our screen over the game's warnings, intro and menu, and the
        // server joined at once (the launcher's pick, else the last one known).
        _loading              = true;
        _loadingAt            = GetTickCount64();
        _autoConnect          = true;
        _connectWindowVisible = false;
        // Every address this build uses belongs to one game build (shared/constants.h): another one
        // is said plainly, and nothing is joined.
        {
            const auto base   = reinterpret_cast<const uint8_t *>(GetModuleHandleW(nullptr));
            const auto pe     = *reinterpret_cast<const uint32_t *>(base + 0x3C);
            const auto stamp  = *reinterpret_cast<const uint32_t *>(base + pe + 8);
            const auto wanted = static_cast<uint32_t>(std::strtoul(Shared::kGameVersion, nullptr, 16));
            if (stamp != wanted) {
                _gameSupported = false;
                _autoConnect   = false;
                _loadingError  = fmt::format("This AvatarMP build is made for game build {:08x}; this game is {:08x}. Update AvatarMP through its launcher.", wanted, stamp);
                _errorAt       = GetTickCount64();
                Trace("game build %08x, expected %08x: not supported", stamp, wanted);
            }
        }
        Shared::Entities::RegisterEntities();
        Features::Player::PlayerService::Install();
        // The save guard first and from the start, not from the connection: the game stored to the
        // save before it (the baseline save was rewritten at 22:10 on 2026-11-22, before any session).
        // It stays in this DLL: a reload of the game module never leaves the save unguarded.
        Game::InitSessionGuard();
        Game::BlockSaving();
        Game::InitSessionStart();
        // The game module's Init (core/game_module.h: again after each reload).
        GameModule::Init();
        GameModule::SetReloadedListener(&Features::Assets::Reapply);
        if (auto *net = GetNetworkingEngine()->GetNetworkClient()) {
            // Done to our own character by the server's commands (/tp, /heal, /revive).
            net->RegisterRPC<Shared::RPC::PlayerAction>([](const Shared::RPC::PlayerAction &action, MafiaNet::Packet *) {
                if (action.kind >= 1 && action.kind <= 3) {
                    Game::QueueLocalAction(action.kind, action.position, action.heading);
                }
            });
            // What the server's scripts ask of our game: on-screen pieces, items (features/script_ui).
            net->RegisterRPC<Shared::RPC::ScriptCommand>([](const Shared::RPC::ScriptCommand &command, MafiaNet::Packet *) {
                Features::ScriptUi::Apply(command.op, command.args);
            });
            // The world's time, one clock for everyone: followed, and reported when ours keeps it.
            net->RegisterRPC<Shared::RPC::WorldTime>([this](const Shared::RPC::WorldTime &time, MafiaNet::Packet *) {
                if (_timeKeeper.exchange(time.keeper != 0) != (time.keeper != 0)) {
                    Trace("time: %s", time.keeper ? "our game keeps the world's time" : "following another player's time");
                }
                if (time.hour >= 0.0f && !time.keeper) {
                    Game::FollowSharedTime(time.hour, time.frozen != 0);
                }
                else if (time.hour >= 0.0f && time.frozen) {
                    Game::FollowSharedTime(time.hour, true);
                }
            });
            // The world's weather, decided by the server.
            net->RegisterRPC<Shared::RPC::WorldWeather>([](const Shared::RPC::WorldWeather &weather, MafiaNet::Packet *) {
                Game::FollowSharedWeather(weather.state, weather.immediate != 0);
            });
            // The server's rules for the session.
            net->RegisterRPC<Shared::RPC::GameRules>([this](const Shared::RPC::GameRules &rules, MafiaNet::Packet *) {
                Game::SetPvpRules(rules.pvp != 0, rules.shotScale, rules.arrowDamage);
                Game::SetPvpHostile(rules.pvpHostile);
                std::vector<std::string> loadout;
                std::string line;
                for (const char c : rules.loadout) {
                    if (c == '\n') {
                        if (!line.empty()) {
                            loadout.push_back(line);
                        }
                        line.clear();
                    }
                    else {
                        line += c;
                    }
                }
                Game::SetServerLoadout(std::move(loadout));
                _serverHud = rules.hud != 0;
                Game::SetHudHidden(!_serverHud);
                Game::SetWorldRules(rules.timeHour, rules.timeFrozen != 0, rules.ambient != 0);
                Game::SetServerSpawn(rules.hasSpawn != 0, rules.spawn);
                Game::SetWorldPopulation(rules.population);
            });
            net->RegisterRPC<Shared::RPC::EntityStates>([](const Shared::RPC::EntityStates &payload, MafiaNet::Packet *) {
                std::vector<Game::EntityStateChange> changes;
                changes.reserve(payload.changes.size());
                for (const auto &change : payload.changes) {
                    changes.push_back({change.uid, change.bit, change.on});
                }
                Game::QueueEntityStateChanges(changes);
            });
            net->RegisterRPC<Shared::RPC::NpcDamage>([this](const Shared::RPC::NpcDamage &payload, MafiaNet::Packet *) {
                if (payload.amount > 0.0f) {
                    _worldService.QueueDamage(payload.npcId, payload.amount);
                }
            });
            net->RegisterRPC<Shared::RPC::Damage>([](const Shared::RPC::Damage &payload, MafiaNet::Packet *) {
                if (payload.amount > 0.0f) {
                    Game::QueueDamageTaken(payload.amount);
                }
            });
            net->RegisterRPC<Shared::RPC::Arrows>([](const Shared::RPC::Arrows &payload, MafiaNet::Packet *) {
                if (payload.playerId && !payload.entries.empty()) {
                    Game::QueueRemoteArrows(payload.playerId, payload.entries);
                }
            });
            net->RegisterRPC<Shared::RPC::Shots>([](const Shared::RPC::Shots &payload, MafiaNet::Packet *) {
                if (payload.playerId && !payload.entries.empty()) {
                    Game::QueueRemoteShots(payload.playerId, payload.entries);
                }
            });
            net->RegisterRPC<Shared::RPC::AnimationState>([](const Shared::RPC::AnimationState &payload, MafiaNet::Packet *) {
                if (payload.playerId && !payload.data.empty()) {
                    if (payload.part == 1) {
                        Game::ApplyMountAnimation(payload.playerId, payload.data);
                    }
                    else if (payload.part == 2) {
                        Game::ApplyRemoteMovement(payload.playerId, payload.data);
                    }
                    else if (payload.part == 3) {
                        Game::ApplyRemoteExtraBlocks(payload.playerId, payload.data);
                    }
                    else {
                        Game::ApplyRemoteAnimation(payload.playerId, payload.data);
                    }
                }
            });
        }
        Framework::Logging::GetLogger("AvatarMP")->info("Client initialized");
    }

    void Application::AttachWindow(HWND window) {
        if (gGameWindowProc || !window) {
            return;
        }
        _input->SetWindow(window);
        _window = window;
        HookCursor();
        gGameWindowProc = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(window, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(WindowProc)));
        Trace("window %p attached (game window procedure %p)", window, gGameWindowProc);
    }

    bool Application::ScriptViewFocused() const {
        auto *web = const_cast<Application *>(this)->GetWebManager();
        return web && web->IsInitialized() && web->IsAnyViewFocused();
    }

    void Application::ModuleRegister(Framework::Scripting::Engine *engine) {
        if (!engine || !engine->IsInitialized()) {
            return;
        }
        v8::Isolate *isolate = engine->GetIsolate();
        v8::Locker locker(isolate);
        v8::Isolate::Scope isolateScope(isolate);
        v8::HandleScope handleScope(isolate);
        v8::Local<v8::Context> context = engine->GetContext();
        v8::Context::Scope contextScope(context);
        ScriptNatives::Register(isolate, context);
        Features::ScriptUi::Register(isolate, context);
    }

    bool Application::WornLook(Shared::Entities::PlayerLook &look) const {
        if (_wornLook.known) {
            look = _wornLook;
            return true;
        }
        if (_savedLook.known) {
            look = _savedLook;
            return true;
        }
        return false;
    }

    void Application::WearLook(const Shared::Entities::PlayerLook &look, bool share) {
        Game::SetMyLook(look);
        if (!share) {
            return;
        }
        _wornLook  = look;
        _savedLook = look;
        if (FILE *file = std::fopen((gProjectPath + "\\look.bin").c_str(), "wb")) {
            std::fwrite(&look, sizeof(look), 1, file);
            std::fclose(file);
        }
        if (auto *net = GetNetworkingEngine()->GetNetworkClient(); net && net->GetConnectionState() == Framework::Networking::PeerState::CONNECTED) {
            Shared::RPC::SetLook message;
            message.look = look;
            net->BroadcastRPC(message);
        }
    }

    // Not as soon as CEF is initialised: a view made while CEF still brings up its first one (the F6
    // panel, preloaded) faulted every later pump (libcef+4bf1d88, a dead WeakPtr). Once that page has
    // answered, and a moment more.
    bool Application::CanShowScriptViews() {
        return _webStarted && !_webFailed && GetWebManager() && GetWebManager()->IsInitialized() && _webPageReadyAt && GetTickCount64() - _webPageReadyAt > 1000;
    }

    void Application::PlayHuman(const std::vector<std::string> &parts) {
        if (parts.empty()) {
            if (_humanShown) {
                Game::StopHumanPlayer();
            }
            _humanShown = false;
            return;
        }
        Game::PlayHumanWithLook(parts);
        _humanShown     = true;
        _humanAppliedAt = GetTickCount64();
    }

    bool Application::OverlayHasInput() const {
        return _connectWindowVisible || _lookEditorVisible || _worldEditorVisible || _studioVisible || _webUiVisible || ScriptViewFocused() || GetChatBox().IsInputActive();
    }

    void Application::QueueImGuiMessage(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
        std::lock_guard lock(_pendingMutex);
        _pending.push_back({window, message, wParam, lParam});
    }

    void Application::FlushInput() {
        std::vector<PendingEvent> pending;
        {
            std::lock_guard lock(_pendingMutex);
            pending.swap(_pending);
        }
        for (const auto &event : pending) {
            GetImGUI()->ProcessEvent(event.window, event.message, event.wParam, event.lParam);
        }
        PollKeyboard();
        // ImGui draws its own cursor while the overlay has the mouse: the game hides the system one.
        ImGui::GetIO().MouseDrawCursor = OverlayHasInput();
    }

    namespace {
        ImGuiKey ToImGuiKey(int vk) {
            if (vk >= 'A' && vk <= 'Z') {
                return static_cast<ImGuiKey>(ImGuiKey_A + (vk - 'A'));
            }
            switch (vk) {
            case VK_BACK: return ImGuiKey_Backspace;
            case VK_RETURN: return ImGuiKey_Enter;
            case VK_ESCAPE: return ImGuiKey_Escape;
            case VK_TAB: return ImGuiKey_Tab;
            case VK_LEFT: return ImGuiKey_LeftArrow;
            case VK_RIGHT: return ImGuiKey_RightArrow;
            case VK_UP: return ImGuiKey_UpArrow;
            case VK_DOWN: return ImGuiKey_DownArrow;
            case VK_HOME: return ImGuiKey_Home;
            case VK_END: return ImGuiKey_End;
            case VK_DELETE: return ImGuiKey_Delete;
            case VK_PRIOR: return ImGuiKey_PageUp;
            case VK_NEXT: return ImGuiKey_PageDown;
            default: return ImGuiKey_None;
            }
        }

        bool IsModifier(int vk) {
            switch (vk) {
            case VK_SHIFT:
            case VK_LSHIFT:
            case VK_RSHIFT:
            case VK_CONTROL:
            case VK_LCONTROL:
            case VK_RCONTROL:
            case VK_MENU:
            case VK_LMENU:
            case VK_RMENU:
            case VK_LWIN:
            case VK_RWIN:
            case VK_CAPITAL: return true;
            default: return false;
            }
        }

        bool IsDown(int vk) {
            return (GetAsyncKeyState(vk) & 0x8000) != 0;
        }
    } // namespace

    namespace {
        // In game the mouse is the game's: it hides the cursor, clips it to the window and puts it
        // back in the middle every frame. While the overlay has the input, those calls are skipped.
        using SetCursorPos_t               = BOOL(WINAPI *)(int, int);
        using ClipCursor_t                 = BOOL(WINAPI *)(const RECT *);
        SetCursorPos_t SetCursorPos_original = nullptr;
        ClipCursor_t ClipCursor_original     = nullptr;

        bool OverlayOwnsMouse() {
            return gApplication && gApplication->OverlayWantsInput();
        }

        BOOL WINAPI SetCursorPosHook(int x, int y) {
            return OverlayOwnsMouse() ? TRUE : SetCursorPos_original(x, y);
        }

        BOOL WINAPI ClipCursorHook(const RECT *rect) {
            return ClipCursor_original(OverlayOwnsMouse() ? nullptr : rect);
        }
    } // namespace

    void Application::HookCursor() {
        static bool hooked = false;
        if (hooked) {
            return;
        }
        hooked           = true;
        const auto first = MH_CreateHookApi(L"user32", "SetCursorPos", reinterpret_cast<LPVOID>(&SetCursorPosHook), reinterpret_cast<LPVOID *>(&SetCursorPos_original));
        const auto other = MH_CreateHookApi(L"user32", "ClipCursor", reinterpret_cast<LPVOID>(&ClipCursorHook), reinterpret_cast<LPVOID *>(&ClipCursor_original));
        MH_EnableHook(MH_ALL_HOOKS);
        Trace("cursor hooks: SetCursorPos %s, ClipCursor %s", first == MH_OK ? "yes" : "no", other == MH_OK ? "yes" : "no");
    }

    // The mouse for ImGui, read once a frame while the overlay has the input: the game's raw input
    // keeps most mouse messages from its window.
    void Application::PollMouse() {
        const bool owned = OverlayHasInput();
        if (owned && !_mouseOwned && ClipCursor_original) {
            ClipCursor_original(nullptr); // free it at once
        }
        _mouseOwned = owned;
        if (!owned) {
            return;
        }
        auto &io = ImGui::GetIO();
        POINT point;
        if (GetCursorPos(&point) && ScreenToClient(_window, &point)) {
            io.AddMousePosEvent(static_cast<float>(point.x), static_cast<float>(point.y));
        }
        const int buttons[3] {VK_LBUTTON, VK_RBUTTON, VK_MBUTTON};
        for (int i = 0; i < 3; ++i) {
            const bool down = (GetAsyncKeyState(buttons[i]) & 0x8000) != 0;
            if (down != _mouseDown[i]) {
                _mouseDown[i] = down;
                io.AddMouseButtonEvent(i, down);
            }
        }
    }

    void Application::PollKeyboard() {
        // The game reads the keyboard without most key messages reaching its window, so the overlay
        // reads the key state itself, once a frame, while the game window has the focus.
        if (!_window || GetForegroundWindow() != _window) {
            static bool reported = false;
            if (OverlayHasInput() && !reported) {
                reported = true;
                Trace("keyboard: not read, the foreground window is %p, not the game's %p", GetForegroundWindow(), _window);
            }
            std::fill(std::begin(_keysDown), std::end(_keysDown), false);
            return;
        }
        PollMouse();
        // Shift only: ImGui drops typed characters while it believes Ctrl is held, and Ctrl and
        // Alt are no use to the overlay's text fields (AltGr text comes from ToUnicode).
        ImGui::GetIO().AddKeyEvent(ImGuiMod_Shift, IsDown(VK_SHIFT));

        const ULONGLONG now = GetTickCount64();
        for (int vk = 0x08; vk < 0xFF; ++vk) {
            if (IsModifier(vk)) {
                continue;
            }
            const bool down = IsDown(vk);
            const bool was  = _keysDown[vk];
            _keysDown[vk]   = down;
            if (down != was && _keyEdgesTraced < 60) {
                ++_keyEdgesTraced;
                Trace("key %02X %s", vk, down ? "down" : "up");
            }
            if (down && !was) {
                _keyRepeatAt[vk] = now + 400;
                OnKey(vk, true);
            }
            else if (down && now >= _keyRepeatAt[vk]) {
                _keyRepeatAt[vk] = now + 40;
                OnKey(vk, true);
            }
            else if (!down && was) {
                OnKey(vk, false);
            }
        }
    }

    void Application::OnKey(int vk, bool down) {
        // F8 shows or hides the connection window; T or Enter starts a chat line once in a session.
        auto &chat = GetChatBox();
        // A release always reaches ImGui: the Enter that sends a line is released after the chat
        // closed, and ImGui would otherwise hold it down and close the next line at once.
        const ImGuiKey key = ToImGuiKey(vk);
        if (!down && key != ImGuiKey_None) {
            ImGui::GetIO().AddKeyEvent(key, false);
        }
        // Test: F10 spawns an NPC 3 m from the player, and removes it the next time
        // (docs/re/spawn.md). F9 does not reach the client on this setup.
        if (down && vk == VK_F10 && !OverlayHasInput()) {
            if (_testNpcOut) {
                Game::RequestTestDespawn();
                Trace("test despawn requested");
            }
            else {
                Game::LocalPlayerState player;
                if (Game::ReadLocalPlayer(player)) {
                    const float position[3] {player.position[0] + 3.0f, player.position[1], player.position[2]};
                    Game::RequestTestSpawn(position, player.heading);
                    Trace("test spawn requested");
                }
            }
            _testNpcOut = !_testNpcOut;
            return;
        }
        if (down && vk == VK_F5) {
            _studioVisible = !_studioVisible;
            return;
        }
        if (down && vk == VK_F7) {
            _worldEditorVisible = !_worldEditorVisible;
            return;
        }
        if (down && vk == VK_F6) {
            SetWebUi(-1);
            return;
        }
        if (down && vk == VK_F8) {
            // Over the loading screen: leave it for the menu.
            if (_loading) {
                _loading              = false;
                _connectWindowVisible = true;
                return;
            }
            _connectWindowVisible = !_connectWindowVisible;
            return;
        }
        if (down && !OverlayHasInput() && chat.IsSessionActive() && (vk == 'T' || vk == VK_RETURN)) {
            chat.OpenInput();
            return;
        }
        if (!OverlayHasInput()) {
            return;
        }

        auto &io = ImGui::GetIO();
        if (down && key != ImGuiKey_None) {
            io.AddKeyEvent(key, true);
        }
        if (!down || IsDown(VK_CONTROL) && !IsDown(VK_MENU)) {
            return;
        }
        // The text the key types with the modifiers held now (AltGr is Ctrl+Alt).
        BYTE keyboard[256] {};
        for (const int modifier : {VK_SHIFT, VK_LSHIFT, VK_RSHIFT, VK_CONTROL, VK_LCONTROL, VK_RCONTROL, VK_MENU, VK_LMENU, VK_RMENU}) {
            keyboard[modifier] = IsDown(modifier) ? 0x80 : 0;
        }
        keyboard[VK_CAPITAL] = (GetKeyState(VK_CAPITAL) & 1) ? 1 : 0;
        keyboard[vk]         = 0x80;
        wchar_t text[8] {};
        const int count = ToUnicode(static_cast<UINT>(vk), MapVirtualKeyW(static_cast<UINT>(vk), MAPVK_VK_TO_VSC), keyboard, text, 8, 0);
        for (int i = 0; i < count; ++i) {
            if (text[i] >= 0x20) {
                io.AddInputCharacterUTF16(text[i]);
                if (_charactersTraced < 20) {
                    ++_charactersTraced;
                    Trace("typed U+%04X (key %02X, chat %s) - async ctrl %d alt %d shift %d, imgui ctrl %d alt %d, text input %d, focus lost %d", text[i], vk, chat.IsInputActive() ? "open" : "closed", IsDown(VK_CONTROL), IsDown(VK_MENU),
                        IsDown(VK_SHIFT), io.KeyCtrl, io.KeyAlt, io.WantTextInput, io.AppFocusLost);
                }
            }
        }
    }

    bool Application::OnWindowMessage(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
        // This runs on the window's thread and ImGui renders on the presenting one: the mouse
        // messages ImGui must see are queued for FlushInput. The keyboard is polled there instead.
        _input->ProcessEvent(window, message, wParam, lParam);
        const bool overlay  = OverlayHasInput();
        const bool keyboard = (message >= WM_KEYFIRST && message <= WM_KEYLAST) || message == WM_INPUT;
        if (!keyboard) {
            QueueImGuiMessage(window, message, wParam, lParam);
        }
        // The HTML panel, while shown, gets the mouse and the keys (F6 itself is the game's toggle).
        if ((_webUiVisible || ScriptViewFocused()) && GetWebManager()) {
            if (message >= WM_MOUSEFIRST && message <= WM_MOUSELAST) {
                GetWebManager()->ProcessMouseEvent(window, message, wParam, lParam);
            }
            else if ((message == WM_KEYDOWN || message == WM_KEYUP || message == WM_CHAR || message == WM_SYSKEYDOWN || message == WM_SYSKEYUP) && wParam != VK_F6) {
                GetWebManager()->ProcessKeyboardEvent(window, message, wParam, lParam);
            }
        }
        return overlay && IsInputMessage(message);
    }

    namespace {
        // Milliseconds of the performance counter: the clock our game module stamps our movement
        // blocks with (guest_movement.cpp PreciseMs).
        double PreciseNowMs() {
            static const double perMs = [] {
                LARGE_INTEGER f;
                QueryPerformanceFrequency(&f);
                return static_cast<double>(f.QuadPart) / 1000.0;
            }();
            LARGE_INTEGER c;
            QueryPerformanceCounter(&c);
            return static_cast<double>(c.QuadPart) / perMs;
        }

        // Heading in radians about the up axis of a rotation, and back. The game is y-up.
        float HeadingOf(const glm::quat &rotation) {
            return std::atan2(2.0f * (rotation.w * rotation.y + rotation.x * rotation.z), 1.0f - 2.0f * (rotation.x * rotation.x + rotation.y * rotation.y));
        }
        glm::quat RotationOf(float heading) {
            return glm::angleAxis(heading, glm::vec3(0.0f, 1.0f, 0.0f));
        }
    } // namespace

    void Application::SendAnimation() {
        auto *net = GetNetworkingEngine()->GetNetworkClient();
        if (!net || net->GetConnectionState() != Framework::Networking::PeerState::CONNECTED) {
            return;
        }
        // Damage we did to other players' characters (PvP), to their owners through the server.
        for (const auto &[target, amount] : Game::TakeDealtDamage()) {
            Shared::RPC::Damage message;
            message.targetId = target;
            message.amount   = amount;
            net->BroadcastRPC(message);
        }
        // The world's entity states our game changed (harvests, crates), for everyone.
        if (const auto changes = Game::TakeEntityStateChanges(); !changes.empty()) {
            Shared::RPC::EntityStates message;
            for (const auto &change : changes) {
                message.changes.push_back({change.uid, change.bit, change.on});
                if (message.changes.size() == Shared::RPC::EntityStates::kMax) {
                    net->BroadcastRPC(message);
                    message.changes.clear();
                }
            }
            if (!message.changes.empty()) {
                net->BroadcastRPC(message);
            }
        }
        // Damage our copies of the server's NPCs took, to their simulators through the server.
        for (const auto &[npc, amount] : _worldService.TakeDamageDealt()) {
            Shared::RPC::NpcDamage message;
            message.npcId  = npc;
            message.amount = amount;
            net->BroadcastRPC(message);
        }
        // Our arrows, as soon as they are launched.
        if (std::string arrows = Game::TakeLocalArrows(); !arrows.empty()) {
            Shared::RPC::Arrows message;
            message.entries = std::move(arrows);
            net->BroadcastRPC(message, MafiaNet::Priority::High, MafiaNet::Reliability::ReliableOrdered, MafiaNet::UNASSIGNED_RAKNET_GUID, Framework::Networking::Channel::Presentation);
        }
        // Our gun shots, as soon as they are fired.
        if (std::string shots = Game::TakeLocalShots(); !shots.empty()) {
            Shared::RPC::Shots message;
            message.entries = std::move(shots);
            net->BroadcastRPC(message, MafiaNet::Priority::High, MafiaNet::Reliability::ReliableOrdered, MafiaNet::UNASSIGNED_RAKNET_GUID, Framework::Networking::Channel::Presentation);
        }
        const ULONGLONG now = GetTickCount64();
        if (now - _animationSentAt < 50) {
            return;
        }
        _animationSentAt = now;
        const bool all   = now - _animationFullSentAt >= 500;
        if (all) {
            _animationFullSentAt = now;
        }
        // Our character's animation variables, then our mount's while we ride. A client's only peer
        // is the server.
        // Part 2, our movement block, is no longer sent: it travels on our avatar's transform as its
        // movement sample (docs/design/sync.md); receivers keep reading part 2 from recordings.
        // Part 3: our extra state blocks (look/aim point, movement input; game/guest_movement.h).
        for (uint8_t part = 0; part < 4; ++part) {
            if (part == 2) {
                continue;
            }
            Shared::RPC::AnimationState message;
            message.part = part;
            message.data = part == 0 ? Game::CaptureLocalAnimation(all)
                         : part == 1 ? Game::CaptureMountAnimation(all)
                         : part == 2 ? Game::TakeLocalMovement()
                                     : Game::TakeLocalExtraBlocks();
            if (!message.data.empty()) {
                // Each part on its own channel, never Presentation, where the shots and arrows go reliable:
                // a lost reliable message held back every animation message queued behind it
                // (shared/net/channels.h).
                net->BroadcastRPC(message, MafiaNet::Priority::High, MafiaNet::Reliability::UnreliableSequenced, MafiaNet::UNASSIGNED_RAKNET_GUID, Shared::Net::AnimationPartChannel(part));
            }
        }
    }

    void Application::SyncPlayers() {
        auto *replication = Framework::CoreModules::GetReplication();
        if (!replication) {
            if (!_remotePlayers.empty()) {
                _remotePlayers.clear();
                Game::SetRemotePlayers({});
                Game::PublishAnimationPoses(nullptr, 0);
                Game::SetNativePoses(nullptr, 0);
            }
            return;
        }
        // Our avatar carries the character's pose; the Framework sends it upstream as it changes.
        Game::LocalPlayerState local;
        const bool hasLocal = Game::ReadLocalPlayer(local);
        if (hasLocal) {
            Game::ProbeLocalPlayerState(local.entity);
        }
        const glm::vec3 localPosition {local.position[0], local.position[1], local.position[2]};
        const auto self = replication->GetMyGUID();
        _remotePlayers.clear();
        _nametags.clear();
        std::vector<Game::RemotePlayerPose> poses;
        std::vector<std::pair<uint64_t, Shared::Entities::PlayerWeapon>> weapons;
        std::vector<std::pair<uint64_t, Shared::Entities::PlayerMount>> mounts;
        std::vector<std::pair<uint64_t, Shared::Entities::PlayerForm>> forms;
        std::vector<std::pair<uint64_t, Shared::Entities::PlayerEmote>> emotes;
        std::vector<std::pair<uint64_t, Shared::Entities::PlayerHumanLook>> humanLooks;
        std::vector<std::pair<uint64_t, float>> healths;
        static ULONGLONG lastReport = 0;
        const bool report           = GetTickCount64() - lastReport >= 5000;
        if (report) {
            lastReport = GetTickCount64();
        }
        const Framework::Networking::Replication::ClientEntities entities(*replication);
        entities.ForEachEntity([&](Framework::Networking::Replication::NetworkEntity *entity) {
            if (report) {
                auto *asPlayer = dynamic_cast<Shared::Entities::PlayerEntity *>(entity);
                Trace("entity %llu: %s, owner %s, at %.1f %.1f %.1f", static_cast<unsigned long long>(entity->GetNetworkID()), asPlayer ? asPlayer->nickname.c_str() : "(not a player)",
                    entity->ownerGUID == self ? "us" : (entity->ownerGUID == MafiaNet::UNASSIGNED_PEER_GUID ? "server" : "another player"), entity->position.x, entity->position.y, entity->position.z);
            }
            auto *player = dynamic_cast<Shared::Entities::PlayerEntity *>(entity);
            if (!player) {
                return;
            }
            if (player->ownerGUID == self) {
                if (auto *mine = dynamic_cast<Features::Player::Player *>(player)) {
                    mine->MarkLocal();
                }
                if (hasLocal) {
                    // Our movement block, as our game last wrote it, on our avatar's transform with the
                    // time it was taken: the sample the others' characters are driven from, on our
                    // clock end to end (docs/design/sync.md).
                    Game::LocalMovementSample sample;
                    if (Game::TakeLocalMovementSample(sample) && sample.size <= player->movement.packed.size()) {
                        player->movement.kind = sample.kind;
                        player->movement.size = sample.size;
                        ++player->movement.seq;
                        std::memcpy(player->movement.packed.data(), sample.packed, sample.size);
                        const auto age          = static_cast<MafiaNet::Time>(std::llround(sample.ageMs));
                        const MafiaNet::Time at = MafiaNet::GetTime();
                        player->movementTakenAt = at > age ? at - age : at;
                        _ownerVelocity.Add(sample.takenMs, glm::vec3(sample.position[0], sample.position[1], sample.position[2]));
                        _ownerVelocityKnown = true;
                    }
                    // Sent with its velocity, so receivers can blend and extrapolate it: the block's own
                    // displacement over its precise times; before our game wrote one, an average of the
                    // frame-to-frame motion.
                    const ULONGLONG now = GetTickCount64();
                    if (_ownerVelocityKnown) {
                        _localVelocity = _ownerVelocity.At(PreciseNowMs());
                    }
                    else if (_lastLocalAt && now > _lastLocalAt) {
                        const glm::vec3 measured = (localPosition - _lastLocalPosition) / (static_cast<float>(now - _lastLocalAt) / 1000.0f);
                        _localVelocity           = glm::mix(_localVelocity, measured, 0.3f);
                    }
                    _lastLocalPosition = localPosition;
                    _lastLocalAt       = now;
                    player->position   = localPosition;
                    player->velocity   = _localVelocity;
                    player->rotation   = RotationOf(local.heading);
                    Game::MovementState movement;
                    if (Game::ReadMovementState(local.entity, movement)) {
                        player->crouched  = movement.crouched ? 1 : 0;
                        player->airType   = static_cast<uint8_t>(movement.airType);
                        player->traversal = static_cast<uint8_t>(movement.traversal);
                        player->charged   = movement.jumpHeight > 2.0f ? 1 : 0;
                        player->jumps     = static_cast<uint16_t>(movement.jumpCount);
                    }
                    Shared::Entities::PlayerWeapon weapon;
                    if (Game::GetLocalWeapon(weapon) && !(player->weapon == weapon)) {
                        player->weapon = weapon;
                    }
                    if (const auto mount = Game::GetLocalMount(); !(player->mount == mount)) {
                        player->mount = mount;
                    }
                    // The form we play instead of the Na'vi (game/forms.h): the others show it over our character.
                    if (const auto form = Game::GetLocalForm(); !(player->form == form)) {
                        player->form = form;
                    }
                    // And the clothes of our Human.play human (game/human_look.h): the others dress theirs with them.
                    if (const auto humanLook = Game::GetLocalHumanLook(); !(player->humanLook == humanLook)) {
                        player->humanLook = humanLook;
                    }
                    // The game emote we play (game/emotes.h): the others play it on our character.
                    if (const auto emote = Game::GetLocalEmote(); !(player->emote == emote)) {
                        player->emote = emote;
                    }
                    if (const float health = Game::GetLocalHealth(); std::abs(health - player->health) > 0.5f) {
                        player->health = health;
                    }
                    if (const float max = Game::GetLocalMaxHealth(); max != player->maxHealth) {
                        player->maxHealth = max;
                    }
                    // Our saved look, sent once on joining (the server forgets looks when it restarts).
                    if (!_savedLookLoaded) {
                        _savedLookLoaded = true;
                        if (FILE *file = std::fopen((gProjectPath + "\\look.bin").c_str(), "rb")) {
                            Shared::Entities::PlayerLook saved;
                            char bytes[sizeof(saved) + 1];
                            const size_t read = std::fread(bytes, 1, sizeof(bytes), file);
                            if (Shared::Entities::PlayerLook::FromBytes(bytes, read, saved) && saved.known) {
                                _savedLook = saved;
                            }
                            std::fclose(file);
                        }
                    }
                    if (!_savedLookSent && _savedLook.known && Game::IsLocalInWorld()) {
                        _savedLookSent = true;
                        if (!(player->look == _savedLook)) {
                            _wornLook = _savedLook;
                            Game::SetMyLook(_savedLook);
                            if (auto *client = GetNetworkingEngine()->GetNetworkClient()) {
                                Shared::RPC::SetLook message;
                                message.look = _savedLook;
                                client->BroadcastRPC(message);
                            }
                        }
                    }
                    // The look the server keeps for us (from last time, or set by it): worn once.
                    if (player->look.known && !(player->look == _wornLook)) {
                        _wornLook = player->look;
                        Game::SetMyLook(player->look);
                    }
                }
                return;
            }
            // Shown a fixed delay behind the newest pose, blended: smooth whatever the network does.
            Framework::Utils::TransformSnapshot shown {player->position, player->velocity, player->rotation};
            if (auto *client = dynamic_cast<Features::Player::Player *>(player); !client || !client->SamplePose(shown)) {
                return;
            }
            Game::RemotePlayerPose pose;
            pose.playerId    = player->GetNetworkID();
            pose.position[0] = shown.position.x;
            pose.position[1] = shown.position.y;
            pose.position[2] = shown.position.z;
            pose.heading     = HeadingOf(shown.rotation);
            pose.velocity[0] = shown.velocity.x;
            pose.velocity[1] = shown.velocity.z;
            pose.crouched    = player->crouched;
            pose.airType     = player->airType;
            pose.traversal   = player->traversal;
            pose.charged     = player->charged;
            pose.jumps       = player->jumps;
            {
                // Turn rate from the shown headings, smoothed over about 0.15 s.
                auto &turn          = _turns[pose.playerId];
                const ULONGLONG now = GetTickCount64();
                if (turn.at && now > turn.at) {
                    const float seconds = static_cast<float>(now - turn.at) / 1000.0f;
                    const float rate    = std::remainder(pose.heading - turn.heading, 6.2831853f) / seconds;
                    turn.rate += (rate - turn.rate) * (1.0f - std::exp(-seconds / 0.15f));
                }
                turn.heading = pose.heading;
                turn.at      = now;
                pose.yawRate = turn.rate;
            }
            poses.push_back(pose);
            weapons.emplace_back(pose.playerId, player->weapon);
            mounts.emplace_back(pose.playerId, player->mount);
            forms.emplace_back(pose.playerId, player->form);
            emotes.emplace_back(pose.playerId, player->emote);
            if (player->humanLook.count) {
                humanLooks.emplace_back(pose.playerId, player->humanLook);
            }
            healths.emplace_back(pose.playerId, player->health);
            {
                // Above the body this client draws (its animation root, read this frame on the main
                // thread), as KCDC does: the tag stays on the body whatever the body's delay. Not the head
                // bone: read from here, its model pose flips between two buffers frame to frame (0.3 m
                // apart on a standing character, measured with `boneproj`), the root does not. The
                // stream's position only while the replica is not drawn.
                Nametag tag {player->nickname, shown.position, player->health >= 0.0f && player->maxHealth > 0.0f ? 100.0f * player->health / player->maxHealth : -1.0f, static_cast<uint64_t>(player->ownerGUID)};
                uint64_t age            = 0;
                const uintptr_t replica = Game::ReplicaOfPlayer(pose.playerId, &age);
                float head[16] {};
                if (replica && age < 500 && Game::AgentBoneWorld(replica, "", head)) {
                    const glm::vec3 bone {head[12], head[13], head[14]};
                    if (glm::distance(bone, shown.position) < 10.0f) {
                        if (GetTickCount64() - _nametagTraceAt >= 2000) {
                            _nametagTraceAt = GetTickCount64();
                            Core::Trace("nametag: %s on the drawn body, %.2f m from the stream's position (horizontal %.2f m)", player->nickname.c_str(), glm::distance(bone, shown.position),
                                glm::distance(glm::vec2(bone.x, bone.z), glm::vec2(shown.position.x, shown.position.z)));
                        }
                        // The height: the head bone's above the root, smoothed (its two buffers average
                        // out), so a human's tag sits on a human's head and a Na'vi's on a Na'vi's.
                        float headRows[16] {};
                        float &height = _nametagHeights[pose.playerId];
                        if (Game::AgentBoneWorld(replica, "C_head", headRows) && std::isfinite(headRows[13])) {
                            const float measured = std::clamp(headRows[13] - bone.y, 0.8f, 3.5f);
                            height               = height > 0.0f ? height + 0.15f * (measured - height) : measured;
                        }
                        constexpr float kAboveHead = 0.45f;
                        tag.position               = bone;
                        tag.position.y += (height > 0.0f ? height : 2.75f) + kAboveHead;
                        tag.onBody = true;
                    }
                }
                _nametags.push_back(tag);
            }
            std::string sync = "no character";
            Game::PuppetStats stats;
            if (Game::GetPuppetStats(player->GetNetworkID(), stats)) {
                sync = fmt::format("sync gap {:.2f} m (max {:.2f}), jumps {}", stats.errorMean, stats.errorMax, stats.jumps);
            }
            const char *air = player->airType == 0 ? "ground" : (player->airType == 5 ? "take-off" : "air");
            _remotePlayers.push_back(fmt::format("{}  {:.1f} m away  -  {}  -  {}{}, jump #{}{}{}", player->nickname, hasLocal ? glm::distance(player->position, localPosition) : 0.0f, sync,
                player->crouched ? "crouched, " : "", air, player->jumps, player->charged ? " (power)" : "", player->traversal == 2 ? ", climbing" : (player->traversal == 1 ? ", step up" : "")));
        });
        if (_nativePlayers) {
            if (!_playHuman) {
                Game::PublishAnimationPoses(nullptr, 0);
            }
            // Playing as a human: the puppet system walks a human NPC to our own pose, and our
            // Na'vi is hidden.
            if (_playHuman && hasLocal) {
                Game::RemotePlayerPose me;
                me.playerId = 0xFFFFFFFFull;
                std::memcpy(me.position, local.position, sizeof(me.position));
                me.heading     = local.heading;
                me.velocity[0] = _localVelocity.x;
                me.velocity[1] = _localVelocity.z;
                // Placed on our pose and animated on this client every frame (puppet_animation).
                Game::PublishAnimationPoses(&me, 1);
                Game::SetRemotePlayers({me});
                Game::SetAgentVisible(local.entity, false);
                Game::SetPhantomlessConfig(_humanConfig);
                Game::SetHumanCamera(true);
                // Movement animation only (crouch/jump state requests made the human crouch and aim).
                // Its walk comes from the motion plans of its server move orders (docs/re/
                // human_animation.md): no variables written here, they overrode the plan's.
                Game::SetPuppetAnimation(false);
                Game::SetPuppetMotionOnly(true);
                // Move orders ahead of us plus placement (no teleport, which cancelled the orders) on the
                // game's server; this client places its replica on our pose every frame.
                Game::SetExactPlacement(false);
                _puppetHumanShown = true;
            }
            else {
                Game::SetRemotePlayers({});
                Game::SetPhantomlessConfig({});
                Game::SetHumanCamera(false);
                Game::SetPuppetAnimation(_driveAnimation);
                Game::SetPuppetMotionOnly(false);
                Game::SetExactPlacement(_exactPlacement);
                // (Its own flag: _humanShown is the modular human's, Human.play and F8.)
                if (_puppetHumanShown && hasLocal) {
                    Game::SetAgentVisible(local.entity, true);
                    _puppetHumanShown = false;
                }
            }
            // Poses for movement only: which players have a character comes from replication
            // (Player's Replica3 hooks, PlayerService).
            Game::SetNativePoses(poses.data(), poses.size());
            Game::SetNativeWeapons(std::move(weapons));
            Game::SetNativeMounts(std::move(mounts));
            Game::SetNativeForms(std::move(forms), std::move(humanLooks));
            Game::SetNativeEmotes(std::move(emotes));
            Game::SetNativeHealths(std::move(healths));
        }
        else {
            Game::SetNativePoses(nullptr, 0);
            Game::PublishAnimationPoses(poses.data(), poses.size());
            Game::SetRemotePlayers(std::move(poses));
        }
        SendAnimation();
    }

    namespace {
        void DrawBackdrop(ImDrawList *draw, ImVec2 size, float t, float scale, float alpha);
    } // namespace

    void Application::PostUpdate() {
        if (_autoConnect && GetConnectionPhase() == Framework::Integrations::Client::ConnectionPhase::Disconnected) {
            _autoConnect = false;
            Connect();
        }
        TellVersion();
        SyncPlayers();
        _syncProbe.Frame();
        _worldService.Sync();
        _voiceService.Update(GetServerConfig(), GetConnectionPhase() != Framework::Integrations::Client::ConnectionPhase::Disconnected, _window && GetForegroundWindow() == _window,
            ImGui::GetCurrentContext() && ImGui::GetIO().WantTextInput);
        Checks::Flush();
        Crash::Poll();
        Watchdog::Start();
        Watchdog::Beat();
        CallTrace::Poll();
        GameModule::Poll();
        Game::MeasureNativeRiders();
        GetImGUI()->PushWidget([this]() {
            Framework::External::ImGUI::Widgets::DrawCornerText(Framework::External::ImGUI::Widgets::CORNER_RIGHT_BOTTOM, fmt::format("AvatarMP {}", AvatarMP::Version::rel));
            if (_showDebugOverlay && !_remotePlayers.empty()) {
                std::string list = "Players:";
                for (const auto &line : _remotePlayers) {
                    list += "\n" + line;
                }
                Framework::External::ImGUI::Widgets::DrawCornerText(Framework::External::ImGUI::Widgets::CORNER_LEFT_TOP, list);
            }
            // Test of docs/re/player.md: the local player as the game holds it.
            Game::LocalPlayerState player;
            if (!_showDebugOverlay) {
            }
            else if (Game::ReadLocalPlayer(player)) {
                Framework::External::ImGUI::Widgets::DrawCornerText(Framework::External::ImGUI::Widgets::CORNER_LEFT_BOTTOM,
                    fmt::format("player {:#x}  x {:.2f}  y {:.2f}  z {:.2f}  heading {:.1f} deg", player.entity, player.position[0], player.position[1], player.position[2], player.heading * 57.2957795f));
            }
            else {
                Framework::External::ImGUI::Widgets::DrawCornerText(Framework::External::ImGUI::Widgets::CORNER_LEFT_BOTTOM, "player: none");
            }
            // Before the loading screen returns: CEF starts behind it, so pages are up when it fades.
            UpdateWebUi();
            if (_loading) {
                DrawLoadingScreen();
                return;
            }
            // Not in the world (menu open after a failure, a disconnection): the game stays covered.
            // (After a second out of it: a short gap while in the world does not flash it.)
            static ULONGLONG outSince = 0;
            const bool out = !(GetConnectionPhase() == Framework::Integrations::Client::ConnectionPhase::InGame && Game::IsLocalInWorld());
            const ULONGLONG tick = GetTickCount64();
            outSince = out ? (outSince ? outSince : tick) : 0;
            if (out && tick - outSince >= 1000) {
                const ImVec2 size = ImGui::GetIO().DisplaySize;
                DrawBackdrop(ImGui::GetBackgroundDrawList(), size, static_cast<float>(GetTickCount64() % 3600000) / 1000.0f, size.y / 1080.0f, 1.0f);
            }
            DrawNametags();
            if (!out) {
                _voiceService.DrawLocalIndicator();
                Features::ScriptUi::Draw();
            }
            GetChatBox().Render();
            if (_worldEditorVisible) {
                DrawWorldGizmo();
                DrawWorldEditor();
            }
            if (_studioVisible) {
                DrawMaterialStudio();
            }
            // The keeper's time to the server, every 5 s.
            if (_timeKeeper.load() && GetTickCount64() - _timeReportAt >= 5000) {
                _timeReportAt = GetTickCount64();
                if (const float hour = Game::LastWorldHour(); hour >= 0.0f) {
                    if (auto *net = GetNetworkingEngine()->GetNetworkClient(); net && net->GetConnectionState() == Framework::Networking::PeerState::CONNECTED) {
                        Shared::RPC::WorldTime report;
                        report.hour = hour;
                        net->BroadcastRPC(report);
                    }
                }
            }
            if (_webStarted && !_webFailed) {
                // A new overlay size (the game's window resized): the views made again at it, and
                // not drawn for a few frames, their old textures being gone with the old size.
                const ImVec2 size = ImGui::GetIO().DisplaySize;
                if (size.x >= 1.0f && size.y >= 1.0f && (size.x != _webSize[0] || size.y != _webSize[1])) {
                    if (_webSize[0] > 0.0f) {
                        GetWebManager()->Resize(static_cast<int>(size.x), static_cast<int>(size.y));
                        Trace("web ui: overlay %.0fx%.0f -> %.0fx%.0f, views resized", _webSize[0], _webSize[1], size.x, size.y);
                    }
                    _webSize[0]      = size.x;
                    _webSize[1]      = size.y;
                    _webSettleFrames = 3;
                }
                if (_webSettleFrames > 0) {
                    --_webSettleFrames;
                }
                else {
                    GetWebManager()->SubmitImGuiDraws();
                }
                if (_webUiVisible && GetTickCount64() - _webTraceAt >= 5000) {
                    _webTraceAt = GetTickCount64();
                    if (auto *view = GetWebManager()->GetView(_webViewId)) {
                        Trace("web ui: shown %d, on screen %d, focus %d, texture %p, suppressed %d", view->ShouldDisplay(), view->IsOnScreen(), view->HasFocus(), view->GetNativeTexture(),
                            GetWebManager()->IsCompositingSuppressed());
                    }
                }
            }
            if (_lookEditorVisible) {
                DrawLookEditor();
            }
            if (_connectWindowVisible) {
                DrawConnectWindow();
            }
        });
    }

    namespace {
        // Night over Pandora behind the loading screen, and over the game whenever our player is not in the
        // world (the game's own warnings, menus and loading never show).
        void DrawBackdrop(ImDrawList *draw, ImVec2 size, float t, float scale, float alpha) {
            const auto colour = [alpha](int r, int g, int b, float a = 1.0f) {
                return IM_COL32(r, g, b, static_cast<int>(255.0f * a * alpha));
            };
            // Night over Pandora: deep blue-green, a violet glow up right, a teal one down left.
            draw->AddRectFilledMultiColor(ImVec2(0, 0), size, colour(6, 14, 22), colour(14, 10, 32), colour(4, 8, 12), colour(4, 18, 22));
            for (int i = 0; i < 3; ++i) {
                const float pulse = 0.5f + 0.5f * std::sin(t * 0.7f + i * 2.1f);
                draw->AddCircleFilled(ImVec2(size.x * (0.82f - i * 0.33f), size.y * (0.18f + i * 0.36f)), size.y * (0.45f + 0.05f * pulse), colour(i == 1 ? 54 : 110, i == 1 ? 208 : 90, i == 1 ? 240 : 255, 0.035f), 64);
            }
            // Drifting spores.
            for (int i = 0; i < 70; ++i) {
                const float seed  = static_cast<float>(i) * 12.9898f;
                const float x0    = std::fmod(std::sin(seed) * 43758.5453f, 1.0f);
                const float speed = 0.015f + 0.02f * std::fmod(std::abs(std::sin(seed * 1.7f)) * 1000.0f, 1.0f);
                const float y     = 1.1f - std::fmod(t * speed + std::abs(std::sin(seed * 3.1f)), 1.2f);
                const float x     = std::abs(x0) + 0.02f * std::sin(t * 0.6f + i);
                const float glow  = 0.35f + 0.65f * (0.5f + 0.5f * std::sin(t * 2.0f + i));
                const bool violet = i % 3 == 0;
                const ImVec2 at(size.x * x, size.y * y);
                draw->AddCircleFilled(at, 6.0f * scale, colour(violet ? 123 : 54, violet ? 108 : 208, violet ? 255 : 240, 0.08f * glow));
                draw->AddCircleFilled(at, 2.0f * scale, colour(violet ? 170 : 120, violet ? 160 : 235, 255, 0.85f * glow));
            }
        }
    } // namespace

    void Application::DrawLoadingScreen() {
        const ULONGLONG now = GetTickCount64();
        const auto phase    = GetConnectionPhase();
        using Phase         = Framework::Integrations::Client::ConnectionPhase;

        // Our player in the world (spawned somewhere real) for a moment: fade out.
        Game::LocalPlayerState player;
        const bool inWorld = phase == Phase::InGame && Game::IsLocalInWorld() && Game::ReadLocalPlayer(player) && (player.position[0] != 0.0f || player.position[2] != 0.0f);
        if (inWorld && !_inWorldAt) {
            _inWorldAt = now;
        }
        if (!inWorld && !_fadeAt) {
            _inWorldAt = 0;
        }
        if (_inWorldAt && !_fadeAt && now - _inWorldAt > 3500) {
            _fadeAt = now;
        }
        // A failure is shown for a while, then the menu takes over.
        if (_errorAt && now - _errorAt > 8000) {
            _loading              = false;
            _connectWindowVisible = true;
            return;
        }
        float alpha = 1.0f;
        if (_fadeAt) {
            alpha = 1.0f - static_cast<float>(now - _fadeAt) / 1200.0f;
            if (alpha <= 0.0f) {
                _loading = false;
                return;
            }
        }
        const auto colour = [alpha](int r, int g, int b, float a = 1.0f) {
            return IM_COL32(r, g, b, static_cast<int>(255.0f * a * alpha));
        };

        ImDrawList *draw   = ImGui::GetForegroundDrawList();
        const ImVec2 size  = ImGui::GetIO().DisplaySize;
        const float t      = static_cast<float>(now - _loadingAt) / 1000.0f;
        const float scale  = size.y / 1080.0f;
        ImFont *font       = ImGui::GetFont();

        DrawBackdrop(draw, size, t, scale, alpha);

        // Title, with a soft glow.
        const char *title     = "AvatarMP";
        const float titleSize = 120.0f * scale;
        const ImVec2 titleDim = font->CalcTextSizeA(titleSize, FLT_MAX, 0.0f, title);
        const ImVec2 titleAt((size.x - titleDim.x) * 0.5f, size.y * 0.34f);
        for (int i = 0; i < 8; ++i) {
            const float angle = i * 0.785f;
            draw->AddText(font, titleSize, ImVec2(titleAt.x + std::cos(angle) * 4.0f * scale, titleAt.y + std::sin(angle) * 4.0f * scale), colour(54, 208, 240, 0.08f), title);
        }
        draw->AddText(font, titleSize, titleAt, colour(236, 248, 252), title);
        const char *subtitle     = "AVATAR: FRONTIERS OF PANDORA  \xC2\xB7  MULTIPLAYER";
        const float subtitleSize = 26.0f * scale;
        const ImVec2 subtitleDim = font->CalcTextSizeA(subtitleSize, FLT_MAX, 0.0f, subtitle);
        draw->AddText(font, subtitleSize, ImVec2((size.x - subtitleDim.x) * 0.5f, titleAt.y + titleDim.y + 6.0f * scale), colour(120, 200, 225), subtitle);

        // Where we are: each part of the start as it really stands (none of them waits on the one before: the
        // server is joined while the game boots), with what the current one is doing and for how long.
        const float textSize = 24.0f * scale;
        const float left     = 90.0f * scale;
        float y              = size.y - 380.0f * scale;
        if (!_loadingError.empty()) {
            y = size.y - 300.0f * scale;
            draw->AddText(font, 30.0f * scale, ImVec2(left, y), colour(255, 110, 100), _gameSupported ? "Could not join the server" : "Game version not supported");
            draw->AddText(font, textSize, ImVec2(left, y + 44.0f * scale), colour(220, 230, 235), _loadingError.c_str());
            draw->AddText(font, textSize * 0.85f, ImVec2(left, y + 84.0f * scale), colour(130, 160, 170), "The menu opens in a moment (F8).");
        }
        else {
            enum class State { Waiting, Active, Done, Failed };
            struct Step {
                const char *name;
                State state;
                std::string detail;
            };
            const bool booted       = Game::BootDone();
            const bool joined       = phase == Phase::InGame;
            const int persistence   = Game::LocalPersistenceState();
            const bool worldStarted = Game::WorldStarted();
            const bool worldUp      = Game::IsInGameStage();
            Step steps[5];

            const auto boot = Game::GetBootStatus();
            steps[0]        = {"Starting the game", booted ? State::Done : boot.stuck ? State::Failed : State::Active, booted ? "" : boot.text.empty() ? "Getting ready" : boot.text};

            std::string serverDetail;
            switch (phase) {
            case Phase::Disconnected: serverDetail = "Waiting to connect"; break;
            case Phase::Connecting: serverDetail = fmt::format("Connecting to {}:{}", _host, _port); break;
            case Phase::Authenticating: serverDetail = "Checking the account"; break;
            case Phase::Downloading: {
                const auto &d = GetAssetDownloadStatus();
                if (const uint64_t consent = GetAssetConsentBytes()) {
                    serverDetail = fmt::format("The server wants to send {:.0f} MB of files: allow it in the menu (F8)", consent / 1048576.0);
                }
                else if (d.waitingForSlot) {
                    serverDetail = d.queuePosition >= 0 ? fmt::format("Server busy: {} ahead in the download queue", d.queuePosition) : "Server busy: waiting for a download slot";
                }
                else if (d.filesTotal) {
                    serverDetail = fmt::format("Downloading the server's files: {}/{}  \xC2\xB7  {:.1f} / {:.1f} MB{}", d.filesDownloaded, d.filesTotal, d.bytesDownloaded / 1048576.0, d.bytesTotal / 1048576.0,
                        d.bytesPerSecond ? fmt::format("  \xC2\xB7  {:.1f} MB/s", d.bytesPerSecond / 1048576.0) : std::string());
                }
                else {
                    serverDetail = "Checking the server's files";
                }
                break;
            }
            case Phase::Starting: serverDetail = "Receiving the world"; break;
            default: break;
            }
            steps[1] = {"Joining the server", joined ? State::Done : State::Active, joined ? "" : serverDetail};

            std::string saveDetail;
            State saveState = State::Waiting;
            if (persistence >= 4 && persistence != 0xB && persistence != 0xC) {
                saveState = State::Done;
            }
            else if (persistence == 0xB || persistence == 0xC) {
                saveState  = State::Failed;
                saveDetail = persistence == 0xB ? "The character could not be read" : "The save could not be read";
            }
            else if (persistence >= 0) {
                saveState  = State::Active;
                saveDetail = persistence <= 1 ? "Reading the save" : "Reading the character";
            }
            else if (worldStarted) {
                saveState  = State::Active;
                saveDetail = "Waiting for the game";
            }
            steps[2] = {Game::SessionSaveIsBaseline() ? "Loading the shared character" : "Loading the character", saveState, saveDetail};

            // The game's own loading: its phase, the streaming's current step, the fraction its bar shows.
            static const char *kPhases[15] = {"Starting", "Waiting for the map", "Loading the map", "Loading the terrain", "Loading around you", "Loading the environment", "Loading the sky",
                "Loading your character", "Finishing paths", "Adding the last objects", "Checking everything is loaded", "Loading vegetation", "Getting the game ready", "Going into the game", "Loaded"};
            const auto load = Game::GetWorldLoad();
            std::string worldDetail;
            if (!worldUp && load.active) {
                worldDetail = fmt::format("{}  \xC2\xB7  {:.0f} %", kPhases[load.phase], load.progress * 100.0f);
                if (load.phase == 4 && !load.step.empty() && load.step != "OK") {
                    worldDetail += "  \xC2\xB7  " + load.step;
                }
            }
            else if (!worldUp && worldStarted) {
                worldDetail = "Starting the world";
            }
            steps[3] = {"Loading Pandora", worldUp ? State::Done : worldStarted || load.active ? State::Active : State::Waiting, worldDetail};
            steps[4] = {"Entering the world", inWorld ? State::Done : worldUp ? State::Active : State::Waiting, inWorld || !worldUp ? "" : "Placing your character"};

            // How long the current step has run (the first active one).
            static int timedStep        = -1;
            static ULONGLONG timedSince = 0;
            int current                 = -1;
            for (int i = 0; i < 5 && current < 0; ++i) {
                if (steps[i].state == State::Active) {
                    current = i;
                }
            }
            if (current != timedStep) {
                timedStep  = current;
                timedSince = now;
            }

            const std::string joining = fmt::format("{}  \xC2\xB7  {}:{}  \xC2\xB7  {:.0f} s", _nickname, _host, _port, t);
            draw->AddText(font, textSize * 0.85f, ImVec2(left, y - 44.0f * scale), colour(130, 160, 170), joining.c_str());
            int done = 0;
            for (int i = 0; i < 5; ++i) {
                const Step &step = steps[i];
                const ImVec2 dot(left + 8.0f * scale, y + 15.0f * scale);
                switch (step.state) {
                case State::Done:
                    ++done;
                    draw->AddCircleFilled(dot, 7.0f * scale, colour(79, 227, 154));
                    break;
                case State::Failed: draw->AddCircleFilled(dot, 7.0f * scale, colour(255, 110, 100)); break;
                case State::Active: {
                    const float pulse = 0.5f + 0.5f * std::sin(t * 5.0f);
                    draw->AddCircleFilled(dot, (9.0f + 5.0f * pulse) * scale, colour(54, 208, 240, 0.18f));
                    draw->AddCircleFilled(dot, 7.0f * scale, colour(54, 208, 240));
                    break;
                }
                default: draw->AddCircle(dot, 6.0f * scale, colour(80, 100, 110), 24, 2.0f * scale); break;
                }
                draw->AddText(font, textSize, ImVec2(left + 30.0f * scale, y), step.state == State::Waiting ? colour(100, 120, 130) : colour(230, 242, 246), step.name);
                y += 36.0f * scale;
                if (!step.detail.empty()) {
                    std::string detail = step.detail;
                    if (i == current && now - timedSince >= 3000) {
                        detail += fmt::format("  \xC2\xB7  {} s", (now - timedSince) / 1000);
                    }
                    draw->AddText(font, textSize * 0.75f, ImVec2(left + 30.0f * scale, y - 4.0f * scale), step.state == State::Failed ? colour(255, 170, 80) : colour(130, 160, 170), detail.c_str());
                    y += 28.0f * scale;
                }
            }
            // Overall: the parts done, the download's share inside its own part.
            float fraction = done / 5.0f;
            if (phase == Phase::Downloading) {
                fraction += std::clamp(GetAssetDownloadStatus().progress, 0.0f, 1.0f) / 5.0f;
            }
            if (steps[3].state == State::Active && load.active) {
                fraction += load.progress / 5.0f;
            }
            const float barLeft = left, barRight = left + 520.0f * scale, barY0 = y + 14.0f * scale;
            draw->AddRectFilled(ImVec2(barLeft, barY0), ImVec2(barRight, barY0 + 6.0f * scale), colour(255, 255, 255, 0.08f), 3.0f * scale);
            draw->AddRectFilled(ImVec2(barLeft, barY0), ImVec2(barLeft + (barRight - barLeft) * fraction, barY0 + 6.0f * scale), colour(54, 208, 240), 3.0f * scale);
        }

        // Tips, one every few seconds.
        static const char *kTips[] = {"F8 opens the AvatarMP menu: appearance, weapons, mounts, players.", "T opens the chat.",
            "Call a direhorse from the Mounts tab of the F8 menu.", "Shots between players do damage: watch the health bars.", "Nothing you do here is written to your save."};
        const char *tip     = kTips[static_cast<size_t>(t / 6.0f) % (sizeof(kTips) / sizeof(kTips[0]))];
        const ImVec2 tipDim = font->CalcTextSizeA(textSize * 0.85f, FLT_MAX, 0.0f, tip);
        draw->AddText(font, textSize * 0.85f, ImVec2(size.x - tipDim.x - left, size.y - 120.0f * scale), colour(150, 190, 205), tip);

        // A thin bar along the bottom, sweeping while we wait.
        const float barY = size.y - 6.0f * scale;
        draw->AddRectFilled(ImVec2(0, barY), ImVec2(size.x, size.y), colour(255, 255, 255, 0.05f));
        const float sweep = std::fmod(t * 0.45f, 1.4f) - 0.2f;
        draw->AddRectFilledMultiColor(ImVec2(size.x * sweep, barY), ImVec2(size.x * (sweep + 0.2f), size.y), colour(54, 208, 240, 0.0f), colour(123, 108, 255, 0.9f), colour(123, 108, 255, 0.9f),
            colour(54, 208, 240, 0.0f));
        const std::string version = fmt::format("AvatarMP {}", AvatarMP::Version::rel);
        draw->AddText(font, 16.0f * scale, ImVec2(left, size.y - 40.0f * scale), colour(80, 105, 115), (version + "   \xC2\xB7   F8: menu").c_str());
    }

    void Application::DrawNametags() {
        // Above the character's feet, at a Na'vi's height (docs/re/camera.md: the game itself uses
        // the entity position plus 2.5 m when it has no head bone).
        constexpr float kTagHeight = 3.2f;
        const ImVec2 screen        = ImGui::GetIO().DisplaySize;
        auto *draw                 = ImGui::GetBackgroundDrawList();
        for (const auto &tag : _nametags) {
            const float lift = tag.onBody ? 0.0f : kTagHeight; // on the body: already above its head
            const float above[3] {tag.position.x, tag.position.y + lift, tag.position.z};
            float x = 0.0f, y = 0.0f, depth = 0.0f;
            if (!Game::WorldToScreen(above, screen.x, screen.y, x, y, depth) || depth > 80.0f) {
                continue;
            }
            // The Framework's nametag: name, a health bar when the player's health is known, and a
            // speaker icon while we hear them (features/voice).
            Framework::External::ImGUI::Widgets::NameTagStyle style;
            style.voiceLevel = _voiceService.SpeakerLevel(tag.owner, style.voiceWaves);
            Framework::External::ImGUI::Widgets::DrawNameTagAt(draw, ImVec2(x, y), depth, tag.name.c_str(), Framework::Networking::Replication::NametagState::kAllComponents, IM_COL32(255, 255, 255, 255), tag.healthPercent, {}, style);
        }
    }

    namespace {
        // The menu's look: rounded, dark, with the mod's accent colour. Applied once.
        void ApplyMenuStyle() {
            static bool applied = false;
            if (applied) {
                return;
            }
            applied           = true;
            ImGuiStyle &style = ImGui::GetStyle();
            style.WindowRounding    = 8.0f;
            style.FrameRounding     = 5.0f;
            style.GrabRounding      = 5.0f;
            style.TabRounding       = 5.0f;
            style.ChildRounding     = 6.0f;
            style.PopupRounding     = 6.0f;
            style.ScrollbarRounding = 6.0f;
            style.WindowPadding     = ImVec2(14.0f, 12.0f);
            style.FramePadding      = ImVec2(9.0f, 5.0f);
            style.ItemSpacing       = ImVec2(9.0f, 7.0f);
            style.WindowBorderSize  = 1.0f;
            ImVec4 *c                         = style.Colors;
            const ImVec4 accent               = ImVec4(0.18f, 0.62f, 0.78f, 1.00f);
            const ImVec4 accentHover          = ImVec4(0.26f, 0.72f, 0.88f, 1.00f);
            const ImVec4 accentActive         = ImVec4(0.12f, 0.50f, 0.66f, 1.00f);
            c[ImGuiCol_WindowBg]              = ImVec4(0.07f, 0.09f, 0.11f, 0.96f);
            c[ImGuiCol_ChildBg]               = ImVec4(0.10f, 0.12f, 0.15f, 1.00f);
            c[ImGuiCol_Border]                = ImVec4(0.20f, 0.30f, 0.36f, 0.70f);
            c[ImGuiCol_TitleBg]               = ImVec4(0.06f, 0.08f, 0.10f, 1.00f);
            c[ImGuiCol_TitleBgActive]         = ImVec4(0.08f, 0.20f, 0.26f, 1.00f);
            c[ImGuiCol_FrameBg]               = ImVec4(0.13f, 0.17f, 0.20f, 1.00f);
            c[ImGuiCol_FrameBgHovered]        = ImVec4(0.17f, 0.24f, 0.29f, 1.00f);
            c[ImGuiCol_FrameBgActive]         = ImVec4(0.20f, 0.30f, 0.36f, 1.00f);
            c[ImGuiCol_Button]                = accentActive;
            c[ImGuiCol_ButtonHovered]         = accentHover;
            c[ImGuiCol_ButtonActive]          = accent;
            c[ImGuiCol_Header]                = ImVec4(0.12f, 0.36f, 0.46f, 0.80f);
            c[ImGuiCol_HeaderHovered]         = accentHover;
            c[ImGuiCol_HeaderActive]          = accent;
            c[ImGuiCol_Tab]                   = ImVec4(0.10f, 0.16f, 0.20f, 1.00f);
            c[ImGuiCol_TabHovered]            = accentHover;
            c[ImGuiCol_TabSelected]           = accentActive;
            c[ImGuiCol_CheckMark]             = accentHover;
            c[ImGuiCol_SliderGrab]            = accent;
            c[ImGuiCol_SliderGrabActive]      = accentHover;
            c[ImGuiCol_Separator]             = ImVec4(0.20f, 0.30f, 0.36f, 0.70f);
            c[ImGuiCol_TextDisabled]          = ImVec4(0.55f, 0.62f, 0.66f, 1.00f);
        }

        void Hint(const char *text) {
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
            ImGui::TextWrapped("%s", text);
            ImGui::PopStyleColor();
        }

        bool WideButton(const char *label) {
            return ImGui::Button(label, ImVec2(-FLT_MIN, 34.0f));
        }
    } // namespace

    void Application::DrawConnectWindow() {
        ApplyMenuStyle();
        ImGui::SetNextWindowSize(ImVec2(520.0f, 470.0f), ImGuiCond_FirstUseEver);
        if (!ImGui::Begin("AvatarMP", &_connectWindowVisible, ImGuiWindowFlags_NoCollapse)) {
            ImGui::End();
            return;
        }
        const auto phase   = GetConnectionPhase();
        const bool offline = phase == Framework::Integrations::Client::ConnectionPhase::Disconnected;
        const bool online  = phase == Framework::Integrations::Client::ConnectionPhase::InGame;

        // Header: who we are and where.
        {
            const ImVec4 colour = online ? ImVec4(0.30f, 0.85f, 0.45f, 1.0f) : (offline ? ImVec4(0.85f, 0.35f, 0.30f, 1.0f) : ImVec4(0.95f, 0.75f, 0.25f, 1.0f));
            // A status dot (drawn: the font may not have the glyph).
            const ImVec2 at       = ImGui::GetCursorScreenPos();
            const float radius    = 5.0f;
            const float lineHeight = ImGui::GetTextLineHeight();
            ImGui::GetWindowDrawList()->AddCircleFilled(ImVec2(at.x + radius, at.y + lineHeight * 0.5f), radius, ImGui::GetColorU32(colour));
            ImGui::Dummy(ImVec2(radius * 2.0f + 2.0f, lineHeight));
            ImGui::SameLine();
            ImGui::TextColored(colour, "%s", online ? "Online" : (offline ? "Offline" : "Connecting..."));
            ImGui::SameLine();
            ImGui::TextDisabled("|  %s  |  %s:%d  |  v%s", _nickname, _host, _port, AvatarMP::Version::rel);
            ImGui::Separator();
        }

        if (ImGui::BeginTabBar("menu")) {
            // --- Server ---
            if (ImGui::BeginTabItem("Server")) {
                ImGui::SeparatorText("Connection");
                ImGui::BeginDisabled(!offline);
                ImGui::InputText("Address", _host, sizeof(_host));
                ImGui::InputInt("Port", &_port);
                ImGui::InputText("Nickname", _nickname, sizeof(_nickname));
                ImGui::EndDisabled();
                ImGui::Spacing();
                if (offline) {
                    if (WideButton("Connect")) {
                        Connect();
                    }
                }
                else if (WideButton("Disconnect")) {
                    (void)GetNetworkingEngine()->GetNetworkClient()->Disconnect();
                }
                // A first download over InstanceOptions::assetConsentThreshold waits for the player's OK
                // (security_audit_2026-12-10.md L5).
                if (const uint64_t consent = GetAssetConsentBytes()) {
                    ImGui::Spacing();
                    ImGui::TextWrapped("This server wants to send %.0f MB of files before you join.", consent / 1048576.0);
                    if (WideButton("Download them")) {
                        GrantAssetConsent();
                    }
                }
                if (!_status.empty()) {
                    ImGui::Spacing();
                    ImGui::TextWrapped("%s", _status.c_str());
                }
                ImGui::SeparatorText("Shortcuts");
                Hint("F8: show / hide this menu\nT: chat\nN (held): talk (push-to-talk; Voice tab)\n/bot stand: a still bot to test with\n/bot follow: the bot follows you (3 s behind)\n/bot off: remove the bot");
                ImGui::EndTabItem();
            }

            // --- Character ---
            if (ImGui::BeginTabItem("Character")) {
                ImGui::SeparatorText("Appearance");
                Hint("Body, face, hair, tattoos, outfits and gear. Other players see your look; nothing is written to your save.");
                ImGui::Spacing();
                if (WideButton("Open the appearance editor (all items)")) {
                    _lookEditorVisible = true;
                    _lookEditorFilled  = false;
                }
                ImGui::EndTabItem();
            }

            // --- Human ---
            if (ImGui::BeginTabItem("Human")) {
                DrawHumanTab();
                ImGui::EndTabItem();
            }

            // --- Weapons ---
            if (ImGui::BeginTabItem("Weapons")) {
                const auto armory = Game::GetArmory();
                ImGui::SeparatorText("Ammo");
                if (WideButton("Refill all ammo")) {
                    std::vector<std::pair<std::string, int>> give;
                    for (const auto &item : armory) {
                        if (item.kind == 3) {
                            give.emplace_back(std::string(reinterpret_cast<const char *>(item.guid), 16), -1); // -1: ammo
                        }
                    }
                    Game::GiveToMe(give);
                }
                Hint("On entering the world you get a longbow, assault rifle, shotgun, precision rifle, heavy bow and short bow, with all ammo. The first three are equipped; swap them in the game's weapons menu.");
                ImGui::SeparatorText("Armory");
                ImGui::SetNextItemWidth(-FLT_MIN);
                ImGui::InputTextWithHint("##weaponfilter", "Search weapons or ammo...", _weaponFilter, sizeof(_weaponFilter));
                const std::string weaponFilter = _weaponFilter;
                if (ImGui::BeginChild("armory", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders)) {
                    if (armory.empty()) {
                        Hint("The list appears once you are in the world.");
                    }
                    for (size_t i = 0; i < armory.size(); ++i) {
                        const auto &item = armory[i];
                        if (item.kind == 3 && weaponFilter.empty()) {
                            continue; // ammo only when searched
                        }
                        const std::string text = fmt::format("{}  ({})", item.uiName, item.group);
                        if (!weaponFilter.empty() && text.find(weaponFilter) == std::string::npos && item.name.find(weaponFilter) == std::string::npos) {
                            continue;
                        }
                        if (ImGui::SmallButton(fmt::format("Take##w{}", i).c_str())) {
                            Game::GiveToMe({{std::string(reinterpret_cast<const char *>(item.guid), 16), 1}});
                        }
                        ImGui::SameLine();
                        ImGui::TextUnformatted(text.c_str());
                    }
                }
                ImGui::EndChild();
                ImGui::EndTabItem();
            }

            // --- Mounts ---
            if (ImGui::BeginTabItem("Mounts")) {
                ImGui::SeparatorText("Call a mount");
                Hint("The mount appears next to you and you get on at once. Other players see you riding it.");
                ImGui::Spacing();
                if (WideButton("Direhorse")) {
                    Game::RequestSummon(1);
                }
                if (WideButton("Ikran")) {
                    Game::RequestSummon(0);
                }
                Hint("Ikran: still unstable (it may fly off without you).");
                if (WideButton("Dismount")) {
                    Game::RequestDismount();
                }
                ImGui::EndTabItem();
            }

            // --- Players ---
            if (ImGui::BeginTabItem("Players")) {
                ImGui::SeparatorText("In the world");
                if (_remotePlayers.empty()) {
                    Hint(online ? "Nobody else yet." : "Connect to see the players.");
                }
                for (const auto &line : _remotePlayers) {
                    ImGui::BulletText("%s", line.c_str());
                }
                ImGui::SeparatorText("What you see of others");
                bool weapons = Game::Toggle(Game::ToggleId::Weapons).load(), puppetMounts = Game::Toggle(Game::ToggleId::FallbackPuppetMounts).load(), looks = Game::Toggle(Game::ToggleId::Looks).load();
                bool features = Game::Toggle(Game::ToggleId::Features).load(), gear = Game::Toggle(Game::ToggleId::Gear).load();
                bool nativeMove = Game::Toggle(Game::ToggleId::NativeMove).load();
                if (ImGui::Checkbox("Their movement, the co-op way", &nativeMove)) {
                    Game::Toggle(Game::ToggleId::NativeMove) = nativeMove;
                }
                bool lookRequests = Game::Toggle(Game::ToggleId::LookRequests).load();
                if (ImGui::Checkbox("Their outfit changes, the co-op way", &lookRequests)) {
                    Game::Toggle(Game::ToggleId::LookRequests) = lookRequests;
                }
                if (ImGui::Checkbox("Their weapons", &weapons)) {
                    Game::Toggle(Game::ToggleId::Weapons) = weapons;
                }
                if (ImGui::Checkbox("Their body and outfits", &looks)) {
                    Game::Toggle(Game::ToggleId::Looks) = looks;
                }
                if (ImGui::Checkbox("Their hair and tattoos", &features)) {
                    Game::Toggle(Game::ToggleId::Features) = features;
                }
                if (ImGui::Checkbox("Their gear", &gear)) {
                    Game::Toggle(Game::ToggleId::Gear) = gear;
                }
                if (ImGui::Checkbox("Their mount: old puppet fallback", &puppetMounts)) {
                    Game::Toggle(Game::ToggleId::FallbackPuppetMounts) = puppetMounts;
                }
                Hint("Off: riders are seated on their own mount by the game (co-op way). On: a puppet mount placed by hand, the rider idle on it.");
                ImGui::SeparatorText("PvP");
                Hint("Shots between players deal damage (30% of normal). Arrows hit by their path.");
                ImGui::EndTabItem();
            }

            // --- Voice ---
            if (ImGui::BeginTabItem("Voice")) {
                _voiceService.DrawSettings();
                ImGui::EndTabItem();
            }

            // --- Experimental ---
            if (ImGui::BeginTabItem("Experimental")) {
                ImGui::SeparatorText("Play as a human (on hold)");
                Hint("Your Na'vi is hidden and a human follows you. Not playable yet: animation and sync need more work.");
                if (ImGui::Checkbox("Play as a human", &_playHuman)) {
                    Game::SetNpcConfig(_playHuman ? _humanConfig : _npcConfig);
                }
                ImGui::SetNextItemWidth(-FLT_MIN);
                if (ImGui::InputText("##humanconfig", _humanConfig, sizeof(_humanConfig)) && _playHuman) {
                    Game::SetNpcConfig(_humanConfig);
                }
                ImGui::EndTabItem();
            }

            // --- Debug ---
            if (ImGui::BeginTabItem("Debug")) {
                ImGui::SeparatorText("Display");
                ImGui::Checkbox("Debug info on screen (position, players)", &_showDebugOverlay);
                ImGui::SeparatorText("Remote players");
                ImGui::Checkbox("Native player characters (else NPCs)", &_nativePlayers);
                if (ImGui::InputText("Players' NPC", _npcConfig, sizeof(_npcConfig))) {
                    Game::SetNpcConfig(_npcConfig);
                }
                if (ImGui::Checkbox("Exact position", &_exactPlacement)) {
                    Game::SetExactPlacement(_exactPlacement);
                }
                if (ImGui::Checkbox("Drive animation", &_driveAnimation)) {
                    Game::SetPuppetAnimation(_driveAnimation);
                }
                ImGui::SeparatorText("Story (this session only)");
                Hint("For a save still in the prologue: list the quests (AvatarMP/quests.txt), skip the running ones the game's own way, then /tp to a player in the open world. Saving stays blocked.");
                if (ImGui::Button("List quests")) {
                    Game::RequestQuestDump();
                }
                ImGui::SameLine();
                if (ImGui::Button("Skip running quests")) {
                    Game::RequestQuestSkip();
                }
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }
        ImGui::End();
    }

    namespace {
        std::string JsonText(const std::string &text) {
            std::string out = "\"";
            for (const unsigned char c : text) {
                if (c == '"' || c == '\\') {
                    out += '\\';
                    out += static_cast<char>(c);
                }
                else if (c < 0x20) {
                    out += fmt::format("\\u{:04x}", c);
                }
                else {
                    out += static_cast<char>(c);
                }
            }
            return out + "\"";
        }
    } // namespace

    // Main thread, every frame: CEF started once the D3D12 overlay is up, the panel's view made, and
    // while shown its state sent twice a second.
    void Application::UpdateWebUi() {
        // Started hidden as soon as we have a character, behind our own loading screen, so that pages
        // (F6, a resource's character creator) are up when it fades: CEF and the page take ~4.5 s
        // under Proton. switches.txt "web_ui 0" keeps it off.
        Game::LocalPlayerState inWorld;
        const bool preload = !_webWanted && !_webStarted && !_webFailed && _gameSupported && Game::ReadLocalPlayer(inWorld) && WebUiAllowedOnce();
        if ((_webWanted || preload) && !_webStarted && !_webFailed && GetWebManager() && GetRenderer() && GetRenderer()->GetD3D12Backend()) {
            _webStarted       = true;
            const ImVec2 size = ImGui::GetIO().DisplaySize;
            const Framework::GUI::ViewportConfiguration viewport {static_cast<int>(size.x), static_cast<int>(size.y)};
            if (const auto result = GetWebManager()->Init(gProjectPath, viewport, GetRenderer(), false); !result) {
                _webFailed = true;
                Trace("web ui: CEF did not start: %s", result.GetError().message.c_str());
                return;
            }
            GetWebManager()->RegisterResourceDirectory("ui", std::filesystem::path(gProjectPath) / "ui");
            const std::string url = Framework::GUI::Manager::ResourceURL("ui", "world.html");
            _webViewId            = GetWebManager()->CreateView(url, viewport.width, viewport.height);
            if (auto *view = GetWebManager()->GetView(_webViewId)) {
                view->Display(false);
                view->AddEventListener("ui", [this](const std::string &payload) {
                    // "<event> <argument>": handled on the main thread.
                    const size_t space = payload.find(' ');
                    const std::string name = payload.substr(0, space), arg = space == std::string::npos ? std::string() : payload.substr(space + 1);
                    std::lock_guard lock(_webEventsMutex);
                    _webEvents.emplace_back(name, arg);
                });
            }
            Trace("web ui: CEF started, view %d on %s (%s)", _webViewId, url.c_str(), _webWanted ? "F6" : "preloaded, hidden");
            if (_webWanted) {
                SetWebUi(1); // the F6 that started it shows it too
            }
        }
        std::vector<std::pair<std::string, std::string>> events;
        {
            std::lock_guard lock(_webEventsMutex);
            events.swap(_webEvents);
        }
        for (const auto &[name, arg] : events) {
            OnWebUiEvent(name, arg);
        }
        if (_webUiVisible && GetTickCount64() - _webStateAt >= 500) {
            SendWebUiState(false);
        }
    }

    void Application::SetWebUi(int mode) {
        if (!WebUiAllowed()) {
            Trace("web ui: not shown (\"web_ui 0\" in switches.txt)");
            return;
        }
        if (_webFailed) {
            Trace("web ui: off for this session (it failed before)");
            return;
        }
        if (_webViewId < 0) {
            _webWanted = mode != 0; // started on the next frame, shown once its view exists
            return;
        }
        const bool show = mode < 0 ? !_webUiVisible : mode > 0;
        _webUiVisible   = show;
        if (auto *view = GetWebManager()->GetView(_webViewId)) {
            view->Display(show);
            view->Focus(show);
        }
        if (show) {
            SendWebUiState(true);
        }
        Trace("web ui: %s", show ? "shown" : "hidden");
    }

    void Application::DisableWebUi(const char *why) {
        _webFailed    = true;
        _webUiVisible = false;
        if (_webViewId >= 0 && GetWebManager()) {
            if (auto *view = GetWebManager()->GetView(_webViewId)) {
                view->Display(false);
                view->Focus(false);
            }
        }
        Trace("web ui: turned off for this session: %s", why);
    }

    void Application::OnWebUiEvent(const std::string &name, const std::string &arg) {
        Trace("web ui: %s %s", name.c_str(), arg.c_str());
        Game::LocalPlayerState local;
        const bool hasLocal = Game::ReadLocalPlayer(local);
        if (name == "ready") {
            _webPageReadyAt = GetTickCount64();
            SendWebUiState(true);
        }
        else if (name == "close") {
            _webUiVisible = false;
            if (auto *view = GetWebManager()->GetView(_webViewId)) {
                view->Display(false);
                view->Focus(false);
            }
        }
        else if (name == "tp" && hasLocal) {
            float at[3] {};
            if (std::sscanf(arg.c_str(), "%f %f %f", &at[0], &at[1], &at[2]) == 3) {
                Game::QueueLocalAction(Shared::RPC::PlayerAction::Teleport, at, local.heading);
            }
        }
        else if (name == "prop" && !arg.empty()) {
            SendWorldEdit(Shared::RPC::WorldEdit::AddProp, 0, arg, true);
        }
        else if (name == "npc" && !arg.empty()) {
            SendWorldEdit(Shared::RPC::WorldEdit::AddNpc, 0, arg, true);
        }
        else if (name == "removeProp") {
            SendWorldEdit(Shared::RPC::WorldEdit::RemoveProp, std::strtoull(arg.c_str(), nullptr, 10), "", false);
        }
        else if (name == "removeNpc") {
            SendWorldEdit(Shared::RPC::WorldEdit::RemoveNpc, std::strtoull(arg.c_str(), nullptr, 10), "", false);
        }
        else if (name == "select") {
            // "prop <id>" or "npc <id>": the F7 gizmo on it.
            char kind[8] {};
            unsigned long long id = 0;
            if (std::sscanf(arg.c_str(), "%7s %llu", kind, &id) == 2) {
                SelectForGizmo(std::string(kind) == "prop" ? GizmoKind::Prop : GizmoKind::Npc, id);
                _worldEditorVisible = true;
            }
        }
        else if (name == "chat" && !arg.empty()) {
            SendChatMessage(arg); // "/time 12" and the other server commands too
        }
    }

    // The page's state: our place, the server's props and NPCs around; once (full) the prop and NPC
    // names to pick from.
    void Application::SendWebUiState(bool full) {
        auto *view = _webViewId >= 0 && GetWebManager() ? GetWebManager()->GetView(_webViewId) : nullptr;
        if (!view) {
            return;
        }
        _webStateAt = GetTickCount64();
        Game::LocalPlayerState local;
        const bool hasLocal = Game::ReadLocalPlayer(local);
        std::string json = "{";
        json += fmt::format("\"me\":{}", hasLocal ? fmt::format("[{:.2f},{:.2f},{:.2f},{:.3f}]", local.position[0], local.position[1], local.position[2], local.heading) : std::string("null"));
        json += ",\"props\":[";
        bool first = true;
        for (const auto &p : _worldService.StreamedProps()) {
            json += fmt::format("{}{{\"id\":{},\"name\":{},\"at\":[{:.2f},{:.2f},{:.2f}],\"in\":{}}}", first ? "" : ",", p.id, JsonText(p.name), p.position[0], p.position[1], p.position[2], p.spawned ? "true" : "false");
            first = false;
        }
        json += "],\"npcs\":[";
        first = true;
        for (const auto &n : _worldService.Streamed()) {
            json += fmt::format("{}{{\"id\":{},\"name\":{},\"at\":[{:.2f},{:.2f},{:.2f}]}}", first ? "" : ",", n.id, JsonText(n.config), n.position[0], n.position[1], n.position[2]);
            first = false;
        }
        json += "]";
        if (full) {
            const auto list = [&](const char *key, const std::vector<std::string> &names) {
                json += fmt::format(",\"{}\":[", key);
                for (size_t i = 0; i < names.size(); ++i) {
                    json += (i ? "," : "") + JsonText(names[i]);
                }
                json += "]";
            };
            list("propNames", Game::PropNames());
            list("npcNames", Game::NpcConfigNames());
        }
        json += "}";
        view->EvaluateScript("window.avatarmp && window.avatarmp.state(" + json + ");");
    }

    void Application::SendWorldEdit(uint8_t action, uint64_t id, const std::string &config, bool atPlayer) {
        auto *net = GetNetworkingEngine()->GetNetworkClient();
        if (!net || net->GetConnectionState() != Framework::Networking::PeerState::CONNECTED) {
            return;
        }
        Shared::RPC::WorldEdit edit;
        edit.action = action;
        edit.id     = id;
        edit.config = config;
        if (atPlayer) {
            // 3 m in front of us, facing us.
            Game::LocalPlayerState local;
            if (!Game::ReadLocalPlayer(local)) {
                return;
            }
            edit.position[0] = local.position[0] + 3.0f * std::sin(local.heading);
            edit.position[1] = local.position[1];
            edit.position[2] = local.position[2] + 3.0f * std::cos(local.heading);
            edit.heading     = local.heading + 3.14159265f;
        }
        net->BroadcastRPC(edit);
        Trace("world editor: action %u, NPC %llu, config %s", action, static_cast<unsigned long long>(id), config.c_str());
    }

    void Application::SendWorldEditAt(uint8_t action, uint64_t id, const std::string &config, const float position[3], float heading, float scale, const float *rotation) {
        auto *net = GetNetworkingEngine()->GetNetworkClient();
        if (!net || net->GetConnectionState() != Framework::Networking::PeerState::CONNECTED) {
            return;
        }
        Shared::RPC::WorldEdit edit;
        edit.action = action;
        edit.id     = id;
        edit.config = config;
        std::copy(position, position + 3, std::begin(edit.position));
        edit.heading = heading;
        edit.scale   = scale;
        if (rotation) {
            std::copy(rotation, rotation + 4, std::begin(edit.rotation));
        }
        net->BroadcastRPC(edit);
        Trace("world editor: action %u on %llu (%s) to %.2f %.2f %.2f heading %.3f scale %.2f", action, static_cast<unsigned long long>(id), config.c_str(), position[0], position[1], position[2], heading, scale);
    }

    void Application::SelectForGizmo(GizmoKind kind, uint64_t id) {
        _gizmoKind     = kind;
        _gizmoId       = id;
        _gizmoDragging = false;
    }

    void Application::DrawWorldGizmo() {
        // The selected object as the server has it now (gone: deselected).
        struct Target {
            bool found = false;
            std::string name;
            float position[3] {};
            float heading = 0.0f;
            float scale   = 1.0f;
            glm::quat rotation = glm::identity<glm::quat>();
        };
        const auto find = [&](GizmoKind kind, uint64_t id) {
            Target t;
            if (kind == GizmoKind::Prop) {
                for (const auto &p : _worldService.StreamedProps()) {
                    if (p.id == id) {
                        t = {true, p.name, {p.position[0], p.position[1], p.position[2]}, p.heading, p.scale, glm::quat(p.rotation[3], p.rotation[0], p.rotation[1], p.rotation[2])};
                    }
                }
            }
            else if (kind == GizmoKind::Npc) {
                for (const auto &n : _worldService.Streamed()) {
                    if (n.id == id) {
                        t = {true, n.config, {n.position[0], n.position[1], n.position[2]}, n.heading, 1.0f, glm::angleAxis(n.heading, glm::vec3(0.0f, 1.0f, 0.0f))};
                    }
                }
            }
            return t;
        };
        float view[16], projection[16];
        if (!Game::CameraMatrices(view, projection)) {
            return;
        }
        const ImVec2 screen = ImGui::GetIO().DisplaySize;
        // A window over the whole screen, behind the editor: the gizmo's draw list and its mouse.
        ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
        ImGui::SetNextWindowSize(screen);
        ImGui::Begin("##world gizmo", nullptr,
            ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus
                | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav);
        ImGuizmo::BeginFrame();
        ImGuizmo::SetOrthographic(false);
        ImGuizmo::SetDrawlist();
        ImGuizmo::SetRect(0.0f, 0.0f, screen.x, screen.y);
        const bool hovered = ImGui::IsWindowHovered();
        ImGuizmo::SetGizmoSizeClipSpace(0.18f);
        // A click in the world, off the gizmo: the server object nearest to it on screen (60 px).
        if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !(_gizmoKind != GizmoKind::None && ImGuizmo::IsOver())) {
            const ImVec2 mouse = ImGui::GetIO().MousePos;
            float best         = 60.0f;
            GizmoKind kind     = GizmoKind::None;
            uint64_t id        = 0;
            const auto consider = [&](GizmoKind k, uint64_t i, const float *at) {
                float x = 0.0f, y = 0.0f, depth = 0.0f;
                if (Game::WorldToScreen(at, screen.x, screen.y, x, y, depth)) {
                    const float d = std::hypot(x - mouse.x, y - mouse.y);
                    if (d < best) {
                        best = d;
                        kind = k;
                        id   = i;
                    }
                }
            };
            for (const auto &p : _worldService.StreamedProps()) {
                consider(GizmoKind::Prop, p.id, p.position);
            }
            for (const auto &n : _worldService.Streamed()) {
                const float chest[3] {n.position[0], n.position[1] + 1.0f, n.position[2]};
                consider(GizmoKind::Npc, n.id, chest);
            }
            SelectForGizmo(kind, id);
        }
        const Target target = find(_gizmoKind, _gizmoId);
        if (!target.found) {
            _gizmoKind = GizmoKind::None;
            ImGui::End();
            return;
        }
        _gizmoName = target.name;
        // Rows: right, up, forward (the heading about the vertical axis, as SpawnProp lays a prop),
        // then the position. Rebuilt from the server's place unless being dragged.
        // Rows: where the rotation takes each axis (glm's columns), times the scale; then the position.
        if (!_gizmoDragging && !_inspectEditing && GetTickCount64() >= _gizmoHoldUntil) {
            const glm::mat3 r = glm::mat3_cast(target.rotation);
            for (int i = 0; i < 3; ++i) {
                for (int j = 0; j < 3; ++j) {
                    _gizmoMatrix[i * 4 + j] = r[i][j] * target.scale;
                }
                _gizmoMatrix[i * 4 + 3] = 0.0f;
            }
            _gizmoMatrix[12] = target.position[0];
            _gizmoMatrix[13] = target.position[1];
            _gizmoMatrix[14] = target.position[2];
            _gizmoMatrix[15] = 1.0f;
        }
        // Arrows to move and the ring to turn together; or the scale handles (props).
        const bool scaling           = _gizmoOp == GizmoOp::Scale && _gizmoKind == GizmoKind::Prop;
        // A prop turns about all three axes; an NPC about the vertical one only.
        const ImGuizmo::OPERATION op = scaling ? ImGuizmo::SCALE : (ImGuizmo::TRANSLATE | (_gizmoKind == GizmoKind::Prop ? ImGuizmo::ROTATE : ImGuizmo::ROTATE_Y));
        ImGuizmo::Manipulate(view, projection, op, ImGuizmo::LOCAL, _gizmoMatrix);
        const auto poseOf = [&](float at[3], float &heading, float &scale) {
            heading = std::atan2(_gizmoMatrix[8], _gizmoMatrix[10]);
            at[0] = _gizmoMatrix[12];
            at[1] = _gizmoMatrix[13];
            at[2] = _gizmoMatrix[14];
            // Uniform: the axis dragged the most from the old scale decides.
            scale = target.scale;
            for (int row = 0; row < 3; ++row) {
                const float *r  = _gizmoMatrix + row * 4;
                const float len = std::sqrt(r[0] * r[0] + r[1] * r[1] + r[2] * r[2]);
                if (std::fabs(len - target.scale) > std::fabs(scale - target.scale)) {
                    scale = len;
                }
            }
            scale = std::clamp(scale, 0.05f, 20.0f);
        };
        const bool using_ = ImGuizmo::IsUsing();
        float x = 0.0f, y = 0.0f, depth = 0.0f;
        if (Game::WorldToScreen(target.position, screen.x, screen.y, x, y, depth)) {
            ImGui::GetWindowDrawList()->AddText(ImVec2(x + 12.0f, y - 28.0f), IM_COL32(255, 230, 120, 255), target.name.c_str());
        }
        ImGui::End();

        // The panel beside the editor: the selected object's values, to set them exactly. Shown as
        // the gizmo has them, unless being edited; an edit moves the object as a drag does.
        const bool isProp = _gizmoKind == GizmoKind::Prop;
        bool panelChanged = false, panelDone = false, panelActive = false;
        {
            float at[3] {}, heading = 0.0f, scale = 1.0f;
            poseOf(at, heading, scale);
            if (!_inspectEditing) {
                std::copy(at, at + 3, _inspectPos);
                glm::mat4 rotation(1.0f);
                for (int i = 0; i < 3; ++i) {
                    rotation[i] = glm::vec4(glm::normalize(glm::vec3(_gizmoMatrix[i * 4], _gizmoMatrix[i * 4 + 1], _gizmoMatrix[i * 4 + 2])), 0.0f);
                }
                float yaw = 0.0f, pitch = 0.0f, roll = 0.0f;
                glm::extractEulerAngleYXZ(rotation, yaw, pitch, roll);
                _inspectAngles[0] = glm::degrees(yaw);
                _inspectAngles[1] = glm::degrees(pitch);
                _inspectAngles[2] = glm::degrees(roll);
                _inspectScale     = scale;
            }
            ImGui::SetNextWindowPos(ImVec2(screen.x - 400.0f, 140.0f), ImGuiCond_FirstUseEver);
            if (ImGui::Begin("Selected", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoFocusOnAppearing)) {
                ImGui::TextUnformatted(target.name.c_str());
                ImGui::TextDisabled("%s %llu: drag a value or Ctrl+click it to type", isProp ? "prop" : "NPC", static_cast<unsigned long long>(_gizmoId));
                const auto track = [&](bool changed) {
                    panelChanged |= changed;
                    panelDone |= ImGui::IsItemDeactivatedAfterEdit();
                    panelActive |= ImGui::IsItemActive();
                };
                ImGui::SetNextItemWidth(260.0f);
                track(ImGui::DragFloat3("Position (m)", _inspectPos, 0.02f, 0.0f, 0.0f, "%.2f"));
                ImGui::SetNextItemWidth(260.0f);
                if (isProp) {
                    track(ImGui::DragFloat3("Yaw / pitch / roll", _inspectAngles, 0.5f, -360.0f, 360.0f, "%.1f deg"));
                    ImGui::SetNextItemWidth(260.0f);
                    track(ImGui::DragFloat("Scale", &_inspectScale, 0.01f, 0.05f, 20.0f, "%.2f"));
                }
                else {
                    track(ImGui::DragFloat("Heading", &_inspectAngles[0], 0.5f, -360.0f, 360.0f, "%.1f deg"));
                }
                if (ImGui::SmallButton("Deselect")) {
                    _gizmoKind = GizmoKind::None;
                }
            }
            ImGui::End();
            _inspectEditing = panelActive;
            if (panelChanged) {
                // The panel's values into the gizmo's matrix.
                const float yaw = glm::radians(_inspectAngles[0]);
                const glm::mat4 rotation = isProp ? glm::eulerAngleYXZ(yaw, glm::radians(_inspectAngles[1]), glm::radians(_inspectAngles[2])) : glm::eulerAngleY(yaw);
                const float k            = isProp ? std::clamp(_inspectScale, 0.05f, 20.0f) : 1.0f;
                for (int i = 0; i < 3; ++i) {
                    for (int j = 0; j < 3; ++j) {
                        _gizmoMatrix[i * 4 + j] = rotation[i][j] * k;
                    }
                }
                _gizmoMatrix[12] = _inspectPos[0];
                _gizmoMatrix[13] = _inspectPos[1];
                _gizmoMatrix[14] = _inspectPos[2];
            }
        }
        if (_gizmoKind == GizmoKind::None) {
            return;
        }

        float at[3] {}, heading = 0.0f, scale = 1.0f;
        poseOf(at, heading, scale);
        if (panelChanged || panelActive) {
            scale = isProp ? std::clamp(_inspectScale, 0.05f, 20.0f) : 1.0f;
        }
        // The rotation: the rows normalised (the scale out), as glm's columns.
        glm::mat3 basis;
        for (int i = 0; i < 3; ++i) {
            basis[i] = glm::normalize(glm::vec3(_gizmoMatrix[i * 4], _gizmoMatrix[i * 4 + 1], _gizmoMatrix[i * 4 + 2]));
        }
        const glm::quat turn = glm::normalize(glm::quat_cast(basis));
        float rows[9];
        const glm::mat3 r = glm::mat3_cast(turn);
        for (int i = 0; i < 3; ++i) {
            for (int j = 0; j < 3; ++j) {
                rows[i * 3 + j] = r[i][j] * scale;
            }
        }
        const auto commit = [&]() {
            if (isProp) {
                _worldService.PreviewProp(_gizmoId, at, rows);
                _worldService.ReleasePropPreview(_gizmoId);
            }
            const float rotation[4] {turn.x, turn.y, turn.z, turn.w};
            SendWorldEditAt(isProp ? Shared::RPC::WorldEdit::MoveProp : Shared::RPC::WorldEdit::MoveNpc, _gizmoId, target.name, at, heading, scale, isProp ? rotation : nullptr);
            // The server's new place takes a moment: the matrix is not rebuilt from the old one meanwhile.
            _gizmoHoldUntil = GetTickCount64() + 600;
        };
        if (using_ || panelActive || panelChanged) {
            _gizmoDragging = true;
            if (isProp) {
                _worldService.PreviewProp(_gizmoId, at, rows); // follows the gizmo (or the panel) in our game
            }
            if (panelDone) {
                _gizmoDragging = false;
                commit();
            }
        }
        else if (_gizmoDragging || panelDone) {
            // Let go: the new place to the server (which moves it for everyone).
            _gizmoDragging = false;
            commit();
        }
    }

    void Application::OnResourceAssetPaksChanged() {
        Features::Assets::Install();
    }

    void Application::OnLocalVoiceStateChanged(bool talking) {
        _voiceService.OnLocalTalking(talking);
    }

    void Application::DrawMaterialStudio() {
        // The cup (NAVI_GEN_Drinking_Cup_B): its bowl's mesh and its material's three textures.
        static const std::string kTexture = "blue/baked/art/props/pr_bbt_0111/PR_BBT_0111_A";
        static const std::string kAlbedo = kTexture + "_D.dds", kMask = kTexture + "_M.dds", kNormal = kTexture + "_N.dds";
        // The models: AvatarMP/models/<name>.mmb (tools/mmb/gltf.py), with <name>_D/_M/_N.dds when they have
        // their own textures (else the cup's); names starting with '_' are helpers. Read again by Refresh.
        struct Mesh {
            std::string name; // empty: the game's cup
            bool textures = false;
        };
        static std::vector<Mesh> meshes;
        static bool scanned = false;
        auto scan = [] {
            meshes.assign(1, Mesh {});
            std::error_code ec;
            const std::filesystem::path dir = std::filesystem::path(gProjectPath) / "models";
            for (const auto &entry : std::filesystem::directory_iterator(dir, ec)) {
                const auto &path = entry.path();
                const std::string stem = path.stem().string();
                if (path.extension() == ".mmb" && !stem.empty() && stem[0] != '_') {
                    meshes.push_back({stem, std::filesystem::exists(dir / (stem + "_D.dds"), ec)});
                }
            }
            std::sort(meshes.begin() + 1, meshes.end(), [](const Mesh &x, const Mesh &y) { return x.name < y.name; });
        };
        if (!scanned) {
            scan();
            scanned = true;
        }
        static float scale = 1.0f, ahead = 2.0f;
        enum { Albedo, Mask, Normal, Channels };
        static int mesh = 0, albedoMode = 0, normalMode = 0;
        static bool maskOn = false;
        static float tint[3] {0.85f, 0.35f, 0.2f}, solid[3] {0.1f, 0.45f, 0.9f};
        static float roughness = 0.5f, maskR = 0.0f, maskB = 1.0f;
        // Edits while dragging: the latest one per texture, sent at most every 120 ms.
        static std::string pending[Channels];
        static ULONGLONG sentAt[Channels] {};
        auto queue = [](int channel, std::string command) {
            pending[channel] = std::move(command);
        };
        auto byte = [](float v) {
            return std::to_string(static_cast<int>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)));
        };
        auto albedoCommand = [&]() -> std::string {
            switch (albedoMode) {
            case 1: return "assets tint " + kAlbedo + " " + byte(tint[0]) + " " + byte(tint[1]) + " " + byte(tint[2]);
            case 2: return "assets fill " + kAlbedo + " " + byte(solid[0]) + " " + byte(solid[1]) + " " + byte(solid[2]);
            case 3: return "assets upload " + kAlbedo + " AvatarMP\\asset_dump\\studio_porcelain_D.dds";
            default: return "assets restore " + kAlbedo;
            }
        };
        auto maskCommand = [&]() -> std::string {
            return maskOn ? "assets fill " + kMask + " " + byte(maskR) + " " + byte(roughness) + " " + byte(maskB) : "assets restore " + kMask;
        };
        auto normalCommand = [&]() -> std::string {
            return normalMode == 1 ? "assets fill " + kNormal + " 128 128 255 255" : "assets restore " + kNormal;
        };

        ImGui::SetNextWindowSize(ImVec2(420.0f, 0.0f), ImGuiCond_FirstUseEver);
        if (!ImGui::Begin("Material studio", &_studioVisible, ImGuiWindowFlags_AlwaysAutoResize)) {
            ImGui::End();
            return;
        }
        ImGui::TextDisabled("The Na'vi cup, changed live on this game (F5 hides).");

        ImGui::SeparatorText("Model");
        if (mesh >= static_cast<int>(meshes.size())) {
            mesh = 0;
        }
        auto label = [](const Mesh &m) { return m.name.empty() ? std::string("Cup (the game's)") : m.name; };
        if (ImGui::BeginCombo("##model", label(meshes[mesh]).c_str())) {
            for (int i = 0; i < static_cast<int>(meshes.size()); ++i) {
                if (ImGui::Selectable(label(meshes[i]).c_str(), i == mesh)) {
                    mesh = i;
                }
            }
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        if (ImGui::Button("Refresh")) {
            scan();
        }
        ImGui::SliderFloat("Scale", &scale, 0.1f, 10.0f, "%.2f", ImGuiSliderFlags_Logarithmic);
        ImGui::SliderFloat("Distance (m)", &ahead, 0.0f, 20.0f, "%.1f");
        if (ImGui::Button("Spawn in front of me")) {
            const Mesh &m = meshes[mesh];
            // Every cup away first: the game keeps a mesh loaded while one shows it.
            std::string script = "s unprop all\nwait 3000\n";
            script += !m.name.empty() ? "assets map pr_bbt_0111_b.mmb AvatarMP\\models\\" + m.name + ".mmb\n" : "assets unmap pr_bbt_0111_b.mmb\n";
            // The cup's liquid is a mesh of its own (PR_MSV_2338_A, a water plane other props share, so often
            // loaded already): our copy of the cup's graph object names PR_MSV_2338_Z instead, an empty one.
            script += !m.name.empty() ? "assets map navi_gen_drinking_cup_b.mgraphobject AvatarMP\\models\\_cup.mgraphobject\n"
                                        "assets map pr_msv_2338_z.mmb AvatarMP\\models\\_no_liquid.mmb\n"
                                      : "assets unmap navi_gen_drinking_cup_b.mgraphobject\n";
            static bool ownTextures = false;
            if (m.textures) {
                for (const char *kind : {"_D", "_M", "_N"}) {
                    script += "assets upload " + kTexture + kind + ".dds AvatarMP\\models\\" + m.name + kind + ".dds\n";
                }
                ownTextures = true;
            }
            else if (ownTextures) {
                script += "assets restore " + kAlbedo + "\nassets restore " + kMask + "\nassets restore " + kNormal + "\n";
                ownTextures = false;
                albedoMode = normalMode = 0;
                maskOn = false;
            }
            char line[96];
            std::snprintf(line, sizeof(line), "s prop NAVI_GEN_Drinking_Cup_B %.1f %.2f\n", ahead, scale);
            LiveConsole::Submit(script + line);
        }
        ImGui::SameLine();
        if (ImGui::Button("Remove")) {
            LiveConsole::Submit("s unprop all\n");
        }

        ImGui::SeparatorText("Colour (albedo)");
        bool albedo = false;
        albedo |= ImGui::RadioButton("Original##d", &albedoMode, 0);
        ImGui::SameLine();
        albedo |= ImGui::RadioButton("Tint", &albedoMode, 1);
        ImGui::SameLine();
        albedo |= ImGui::RadioButton("Solid", &albedoMode, 2);
        ImGui::SameLine();
        albedo |= ImGui::RadioButton("Porcelain", &albedoMode, 3);
        if (albedoMode == 1) {
            albedo |= ImGui::ColorEdit3("Tint colour", tint, ImGuiColorEditFlags_PickerHueWheel);
        }
        if (albedoMode == 2) {
            albedo |= ImGui::ColorEdit3("Colour", solid, ImGuiColorEditFlags_PickerHueWheel);
        }
        if (albedo) {
            queue(Albedo, albedoCommand());
        }

        ImGui::SeparatorText("Surface (mask)");
        bool mask = ImGui::Checkbox("Custom surface", &maskOn);
        if (maskOn) {
            mask |= ImGui::SliderFloat("Roughness (G)", &roughness, 0.0f, 1.0f);
            mask |= ImGui::SliderFloat("Metallic (R)", &maskR, 0.0f, 1.0f);
            mask |= ImGui::SliderFloat("Mask B", &maskB, 0.0f, 1.0f);
        }
        if (mask) {
            queue(Mask, maskCommand());
        }

        ImGui::SeparatorText("Relief (normal map)");
        bool normal = ImGui::RadioButton("Original##n", &normalMode, 0);
        ImGui::SameLine();
        normal |= ImGui::RadioButton("Flat (smooth)", &normalMode, 1);
        if (normal) {
            queue(Normal, normalCommand());
        }

        ImGui::Separator();
        if (ImGui::Button("Reset all")) {
            albedoMode = normalMode = 0;
            maskOn = false;
            queue(Albedo, albedoCommand());
            queue(Mask, maskCommand());
            queue(Normal, normalCommand());
        }
        ImGui::SameLine();
        ImGui::TextDisabled("Textures apply to every cup in view.");

        DrawCharacterColors();

        const ULONGLONG now = GetTickCount64();
        for (int c = 0; c < Channels; ++c) {
            if (!pending[c].empty() && now - sentAt[c] >= 120) {
                LiveConsole::Submit(pending[c] + "\n");
                pending[c].clear();
                sentAt[c] = now;
            }
        }
        ImGui::End();
    }

    void Application::DrawCharacterColors() {
        // The colour features the character wears (game/customization.h): their four colours edited live.
        struct Slot {
            const char *label;
            uint32_t slot;
        };
        static const Slot kSlots[] {{"Hair", Game::kSlotHairColor}, {"Eyes", Game::kSlotEyeColor}, {"Skin", Game::kSlotSkinColor}, {"Paint", Game::kSlotPaintColor}};
        static Game::SlotColors colors[std::size(kSlots)];
        static std::string items[std::size(kSlots)];
        static bool read[std::size(kSlots)] {};
        ImGui::SeparatorText("Character colours");
        if (ImGui::Button("Read from character")) {
            std::fill(std::begin(read), std::end(read), false);
        }
        ImGui::SameLine();
        if (ImGui::Button("Game colours")) {
            Game::RestoreSlotColors();
            std::fill(std::begin(read), std::end(read), false);
        }
        for (size_t i = 0; i < std::size(kSlots); ++i) {
            if (!read[i]) {
                read[i] = Game::ReadSlotColors(kSlots[i].slot, colors[i], &items[i]);
            }
            ImGui::PushID(static_cast<int>(i));
            if (!read[i]) {
                ImGui::TextDisabled("%s: nothing worn", kSlots[i].label);
                ImGui::PopID();
                continue;
            }
            if (ImGui::TreeNode(kSlots[i].label, "%s  (%s)", kSlots[i].label, items[i].c_str())) {
                bool changed = false;
                for (int c = 0; c < 4; ++c) {
                    changed |= ImGui::ColorEdit3(fmt::format("Colour {}", c + 1).c_str(), colors[i].color[c], ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR);
                }
                if (colors[i].hasRoughness) {
                    changed |= ImGui::SliderFloat4("Roughness", colors[i].roughness, 0.0f, 1.0f);
                }
                if (changed && !Game::WriteSlotColors(kSlots[i].slot, colors[i])) {
                    read[i] = false;
                }
                ImGui::TreePop();
            }
            ImGui::PopID();
        }
    }

    void Application::DrawWorldEditor() {
        ImGui::SetNextWindowSize(ImVec2(520.0f, 640.0f), ImGuiCond_FirstUseEver);
        if (!ImGui::Begin("World editor", &_worldEditorVisible)) {
            ImGui::End();
            return;
        }
        ImGui::TextWrapped("What you put here is the server's: every player sees it, and the server keeps it (world.json). Allowed to the players in server.json \"editors\" (everyone while it is empty).");
        ImGui::TextDisabled("Click a prop or NPC in the world (or Select below): drag its arrows to move it, its ring to turn it; let go to place it.");
        if (ImGui::RadioButton("Move / turn", _gizmoOp != GizmoOp::Scale)) {
            _gizmoOp = GizmoOp::Move;
        }
        ImGui::SameLine();
        if (ImGui::RadioButton("Scale (props)", _gizmoOp == GizmoOp::Scale)) {
            _gizmoOp = GizmoOp::Scale;
        }
        ImGui::SeparatorText("Put an NPC");
        ImGui::InputTextWithHint("##filter", "search a config (navi_, human_, wildlife_...)", _worldEditorFilter, sizeof(_worldEditorFilter));
        const auto names = Game::NpcConfigNames();
        if (names.empty()) {
            ImGui::TextDisabled("The NPC configs are read once you are in the world.");
        }
        else if (ImGui::BeginListBox("##configs", ImVec2(-1.0f, 240.0f))) {
            const std::string filter = _worldEditorFilter;
            int shown                = 0;
            for (const auto &name : names) {
                if (!filter.empty() && name.find(filter) == std::string::npos) {
                    continue;
                }
                if (++shown > 400) {
                    ImGui::TextDisabled("... narrow the search");
                    break;
                }
                if (ImGui::Selectable(name.c_str(), name == _worldEditorConfig)) {
                    _worldEditorConfig = name;
                }
            }
            ImGui::EndListBox();
        }
        ImGui::BeginDisabled(_worldEditorConfig.empty());
        if (ImGui::Button("Put it 3 m in front of me")) {
            SendWorldEdit(Shared::RPC::WorldEdit::AddNpc, 0, _worldEditorConfig, true);
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::TextDisabled("%s", _worldEditorConfig.empty() ? "pick a config" : _worldEditorConfig.c_str());

        ImGui::SeparatorText("The server's NPCs around you");
        Game::LocalPlayerState local;
        const bool hasLocal = Game::ReadLocalPlayer(local);
        auto npcs           = _worldService.Streamed();
        const auto distance = [&](const Features::World::WorldService::Seen &n) {
            const float dx = n.position[0] - local.position[0], dy = n.position[1] - local.position[1], dz = n.position[2] - local.position[2];
            return std::sqrt(dx * dx + dy * dy + dz * dz);
        };
        if (hasLocal) {
            std::sort(npcs.begin(), npcs.end(), [&](const auto &a, const auto &b) {
                return distance(a) < distance(b);
            });
        }
        if (npcs.empty()) {
            ImGui::TextDisabled("None within 300 m.");
        }
        for (const auto &npc : npcs) {
            ImGui::PushID(static_cast<int>(npc.id));
            ImGui::Text("%-44s %5.0f m", npc.config.c_str(), hasLocal ? distance(npc) : 0.0f);
            ImGui::SameLine();
            if (ImGui::SmallButton(_gizmoKind == GizmoKind::Npc && _gizmoId == npc.id ? "Selected" : "Select")) {
                SelectForGizmo(GizmoKind::Npc, npc.id);
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Move here")) {
                SendWorldEdit(Shared::RPC::WorldEdit::MoveNpc, npc.id, npc.config, true);
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Remove")) {
                SendWorldEdit(Shared::RPC::WorldEdit::RemoveNpc, npc.id, npc.config, false);
            }
            ImGui::PopID();
        }

        ImGui::SeparatorText("Put a prop");
        ImGui::InputTextWithHint("##propfilter", "search a prop (Box, Harvestable_, crate...)", _worldEditorPropFilter, sizeof(_worldEditorPropFilter));
        const auto propNames = Game::PropNames();
        if (propNames.empty()) {
            ImGui::TextDisabled("The props are read once you are in the world.");
        }
        else if (ImGui::BeginListBox("##props", ImVec2(-1.0f, 200.0f))) {
            const std::string filter = _worldEditorPropFilter;
            int shown                = 0;
            for (const auto &name : propNames) {
                if (!filter.empty() && name.find(filter) == std::string::npos) {
                    continue;
                }
                if (++shown > 400) {
                    ImGui::TextDisabled("... narrow the search");
                    break;
                }
                if (ImGui::Selectable(name.c_str(), name == _worldEditorProp)) {
                    _worldEditorProp = name;
                }
            }
            ImGui::EndListBox();
        }
        ImGui::BeginDisabled(_worldEditorProp.empty());
        if (ImGui::Button("Put the prop 3 m in front of me")) {
            SendWorldEdit(Shared::RPC::WorldEdit::AddProp, 0, _worldEditorProp, true);
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::TextDisabled("%s", _worldEditorProp.empty() ? "pick a prop" : _worldEditorProp.c_str());

        ImGui::SeparatorText("The server's props around you");
        auto props              = _worldService.StreamedProps();
        const auto propDistance = [&](const Features::World::WorldService::SeenProp &p) {
            const float dx = p.position[0] - local.position[0], dy = p.position[1] - local.position[1], dz = p.position[2] - local.position[2];
            return std::sqrt(dx * dx + dy * dy + dz * dz);
        };
        if (hasLocal) {
            std::sort(props.begin(), props.end(), [&](const auto &a, const auto &b) {
                return propDistance(a) < propDistance(b);
            });
        }
        if (props.empty()) {
            ImGui::TextDisabled("None within 300 m.");
        }
        for (const auto &prop : props) {
            ImGui::PushID(static_cast<int>(prop.id ^ 0x40000000u));
            ImGui::Text("%-44s %5.0f m%s", prop.name.c_str(), hasLocal ? propDistance(prop) : 0.0f, prop.spawned ? "" : "  (not in our game)");
            ImGui::SameLine();
            if (ImGui::SmallButton(_gizmoKind == GizmoKind::Prop && _gizmoId == prop.id ? "Selected" : "Select")) {
                SelectForGizmo(GizmoKind::Prop, prop.id);
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Move here")) {
                SendWorldEdit(Shared::RPC::WorldEdit::MoveProp, prop.id, prop.name, true);
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Remove")) {
                SendWorldEdit(Shared::RPC::WorldEdit::RemoveProp, prop.id, prop.name, false);
            }
            ImGui::PopID();
        }
        ImGui::End();
    }

    void Application::DrawHumanTab() {
        static const char *const kTones[] = {"afr", "cau", "eas", "his", "mid", "sas"};
        static const char *const kToneNames[] = {"African", "Caucasian", "East Asian", "Hispanic", "Middle Eastern", "South Asian"};
        const std::string savePath = gProjectPath + "\\human_look.txt";
        if (!_humanChoiceLoaded) {
            _humanChoiceLoaded = true;
            if (FILE *file = std::fopen(savePath.c_str(), "r")) {
                char line[128];
                std::string *fields[] = {&_humanTone, &_humanTorso, &_humanTop, &_humanBottom, &_humanMask, &_humanHair};
                for (std::string *field : fields) {
                    if (!std::fgets(line, sizeof(line), file)) {
                        break;
                    }
                    *field = line;
                    while (!field->empty() && (field->back() == '\n' || field->back() == '\r')) {
                        field->pop_back();
                    }
                }
                std::fclose(file);
            }
        }
        ImGui::SeparatorText("Play as a human");
        Hint("Your Na'vi is hidden and a human made of the parts below follows your moves. Changing the look makes the human appear again with it.");
        if (!_humanPartsScanned || WideButton("Read the parts again")) {
            _humanParts        = Game::ScanLookCatalog();
            _humanPartsScanned = true;
        }
        Hint("The parts come from the human NPCs the game has loaded: more appear after meeting more of them.");

        // Skin: tone, then the torso the tone is drawn on (g_rst_upperbody_NN_<tone>_m).
        auto torsoOf = [](const std::string &name, const std::string &tone) -> std::string {
            const std::string head = "g_rst_upperbody_", tail = "_" + tone + "_m";
            if (name.rfind(head, 0) != 0 || name.size() <= head.size() + tail.size() || name.compare(name.size() - tail.size(), tail.size(), tail) != 0) {
                return {};
            }
            return name.substr(head.size(), name.size() - head.size() - tail.size());
        };
        ImGui::SeparatorText("Skin");
        for (int i = 0; i < 6; ++i) {
            if (i % 3) {
                ImGui::SameLine();
            }
            if (ImGui::RadioButton(kToneNames[i], _humanTone == kTones[i])) {
                _humanTone = kTones[i];
            }
        }
        std::vector<std::string> torsos;
        for (const auto &name : _humanParts.skin) {
            const std::string torso = torsoOf(name, _humanTone);
            if (!torso.empty()) {
                torsos.push_back(torso);
            }
        }
        if (!torsos.empty() && std::find(torsos.begin(), torsos.end(), _humanTorso) == torsos.end()) {
            _humanTorso = torsos.front();
        }
        auto combo = [](const char *label, const std::vector<std::string> &items, std::string &choice, bool allowNone) {
            const char *shown = choice.empty() ? "(none)" : choice.c_str();
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (ImGui::BeginCombo(label, shown)) {
                if (allowNone && ImGui::Selectable("(none)", choice.empty())) {
                    choice.clear();
                }
                for (const auto &item : items) {
                    if (ImGui::Selectable(item.c_str(), item == choice)) {
                        choice = item;
                    }
                }
                ImGui::EndCombo();
            }
        };
        ImGui::TextUnformatted("Body");
        combo("##torso", torsos, _humanTorso, false);
        ImGui::SeparatorText("Clothes");
        ImGui::TextUnformatted("Top");
        combo("##top", _humanParts.top, _humanTop, true);
        ImGui::TextUnformatted("Trousers");
        combo("##bottom", _humanParts.bottom, _humanBottom, false);
        ImGui::TextUnformatted("Mask");
        combo("##mask", _humanParts.mask, _humanMask, true);
        ImGui::TextUnformatted("Hair");
        combo("##hair", _humanParts.hair, _humanHair, true);
        if (_humanBottom.empty() && !_humanParts.bottom.empty()) {
            _humanBottom = _humanParts.bottom.front();
        }

        ImGui::Spacing();
        const bool ready = !_humanTorso.empty() && !_humanBottom.empty();
        const bool busy = GetTickCount64() - _humanAppliedAt < 4000;
        ImGui::BeginDisabled(!ready || !_humanPartsScanned || busy);
        if (WideButton(_humanShown ? "Apply this look" : "Play as this human")) {
            // In the game's order: mask, trousers, skin, top, hair (the body goes first by itself).
            std::vector<std::string> parts;
            if (!_humanMask.empty()) {
                parts.push_back(_humanMask);
            }
            parts.push_back(_humanBottom);
            parts.push_back("g_rst_upperbody_" + _humanTorso + "_" + _humanTone + "_m");
            if (!_humanTop.empty()) {
                parts.push_back(_humanTop);
            }
            if (!_humanHair.empty()) {
                parts.push_back(_humanHair);
            }
            Game::PlayHumanWithLook(parts);
            _humanShown     = true;
            _humanAppliedAt = GetTickCount64();
            if (FILE *file = std::fopen(savePath.c_str(), "w")) {
                std::fprintf(file, "%s\n%s\n%s\n%s\n%s\n%s\n", _humanTone.c_str(), _humanTorso.c_str(), _humanTop.c_str(), _humanBottom.c_str(), _humanMask.c_str(), _humanHair.c_str());
                std::fclose(file);
            }
        }
        ImGui::EndDisabled();
        if (busy) {
            Hint("The human is on its way...");
        }
        if (_humanShown && !busy && WideButton("Back to the Na'vi")) {
            Game::StopHumanPlayer();
            _humanShown = false;
        }
    }

    void Application::DrawLookEditor() {
        ImGui::SetNextWindowSize(ImVec2(520.0f, 600.0f), ImGuiCond_FirstUseEver);
        if (!ImGui::Begin("Appearance", &_lookEditorVisible)) {
            ImGui::End();
            return;
        }
        // Filled from the character as it is, once the game has told us.
        if (!_lookEditorFilled) {
            Shared::Entities::PlayerLook now;
            if (Game::GetLocalLook(now)) {
                _editLook.isMale = now.isMale;
                std::copy(std::begin(now.facial), std::end(now.facial), std::begin(_editLook.facial));
                _lookEditorFilled = true;
            }
        }
        const auto catalog = Game::GetCatalog();
        if (catalog.empty()) {
            ImGui::TextWrapped("The item catalog is read once you are in the world.");
        }
        bool male = _editLook.isMale != 0;
        if (ImGui::Checkbox("Male", &male)) {
            _editLook.isMale = male ? 1 : 0;
        }
        if (ImGui::CollapsingHeader("Face")) {
            for (int i = 0; i < 18; ++i) {
                ImGui::SliderFloat(fmt::format("Face {}", i + 1).c_str(), &_editLook.facial[i], 0.0f, 1.0f);
            }
        }
        // Weapons and ammo, given (not worn) for the session.
        // (Weapons and ammo: the menu's "Armes" tab.)
        ImGui::InputText("Filter", _lookFilter, sizeof(_lookFilter));
        const std::string filter = _lookFilter;
        // One choice per slot: features (hair, tattoos...) are slots 0x10..0x1F, gear below.
        // The editor starts from the saved look, once the catalog is there.
        if (!_lookChoiceRestored && !catalog.empty()) {
            _lookChoiceRestored = true;
            if (!_savedLookLoaded) {
                _savedLookLoaded = true;
                if (FILE *file = std::fopen((gProjectPath + "\\look.bin").c_str(), "rb")) {
                    Shared::Entities::PlayerLook saved;
                    char bytes[sizeof(saved) + 1];
                    const size_t read = std::fread(bytes, 1, sizeof(bytes), file);
                    if (Shared::Entities::PlayerLook::FromBytes(bytes, read, saved) && saved.known) {
                        _savedLook = saved;
                    }
                    std::fclose(file);
                }
            }
            if (_savedLook.known) {
                _editLook = _savedLook;
                for (uint8_t i = 0; i < _savedLook.itemCount; ++i) {
                    for (const auto &item : catalog) {
                        if (std::memcmp(item.guid, _savedLook.items[i], 16) == 0) {
                            _lookChoice[item.slot] = item.name;
                            break;
                        }
                    }
                }
            }
        }
        std::map<uint32_t, std::vector<size_t>> bySlot;
        for (size_t i = 0; i < catalog.size(); ++i) {
            if (Game::IsRefusedItem(catalog[i].guid)) {
                continue; // the game refused it to our character
            }
            bySlot[catalog[i].slot].push_back(i);
        }
        const auto label = [](const Game::CatalogItem &item) {
            return item.uiName.empty() ? item.name : fmt::format("{} ({})", item.uiName, item.name);
        };
        if (ImGui::BeginChild("slots", ImVec2(0.0f, -40.0f))) {
            for (const auto &[slot, items] : bySlot) {
                // Named after its items: the most common group among them.
                std::map<std::string, int> groups;
                for (const size_t i : items) {
                    ++groups[catalog[i].group];
                }
                std::string group;
                int best = 0;
                for (const auto &[name, count] : groups) {
                    if (!name.empty() && count > best) {
                        group = name;
                        best  = count;
                    }
                }
                const std::string title = fmt::format("{} ({})##{}", group.empty() ? fmt::format("Slot {}", slot) : group, items.size(), slot);
                auto &chosen            = _lookChoice[slot];
                const std::string shown = chosen.empty() ? std::string("(unchanged)") : chosen;
                if (ImGui::BeginCombo(title.c_str(), shown.c_str())) {
                    if (ImGui::Selectable("(unchanged)", chosen.empty())) {
                        chosen.clear();
                    }
                    for (const size_t i : items) {
                        const std::string text = label(catalog[i]);
                        if (!filter.empty() && text.find(filter) == std::string::npos) {
                            continue;
                        }
                        if (ImGui::Selectable(text.c_str(), chosen == catalog[i].name)) {
                            chosen = catalog[i].name;
                        }
                    }
                    ImGui::EndCombo();
                }
            }
        }
        ImGui::EndChild();
        // Random: gender, face and one item per slot drawn at random, then worn at once.
        bool apply = ImGui::Button("Apply");
        ImGui::SameLine();
        if (ImGui::Button("Random")) {
            static std::mt19937 random {std::random_device {}()};
            _editLook.isMale = std::uniform_int_distribution<int>(0, 1)(random) ? 1 : 0;
            for (auto &value : _editLook.facial) {
                value = std::uniform_real_distribution<float>(0.0f, 1.0f)(random);
            }
            for (const auto &[slot, items] : bySlot) {
                _lookChoice[slot] = catalog[items[std::uniform_int_distribution<size_t>(0, items.size() - 1)(random)]].name;
            }
            apply = true;
        }
        if (apply) {
            Shared::Entities::PlayerLook look = _editLook;
            look.known                        = 1;
            look.itemCount                    = 0;
            for (const auto &[slot, name] : _lookChoice) {
                if (name.empty() || look.itemCount >= Shared::Entities::PlayerLook::kMaxItems) {
                    continue;
                }
                for (const auto &item : catalog) {
                    if (item.slot == slot && item.name == name) {
                        std::memcpy(look.items[look.itemCount++], item.guid, 16);
                        break;
                    }
                }
            }
            // Worn at once; the server keeps it and gives it to everyone else. Kept here for next time.
            _wornLook = look;
            _savedLook = look;
            if (FILE *file = std::fopen((gProjectPath + "\\look.bin").c_str(), "wb")) {
                std::fwrite(&look, sizeof(look), 1, file);
                std::fclose(file);
            }
            Game::SetMyLook(look);
            if (auto *net = GetNetworkingEngine()->GetNetworkClient(); net && net->GetConnectionState() == Framework::Networking::PeerState::CONNECTED) {
                Shared::RPC::SetLook message;
                message.look = look;
                net->BroadcastRPC(message);
            }
        }
        ImGui::SameLine();
        ImGui::TextDisabled("Items are made for the session only, never saved.");
        ImGui::End();
    }

    void Application::Connect() {
        if (!_gameSupported) {
            _status = "This game build is not supported by this AvatarMP build.";
            return;
        }
        {
            Game::LocalPlayerState player;
            const bool inWorld = Game::ReadLocalPlayer(player) && (player.position[0] != 0.0f || player.position[2] != 0.0f);
            if (!inWorld) {
                _loading   = true;
                _loadingAt = GetTickCount64();
                _inWorldAt = _fadeAt = _errorAt = 0;
                _loadingError.clear();
            }
        }
        Framework::Integrations::Client::CurrentState state {};
        state.host     = _host;
        state.port     = _port;
        state.nickname = _nickname;
        SetCurrentState(state);
        if (const auto result = ConnectToServer(state.host, state.port); !result) {
            _status = fmt::format("Could not connect: {}", result.GetError().message);
            return;
        }
        _status = fmt::format("Connecting to {}:{}...", state.host, state.port);
        Framework::Logging::GetLogger("AvatarMP")->info("Connecting to {}:{} as {}", state.host, state.port, state.nickname);
    }

    void Application::PreShutdown() {}

    // The server's version gate (features/security on the server, shared/version_policy.h): our
    // protocol and release, told every few seconds once the build check passed until we are in the
    // world, then once more (the server kicks a joined client that told nothing within
    // VersionPolicy::kHelloGraceSeconds). A mismatch comes back as a kick whose reason
    // OnConnectionClosed shows.
    void Application::SendClientVersion() {
        if (auto *net = GetNetworkingEngine()->GetNetworkClient(); net && net->GetConnectionState() == Framework::Networking::PeerState::CONNECTED) {
            Shared::RPC::ClientVersion message;
            message.protocol = Shared::kProtocolVersion;
            message.release  = AvatarMP::Version::rel;
            net->BroadcastRPC(message);
        }
    }

    void Application::TellVersion() {
        using Phase      = Framework::Integrations::Client::ConnectionPhase;
        const auto phase = GetConnectionPhase();
        if (phase == Phase::Disconnected || phase == Phase::Connecting || phase == Phase::Authenticating) {
            _versionSentAt  = 0;
            _versionInWorld = false;
            return;
        }
        if (phase == Phase::InGame) {
            if (!_versionInWorld) {
                _versionInWorld = true;
                SendClientVersion();
            }
            return;
        }
        const ULONGLONG now = GetTickCount64();
        if (!_versionSentAt || now - _versionSentAt >= 5000) {
            _versionSentAt = now;
            SendClientVersion();
        }
    }

    void Application::OnConnectionFinalized(float serverTickRate) {
        // A multiplayer session never reaches the player's save, and starts the world itself.
        Game::BlockSaving();
        Game::RequestSessionStart();
        _status               = "Connected.";
        _connectWindowVisible = false;
        GetChatBox().AddMessage("", fmt::format("Connected to {}:{}", _host, _port));
        Framework::Logging::GetLogger("AvatarMP")->info("Connected (tick rate {})", serverTickRate);
    }

    void Application::OnConnectionClosed() {
        const auto &reason = GetLastDisconnectionReason();
        _status            = reason.empty() ? "Disconnected." : fmt::format("Disconnected: {}", reason);
        if (_loading && !_fadeAt) {
            _loadingError = reason.empty() ? "The server closed the connection." : reason;
            _errorAt      = GetTickCount64();
        }
        Framework::Logging::GetLogger("AvatarMP")->info("Disconnected: {}", reason);
        _playerService.Reset();
        _syncProbe.Reset();
    }
} // namespace AvatarMP::Core
