#include <utils/safe_win32.h>

#include "character_sync.h"

#include "core/checks.h"
#include "core/crash.h"
#include "core/trace.h"
#include "game/guest_movement.h"

#include <algorithm>
#include <cmath>
#include <iterator>

namespace AvatarMP::Features::Player {
    namespace {
        unsigned long long U(uint64_t value) {
            return static_cast<unsigned long long>(value);
        }

        float Gap(const CharacterSync::Observation &seen) {
            const float dx = seen.pose[0] - seen.position[0], dy = seen.pose[1] - seen.position[1], dz = seen.pose[2] - seen.position[2];
            return std::sqrt(dx * dx + dy * dy + dz * dz);
        }
    } // namespace

    const char *CharacterSync::StateName(State state) {
        switch (state) {
        case State::Synced: return "synced";
        case State::Far: return "far";
        case State::Busy: return "teleport busy";
        case State::Repairing: return "repairing";
        case State::Stuck: return "stuck";
        }
        return "?";
    }

    void CharacterSync::Enter(Track &track, State state, uint64_t now, const Observation &seen, const char *why) {
        if (track.state == state) {
            return;
        }
        Core::Trace("sync: player %llu's character %llu: %s -> %s (%s; %s)", U(seen.playerId), U(seen.index), StateName(track.state), StateName(state), why,
            Game::TeleportDebug(seen.agent).c_str());
        track.state = state;
        track.since = now;
    }

    CharacterSync::Action CharacterSync::Observe(const Observation &seen, uint64_t now) {
        Track &track = _tracks[seen.playerId];
        // Not ours to judge: just made, dead here, riding (the mount adapter places it), or no pose
        // or position to compare.
        if (!seen.agent || now - seen.madeAt < kSettleAfterMade || seen.exempt || !seen.hasPose || !seen.hasPosition) {
            track.farSince = track.busySince = 0;
            Enter(track, State::Synced, now, seen, "not judged");
            return Action::None;
        }
        const float gap  = Gap(seen);
        const bool outOfReach = !(gap <= kFarM); // NaN counts as far
        const bool busy  = Game::TeleportBusy(seen.teleport);
        track.farSince   = outOfReach ? (track.farSince ? track.farSince : now) : 0;
        track.busySince  = busy ? (track.busySince ? track.busySince : now) : 0;
        const uint64_t farFor  = track.farSince ? now - track.farSince : 0;
        const uint64_t busyFor = track.busySince ? now - track.busySince : 0;

        Action action = Action::None;
        const auto replace = [&](const char *why) {
            if (track.replacedAt && now - track.replacedAt < kReplaceEveryMs) {
                Enter(track, State::Stuck, now, seen, "repairs failed, replace budget spent");
                return;
            }
            Core::Crumb("sync replace", seen.playerId, seen.agent);
            Core::Trace("sync: player %llu's character %llu replaced: %s (gap %.0f m, busy %llu ms)", U(seen.playerId), U(seen.index), why, gap, U(busyFor));
            track.replacedAt = now;
            track.settled = track.teleported = false;
            track.farSince = track.busySince = 0;
            action = Action::Replace;
        };
        const bool repairDue = track.repairAt && now - track.repairAt >= kRepairMs;

        if (!outOfReach && !busy) {
            Enter(track, State::Synced, now, seen, "within reach, controller idle");
            track.settled = track.teleported = false;
            track.repairAt = 0;
        }
        else if (track.state == State::Stuck) {
            // Waits for the replace budget or for the player to come back within reach.
            if (now - track.replacedAt >= kReplaceEveryMs) {
                replace("still out of sync once the budget came back");
            }
        }
        else if (busy) {
            if (!track.settled && busyFor >= kBusyMs) {
                // State 2 waits on the world's area lists, which our server may never empty; 5 and 6
                // wait for a game client our characters do not have.
                const bool ok = seen.teleport.state == 2 ? Game::ForceFinishTeleport(seen.agent) : Game::SettleTeleport(seen.agent) >= 0;
                Core::Crumb("sync unblock", seen.playerId, static_cast<uintptr_t>(seen.teleport.state));
                Enter(track, State::Repairing, now, seen, ok ? "teleport held: unblocked by hand" : "teleport held: unblocking FAILED");
                track.settled  = true;
                track.repairAt = now;
            }
            else if (track.settled && repairDue && busyFor >= 2 * kBusyMs) {
                replace("teleport still held after unblocking");
            }
            else if (track.state == State::Synced) {
                Enter(track, State::Busy, now, seen, "teleport running");
            }
        }
        else { // far, controller idle
            if (!track.teleported && farFor >= kFarMs) {
                // Out of the movement blocks' reach: the game's own teleport to the player's pose.
                const bool ok = Game::RequestTeleport(seen.agent, seen.pose, seen.heading);
                Core::Crumb("sync teleport", seen.playerId, seen.agent);
                Enter(track, State::Repairing, now, seen, ok ? "far: native teleport to the pose" : "far: native teleport REFUSED");
                track.teleported = true;
                track.repairAt   = now;
            }
            else if (track.teleported && repairDue) {
                replace("still far after the native teleport");
            }
            else if (track.state == State::Synced) {
                Enter(track, State::Far, now, seen, "out of reach");
            }
        }

        // One verdict per tick: in sync, or why not and since when.
        const bool ok = track.state == State::Synced || (track.state != State::Stuck && now - track.since < kFarMs);
        Core::Checks::Record("sync.character", ok, outOfReach ? gap : static_cast<float>(busyFor) / 1000.0f, "player %llu %s for %llu ms, gap %.1f m, teleport state %d",
            U(seen.playerId), StateName(track.state), U(now - track.since), gap, seen.teleport.state);
        return action;
    }

    void CharacterSync::Forget(uint64_t playerId) {
        _tracks.erase(playerId);
    }

    void CharacterSync::KeepOnly(const std::vector<uint64_t> &playerIds) {
        for (auto it = _tracks.begin(); it != _tracks.end();) {
            it = std::find(playerIds.begin(), playerIds.end(), it->first) == playerIds.end() ? _tracks.erase(it) : std::next(it);
        }
    }
} // namespace AvatarMP::Features::Player
