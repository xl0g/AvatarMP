#pragma once

#include "core/module_support.h"

#include <cstdint>
#include <unordered_set>

namespace AvatarMP {
    class Server;
}

namespace AvatarMP::Features::Voice {
    // Proximity voice (docs/design/voice.md). The Framework relays the frames, routes them by each
    // player's avatar and mixes them on the clients; this module only applies server.json "mod":
    // voice (on/off), voice_range, voice_whisper_range, voice_shout_range. voice and voice_mode are
    // also replicated to the clients (the session config), which follow them.
    //
    // Threads: the tick thread only.
    class VoiceModule final {
      public:
        explicit VoiceModule(Server &server);

        VoiceModule(const VoiceModule &)            = delete;
        VoiceModule &operator=(const VoiceModule &) = delete;

        void Update();

        // The Framework's talking edges (Instance::OnPlayerVoiceStateChanged).
        void OnTalking(uint64_t playerId, bool talking);

      private:
        Server &_server;
        bool _enabled   = true;
        double _checkAt = 0.0;
        // voice off: the players muted so far (by peer GUID), so each is muted once.
        std::unordered_set<uint64_t> _muted;
    };
} // namespace AvatarMP::Features::Voice
