#include "application.h"

#include <cstring>
#include <MinHook.h>

#include "client_player.h"
#include "trace.h"

#include "game/player_clone.h"
#include "game/session_guard.h"
#include "game/session_start.h"
#include "shared/rpc/animation_state.h"
#include "shared/rpc/set_look.h"
#include "shared/rpc/shots.h"
#include "shared/rpc/arrows.h"
#include "shared/rpc/damage.h"
#include "game/pvp.h"

#include <external/imgui/widgets/nametag.h>
#include <networking/replication/nametag_state.h>
#include "game/weapons.h"
#include "game/mounts.h"
#include "game/toggles.h"
#include "game/appearance.h"
#include "game/camera.h"
#include "game/local_player.h"
#include "game/human_camera.h"
#include "game/puppet_animation.h"
#include "game/state_probe.h"
#include "game/server_world.h"

#include "shared/entities/player_entity.h"
#include "shared/entities/register_entities.h"
#include "shared/version.h"

#include <cmath>
#include <cstdio>
#include <map>
#include <random>
#include <external/imgui/widgets/corner_text.h>
#include <external/imgui/wrapper.h>
#include <logging/logger.h>
#include <core_modules.h>
#include <networking/network_client.h>
#include <networking/replication/replication_manager.h>

#include <glm/gtc/quaternion.hpp>

#include <fmt/format.h>
#include <imgui.h>

namespace AvatarMP::Core {
    std::unique_ptr<Application> gApplication;
    std::string gProjectPath;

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
        Shared::Entities::RegisterEntities();
        ClientPlayer::Register();
        Game::InitLocalPlayer();
        Game::InitServerWorld();
        Game::InitCamera();
        Game::InitPuppetAnimation();
        Game::InitNativePlayers();
        Game::InitSessionGuard();
        Game::InitSessionStart();
        Game::InitShots(0);
        Game::InitMounts();
        Game::InitPvp();
        Game::InitHumanCamera();
        if (auto *net = GetNetworkingEngine()->GetNetworkClient()) {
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

    bool Application::OverlayHasInput() const {
        return _connectWindowVisible || _lookEditorVisible || GetChatBox().IsInputActive();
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
        if (down && vk == VK_F8) {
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
        return overlay && IsInputMessage(message);
    }

    namespace {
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
        for (uint8_t part = 0; part < 2; ++part) {
            Shared::RPC::AnimationState message;
            message.part = part;
            message.data = part == 0 ? Game::CaptureLocalAnimation(all) : Game::CaptureMountAnimation(all);
            if (!message.data.empty()) {
                net->BroadcastRPC(message, MafiaNet::Priority::High, MafiaNet::Reliability::UnreliableSequenced, MafiaNet::UNASSIGNED_RAKNET_GUID, Framework::Networking::Channel::Presentation);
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
                Game::SetNativePlayers(nullptr, 0);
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
        std::vector<std::pair<uint64_t, Shared::Entities::PlayerLook>> looks;
        std::vector<std::pair<uint64_t, Shared::Entities::PlayerWeapon>> weapons;
        std::vector<std::pair<uint64_t, Shared::Entities::PlayerMount>> mounts;
        std::vector<std::pair<uint64_t, float>> healths;
        static ULONGLONG lastReport = 0;
        const bool report           = GetTickCount64() - lastReport >= 5000;
        if (report) {
            lastReport = GetTickCount64();
        }
        replication->ForEachEntity([&](Framework::Networking::Replication::NetworkEntity *entity) {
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
                if (hasLocal) {
                    // Sent with its velocity, so receivers can blend and extrapolate it.
                    const ULONGLONG now = GetTickCount64();
                    if (_lastLocalAt && now > _lastLocalAt) {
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
                    if (const float health = Game::GetLocalHealth(); std::abs(health - player->health) > 0.5f) {
                        player->health = health;
                    }
                    if (const float max = Game::GetLocalMaxHealth(); max != player->maxHealth) {
                        player->maxHealth = max;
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
            if (auto *client = dynamic_cast<ClientPlayer *>(player); !client || !client->SamplePose(shown)) {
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
            looks.emplace_back(pose.playerId, player->look);
            weapons.emplace_back(pose.playerId, player->weapon);
            mounts.emplace_back(pose.playerId, player->mount);
            healths.emplace_back(pose.playerId, player->health);
            _nametags.push_back({player->nickname, shown.position, player->health >= 0.0f && player->maxHealth > 0.0f ? 100.0f * player->health / player->maxHealth : -1.0f});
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
                _humanShown = true;
            }
            else {
                Game::SetRemotePlayers({});
                Game::SetPhantomlessConfig({});
                Game::SetHumanCamera(false);
                Game::SetPuppetAnimation(_driveAnimation);
                Game::SetPuppetMotionOnly(false);
                Game::SetExactPlacement(_exactPlacement);
                if (_humanShown && hasLocal) {
                    Game::SetAgentVisible(local.entity, true);
                    _humanShown = false;
                }
            }
            Game::SetNativePlayers(poses.data(), poses.size());
            Game::SetNativeLooks(std::move(looks));
            Game::SetNativeWeapons(std::move(weapons));
            Game::SetNativeMounts(std::move(mounts));
            Game::SetNativeHealths(std::move(healths));
        }
        else {
            Game::SetNativePlayers(nullptr, 0);
            Game::PublishAnimationPoses(poses.data(), poses.size());
            Game::SetRemotePlayers(std::move(poses));
        }
        SendAnimation();
    }

    void Application::PostUpdate() {
        SyncPlayers();
        GetImGUI()->PushWidget([this]() {
            Framework::External::ImGUI::Widgets::DrawCornerText(Framework::External::ImGUI::Widgets::CORNER_RIGHT_BOTTOM, fmt::format("AvatarMP {}", AvatarMP::Version::rel));
            if (!_remotePlayers.empty()) {
                std::string list = "Players:";
                for (const auto &line : _remotePlayers) {
                    list += "\n" + line;
                }
                Framework::External::ImGUI::Widgets::DrawCornerText(Framework::External::ImGUI::Widgets::CORNER_LEFT_TOP, list);
            }
            // Test of docs/re/player.md: the local player as the game holds it.
            Game::LocalPlayerState player;
            if (Game::ReadLocalPlayer(player)) {
                Framework::External::ImGUI::Widgets::DrawCornerText(Framework::External::ImGUI::Widgets::CORNER_LEFT_BOTTOM,
                    fmt::format("player {:#x}  x {:.2f}  y {:.2f}  z {:.2f}  heading {:.1f} deg", player.entity, player.position[0], player.position[1], player.position[2], player.heading * 57.2957795f));
            }
            else {
                Framework::External::ImGUI::Widgets::DrawCornerText(Framework::External::ImGUI::Widgets::CORNER_LEFT_BOTTOM, "player: none");
            }
            DrawNametags();
            GetChatBox().Render();
            if (_lookEditorVisible) {
                DrawLookEditor();
            }
            if (_connectWindowVisible) {
                DrawConnectWindow();
            }
        });
    }

    void Application::DrawNametags() {
        // Above the character's feet, at a Na'vi's height (docs/re/camera.md: the game itself uses
        // the entity position plus 2.5 m when it has no head bone).
        constexpr float kTagHeight = 3.2f;
        const ImVec2 screen        = ImGui::GetIO().DisplaySize;
        auto *draw                 = ImGui::GetBackgroundDrawList();
        for (const auto &tag : _nametags) {
            const float above[3] {tag.position.x, tag.position.y + kTagHeight, tag.position.z};
            float x = 0.0f, y = 0.0f, depth = 0.0f;
            if (!Game::WorldToScreen(above, screen.x, screen.y, x, y, depth) || depth > 80.0f) {
                continue;
            }
            // The Framework's nametag: name, and a health bar when the player's health is known.
            Framework::External::ImGUI::Widgets::DrawNameTagAt(draw, ImVec2(x, y), depth, tag.name.c_str(), Framework::Networking::Replication::NametagState::kAllComponents, IM_COL32(255, 255, 255, 255), tag.healthPercent);
        }
    }

    void Application::DrawConnectWindow() {
        if (!ImGui::Begin("AvatarMP", &_connectWindowVisible, ImGuiWindowFlags_AlwaysAutoResize)) {
            ImGui::End();
            return;
        }
        const bool offline = GetConnectionPhase() == Framework::Integrations::Client::ConnectionPhase::Disconnected;
        ImGui::BeginDisabled(!offline);
        ImGui::InputText("Server", _host, sizeof(_host));
        ImGui::InputInt("Port", &_port);
        ImGui::InputText("Nickname", _nickname, sizeof(_nickname));
        ImGui::EndDisabled();
        // Test: the NPC config other players appear as (docs/re/npc_configs.txt).
        if (ImGui::InputText("Remote NPC", _npcConfig, sizeof(_npcConfig))) {
            Game::SetNpcConfig(_npcConfig);
        }
        if (ImGui::Checkbox("Exact position", &_exactPlacement)) {
            Game::SetExactPlacement(_exactPlacement);
        }
        if (ImGui::Checkbox("Drive animation", &_driveAnimation)) {
            Game::SetPuppetAnimation(_driveAnimation);
        }
        // Play as a human: the NPC config used for us (needs reconnecting the puppet to change).
        if (ImGui::Checkbox("Play as human", &_playHuman)) {
            Game::SetNpcConfig(_playHuman ? _humanConfig : _npcConfig);
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(260.0f);
        if (ImGui::InputText("##humanconfig", _humanConfig, sizeof(_humanConfig)) && _playHuman) {
            Game::SetNpcConfig(_humanConfig);
        }
        // Remote players as the game's own player character (docs/re/remote_player.md), or as
        // NPCs (the "Remote NPC" config).
        ImGui::Checkbox("Players as player characters", &_nativePlayers);
        // Test switches: what remote characters get.
        bool weapons = Game::gToggleWeapons.load(), riding = Game::gToggleRiding.load(), looks = Game::gToggleLooks.load();
        if (ImGui::Checkbox("Their weapons", &weapons)) {
            Game::gToggleWeapons = weapons;
        }
        ImGui::SameLine();
        if (ImGui::Checkbox("Their riding", &riding)) {
            Game::gToggleRiding = riding;
        }
        ImGui::SameLine();
        if (ImGui::Checkbox("Their body", &looks)) {
            Game::gToggleLooks = looks;
        }
        bool features = Game::gToggleFeatures.load(), gear = Game::gToggleGear.load();
        if (ImGui::Checkbox("Their hair & tattoos", &features)) {
            Game::gToggleFeatures = features;
        }
        ImGui::SameLine();
        if (ImGui::Checkbox("Their gear", &gear)) {
            Game::gToggleGear = gear;
        }
        // Our mount, spawned beside us and mounted at once.
        if (ImGui::Button("Ikran")) {
            Game::RequestSummon(0);
        }
        ImGui::SameLine();
        if (ImGui::Button("Direhorse")) {
            Game::RequestSummon(1);
        }
        ImGui::SameLine();
        if (ImGui::Button("Appearance...")) {
            _lookEditorVisible = true;
            _lookEditorFilled  = false;
        }

        if (offline) {
            if (ImGui::Button("Connect")) {
                Connect();
            }
        }
        else if (ImGui::Button("Disconnect")) {
            (void)GetNetworkingEngine()->GetNetworkClient()->Disconnect();
        }
        if (!_status.empty()) {
            ImGui::TextWrapped("%s", _status.c_str());
        }
        ImGui::TextDisabled("F8: show/hide this window. T: chat.");
        ImGui::End();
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
        if (ImGui::CollapsingHeader("Weapons")) {
            const auto armory = Game::GetArmory();
            if (ImGui::Button("Refill all ammo")) {
                std::vector<std::pair<std::string, int>> give;
                for (const auto &item : armory) {
                    if (item.kind == 3) {
                        give.emplace_back(std::string(reinterpret_cast<const char *>(item.guid), 16), -1); // -1: ammo
                    }
                }
                Game::GiveToMe(give);
            }
            ImGui::InputText("Weapon filter", _weaponFilter, sizeof(_weaponFilter));
            const std::string weaponFilter = _weaponFilter;
            if (ImGui::BeginChild("armory", ImVec2(0.0f, 200.0f), true)) {
                for (size_t i = 0; i < armory.size(); ++i) {
                    const auto &item       = armory[i];
                    const std::string text = fmt::format("[{}] {} ({})", item.group, item.uiName, item.name);
                    if (!weaponFilter.empty() && text.find(weaponFilter) == std::string::npos) {
                        continue;
                    }
                    if (ImGui::SmallButton(fmt::format("Give##w{}", i).c_str())) {
                        Game::GiveToMe({{std::string(reinterpret_cast<const char *>(item.guid), 16), 1}});
                    }
                    ImGui::SameLine();
                    ImGui::TextUnformatted(text.c_str());
                }
            }
            ImGui::EndChild();
        }
        ImGui::InputText("Filter", _lookFilter, sizeof(_lookFilter));
        const std::string filter = _lookFilter;
        // One choice per slot: features (hair, tattoos...) are slots 0x10..0x1F, gear below.
        std::map<uint32_t, std::vector<size_t>> bySlot;
        for (size_t i = 0; i < catalog.size(); ++i) {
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
            // Worn at once; the server keeps it and gives it to everyone else.
            _wornLook = look;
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
        Framework::Logging::GetLogger("AvatarMP")->info("Disconnected: {}", reason);
    }
} // namespace AvatarMP::Core
