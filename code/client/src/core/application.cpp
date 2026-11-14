#include "application.h"

#include "trace.h"

#include "game/local_player.h"

#include "shared/entities/register_entities.h"
#include "shared/version.h"

#include <external/imgui/widgets/corner_text.h>
#include <external/imgui/wrapper.h>
#include <logging/logger.h>
#include <networking/network_client.h>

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
        Shared::Entities::RegisterEntities();
        Game::InitLocalPlayer();
        Framework::Logging::GetLogger("AvatarMP")->info("Client initialized");
    }

    void Application::AttachWindow(HWND window) {
        if (gGameWindowProc || !window) {
            return;
        }
        _input->SetWindow(window);
        gGameWindowProc = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(window, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(WindowProc)));
        Trace("window %p attached (game window procedure %p)", window, gGameWindowProc);
    }

    bool Application::OverlayHasInput() const {
        return _connectWindowVisible || _openChatRequested || GetChatBox().IsInputActive();
    }

    void Application::QueueImGuiMessage(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
        std::lock_guard lock(_pendingMutex);
        _pending.push_back({window, message, wParam, lParam, 0});
    }

    void Application::QueueImGuiCharacter(wchar_t character) {
        std::lock_guard lock(_pendingMutex);
        _pending.push_back({nullptr, 0, 0, 0, character});
    }

    void Application::FlushInput() {
        std::vector<PendingEvent> pending;
        {
            std::lock_guard lock(_pendingMutex);
            pending.swap(_pending);
        }
        if (_openChatRequested.exchange(false)) {
            GetChatBox().OpenInput();
        }
        for (const auto &event : pending) {
            if (event.character) {
                ImGui::GetIO().AddInputCharacterUTF16(event.character);
            }
            else {
                GetImGUI()->ProcessEvent(event.window, event.message, event.wParam, event.lParam);
            }
        }
        // ImGui draws its own cursor while the overlay has the mouse: the game hides the system one.
        ImGui::GetIO().MouseDrawCursor = OverlayHasInput();
    }

    bool Application::OnKey(HWND window, UINT vk, UINT scanCode, bool down, bool repeat) {
        // F8 shows or hides the connection window; T or Enter starts a chat line once in a session.
        if (down && !repeat) {
            if (vk == VK_F8) {
                _connectWindowVisible = !_connectWindowVisible;
                return true;
            }
            auto &chat = GetChatBox();
            if (!OverlayHasInput() && chat.IsSessionActive() && (vk == 'T' || vk == VK_RETURN)) {
                _openChatRequested = true;
                return true;
            }
        }
        if (!OverlayHasInput()) {
            return false;
        }

        const LPARAM flags = 1 | (static_cast<LPARAM>(scanCode & 0xFF) << 16) | (repeat ? (1L << 30) : 0) | (down ? 0 : (3L << 30));
        QueueImGuiMessage(window, down ? WM_KEYDOWN : WM_KEYUP, vk, flags);

        // The game translates only some of its keys into WM_CHAR, so the overlay turns every key
        // into text itself, from the modifier keys as they are now (raw input leaves the thread's
        // keyboard state behind), and leaves the game's WM_CHAR out.
        if (down) {
            BYTE keyboard[256] {};
            for (const int key : {VK_SHIFT, VK_LSHIFT, VK_RSHIFT, VK_CONTROL, VK_LCONTROL, VK_RCONTROL, VK_MENU, VK_LMENU, VK_RMENU}) {
                keyboard[key] = (GetAsyncKeyState(key) & 0x8000) ? 0x80 : 0;
            }
            keyboard[VK_CAPITAL] = (GetKeyState(VK_CAPITAL) & 1) ? 1 : 0;
            keyboard[vk]         = 0x80;
            wchar_t text[8] {};
            const int count = ToUnicode(vk, scanCode, keyboard, text, 8, 0);
            for (int i = 0; i < count; ++i) {
                if (text[i] >= 0x20) {
                    QueueImGuiCharacter(text[i]);
                    if (_charactersTraced < 20) {
                        ++_charactersTraced;
                        Trace("typed U+%04X (key %02X, chat %s)", text[i], vk, GetChatBox().IsInputActive() ? "open" : "closed");
                    }
                }
            }
        }
        return true;
    }

    bool Application::OnWindowMessage(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
        // This runs on the window's thread and ImGui renders on the presenting one: what ImGui must
        // see is queued for FlushInput.
        _input->ProcessEvent(window, message, wParam, lParam);

        switch (message) {
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN:
        case WM_KEYUP:
        case WM_SYSKEYUP: {
            if (!_legacyKeys) {
                _legacyKeys = true;
                Trace("keyboard: window key messages");
            }
            const bool down = message == WM_KEYDOWN || message == WM_SYSKEYDOWN;
            return OnKey(window, static_cast<UINT>(wParam), (lParam >> 16) & 0xFF, down, down && (lParam & (1L << 30)));
        }
        case WM_CHAR:
        case WM_SYSCHAR:
        case WM_DEADCHAR:
            // Typed from the key messages already (OnKey).
            return OverlayHasInput();
        case WM_INPUT: {
            // The game reads the keyboard as raw input, which can leave no key message at all.
            RAWINPUT input {};
            UINT size = sizeof(input);
            if (!_legacyKeys && GetRawInputData(reinterpret_cast<HRAWINPUT>(lParam), RID_INPUT, &input, &size, sizeof(RAWINPUTHEADER)) != static_cast<UINT>(-1) && input.header.dwType == RIM_TYPEKEYBOARD) {
                if (!_rawKeys) {
                    _rawKeys = true;
                    Trace("keyboard: raw input only");
                }
                const auto &key = input.data.keyboard;
                if (key.VKey != 0 && key.VKey != 0xFF) {
                    const bool down   = !(key.Flags & RI_KEY_BREAK);
                    const bool repeat = down && _keysDown[key.VKey & 0xFF];
                    _keysDown[key.VKey & 0xFF] = down;
                    if (OnKey(window, key.VKey, key.MakeCode, down, repeat)) {
                        return true;
                    }
                }
            }
        } break;
        }

        const bool overlay = OverlayHasInput();
        QueueImGuiMessage(window, message, wParam, lParam);
        return overlay && IsInputMessage(message);
    }

    void Application::PostUpdate() {
        GetImGUI()->PushWidget([this]() {
            Framework::External::ImGUI::Widgets::DrawCornerText(Framework::External::ImGUI::Widgets::CORNER_RIGHT_BOTTOM, fmt::format("AvatarMP {}", AvatarMP::Version::rel));
            // Test of docs/re/player.md: the local player as the game holds it.
            Game::LocalPlayerState player;
            if (Game::ReadLocalPlayer(player)) {
                Framework::External::ImGUI::Widgets::DrawCornerText(Framework::External::ImGUI::Widgets::CORNER_LEFT_BOTTOM,
                    fmt::format("player {:#x}  x {:.2f}  y {:.2f}  z {:.2f}  heading {:.1f} deg", player.entity, player.position[0], player.position[1], player.position[2], player.heading * 57.2957795f));
            }
            else {
                Framework::External::ImGUI::Widgets::DrawCornerText(Framework::External::ImGUI::Widgets::CORNER_LEFT_BOTTOM, "player: none");
            }
            GetChatBox().Render();
            if (_connectWindowVisible) {
                DrawConnectWindow();
            }
        });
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
