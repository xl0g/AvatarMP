#pragma once

#include <utils/safe_win32.h>

#include <input/window_input.h>
#include <integrations/client/instance.h>

#include <glm/vec3.hpp>

#include "features/world/world_service.h"
#include "game/human_look.h"
#include "features/player/player_service.h"
#include "features/player/sync_probe.h"
#include "features/voice/voice_service.h"
#include "shared/features/player/player_entity.h"
#include "shared/sync/owner_velocity.h"

#include <atomic>
#include <map>
#include <unordered_map>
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

        // Client scripts get the game's building blocks (core/script_natives.h).
        void ModuleRegister(Framework::Scripting::Engine *engine) override;
        // For the script natives: our look (worn, false if none yet), a look worn (share: kept in
        // look.bin and sent to the server, which gives it to everyone), whether views can be made,
        // and the human (empty parts: back to the Na'vi).
        bool WornLook(Shared::Entities::PlayerLook &look) const;
        void WearLook(const Shared::Entities::PlayerLook &look, bool share);
        bool CanShowScriptViews();
        void PlayHuman(const std::vector<std::string> &parts);
        bool IsPlayingHuman() const {
            return _humanShown;
        }
        // A form (game/forms.h) took over from the human: it is no longer shown.
        void ForgetHuman() {
            _humanShown = false;
        }

        void OnConnectionFinalized(float serverTickRate) override;
        void OnConnectionClosed() override;
        // The server's props/ and mods/ asset paks landed or changed (features/assets/streamed_assets.h).
        void OnResourceAssetPaksChanged() override;
        // We started or stopped talking (features/voice).
        void OnLocalVoiceStateChanged(bool talking) override;

        Framework::Input::IInput *GetBaseInput() const override {
            return _input.get();
        }

        // Takes the game window's messages: they feed the Framework input and ImGui first, and the
        // game does not see the ones the overlay uses.
        void AttachWindow(HWND window);
        // True when the message is the overlay's and must not reach the game.
        bool OnWindowMessage(HWND window, UINT message, WPARAM wParam, LPARAM lParam);
        // The F6 web panel: -1 toggle, 0 hide, 1 show (CEF started on first use). Also from the game
        // module's live console (game/bridge/core_services.h webUi).
        void SetWebUi(int mode);
        // A fault while it was drawn (hooks/swap_chain.cpp): the panel is off for the session.
        void DisableWebUi(const char *why);

        // Whether the overlay owns the keyboard and mouse (its window or the chat line is open).
        bool OverlayWantsInput() const {
            return OverlayHasInput();
        }

        // Hands ImGui the window events queued since the last frame; called on the rendering thread.
        void FlushInput();

        // Remote players' native characters (features/player).
        Features::Player::PlayerService &GetPlayerService() {
            return _playerService;
        }
        Features::World::WorldService &GetWorldService() {
            return _worldService;
        }
        // Observer-side sync metrics (docs/design/sync.md).
        Features::Player::SyncProbe &GetSyncProbe() {
            return _syncProbe;
        }

      private:
        Features::Player::PlayerService _playerService;
        Features::World::WorldService _worldService;
        Features::Player::SyncProbe _syncProbe;
        Features::Voice::VoiceService _voiceService;
        void PollKeyboard();
        void PollMouse();
        void HookCursor();
        bool _mouseOwned = false;
        bool _mouseDown[3] {};
        // A key going down (or repeating) or up, from PollKeyboard.
        void OnKey(int vk, bool down);
        void QueueImGuiMessage(HWND window, UINT message, WPARAM wParam, LPARAM lParam);
        // Sends the character's pose on our avatar and lists the other players.
        void SyncPlayers();
        std::vector<std::string> _remotePlayers;
        // The local player's velocity, measured from its positions.
        glm::vec3 _lastLocalPosition {};
        glm::vec3 _localVelocity {};
        ULONGLONG _lastLocalAt = 0;
        // Our velocity from our movement block's own positions and times (shared/sync/owner_velocity.h);
        // the EMA above only until our game has written a block.
        Shared::Sync::OwnerVelocity _ownerVelocity;
        bool _ownerVelocityKnown = false;
        // Remote players' turn rates, from the headings shown.
        struct Turn {
            float heading = 0.0f;
            float rate    = 0.0f;
            ULONGLONG at  = 0;
        };
        std::unordered_map<uint64_t, Turn> _turns;

        // Names over the other players' characters.
        struct Nametag {
            std::string name;
            glm::vec3 position;
            float healthPercent = -1.0f; // none when negative
            uint64_t owner      = 0;     // their peer GUID: the voice speaker id
            bool onBody         = false; // position is above the drawn body's head (else the stream's feet)
        };
        ULONGLONG _nametagTraceAt = 0;
        std::unordered_map<uint64_t, float> _nametagHeights; // per player: the drawn head's height above its root, smoothed
        std::vector<Nametag> _nametags;
        void DrawNametags();

        void DrawConnectWindow();
        // Full-screen AvatarMP loading screen over the game (logos, menu, loading) from the start of a
        // session until our player stands in the world, as FiveM's.
        void DrawLoadingScreen();
        bool _loading                 = false;
        unsigned long long _loadingAt = 0;  // GetTickCount64 when shown
        unsigned long long _inWorldAt = 0;  // when our player was first seen in the world
        unsigned long long _fadeAt    = 0;  // when it started to fade out
        unsigned long long _errorAt   = 0;
        std::string _loadingError;
        void Connect();
        // Whether the overlay currently owns the keyboard and mouse.
        bool OverlayHasInput() const;
        // A web view of a resource's (or ours) has the keyboard: it gets the mouse and keys.
        bool ScriptViewFocused() const;

        std::unique_ptr<Framework::Input::WindowInput> _input = std::make_unique<Framework::Input::WindowInput>();

        bool _connectWindowVisible = true;
        bool _showDebugOverlay     = false;
        bool _serverHud            = true;
        bool _gameSupported        = true;  // the game build this AvatarMP build was made for  // the server's rules: the game's HUD shown
        bool _autoConnect          = false; // the launcher's connect.txt: join on the first update
        char _host[128]            = "127.0.0.1";
        int _port                  = 27015;
        char _nickname[64]         = "Player";
        char _npcConfig[96]        = "navi_rainforest_hunter_male1";
        bool _exactPlacement       = true;
        bool _driveAnimation       = true;
        bool _nativePlayers        = true;
        // Play as a human (docs/re/play_as_human.md): our Na'vi hidden, a human NPC of this config
        // walked to our pose every server tick.
        bool _playHuman            = false;
        bool _humanShown           = false;
        bool _puppetHumanShown     = false; // the old play-as-human puppet mode
        char _humanConfig[96]      = "human_resistance_munition_expert_patroller_male1";
        // F8 "Human" tab: play as a human made of chosen parts (docs/re/human_looks.md).
        void DrawHumanTab();
        Game::LookCatalog _humanParts;
        bool _humanPartsScanned = false;
        std::string _humanTone  = "cau";
        std::string _humanTorso, _humanTop, _humanBottom, _humanMask, _humanHair;
        bool _humanChoiceLoaded = false;
        ULONGLONG _humanAppliedAt = 0; // a new human takes ~3 s: one request at a time
        // The appearance editor.
        void DrawLookEditor();
        bool _lookEditorVisible = false;
        // F7: the world editor (docs/design/world_sync.md): the server's NPCs put, moved, removed.
        void DrawWorldEditor();
        void SendWorldEdit(uint8_t action, uint64_t id, const std::string &config, bool atPlayer);
        void SendWorldEditAt(uint8_t action, uint64_t id, const std::string &config, const float position[3], float heading, float scale = 1.0f, const float *rotation = nullptr);
        // The world editor's gizmo (ImGuizmo) on the selected server object: moved or turned, the new
        // place goes to the server when the mouse is let go.
        enum class GizmoKind : uint8_t { None, Prop, Npc };
        void SelectForGizmo(GizmoKind kind, uint64_t id);
        void DrawWorldGizmo();
        GizmoKind _gizmoKind = GizmoKind::None;
        uint64_t _gizmoId    = 0;
        std::string _gizmoName;
        float _gizmoMatrix[16] {};
        bool _gizmoDragging  = false;
        uint64_t _gizmoHoldUntil = 0; // after a placement is sent: not rebuilt from the server's old one
        // The "Selected" panel's values (position, yaw/pitch/roll in degrees, scale) and whether one
        // is being edited.
        float _inspectPos[3] {};
        float _inspectAngles[3] {};
        float _inspectScale  = 1.0f;
        bool _inspectEditing = false;
        enum class GizmoOp : uint8_t { Move, Turn, Scale };
        GizmoOp _gizmoOp     = GizmoOp::Move; // W, E, R (scale: props only)
        bool _worldEditorVisible = false;
        // F5: the material studio (docs/re/mmb_format.md): the Na'vi cup's textures and mesh changed live, for
        // a demo. It only queues live console commands (the game module does the work).
        void DrawMaterialStudio();
        void DrawCharacterColors();
        bool _studioVisible = false;
        // The shared clock (Shared::RPC::WorldTime): whether our game keeps it (reports its time).
        std::atomic_bool _timeKeeper {false};
        uint64_t _timeReportAt = 0;
        // The HTML world panel (F6, AvatarMP/ui/world.html in a CEF view): the web UI's first use.
        // CEF is started once the renderer is up; the page talks through window.callEvent and is
        // sent the world's state with EvaluateScript.
        void UpdateWebUi();
        void OnWebUiEvent(const std::string &name, const std::string &payload);
        void SendWebUiState(bool full);
        bool _webStarted   = false;
        ULONGLONG _webPageReadyAt = 0; // the F6 page answered: CEF is up
        bool _webWanted    = false; // F6 pressed once: CEF is started only then
        float _webSize[2] {};        // the overlay size the views were made for
        int _webSettleFrames = 0;    // frames left without drawing the views after a resize
        uint64_t _webTraceAt = 0;
        bool _webFailed    = false;
        int _webViewId     = -1;
        bool _webUiVisible = false;
        uint64_t _webStateAt = 0;
        std::mutex _webEventsMutex;
        std::vector<std::pair<std::string, std::string>> _webEvents; // from CEF's thread, under _webEventsMutex
        char _worldEditorFilter[64] {};
        std::string _worldEditorConfig;
        char _worldEditorPropFilter[64] {};
        std::string _worldEditorProp;
        bool _lookEditorFilled  = false;
        Shared::Entities::PlayerLook _editLook;
        Shared::Entities::PlayerLook _wornLook; // the look our character was last given
        // Our look as last applied in the editor, kept in AvatarMP/look.bin: sent on joining, and the
        // editor starts from it.
        Shared::Entities::PlayerLook _savedLook;
        bool _savedLookLoaded = false;
        bool _savedLookSent   = false;
        bool _lookChoiceRestored = false;
        std::map<uint32_t, std::string> _lookChoice; // slot -> item instance name
        char _lookFilter[64] {};
        char _weaponFilter[64] {};
        // The local player's animation variables to the server, 20 times a second (all of them
        // twice a second, the rest only what changed).
        void SendAnimation();
        ULONGLONG _animationSentAt     = 0;
        ULONGLONG _animationFullSentAt = 0;
        std::string _status;
        // Our version told to the server (TellVersion, each frame; SendClientVersion sends it).
        void TellVersion();
        void SendClientVersion();
        ULONGLONG _versionSentAt = 0;
        bool _versionInWorld     = false;
        int _charactersTraced = 0;
        int _keyEdgesTraced   = 0;
        bool _testNpcOut      = false;
        HWND _window = nullptr;
        bool _keysDown[256] {};
        ULONGLONG _keyRepeatAt[256] {};

        // Window events for ImGui, from the window's thread to the rendering one.
        struct PendingEvent {
            HWND window;
            UINT message;
            WPARAM wParam;
            LPARAM lParam;
        };
        std::mutex _pendingMutex;
        std::vector<PendingEvent> _pending;
    };

    extern std::unique_ptr<Application> gApplication;
    extern std::string gProjectPath;
} // namespace AvatarMP::Core
