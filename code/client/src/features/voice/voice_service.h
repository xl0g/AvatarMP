#pragma once

#include <nlohmann/json.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace AvatarMP::Features::Voice {
    // Proximity voice on this client (docs/design/voice.md). The Framework's VoiceClient does the
    // relay session, capture, Opus, the mixer and each remote player's position (their avatars); this
    // gives it what only the mod knows: the listener (the game's camera, and our character for the
    // distance), the push-to-talk key, the server's rules (session config: voice, voice_mode), and the
    // player's settings, kept in AvatarMP/voice.json and edited in F8's Voice tab.
    //
    // Threads: the main (presenting) thread only, like the VoiceClient.
    class VoiceService final {
      public:
        // PostInit: the saved settings, applied to the voice client.
        void Load();

        // Every frame. `serverConfig`: the server's session config (empty object offline); `online`:
        // a session is up; `focused`: the game window has the keyboard; `typing`: a text field has it.
        void Update(const nlohmann::json &serverConfig, bool online, bool focused, bool typing);

        // F8's Voice tab.
        void DrawSettings();
        // Our own speaker icon on the HUD while we talk (or just after a tier change).
        void DrawLocalIndicator();
        // For a remote player's nametag: <0 when not heard now, else the loudness in [0, 1]; `waves`
        // gets the tier they speak at (1 whisper .. 3 shout).
        float SpeakerLevel(uint64_t peerGuid, int &waves) const;

        // The Framework's edge (Instance::OnLocalVoiceStateChanged).
        void OnLocalTalking(bool talking);

        // Waiting for the key to bind: the overlay must not act on it.
        bool CapturingKey() const {
            return _capturing;
        }

      private:
        void Save();
        void Apply();
        void PublishListener();
        void PollCapture();

        // The player's settings (voice.json).
        bool _enabled          = true;
        bool _voiceActivity    = false; // else push-to-talk
        int _key               = 'N';
        float _volume          = 1.0f;
        float _threshold       = 0.03f;
        int _releaseMs         = 150;
        bool _noiseSuppression = false;
        int _tier              = 1; // 0 whisper, 1 normal, 2 shout
        std::string _device;        // empty: the system's default microphone

        // The server's rules (session config), while online.
        bool _serverAllows    = true;
        std::string _serverMode = "any";
        float _serverRange      = 0.0f;

        bool _applied        = false;
        bool _appliedEnabled = false;
        int _appliedMode     = -1;
        bool _dirty          = false;
        uint64_t _savedAt    = 0;
        bool _capturing      = false;
        bool _captureHeld[256] {};
        bool _localTalking = false;
        bool _listenerWarned = false;
        bool _deviceListOpen = false;
        std::vector<std::string> _devices;
    };
} // namespace AvatarMP::Features::Voice
