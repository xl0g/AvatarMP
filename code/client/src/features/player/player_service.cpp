#include <utils/safe_win32.h>

#include "player_service.h"
#include <cstring>
#include <mafianet/get_time.h>

#include "player.h"
#include "player_native.h"

#include "core/checks.h"
#include "core/crash.h"
#include "core/trace.h"
#include "game/guest_movement.h"
#include "game/mounts.h"
#include "game/native_mount.h"
#include "game/player_clone.h"
#include "game/pvp.h"
#include "game/remote_checks.h"
#include "game/server_world.h"
#include "game/teleport.h"

#include <networking/replication/entity_registry.h>

#include <algorithm>
#include <cmath>
#include <chrono>

namespace AvatarMP::Features::Player {
    namespace {
        unsigned long long U(uint64_t value) {
            return static_cast<unsigned long long>(value);
        }

        void *P(uintptr_t value) {
            return reinterpret_cast<void *>(value);
        }
    } // namespace

    const char *PlayerService::KindName(JobKind kind) {
        switch (kind) {
        case JobKind::Spawn: return "spawn";
        case JobKind::Despawn: return "despawn";
        case JobKind::Look: return "look";
        case JobKind::Free: return "free";
        case JobKind::MountUp: return "mount-up";
        case JobKind::Dismount: return "dismount";
        }
        return "?";
    }

    void PlayerService::Install() {
        // The client half replaces the shared type for the player entity (the server keeps the shared one).
        Framework::Networking::Replication::EntityRegistry::Get().Register<Player>(Shared::Entities::PlayerEntity::kTypeName);
    }

    // --- Main thread ---

    void PlayerService::NotifyStreamedIn(uint64_t playerId, const std::string &nickname, bool isLocal, const Look &look, float health, const Mount &mount, const glm::vec3 &position,
        std::shared_ptr<RemoteMovement> movement) {
        Core::Trace("player: %llu (%s) streamed in at %.1f %.1f %.1f%s, look %s", U(playerId), nickname.c_str(), position.x, position.y, position.z, isLocal ? " (our own avatar: no character)" : "",
            look.known ? "known" : "not known yet");
        if (isLocal) {
            return;
        }
        Event event {EventKind::StreamedIn, playerId, nickname, look, health, mount, {position.x, position.y, position.z}, std::move(movement)};
        // Another player's values, as their client sent them: checked before they reach the game (M5).
        Game::RemoteChecks::SanitizeLook(event.look);
        Game::RemoteChecks::SanitizeMount(event.mount);
        std::lock_guard lock(_inboxMutex);
        _inbox.push_back(std::move(event));
    }

    void PlayerService::NotifyState(uint64_t playerId, const Look &remoteLook, float health, const Mount &remoteMount) {
        Look look   = remoteLook;
        Mount mount = remoteMount;
        Game::RemoteChecks::SanitizeLook(look);
        Game::RemoteChecks::SanitizeMount(mount);
        std::lock_guard lock(_inboxMutex);
        // Only the latest state counts: one waiting for this player is replaced (the inbox does not
        // grow while the game's server does not tick, in menus and loading screens).
        for (auto it = _inbox.rbegin(); it != _inbox.rend(); ++it) {
            if (it->playerId != playerId) {
                continue;
            }
            if (it->kind == EventKind::State || it->kind == EventKind::StreamedIn) {
                it->look   = look;
                it->health = health;
                it->mount  = mount;
                return;
            }
            break;
        }
        Event event {EventKind::State, playerId, {}, look, health, mount};
        _inbox.push_back(std::move(event));
    }

    void PlayerService::NotifyStreamedOut(uint64_t playerId, bool isLocal) {
        Core::Trace("player: %llu streamed out%s", U(playerId), isLocal ? " (our own avatar)" : "");
        if (isLocal) {
            return;
        }
        std::lock_guard lock(_inboxMutex);
        _inbox.push_back({EventKind::StreamedOut, playerId});
    }

    void PlayerService::Reset() {
        Core::Trace("player: reset (session ended): every character leaves");
        std::lock_guard lock(_inboxMutex);
        _inbox.push_back({EventKind::Reset});
    }

    // --- Game's server thread ---

    void PlayerService::Queue(JobKind kind, uint64_t playerId, uint64_t index, uint64_t now) {
        _staged.push_back({kind, playerId, index, now});
        Core::Trace("player: job %s queued for player %llu (character %llu), %zu waiting", KindName(kind), U(playerId), U(index), _jobs.size() + _staged.size());
    }

    bool PlayerService::HasJob(JobKind kind, uint64_t playerId) const {
        const auto match = [&](const Job &job) {
            return job.kind == kind && job.playerId == playerId;
        };
        return std::any_of(_jobs.begin(), _jobs.end(), match) || std::any_of(_staged.begin(), _staged.end(), match);
    }

    void PlayerService::CancelJobs(uint64_t playerId) {
        // A despawn cancels that player's other pending jobs; the despawn itself stays.
        const auto cancelled = [&](const Job &job) {
            const bool cancel = job.playerId == playerId && job.kind != JobKind::Despawn && job.kind != JobKind::Free;
            if (cancel) {
                Core::Trace("player: job %s for player %llu cancelled", KindName(job.kind), U(playerId));
            }
            return cancel;
        };
        _jobs.erase(std::remove_if(_jobs.begin(), _jobs.end(), cancelled), _jobs.end());
        _staged.erase(std::remove_if(_staged.begin(), _staged.end(), cancelled), _staged.end());
    }

    void PlayerService::TakeInbox(uint64_t now) {
        std::vector<Event> events;
        {
            std::lock_guard lock(_inboxMutex);
            events.swap(_inbox);
        }
        const auto goes = [&](uint64_t playerId, Slot &slot) {
            slot.streamed = false;
            CancelJobs(playerId);
            if (slot.agent) {
                if (!HasJob(JobKind::Despawn, playerId)) {
                    Queue(JobKind::Despawn, playerId, slot.index, now);
                }
                return false;
            }
            return true; // no character: the slot simply goes
        };
        for (auto &event : events) {
            switch (event.kind) {
            case EventKind::StreamedIn: {
                auto &slot       = _slots[event.playerId];
                slot.streamed    = true;
                slot.nickname    = event.nickname;
                slot.look        = event.look;
                slot.health      = event.health;
                slot.mount       = event.mount;
                slot.requestedAt = now;
                slot.movement    = event.movement;
                std::copy(std::begin(event.position), std::end(event.position), std::begin(slot.position));
                // With a character still there (its despawn pending), the despawn queues the new one.
                if (!slot.agent && !HasJob(JobKind::Spawn, event.playerId)) {
                    Queue(JobKind::Spawn, event.playerId, 0, now);
                }
                break;
            }
            case EventKind::State:
                if (const auto it = _slots.find(event.playerId); it != _slots.end()) {
                    it->second.look   = event.look;
                    it->second.health = event.health;
                    it->second.mount  = event.mount;
                }
                break;
            case EventKind::StreamedOut:
                if (const auto it = _slots.find(event.playerId); it != _slots.end() && goes(event.playerId, it->second)) {
                    _slots.erase(it);
                }
                break;
            case EventKind::Reset:
                for (auto it = _slots.begin(); it != _slots.end();) {
                    it = goes(it->first, it->second) ? _slots.erase(it) : std::next(it);
                }
                break;
            }
        }
    }

    void PlayerService::DropNativeContext(const char *why) {
        // The characters belong to a game session that is gone: forgotten without a native call
        // (their objects may not exist any more), and made again for the players still streamed.
        size_t dropped = 0;
        for (auto &[playerId, slot] : _slots) {
            if (!slot.agent) {
                continue;
            }
            ++dropped;
            Game::ForgetCharacter(playerId, slot.index, slot.agent, false);
            slot.agent  = 0;
            slot.client = 0;
            slot.index  = 0;
        }
        Core::Trace("player: native context changed (%s): %zu characters, %zu leaving and %zu kept clients forgotten without native calls", why, dropped, _leaving.size(), _kept.size());
        _leaving.clear();
        _kept.clear();
        _forgetAgain.clear();
        _mounts.Reset();
        const auto native = [](const Job &job) {
            return job.kind == JobKind::Free || job.kind == JobKind::Look || job.kind == JobKind::MountUp || job.kind == JobKind::Dismount;
        };
        _jobs.erase(std::remove_if(_jobs.begin(), _jobs.end(), native), _jobs.end());
        _staged.erase(std::remove_if(_staged.begin(), _staged.end(), native), _staged.end());
        const uint64_t now = GetTickCount64();
        for (auto it = _slots.begin(); it != _slots.end();) {
            if (!it->second.streamed) {
                it = _slots.erase(it);
                continue;
            }
            if (!HasJob(JobKind::Spawn, it->first)) {
                Queue(JobKind::Spawn, it->first, 0, now);
            }
            ++it;
        }
        _realClient = 0;
    }

    void PlayerService::PlanLooksAndDeaths(uint64_t now) {
        // Each character's sync, judged and repaired by CharacterSync (character_sync.h): a native
        // teleport to its player's pose, a teleport controller unblocked by hand, and only as the
        // last resort a new character (two-player tests, 2026-11-24: stranded characters stood idle
        // while their replica slid along). Poses are the native ones (PoseOfPlayer).
        std::vector<uint64_t> present;
        present.reserve(_slots.size());
        for (auto &[playerId, slot] : _slots) {
            present.push_back(playerId);
            if (!slot.agent || !slot.streamed || HasJob(JobKind::Despawn, playerId)) {
                continue;
            }
            // Given again every tick: a reloaded game module starts without it, and its replica was
            // then drawn as nobody's (hidden, no pose, no PvP).
            Game::SetCharacterPlayer(slot.index, playerId);
            CharacterSync::Observation seen;
            seen.playerId = playerId;
            seen.index    = slot.index;
            seen.agent    = slot.agent;
            seen.madeAt   = slot.madeAt;
            seen.exempt   = Game::IsDeadHere(playerId) || Game::RemoteMounted(playerId);
            Game::RemotePlayerPose pose;
            if ((seen.hasPose = Game::PoseOfPlayer(playerId, pose))) {
                std::copy(std::begin(pose.position), std::end(pose.position), std::begin(seen.pose));
                seen.heading = pose.heading;
            }
            seen.hasPosition = Game::ReadEntityPosition(slot.agent, seen.position);
            seen.teleport    = Game::ReadTeleport(slot.agent);
            if (_sync.Observe(seen, now) == CharacterSync::Action::Replace) {
                CancelJobs(playerId);
                Queue(JobKind::Despawn, playerId, slot.index, now);
            }
        }
        _sync.KeepOnly(present);
        for (auto &[playerId, slot] : _slots) {
            if (!slot.agent || !slot.streamed || HasJob(JobKind::Despawn, playerId)) {
                continue;
            }
            // Died here, once its player lives again (or 8 s on, alive for its player): a dead
            // character's body does not come back on the client, so it leaves and a new one comes.
            if (Game::HasDied(slot.agent)) {
                if (!slot.diedAt) {
                    slot.diedAt = now;
                }
                if (slot.health <= 0.0f && slot.health > -0.5f) {
                    slot.playerDied = true;
                }
                if (slot.health > 0.0f && (slot.playerDied || now - slot.diedAt > 8000)) {
                    Core::Trace("player: %llu lives again: character %llu replaced (native leave, then a new one)", U(playerId), U(slot.index));
                    CancelJobs(playerId);
                    Queue(JobKind::Despawn, playerId, slot.index, now);
                }
                continue;
            }
            // Its player's look: given before it entered the world; a later change once it has held
            // for 1.5 s (a player in the editor sends many), 3 s after it was made, at most every 2 s.
            if (now - slot.madeAt < 3000 || now - slot.lookAt < 2000 || HasJob(JobKind::Look, playerId)) {
                continue;
            }
            if (slot.look.known && !(slot.look == slot.pending)) {
                slot.pending      = slot.look;
                slot.pendingSince = now;
            }
            if (slot.look.known && !(slot.look == slot.given) && now - slot.pendingSince >= 1500) {
                Queue(JobKind::Look, playerId, slot.index, now);
            }
        }
    }

    void PlayerService::PlanMounts(uint64_t now) {
        for (auto &[playerId, slot] : _slots) {
            if (!slot.agent || !slot.streamed || HasJob(JobKind::Despawn, playerId) || now - slot.madeAt < 1000) {
                continue;
            }
            switch (_mounts.Plan(playerId, slot.agent, slot.mount)) {
            case MountAdapter::Need::MountUp:
                // Not on a dead character (it is replaced first), nor before a pending dismount ends.
                if (!Game::HasDied(slot.agent) && !HasJob(JobKind::MountUp, playerId) && !HasJob(JobKind::Dismount, playerId)) {
                    Queue(JobKind::MountUp, playerId, slot.index, now);
                }
                break;
            case MountAdapter::Need::Dismount:
                if (!HasJob(JobKind::Dismount, playerId)) {
                    Queue(JobKind::Dismount, playerId, slot.index, now);
                }
                break;
            case MountAdapter::Need::Nothing: break;
            }
        }
    }

    void PlayerService::WatchLeaving(uintptr_t worldOwner, uint64_t now) {
        for (auto it = _leaving.begin(); it != _leaving.end();) {
            if (it->freeQueued) {
                ++it;
                continue;
            }
            const uint64_t elapsed = now - it->closedAt;
            const int found        = Native::FindAgentGuid(worldOwner, it->index);
            if (found != it->lastFound) {
                it->lastFound = found;
                Core::Trace("player: T6: character %llu's GUID in the agent map: %d, %llu ms after its close, %d packets waiting", U(it->index), found, U(elapsed), Native::PacketsWaiting(it->client));
            }
            // Gone from the map (or the map unreadable, then 2 s as a plain wait), and as many ticks
            // as the game's own 13 -> 17: the client may be freed.
            if (elapsed >= kFreeAfterMs && (found == -1 || (found == -2 && elapsed >= 2 * kFreeAfterMs))) {
                it->freeQueued = true;
                Queue(JobKind::Free, it->playerId, it->index, now);
                ++it;
                continue;
            }
            if (elapsed >= kFreeCapMs) {
                Core::Trace("player: character %llu still in the agent map %llu ms after its close: its client kept for good (R2)", U(it->index), U(elapsed));
                _kept.push_back(it->client);
                it = _leaving.erase(it);
                continue;
            }
            ++it;
        }
    }

    bool PlayerService::RunSpawn(uintptr_t worldOwner, const Job &job, uint64_t now, bool &used) {
        const auto it = _slots.find(job.playerId);
        if (it == _slots.end() || !it->second.streamed || it->second.agent) {
            Core::Trace("player: spawn for %llu dropped: %s", U(job.playerId), it == _slots.end() || !it->second.streamed ? "no longer streamed" : "it has a character");
            return true;
        }
        Slot &slot = it->second;
        if (_broken) {
            Core::Trace("player: spawn for %llu refused: an earlier spawn went wrong", U(job.playerId));
            return true;
        }
        // Its look is waited for (it is dressed before entering the world), up to kLookWaitMs.
        if (!slot.look.known && now - slot.requestedAt < kLookWaitMs) {
            return false;
        }
        if (now - _lastSpawnTry < kSpawnRetryMs) {
            return false;
        }
        _lastSpawnTry = now;
        Game::RemotePlayerPose pose;
        if (!Game::PoseOfPlayer(job.playerId, pose)) {
            std::copy(std::begin(slot.position), std::end(slot.position), std::begin(pose.position));
        }
        const uint64_t index = _nextIndex;
        Core::Crumb("job spawn", job.playerId, index);
        Game::MadeCharacter made;
        const auto result = Game::MakeCharacter(worldOwner, index, pose.position, pose.heading, &slot.look, made);
        if (result == Game::MakeResult::NotReady) {
            return false;
        }
        used = true;
        ++_nextIndex;
        if (result == Game::MakeResult::Broken) {
            _broken = true;
            Core::Trace("player: spawn of character %llu for %llu FAILED: no more spawns this session", U(index), U(job.playerId));
            return true;
        }
        slot.index        = index;
        slot.agent        = made.agent;
        slot.client       = made.client;
        slot.realClient   = made.realClient;
        slot.ownLogin     = made.ownLogin;
        slot.shared       = made.shared;
        slot.madeAt       = now;
        slot.given        = slot.look.known ? slot.look : Look {};
        slot.lookAt       = 0;
        slot.pending      = {};
        slot.pendingSince = 0;
        slot.checkAt      = slot.look.known ? now + 5000 : 0; // the worn check once its replica is up
        slot.diedAt       = 0;
        slot.playerDied   = false;
        slot.leaveWaitSince = 0;
        _realClient       = made.realClient;
        Game::SetCharacterPlayer(index, job.playerId);
        Core::Crumb("job spawned", job.playerId, made.agent);
        Core::Trace("player: %llu (%s) shown by character %llu: agent %p, client %p, %s, at %.1f %.1f %.1f", U(job.playerId), slot.nickname.c_str(), U(index), P(made.agent), P(made.client),
            made.shared ? "SHARED character data" : "its own character data", pose.position[0], pose.position[1], pose.position[2]);
        return true;
    }

    bool PlayerService::RunDespawn(uintptr_t worldOwner, const Job &job, uint64_t now, bool &used) {
        (void)worldOwner;
        const auto it = _slots.find(job.playerId);
        if (it == _slots.end()) {
            return true;
        }
        Slot &slot = it->second;
        if (!slot.agent) {
            if (!slot.streamed) {
                _slots.erase(it);
            }
            return true;
        }
        // Step b first (read only, but for parking the persistence): the game itself waits while
        // the agent is alive with pending profile operations.
        std::string gateTrace = "leave path not resolved";
        const Native::Gate gate = Native::Resolve() ? Native::CheckLeave(slot.client, gateTrace) : Native::Gate::Impossible;
        if (gate == Native::Gate::Wait) {
            if (!slot.leaveWaitSince) {
                slot.leaveWaitSince = now;
                Core::Trace("player: despawn of character %llu waits (pending profile operations): %s", U(slot.index), gateTrace.c_str());
            }
            if (now - slot.leaveWaitSince < kLeaveWaitCapMs) {
                return false;
            }
            Core::Trace("player: despawn of character %llu waited %llu ms: closed anyway", U(slot.index), U(now - slot.leaveWaitSince));
        }
        used = true;
        const uint64_t index = slot.index;
        Core::Crumb("job despawn", job.playerId, slot.agent);
        // a. Its mount first (off it, slot released, despawned), then everything that names the
        // character or its replica, on both sides, before the agent goes.
        Core::Trace("player: despawn of %llu, character %llu: a. mount: %s", U(job.playerId), U(index), _mounts.Release(job.playerId, slot.agent, true).c_str());
        Core::Trace("player: despawn of %llu, character %llu: a. forgotten: %s", U(job.playerId), U(index), Game::ForgetCharacter(job.playerId, index, slot.agent, true).c_str());
        _forgetAgain.push_back({job.playerId, index, slot.agent});
        Core::Trace("player: despawn of character %llu: b. %s", U(index), gateTrace.c_str());
        Leaving leaving;
        leaving.playerId = job.playerId;
        leaving.index    = index;
        leaving.client   = slot.client;
        leaving.ownLogin = slot.ownLogin;
        leaving.shared   = slot.shared;
        leaving.closedAt = now;
        if (gate == Native::Gate::Ready || gate == Native::Gate::Wait) {
            // c. The game's own close: the world removes the agent, observers get its destroy event.
            std::string closeTrace;
            Core::Crumb("job despawn close", index, slot.client);
            const bool closed = Native::Close(slot.client, closeTrace);
            Core::Trace("player: despawn of character %llu: c. %s", U(index), closeTrace.c_str());
            if (closed) {
                _leaving.push_back(leaving);
            }
            else {
                Core::Trace("player: despawn of character %llu: its client kept for good (R2): the close did not complete", U(index));
                _kept.push_back(slot.client);
            }
        }
        else if (gate == Native::Gate::NoAgent) {
            Core::Trace("player: despawn of character %llu: c. no agent to remove, only its client to free", U(index));
            _leaving.push_back(leaving);
        }
        else {
            Core::Trace("player: despawn of character %llu: c. NOT closed (cannot be): forgotten, its client kept (R2)", U(index));
            _kept.push_back(slot.client);
        }
        slot.agent  = 0;
        slot.client = 0;
        slot.index  = 0;
        if (!slot.streamed) {
            _slots.erase(it);
        }
        else {
            // Replaced (died) or streamed in again meanwhile: a new character, never the old index.
            Queue(JobKind::Spawn, job.playerId, 0, now);
        }
        return true;
    }

    bool PlayerService::RunLook(const Job &job, uint64_t now, bool &used) {
        const auto it = _slots.find(job.playerId);
        if (it == _slots.end() || !it->second.agent || !it->second.look.known || it->second.look == it->second.given) {
            return true;
        }
        Slot &slot = it->second;
        used       = true;
        const Look previous = slot.given;
        Look given;
        Core::Crumb("job look", job.playerId, slot.agent);
        Game::ChangeLook(slot.index, job.playerId, slot.agent, !slot.shared, previous, slot.look, given);
        slot.given   = given;
        slot.lookAt  = now;
        slot.checkAt = now + 3000;
        return true;
    }

    bool PlayerService::RunFree(uintptr_t worldOwner, const Job &job, uint64_t now, bool &used) {
        const auto it = std::find_if(_leaving.begin(), _leaving.end(), [&](const Leaving &leaving) {
            return leaving.index == job.index;
        });
        if (it == _leaving.end()) {
            return true;
        }
        used = true;
        std::string trace;
        Native::FreeResult result = Native::FreeResult::Kept;
        if (_freeUnsafe) {
            trace = "a free crashed earlier: kept (R2)";
        }
        else {
            // f. Off the drain list first (it is erased below, before the next drain).
            Core::Crumb("job free", it->index, it->client);
            result = Native::Free(worldOwner, it->client, it->ownLogin, trace);
        }
        Core::Trace("player: free of character %llu's client %p (%llu ms after its close, %s): %s", U(it->index), P(it->client), U(now - it->closedAt), it->shared ? "shared data" : "own data", trace.c_str());
        if (result == Native::FreeResult::Kept) {
            _kept.push_back(it->client);
        }
        else if (result == Native::FreeResult::Crashed) {
            _freeUnsafe = true;
            Core::Trace("player: the free CRASHED: every later leave keeps its client (R2)");
        }
        _leaving.erase(it);
        return true;
    }

    bool PlayerService::RunMount(const Job &job, uint64_t now, bool &used) {
        const auto it = _slots.find(job.playerId);
        if (it == _slots.end() || !it->second.agent) {
            return true; // its character went (its mount with it)
        }
        Slot &slot = it->second;
        Core::Crumb(job.kind == JobKind::MountUp ? "job mount-up" : "job dismount", job.playerId, slot.agent);
        if (job.kind == JobKind::MountUp) {
            return _mounts.RunMountUp(job.playerId, slot.agent, slot.mount, now, used);
        }
        return _mounts.RunDismount(job.playerId, slot.agent, now, used);
    }

    void PlayerService::RunJobs(uintptr_t worldOwner, uint64_t now) {
        // Jobs queued while running go to the next tick (and a deque cannot grow under its iterators).
        _jobs.insert(_jobs.end(), _staged.begin(), _staged.end());
        _staged.clear();
        int heavyLeft = kHeavyJobsPerTick;
        // Players with an earlier job still waiting: their later jobs wait too (one player's jobs
        // run in order).
        std::vector<uint64_t> blocked;
        const auto keyOf = [](const Job &job) {
            return job.kind == JobKind::Free ? (job.index | (1ULL << 63)) : job.playerId;
        };
        for (auto it = _jobs.begin(); it != _jobs.end();) {
            const uint64_t key = keyOf(*it);
            if (std::find(blocked.begin(), blocked.end(), key) != blocked.end()) {
                ++it;
                continue;
            }
            if (heavyLeft <= 0) {
                ++_deferredSinceSummary;
                if (!it->deferredTraced) {
                    it->deferredTraced = true;
                    Core::Trace("player: budget: job %s for player %llu (character %llu) deferred to a later tick, %zu queued", KindName(it->kind), U(it->playerId), U(it->index), _jobs.size());
                }
                blocked.push_back(key);
                ++it;
                continue;
            }
            const Job job    = *it;
            bool used        = false;
            const auto start = std::chrono::steady_clock::now();
            bool done        = true;
            switch (job.kind) {
            case JobKind::Spawn: done = RunSpawn(worldOwner, job, now, used); break;
            case JobKind::Despawn: done = RunDespawn(worldOwner, job, now, used); break;
            case JobKind::Look: done = RunLook(job, now, used); break;
            case JobKind::Free: done = RunFree(worldOwner, job, now, used); break;
            case JobKind::MountUp:
            case JobKind::Dismount: done = RunMount(job, now, used); break;
            }
            if (used) {
                --heavyLeft;
                const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
                Core::Trace("player: job %s for player %llu ran in %.2f ms (%llu ms after queued)%s", KindName(job.kind), U(job.playerId), ms, U(now - job.queuedAt), done ? "" : ", kept for a later tick");
            }
            if (done) {
                it = _jobs.erase(it);
            }
            else {
                blocked.push_back(key);
                ++it;
            }
        }
    }

    void PlayerService::FeedMovement(uint64_t now) {
        const MafiaNet::Time netNow = MafiaNet::GetTime();
        std::vector<Game::MovementFeed> feeds;
        feeds.reserve(_slots.size());
        size_t held = 0, resets = 0;
        for (const auto &[playerId, slot] : _slots) {
            RemoteMovement::Feed sampled;
            if (!slot.agent || !slot.movement || !slot.movement->Sample(netNow, sampled) || sampled.sample.size > sizeof(Game::MovementFeed::packed)) {
                continue;
            }
            Game::MovementFeed &feed = feeds.emplace_back();
            feed.playerId    = playerId;
            feed.kind        = sampled.sample.kind;
            feed.size        = sampled.sample.size;
            feed.reset       = sampled.reset ? 1 : 0;
            feed.held        = sampled.held ? 1 : 0;
            feed.latestKind  = sampled.latestKind;
            feed.latestAgeMs = static_cast<uint32_t>(std::min<uint64_t>(sampled.latestAgeMs, UINT32_MAX));
            feed.heading     = sampled.sample.yaw;
            feed.velocity[0] = sampled.sample.velocity.x;
            feed.velocity[1] = sampled.sample.velocity.y;
            feed.velocity[2] = sampled.sample.velocity.z;
            std::memcpy(feed.packed, sampled.sample.packed.data(), sampled.sample.size);
            held += feed.held;
            resets += feed.reset;
        }
        Game::SetMovementFeeds(feeds.data(), feeds.size());
        if (!feeds.empty() && now - _feedTraceAt >= 5000) {
            _feedTraceAt = now;
            Core::Trace("player: movement feed: %zu characters fed this tick (%zu held past their newest sample, %zu warps)", feeds.size(), held, resets);
        }
    }

    void PlayerService::Update(uintptr_t worldOwner) {
        const uint64_t now = GetTickCount64();
        Native::Resolve();
        // Characters made under another game client than ours now belong to a session that is gone.
        const uintptr_t real = Game::RealGameClient(worldOwner);
        if (_realClient && real && real != _realClient) {
            DropNativeContext("our game client changed");
        }
        // Before any job: a new character for the same player is made from the next RunJobs on.
        for (const auto &forgotten : _forgetAgain) {
            Game::ForgetCharacter(forgotten.playerId, forgotten.index, forgotten.agent, false);
        }
        _forgetAgain.clear();
        TakeInbox(now);
        // Our fake clients' packets: the world queues each client's view every tick, and only the
        // real client is flushed (docs/re/fake_client_v2.md 1): drained here, until freed.
        for (const auto &[playerId, slot] : _slots) {
            if (slot.client) {
                Native::Drain(slot.client);
            }
        }
        for (const auto &leaving : _leaving) {
            Native::Drain(leaving.client);
        }
        for (const auto client : _kept) {
            Native::Drain(client);
        }
        if (now - _lastPacketsAt >= 10000) {
            _lastPacketsAt = now;
            for (const auto &[playerId, slot] : _slots) {
                if (slot.client) {
                    Core::Trace("player: character %llu: %d packets waiting on its client", U(slot.index), Native::PacketsWaiting(slot.client));
                }
            }
        }
        PlanLooksAndDeaths(now);
        PlanMounts(now);
        WatchLeaving(worldOwner, now);
        RunJobs(worldOwner, now);
        // This tick's movement samples, before the drives (riding, then on foot) read them.
        FeedMovement(now);
        // The seated characters' riding blocks (light, every tick), before the on-foot drive skips them.
        _mounts.Update(now);
        // 3 s after a look change: what it wears here and on our client's replica (the worn check).
        std::vector<Game::NativeCharacter> characters;
        for (auto &[playerId, slot] : _slots) {
            if (!slot.agent) {
                continue;
            }
            if (slot.checkAt && now >= slot.checkAt) {
                slot.checkAt = 0;
                Game::CheckWorn(slot.index, playerId, slot.agent, slot.look);
            }
            characters.push_back({playerId, slot.index, slot.agent, _mounts.DrivesMovement(playerId)});
        }
        Game::ProcessNativePlayers(worldOwner, characters);
        // Observer-side checks, every second: each character's replica exists, is drawn, and stands
        // where the character is (on foot; riders are checked by the mount measures).
        if (now - _checkedAt >= 1000) {
            _checkedAt = now;
            for (const auto &character : characters) {
                const auto slot = _slots.find(character.playerId);
                if (slot == _slots.end() || now - slot->second.madeAt < 3000) {
                    continue;
                }
                uint64_t age            = 0;
                const uintptr_t replica = Game::ReplicaOfPlayer(character.playerId, &age);
                const bool drawn        = replica && age < 1000;
                Core::Checks::Record("replica.shown", drawn, replica ? static_cast<float>(age) : 1e9f, "player %llu's character made %llu ms ago: %s", U(character.playerId), U(now - slot->second.madeAt),
                    replica ? "replica not drawn lately" : "no replica ever drawn");
                if (!drawn || character.mountDriven) {
                    continue;
                }
                float at[3] {}, replicaAt[3] {};
                if (Game::NativeMount::ReadPosition(character.agent, at) && Game::NativeMount::ReadPosition(replica, replicaAt)) {
                    const float dx = at[0] - replicaAt[0], dy = at[1] - replicaAt[1], dz = at[2] - replicaAt[2];
                    const float gap = std::sqrt(dx * dx + dy * dy + dz * dz);
                    Core::Checks::Record("replica.place", gap < 2.0f, gap, "player %llu's replica %.2f m from its character (%.1f %.1f %.1f / %.1f %.1f %.1f), moved by %s, teleport state %d", U(character.playerId), gap,
                        replicaAt[0], replicaAt[1], replicaAt[2], at[0], at[1], at[2], Game::IsNativelyMoved(character.playerId) ? "its movement blocks" : "teleports", Game::TeleportState(character.agent));
                }
                // The on-foot block itself reaches the replica (relayed only as forwarded copies,
                // docs/re/native/replication.md 6.4): left at zero, the replica slid in idle.
                float block[3] {}, replicaBlock[3] {};
                if (Game::IsNativelyMoved(character.playerId) && Game::ReadOnFootBlockPosition(character.agent, block) && Game::ReadOnFootBlockPosition(replica, replicaBlock)) {
                    const float dx = block[0] - replicaBlock[0], dy = block[1] - replicaBlock[1], dz = block[2] - replicaBlock[2];
                    const float gap = std::sqrt(dx * dx + dy * dy + dz * dz);
                    Core::Checks::Record("replica.walk", gap < 2.0f, gap, "player %llu's replica on-foot block %.2f m from its character's (%.1f %.1f %.1f / %.1f %.1f %.1f)", U(character.playerId), gap,
                        replicaBlock[0], replicaBlock[1], replicaBlock[2], block[0], block[1], block[2]);
                }
            }
        }
        if (now - _lastSummaryAt >= 5000 && (!_jobs.empty() || !_staged.empty() || _deferredSinceSummary || !_leaving.empty())) {
            _lastSummaryAt = now;
            Core::Trace("player: %zu characters, %zu leaving, %zu clients kept, %zu jobs queued, %zu budget deferrals in the last 5 s", characters.size(), _leaving.size(), _kept.size(), _jobs.size() + _staged.size(),
                _deferredSinceSummary);
            _deferredSinceSummary = 0;
        }
    }
} // namespace AvatarMP::Features::Player
