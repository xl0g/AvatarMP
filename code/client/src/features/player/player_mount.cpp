#include <utils/safe_win32.h>

#include "player_mount.h"

#include "core/trace.h"
#include "game/guest_movement.h"
#include "game/mounts.h"
#include "game/native_mount.h"
#include "game/player_clone.h"
#include "game/server_world.h"
#include "game/toggles.h"

#include <cmath>
#include <cstring>

namespace AvatarMP::Features::Player {
    namespace {
        namespace NM = Game::NativeMount;

        // A mount waits this long for its GUID (linked with GUID 0, an ikran flew off: riding.md),
        // then at least kSettleMs after it was spawned before the mount-up.
        constexpr uint64_t kGuidWaitMs   = 10000;
        constexpr uint64_t kSettleMs     = 500;
        // The game seats the character within this after the request, or the mount-up failed.
        constexpr uint64_t kSeatWaitMs   = 3000;
        // After the dismount request, the mount stays this long (the dismount plays) before it goes.
        constexpr uint64_t kDismountMs   = 1500;
        constexpr uint64_t kCheckEveryMs = 2000;

        unsigned long long U(uint64_t value) {
            return static_cast<unsigned long long>(value);
        }

        void *P(uintptr_t value) {
            return reinterpret_cast<void *>(value);
        }

        const char *TypeName(int type) {
            return type == 0 ? "ikran" : "direhorse";
        }

        float Distance(const float *a, const float *b) {
            const float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
            return std::sqrt(dx * dx + dy * dy + dz * dz);
        }
    } // namespace

    const char *MountAdapter::StateName(State state) {
        switch (state) {
        case State::Spawned: return "spawned";
        case State::Mounting: return "mounting";
        case State::Riding: return "riding";
        case State::Dismounting: return "dismounting";
        }
        return "?";
    }

    bool MountAdapter::Wants(const Mount &wanted) {
        return wanted.mounted && wanted.type <= 1 && !Game::Toggle(Game::ToggleId::FallbackPuppetMounts).load() && NM::Resolve();
    }

    void MountAdapter::Fail(uint64_t playerId, const char *why) {
        Core::Trace("ride: %llu: native mount-up FAILED (%s): not tried again until they get off", U(playerId), why);
        _failed.insert(playerId);
    }

    MountAdapter::Need MountAdapter::Plan(uint64_t playerId, uintptr_t agent, const Mount &wanted) {
        if (!wanted.mounted) {
            _failed.erase(playerId);
        }
        const bool wants = Wants(wanted) && !_failed.count(playerId);
        const auto it    = _riders.find(playerId);
        if (it == _riders.end()) {
            return wants ? Need::MountUp : Need::Nothing;
        }
        const Rider &rider = it->second;
        if (rider.state == State::Dismounting || !wants || rider.type != wanted.type || rider.agent != agent) {
            return Need::Dismount;
        }
        return Need::Nothing;
    }

    bool MountAdapter::RunMountUp(uint64_t playerId, uintptr_t agent, const Mount &wanted, uint64_t now, bool &used) {
        if (!Wants(wanted) || _failed.count(playerId)) {
            return true; // no longer wanted: a dismount job follows if needed
        }
        auto it = _riders.find(playerId);
        if (it == _riders.end()) {
            // 1. The mount: an NPC of a mount config (cfg+0x7A8 = type, which gives it the ridden
            // context and makes it ownable), where the character is. (The player's mount position is
            // in the sender's coordinates: a replay's was 8 km away, and its replica reached observers
            // 8 s late, the rider unattached until then; test session 2026-11-21.)
            const int type = wanted.type;
            float position[3] {};
            if (!NM::ReadPosition(agent, position)) {
                std::memcpy(position, wanted.position, sizeof(position));
            }
            used                  = true;
            uintptr_t record      = 0;
            const uintptr_t mount = Game::SpawnNpcAt(NM::ConfigFor(type), position, wanted.euler[0], &record);
            if (!mount) {
                Core::Trace("ride: %llu mounts a %s: its mount (%s) could not be spawned", U(playerId), TypeName(type), NM::ConfigFor(type));
                Fail(playerId, "no mount spawned");
                return true;
            }
            Rider rider;
            rider.type   = type;
            rider.agent  = agent;
            rider.mount  = mount;
            rider.record = record;
            rider.since  = now;
            Game::ReadNpcGroup(record, rider.group);
            _riders[playerId] = rider;
            Core::Trace("ride: %llu mounts a %s: mount NPC %p (record %p, %s) spawned at %.1f %.1f %.1f for character %p", U(playerId), TypeName(type), P(mount), P(record), NM::ConfigFor(type), position[0],
                position[1], position[2], P(agent));
            return false;
        }
        Rider &rider = it->second;
        if (rider.state != State::Spawned) {
            return true;
        }
        // 2. Its GUID known (and a moment to settle), it becomes the character's own mount, then the
        // guest's mount-up request.
        const bool hasGuid = NM::ReadGuid(rider.mount, rider.guid) && (rider.guid[0] || rider.guid[1]);
        if (!hasGuid || now - rider.since < kSettleMs) {
            if (now - rider.since > kGuidWaitMs) {
                Core::Trace("ride: %llu: mount %p never got a GUID: despawned", U(playerId), P(rider.mount));
                Game::DespawnNpcGroup(rider.group);
                _riders.erase(it);
                Fail(playerId, "no GUID");
            }
            return false;
        }
        used               = true;
        const int ownType  = NM::OwnType(rider.mount);
        if (ownType != rider.type) {
            Core::Trace("ride: %llu: mount %p's own mount type is %d, not %d (%s is not a %s mount config): despawned", U(playerId), P(rider.mount), ownType, rider.type, NM::ConfigFor(rider.type), TypeName(rider.type));
            Game::DespawnNpcGroup(rider.group);
            _riders.erase(it);
            NM::ConfigRefused(rider.type);
            Fail(playerId, "not a mount");
            return true;
        }
        // The request mounts slot 0 (ikran) first: empty for a direhorse.
        const char *slot0 = "empty";
        if (rider.type == 1 && NM::SlotAgent(agent, 0)) {
            slot0 = NM::ReleaseName(NM::ReleaseSlot(agent, 0));
        }
        const uintptr_t gameRecord = NM::RecordOf(rider.mount);
        const uintptr_t record     = gameRecord ? gameRecord : rider.record;
        const bool assigned        = NM::Assign(agent, record);
        const bool inSlot          = NM::SlotAgent(agent, rider.type) == rider.mount;
        const bool slot0Free       = rider.type == 0 || !NM::SlotAgent(agent, 0);
        const bool viaRequest      = assigned && inSlot && slot0Free;
        // The guest's own request (MountUp(&6) on its slot); MountUp(&6) on the mount itself when the
        // request could not pick it.
        const bool asked = viaRequest ? NM::RequestMountUp(agent) : NM::MountUpDirect(agent, rider.mount, 6);
        Core::Trace("ride: %llu: mount %p has GUID %016llX %016llX, own type %d; slot 0 %s; assigned %s (game's record %p, ours %p), in slot %d: %s; %s: %s", U(playerId), P(rider.mount), U(rider.guid[0]),
            U(rider.guid[1]), ownType, slot0, assigned ? "yes" : "CRASHED (caught)", P(gameRecord), P(rider.record), rider.type, inSlot ? "yes" : "NO", viaRequest ? "mount-up request" : "MountUp(&6) directly",
            asked ? "sent" : "CRASHED (caught)");
        if (!asked) {
            Game::DespawnNpcGroup(rider.group);
            _riders.erase(it);
            Fail(playerId, "the mount-up crashed");
            return true;
        }
        rider.state  = State::Mounting;
        rider.since  = now;
        rider.drives = true;
        Game::SetNativeMountShown(playerId, rider.guid, rider.type, true);
        return true;
    }

    void MountAdapter::CheckSeated(uint64_t playerId, Rider &rider, uint64_t now) {
        const int mountedType = NM::MountedType(rider.agent);
        if (mountedType == rider.type) {
            rider.state   = State::Riding;
            rider.checkAt = now + kCheckEveryMs;
            const bool handed = rider.type == 0 || (NM::ControllerHandle(rider.mount) && NM::ControllerHandle(rider.mount) == NM::ControllerHandle(rider.agent));
            const uintptr_t ctx = NM::ContextRva(rider.agent);
            Core::Trace("ride: %llu seated on its %s %llu ms after the request: IsMounted 1, type %d, context +0x%llx (%s), mount's controller %s", U(playerId), TypeName(rider.type), U(now - rider.since),
                mountedType, U(ctx), ctx == NM::kServerRidingContextRva ? "riding" : (rider.type == 0 ? "expected flying" : "NOT the riding one"),
                rider.type == 0 ? "kept (ikran)" : (handed ? "handed to the character" : "NOT handed over"));
            Game::SetNativeRider(playerId, rider.type, true);
            rider.since = now;
            return;
        }
        if (now - rider.since > kSeatWaitMs) {
            Core::Trace("ride: %llu NOT seated %llu ms after the request: IsMounted %d (type %d), slots %p / %p, context +0x%llx", U(playerId), U(now - rider.since), NM::IsMounted(rider.agent) ? 1 : 0,
                mountedType, P(NM::SlotAgent(rider.agent, 0)), P(NM::SlotAgent(rider.agent, 1)), U(NM::ContextRva(rider.agent)));
            rider.drives = false;
            Fail(playerId, "not seated");
        }
    }

    void MountAdapter::Drive(uint64_t playerId, Rider &rider, uint64_t now) {
        if (!NM::IsMounted(rider.agent)) {
            // Their on-foot block (unreliable, sequenced) can reach us before their dismount (reliable):
            // the game then gets them off itself, which is their own dismount, not a failure.
            Game::MovementKind latest = Game::MovementKind::None;
            uint64_t age              = 0;
            Game::LatestRemoteMovement(playerId, &latest, &age);
            const bool onFoot = latest == Game::MovementKind::OnFoot;
            Core::Trace("ride: %llu's character is no longer mounted (%s), context +0x%llx", U(playerId), onFoot ? "their on-foot block came before their dismount" : "the game dismounted it",
                U(NM::ContextRva(rider.agent)));
            rider.drives = false;
            Game::SetNativeRider(playerId, rider.type, false);
            if (!onFoot) {
                Fail(playerId, "dismounted by the game");
            }
            return;
        }
        Game::RemotePlayerPose pose;
        const bool shown = Game::PoseOfPlayer(playerId, pose);
        Game::MountedDrive drive;
        const auto kind = rider.type == 0 ? Game::MovementKind::Flying : Game::MovementKind::Riding;
        switch (Game::DriveMounted(rider.agent, playerId, kind, shown ? pose.position : nullptr, &drive)) {
        case Game::DriveResult::Driven:
            ++rider.driven;
            std::memcpy(rider.riderBlock, drive.riderBlock, sizeof(rider.riderBlock));
            std::memcpy(rider.mountBlock, drive.mountBlock, sizeof(rider.mountBlock));
            rider.teleportState = drive.teleportState;
            break;
        case Game::DriveResult::Stale: ++rider.stale; break;
        case Game::DriveResult::Rebasing: ++rider.rebasing; break;
        case Game::DriveResult::Failed: ++rider.failed; break;
        case Game::DriveResult::Held: ++rider.held; break;
        }
        if (now < rider.checkAt) {
            return;
        }
        // Every 2 s: where the game has rider and mount against where the block puts them.
        rider.checkAt = now + kCheckEveryMs;
        float riderAt[3] {}, mountAt[3] {};
        NM::ReadPosition(rider.agent, riderAt);
        NM::ReadPosition(rider.mount, mountAt);
        Game::MovementKind latest = Game::MovementKind::None;
        uint64_t age              = 0;
        Game::LatestRemoteMovement(playerId, &latest, &age);
        Core::Trace("ride: %llu riding its %s: character at %.1f %.1f %.1f (%.2f m from the block's rider), mount %p at %.1f %.1f %.1f (%.2f m from the block's mount, %.2f m from the character); "
                    "context +0x%llx; ticks driven %u, held %u, stale %u, rebasing %u, failed %u; latest block %s, %llu ms old; teleport state %d",
            U(playerId), TypeName(rider.type), riderAt[0], riderAt[1], riderAt[2], rider.driven ? Distance(riderAt, rider.riderBlock) : -1.0f, P(rider.mount), mountAt[0], mountAt[1], mountAt[2],
            rider.driven ? Distance(mountAt, rider.mountBlock) : -1.0f, Distance(riderAt, mountAt), U(NM::ContextRva(rider.agent)), rider.driven, rider.held, rider.stale, rider.rebasing, rider.failed,
            Game::MovementKindName(latest), U(age), rider.teleportState);
        rider.driven = rider.held = rider.stale = rider.rebasing = rider.failed = 0;
        // What this client's game shows of it: the replica's own block, against the server's.
        uint64_t replicaAge        = 0;
        const uintptr_t replica    = Game::ReplicaOfPlayer(playerId, &replicaAge);
        const uintptr_t mountShown = Game::MountReplicaOf(playerId);
        float mountShownAt[3] {};
        const bool haveMountShown = mountShown && NM::ReadPosition(mountShown, mountShownAt);
        Core::Trace("ride: %llu replication: %s; replica last drawn %llu ms ago, context +0x%llx; mount replica %p at %.1f %.1f %.1f", U(playerId), Game::DescribeReplication(rider.agent, replica, kind).c_str(),
            U(replica ? replicaAge : 0), U(replica ? NM::ContextRva(replica) : 0), P(mountShown), haveMountShown ? mountShownAt[0] : 0.0f, haveMountShown ? mountShownAt[1] : 0.0f,
            haveMountShown ? mountShownAt[2] : 0.0f);
    }

    void MountAdapter::Update(uint64_t now) {
        for (auto &[playerId, rider] : _riders) {
            switch (rider.state) {
            case State::Mounting:
                if (rider.drives) {
                    CheckSeated(playerId, rider, now);
                }
                break;
            case State::Riding:
                if (rider.drives) {
                    Drive(playerId, rider, now);
                }
                break;
            case State::Dismounting: rider.drives = NM::IsMounted(rider.agent); break;
            case State::Spawned: break;
            }
        }
    }

    bool MountAdapter::DrivesMovement(uint64_t playerId) const {
        const auto it = _riders.find(playerId);
        return it != _riders.end() && it->second.drives;
    }

    bool MountAdapter::RunDismount(uint64_t playerId, uintptr_t agent, uint64_t now, bool &used) {
        const auto it = _riders.find(playerId);
        if (it == _riders.end()) {
            return true;
        }
        Rider &rider = it->second;
        if (rider.state != State::Dismounting) {
            // 1. The guest's dismount request (restores the mount's controller, saves its pose).
            used               = true;
            const bool mounted = NM::IsMounted(rider.agent);
            const bool asked   = !mounted || NM::RequestDismount(rider.agent);
            Core::Trace("ride: %llu gets off its %s (was %s): dismount request %s; IsMounted now %d, context +0x%llx (on foot +0x%llx)", U(playerId), TypeName(rider.type), StateName(rider.state),
                !mounted ? "not needed (not mounted)" : (asked ? "sent" : "CRASHED (caught)"), NM::IsMounted(rider.agent) ? 1 : 0, U(NM::ContextRva(rider.agent)), U(NM::kServerOnFootContextRva));
            Game::SetNativeRider(playerId, rider.type, false);
            rider.state  = State::Dismounting;
            rider.since  = now;
            rider.drives = NM::IsMounted(rider.agent);
            (void)agent;
            return false;
        }
        if (now - rider.since < kDismountMs) {
            return false;
        }
        // 2. The slot released, then the mount despawned (by its group: the release may have taken
        // the record already).
        used               = true;
        const auto release = NM::ReleaseSlot(rider.agent, rider.type);
        Game::DespawnNpcGroup(rider.group);
        Game::SetNativeMountShown(playerId, rider.guid, rider.type, false);
        Core::Trace("ride: %llu's %s put away: slot %d %s, mount NPC despawned; IsMounted %d, context +0x%llx (on foot +0x%llx)", U(playerId), TypeName(rider.type), rider.type, NM::ReleaseName(release),
            NM::IsMounted(rider.agent) ? 1 : 0, U(NM::ContextRva(rider.agent)), U(NM::kServerOnFootContextRva));
        _riders.erase(it);
        return true;
    }

    std::string MountAdapter::Release(uint64_t playerId, uintptr_t agent, bool native) {
        const auto it = _riders.find(playerId);
        if (it == _riders.end()) {
            _failed.erase(playerId);
            return "no native mount";
        }
        Rider &rider = it->second;
        std::string report;
        if (native && rider.agent == agent) {
            const bool mounted = NM::IsMounted(agent);
            if (mounted) {
                NM::RequestDismount(agent);
            }
            const auto release = NM::ReleaseSlot(agent, rider.type);
            Game::DespawnNpcGroup(rider.group);
            report = std::string("native ") + TypeName(rider.type) + (mounted ? " dismounted, slot " : ", slot ") + NM::ReleaseName(release) + ", NPC despawned";
        }
        else if (native) {
            Game::DespawnNpcGroup(rider.group);
            report = std::string("native ") + TypeName(rider.type) + " of another character despawned";
        }
        else {
            report = "native mount forgotten";
        }
        Game::SetNativeMountShown(playerId, rider.guid, rider.type, false);
        Game::SetNativeRider(playerId, rider.type, false);
        _riders.erase(it);
        _failed.erase(playerId);
        return report;
    }

    void MountAdapter::Reset() {
        if (!_riders.empty()) {
            Core::Trace("ride: %zu native mounts forgotten (native context changed)", _riders.size());
        }
        _riders.clear();
        _failed.clear();
    }
} // namespace AvatarMP::Features::Player
