#include "sync_probe.h"

#include "core/checks.h"
#include "core/trace.h"
#include "game/native_mount.h"
#include "game/player_clone.h"

#include <fmt/format.h>
#include <mafianet/get_time.h>

#include <algorithm>
#include <vector>

namespace AvatarMP::Features::Player {
    double SyncProbe::NowMs() {
        return static_cast<double>(MafiaNet::GetTimeUS()) / 1000.0;
    }

    void SyncProbe::OnOwnerPose(uint64_t playerId, const std::string &nickname, double ownerTimeMs, const glm::vec3 &position) {
        std::lock_guard lock(_mutex);
        auto &track = _tracks[playerId];
        if (track.nickname != nickname) {
            track.nickname = nickname;
        }
        track.metrics.AddOwner(ownerTimeMs, position);
    }

    void SyncProbe::Forget(uint64_t playerId) {
        std::lock_guard lock(_mutex);
        _tracks.erase(playerId);
    }

    void SyncProbe::Reset() {
        std::lock_guard lock(_mutex);
        _tracks.clear();
    }

    void SyncProbe::Frame() {
        const double now = NowMs();
        std::lock_guard lock(_mutex);
        for (auto &[playerId, track] : _tracks) {
            uint64_t age            = 0;
            const uintptr_t replica = Game::ReplicaOfPlayer(playerId, &age);
            float at[3] {};
            // A replica drawn lately (the animation thread names it every frame it is drawn).
            if (replica && age < 500 && Game::NativeMount::ReadPosition(replica, at)) {
                track.metrics.AddDrawn(now, glm::vec3(at[0], at[1], at[2]));
            }
        }
        if (now - _lastTraceMs < 1000.0) {
            return;
        }
        _lastTraceMs = now;
        for (const auto &[playerId, track] : _tracks) {
            const auto stats = track.metrics.Compute(now, kTraceWindowMs, kPresentationDelayMs);
            if (stats.frames < 2) {
                continue;
            }
            Core::Trace("sync: %s", Line(playerId, track, stats).c_str());
            if (stats.movingFrames >= 30) {
                Core::Checks::Record("sync.snaps", stats.snaps == 0, stats.snapMax, "player %llu (%s): %u snaps in %.0f s (largest %.2f m)", static_cast<unsigned long long>(playerId),
                    track.nickname.c_str(), stats.snaps, kTraceWindowMs / 1000.0, stats.snapMax);
                const float stallShare = static_cast<float>(stats.stalls) / static_cast<float>(stats.movingFrames);
                Core::Checks::Record("sync.stalls", stallShare < 0.05f, stallShare, "player %llu (%s): %u of %zu moving frames stood still", static_cast<unsigned long long>(playerId),
                    track.nickname.c_str(), stats.stalls, stats.movingFrames);
            }
        }
    }

    std::string SyncProbe::Line(uint64_t playerId, const Track &track, const Shared::Sync::SyncStats &stats) {
        return fmt::format("{} ({}): {} frames, {} owner poses; lag {} ms, rms {:.3f} m at lag, {:.3f} m (max {:.2f}) vs target at -{:.0f} ms; speed {:.2f} +- {:.2f} m/s (cv {:.1f}%, owner {:.2f}) "
                           "over {} moving frames; stalls {}; snaps {} (largest {:.2f} m)",
            track.nickname, playerId, stats.frames, stats.ownerSamples, stats.lagMs >= 0.0f ? fmt::format("{:.0f}", stats.lagMs) : std::string("?"), stats.rmsAtLag, stats.rmsAtDelay, stats.maxAtDelay,
            kPresentationDelayMs, stats.drawnSpeed, stats.drawnSpeedStdDev, 100.0f * stats.drawnSpeedCv, stats.ownerSpeed, stats.movingFrames, stats.stalls, stats.snaps, stats.snapMax);
    }

    std::string SyncProbe::Report(int seconds) {
        seconds          = std::clamp(seconds, 1, 60);
        const double now = NowMs();
        std::lock_guard lock(_mutex);
        if (_tracks.empty()) {
            return "no remote player measured (none streamed in)";
        }
        std::string out = fmt::format("last {} s, target = owner stream {:.0f} ms back:", seconds, kPresentationDelayMs);
        for (const auto &[playerId, track] : _tracks) {
            const auto stats = track.metrics.Compute(now, seconds * 1000.0, kPresentationDelayMs);
            out += "\n" + (stats.frames < 2 ? fmt::format("{} ({}): no replica drawn", track.nickname, playerId) : Line(playerId, track, stats));
        }
        return out;
    }
} // namespace AvatarMP::Features::Player
