#pragma once

#include <utils/safe_win32.h>

#include <input/window_input.h>
#include <integrations/client/instance.h>

#include <atomic>
#include <memory>
#include <mutex>
#include <vector>
#include <string>

namespace AvatarMP::Core {
    class Application final: public Framework::Integrations::Client::Instance {
      public:
        void PostInit() override;
        void PostUpdate() override;
        void PreShutdown() override;

        void OnConnectionFinalized(float serverTickRate) override;
        void OnConnectionClosed() override;

        Framework::Input::IInput *GetBaseInput() const override {
            return _input.get();
        }

        // Takes the game window's messages: they feed the Framework input and ImGui first, and the
        // game does not see the ones the overlay uses.
        void AttachWindow(HWND window);
        // True when the message is the overlay's and must not reach the game.
        bool OnWindowMessage(HWND window, UINT message, WPARAM wParam, LPARAM lParam);
        // Hands ImGui the window events queued since the last frame; called on the rendering thread.
        void FlushInput();

      private:
        // A key from either path; true when the overlay takes it.
        bool OnKey(HWND window, UINT vk, UINT scanCode, bool down, bool repeat);
        void QueueImGuiMessage(HWND window, UINT message, WPARAM wParam, LPARAM lParam);
        void QueueImGuiCharacter(wchar_t character);
        void DrawConnectWindow();
        void Connect();
        // Whether the overlay currently owns the keyboard and mouse.
        bool OverlayHasInput() const;

        std::unique_ptr<Framework::Input::WindowInput> _input = std::make_unique<Framework::Input::WindowInput>();

        bool _connectWindowVisible = true;
        char _host[128]            = "127.0.0.1";
        int _port                  = 27015;
        char _nickname[64]         = "Player";
        std::string _status;
        bool _gameTranslatesKeys = false;
        // How keys reach the window: key messages, or raw input only.
        bool _legacyKeys    = false;
        bool _rawKeys       = false;
        bool _keysDown[256] = {};

        // Window events for ImGui, from the window's thread to the rendering one.
        struct PendingEvent {
            HWND window;
            UINT message;
            WPARAM wParam;
            LPARAM lParam;
            wchar_t character; // nonzero: a character to type
        };
        std::mutex _pendingMutex;
        std::vector<PendingEvent> _pending;
        std::atomic_bool _openChatRequested {false};
    };

    extern std::unique_ptr<Application> gApplication;
    extern std::string gProjectPath;
} // namespace AvatarMP::Core
