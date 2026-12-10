#include "voice_module.h"

#include "core/server.h"

#include "shared/features/player/player_entity.h"

#include <core_modules.h>
#include <logging/logger.h>
#include <voice/server/voice_server.h>

#include <algorithm>
#include <vector>

namespace AvatarMP::Features::Voice {
    namespace {
        // A voice heard past the players' streaming range could not be placed by the listener.
        float Range(double configured, float fallback) {
            const float range = configured > 0.0 ? static_cast<float>(configured) : fallback;
            return std::clamp(range, 1.0f, Shared::Entities::PlayerEntity::kStreamRange);
        }
    } // namespace

    VoiceModule::VoiceModule(Server &server): _server(server) {
        const auto config = _server.GetModConfig();
        _enabled          = config.Get<bool>("voice");
        auto *voice       = Framework::CoreModules::GetVoiceServer();
        if (!voice) {
            Framework::Logging::GetLogger("AvatarMP")->warn("Voice: the Framework's relay is not running, no voice chat");
            return;
        }
        const float normal  = Range(config.Get<double>("voice_range"), 30.0f);
        const float whisper = std::min(Range(config.Get<double>("voice_whisper_range"), 5.0f), normal);
        const float shout   = std::max(Range(config.Get<double>("voice_shout_range"), 60.0f), normal);
        voice->SetProximityRange(normal);
        voice->SetTierRange(Framework::Voice::VoiceTier::Whisper, whisper);
        voice->SetTierRange(Framework::Voice::VoiceTier::Normal, normal);
        voice->SetTierRange(Framework::Voice::VoiceTier::Shout, shout);
        Framework::Logging::GetLogger("AvatarMP")->info("Voice: {} (whisper {:.0f} m, normal {:.0f} m, shout {:.0f} m, mode {})", _enabled ? "on" : "off", whisper, normal, shout,
            config.Get<std::string>("voice_mode"));
    }

    void VoiceModule::Update() {
        // voice off: every player is muted on the relay (a client that ignores the session config
        // reaches nobody); the clients themselves close their session (features/voice on the client).
        if (_enabled) {
            return;
        }
        const double now = Seconds();
        auto *voice      = Framework::CoreModules::GetVoiceServer();
        auto *replication = Replication(_server);
        if (!voice || !replication || now < _checkAt) {
            return;
        }
        _checkAt = now + 1.0;
        std::vector<uint64_t> present;
        replication->GetWorld().ForEachRead<Shared::Entities::PlayerEntity>([&](Framework::Networking::Replication::ConstRef<Shared::Entities::PlayerEntity> &player) {
            if (player->ownerGUID != MafiaNet::UNASSIGNED_PEER_GUID) {
                present.push_back(static_cast<uint64_t>(player->ownerGUID));
            }
        });
        for (const uint64_t guid : present) {
            if (_muted.insert(guid).second) {
                voice->WithRouter([guid](Framework::Voice::VoiceRouter &router) {
                    router.SetPlayerMuted(guid, true);
                    return 0;
                });
            }
        }
        // A GUID gone is forgotten (the relay drops its state on disconnect).
        std::erase_if(_muted, [&](uint64_t guid) {
            return std::find(present.begin(), present.end(), guid) == present.end();
        });
    }

    void VoiceModule::OnTalking(uint64_t playerId, bool talking) {
        Framework::Logging::GetLogger("AvatarMP")->debug("Voice: player {} {} talking", playerId, talking ? "started" : "stopped");
    }
} // namespace AvatarMP::Features::Voice
