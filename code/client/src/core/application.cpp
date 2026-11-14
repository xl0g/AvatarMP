#include "application.h"

#include "trace.h"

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
        return _connectWindowVisible || GetChatBox().IsInputActive();
    }

    bool Application::OnWindowMessage(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
        _input->ProcessEvent(window, message, wParam, lParam);

        // F8 shows or hides the connection window; T or Enter starts a chat line once in a session.
        if (message == WM_KEYDOWN && !(lParam & (1L << 30))) {
            if (wParam == VK_F8) {
                _connectWindowVisible = !_connectWindowVisible;
                return true;
            }
            auto &chat = GetChatBox();
            if (!OverlayHasInput() && chat.IsSessionActive() && (wParam == 'T' || wParam == VK_RETURN)) {
                chat.OpenInput();
                return true;
            }
        }

        const bool overlay = OverlayHasInput();
        // ImGui draws its own cursor while the overlay has the mouse: the game hides the system one.
        ImGui::GetIO().MouseDrawCursor = overlay;
        GetImGUI()->ProcessEvent(window, message, wParam, lParam);

        // The game does not translate its key messages, so no WM_CHAR comes: the overlay turns its
        // keys into text itself, unless the game turns out to translate them after all.
        if (message == WM_CHAR) {
            _gameTranslatesKeys = true;
        }
        else if (overlay && !_gameTranslatesKeys && (message == WM_KEYDOWN || message == WM_SYSKEYDOWN)) {
            BYTE keyboard[256] {};
            wchar_t text[8] {};
            if (GetKeyboardState(keyboard)) {
                const int count = ToUnicode(static_cast<UINT>(wParam), (lParam >> 16) & 0xFF, keyboard, text, 8, 0);
                for (int i = 0; i < count; ++i) {
                    if (text[i] >= 0x20) {
                        ImGui::GetIO().AddInputCharacterUTF16(text[i]);
                    }
                }
            }
        }
        return overlay && IsInputMessage(message);
    }

    void Application::PostUpdate() {
        GetImGUI()->PushWidget([this]() {
            Framework::External::ImGUI::Widgets::DrawCornerText(Framework::External::ImGUI::Widgets::CORNER_RIGHT_BOTTOM, fmt::format("AvatarMP {}", AvatarMP::Version::rel));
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
