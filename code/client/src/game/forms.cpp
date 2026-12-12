#include <utils/safe_win32.h>

#include "forms.h"

#include "human_camera.h"
#include "human_capsule.h"
#include "human_look.h"
#include "local_player.h"
#include "mounts.h"
#include "player_clone.h"
#include "retarget.h"
#include "server_world.h"

#include "core/crash.h"
#include "core/live_console.h"
#include "core/trace.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace AvatarMP::Game {
    namespace {
        using Shared::Entities::PlayerForm;

        bool Has(const std::string &s, const char *part) {
            return s.find(part) != std::string::npos;
        }

        bool Starts(const std::string &s, const char *prefix) {
            return s.rfind(prefix, 0) == 0;
        }

        // Short names for the console and scripts (docs/design/forms.md 2).
        const std::pair<const char *, const char *> kAliases[] = {
            {"amp", "human_ampsuit"},
            {"ampsuit", "human_ampsuit"},
            {"hexapede", "wildlife_hexapede"},
            {"viperwolf", "wildlife_viperwolf"},
            {"thanator", "wildlife_thanator"},
            {"direhorse", "wildlife_direhorse"},
            {"sturmbeest", "wildlife_sturmbeest"},
            {"banshee", "wildlife_banshee_donothing"},
            {"ikran", "wildlife_banshee_donothing"},
            {"samson", "rda_samson"},
            {"scorpion", "rda_scorpion"},
            {"dragon", "rda_dragon"},
            {"human", "human_resistance_male"},
            {"soldier", "rda_soldier_grunt"},
        };

        // The config database's names, cached once it has been read (it is read in the world).
        std::mutex gNamesMutex;
        std::set<std::string> gNames;

        const std::set<std::string> &KnownConfigs() {
            if (gNames.empty()) {
                const auto names = NpcConfigNames();
                gNames.insert(names.begin(), names.end());
            }
            return gNames;
        }

        bool IsKnown(const std::string &config) {
            std::lock_guard lock(gNamesMutex);
            const auto &names = KnownConfigs();
            return names.empty() || names.count(config) != 0; // not read yet: the spawn decides
        }

        bool ValidName(const char *name, size_t max) {
            size_t n = 0;
            for (; n < max && name[n]; ++n) {
                const char c = name[n];
                if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '\'')) {
                    return false;
                }
            }
            return n > 0 && n < max;
        }

        float Clamp(float v, float lo, float hi) {
            return std::clamp(v, lo, hi);
        }

        bool ReadPlace(uintptr_t agent, float position[3], float *heading) {
            __try {
                std::memcpy(position, reinterpret_cast<const void *>(agent + 0x94), 12);
                *heading = *reinterpret_cast<const float *>(agent + 0xA0);
                return std::isfinite(position[0]) && std::isfinite(position[1]) && std::isfinite(position[2]);
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        // Once a second, the local ground form's replica: what its graph is given (section 10). The plan's
        // gait shows in IdealSpeed and NPC Speed (1 idle, 2 walk, 3 run, 4 sprint); MovementSpeed is what the
        // client's path follower (or the replica's measured motion) says.
        void TraceReplicaAnimation(uintptr_t replica, const char *config) {
            static double tracedAt = 0.0;
            const double now = static_cast<double>(GetTickCount64()) / 1000.0;
            if (now - tracedAt < 1.0) {
                return;
            }
            tracedAt = now;
            const uintptr_t movement = NpcVariableAddress(replica, "MovementSpeed");
            const uintptr_t ideal    = NpcVariableAddress(replica, "IdealSpeed");
            const uintptr_t mode     = NpcVariableAddress(replica, "NPC Speed");
            const uintptr_t turn     = NpcVariableAddress(replica, "RateOfTurn");
            const uintptr_t event    = NpcVariableAddress(replica, "MotionEventType");
            float m = -1.0f, i = -1.0f, r = 0.0f;
            int s = -1, e = -1;
            __try {
                if (movement) {
                    m = *reinterpret_cast<const float *>(movement);
                }
                if (ideal) {
                    i = *reinterpret_cast<const float *>(ideal);
                }
                if (mode) {
                    s = *reinterpret_cast<const int *>(mode);
                }
                if (turn) {
                    r = *reinterpret_cast<const float *>(turn);
                }
                if (event) {
                    e = *reinterpret_cast<const int *>(event);
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return;
            }
            Core::Trace("form anim: %s replica %p: MovementSpeed %.2f, IdealSpeed %.2f, NPC Speed %d, RateOfTurn %.0f, MotionEventType %d", config, reinterpret_cast<void *>(replica), m, i, s, r, e);
        }

        // --- Direct animation of a ground form (docs/re/creature_animation.md) ---
        // Variables written into the target replica's NPC variable object before each of its animation updates,
        // after the client NPC controller's own writer (its Update, slot 15, runs before the animation step that
        // calls the update we hook). Test overrides by name ("form @f:<name>:<v>"), and the drive: the player's
        // speed, turn rate and way.
        struct AnimOverride {
            char name[48] {};
            int type = 0; // 0 float, 1 int, 2 vec3
            float v[3] {};
            uintptr_t agent = 0, address = 0; // resolved for this agent
        };
        std::mutex gAnimMutex;
        std::vector<AnimOverride> gAnimOverrides; // under gAnimMutex
        std::atomic<bool> gAnimAnyOverride {false};
        std::atomic<uintptr_t> gAnimTarget {0};         // a test target (0: our ground form's replica)
        std::atomic<uintptr_t> gLocalGroundReplica {0}; // our ground form's replica, once attached
        std::atomic<bool> gAnimDrive {false};
        std::atomic<float> gTurnSign {1.0f};
        // The player's motion (main thread, FormsFrame), what the drive writes.
        std::atomic<float> gDriveSpeed {0.0f}, gDriveTurn {0.0f}, gDriveAccel {0.0f}, gDriveDirX {0.0f}, gDriveDirZ {0.0f};
        // The drive's named graph states (docs/re/creature_animation.md 2): requested as the client's plan segments
        // request them (RequestAnimState), on start, once the start is under way, on stop and once stopped.
        std::mutex gStateMutex;
        std::string gStartState = "WalkStart", gLoopState = "Ready", gStopState = "Walk_Stop", gIdleState = "Ready";
        float gLoopDelay = 0.6f, gIdleDelay = 0.9f;
        // A request is made from the target's own animation update (as the plan's segments make them, on
        // its update thread), not from the main thread (@reqthread:main for the other way).
        std::string gPendingState;                    // under gStateMutex
        std::atomic<bool> gRequestOnUpdate {true};
        // The values a native segment writes with its state (live, a test hexapede, 2026-12-11): start:
        // AnimationDuration 1.13 s, ExitSpeed, TurnAngle; loop: AnimationDuration 2.77 s; stop:
        // AnimationDuration 1 s, EntrySpeed, DisplacementHorizontal 1.56 m; idle: all 0.
        std::atomic<int> gSegment {3};                // 0 start, 1 loop, 2 stop, 3 idle
        std::atomic<float> gSegmentSpeed {0.0f};
        std::atomic<bool> gSegmentVars {true};
        // Pilot (docs/re/creature_animation.md 7): the creature is the body; the Na'vi is put on its replica every
        // frame (the client agent's teleport apply, agent vfunc +0x190, 0x1437C3810), what it moves by itself
        // in a frame is the player's intent, sent to the server's order.
        std::atomic<bool> gPilot {false};
        constexpr size_t kAgentPlaceSlot = 0x190;
        // The probe (main thread): bones' motion in the body, a second's mean, m/s.
        float gProbePose = -1.0f;

        uintptr_t AnimTarget() {
            const uintptr_t t = gAnimTarget.load(std::memory_order_relaxed);
            return t ? t : gLocalGroundReplica.load(std::memory_order_relaxed);
        }

        void WriteVar(uintptr_t address, int type, const float *v) {
            if (!address) {
                return;
            }
            __try {
                if (type == 1) {
                    *reinterpret_cast<int *>(address) = static_cast<int>(v[0]);
                }
                else if (type == 2) {
                    std::memcpy(reinterpret_cast<void *>(address), v, 12);
                }
                else {
                    *reinterpret_cast<float *>(address) = v[0];
                }
            }
            __except (AVATARMP_EXCEPT) {
            }
        }

        float ReadVarF(uintptr_t agent, const char *name) {
            const uintptr_t a = NpcVariableAddress(agent, name);
            __try {
                return a ? *reinterpret_cast<const float *>(a) : 0.0f;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return 0.0f;
            }
        }

        int ReadVarI(uintptr_t agent, const char *name) {
            const uintptr_t a = NpcVariableAddress(agent, name);
            __try {
                return a ? *reinterpret_cast<const int *>(a) : 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return 0;
            }
        }

        struct DriveAddresses {
            uintptr_t agent = 0, speed = 0, turn = 0, accel = 0, dir = 0, ahead = 0;
        };

        // Before the target's animation update (its update thread).
        void ApplyFormAnimation(uintptr_t agent) {
            if (gPilot.load(std::memory_order_relaxed)) {
                // Its head and aim straight ahead (left to itself it kept turning its head to the player).
                static uintptr_t cached = 0, aim = 0, look = 0;
                if (cached != agent) {
                    cached = agent;
                    aim    = NpcVariableAddress(agent, "AimVector");
                    look   = NpcVariableAddress(agent, "LookAtVector");
                }
                float place[3] {}, h = 0.0f;
                if (ReadPlace(agent, place, &h)) {
                    const float ahead[3] {std::sin(h), 0.0f, std::cos(h)};
                    WriteVar(aim, 2, ahead);
                    WriteVar(look, 2, ahead);
                }
            }
            {
                std::string pending;
                {
                    std::lock_guard lock(gStateMutex);
                    pending.swap(gPendingState);
                }
                if (!pending.empty()) {
                    const bool ok = RequestClientAnimState(agent, pending);
                    static int traces = 0;
                    if (traces++ < 200) {
                        Core::Trace("form anim: %s requested on the update thread (%s)", pending.c_str(), ok ? "ok" : "FAILED");
                    }
                }
            }
            if (gAnimDrive.load(std::memory_order_relaxed) && gSegmentVars.load(std::memory_order_relaxed)) {
                static uintptr_t cached = 0, duration = 0, exitSpeed = 0, entrySpeed = 0, turnAngle = 0, displacement = 0;
                if (cached != agent) {
                    cached       = agent;
                    duration     = NpcVariableAddress(agent, "AnimationDuration");
                    exitSpeed    = NpcVariableAddress(agent, "ExitSpeed");
                    entrySpeed   = NpcVariableAddress(agent, "EntrySpeed");
                    turnAngle    = NpcVariableAddress(agent, "TurnAngle");
                    displacement = NpcVariableAddress(agent, "DisplacementHorizontal");
                }
                const int segment = gSegment.load(std::memory_order_relaxed);
                const float speed = gSegmentSpeed.load(std::memory_order_relaxed);
                const float zero  = 0.0f;
                const float d     = segment == 0 ? 1.1333f : segment == 1 ? 2.7667f : segment == 2 ? 1.0f : 0.0f;
                const float ex    = segment == 0 ? speed : 0.0f;
                const float en    = segment == 2 ? speed : 0.0f;
                const float dh    = segment == 2 ? 1.56f : 0.0f;
                WriteVar(duration, 0, &d);
                WriteVar(exitSpeed, 0, &ex);
                WriteVar(entrySpeed, 0, &en);
                WriteVar(turnAngle, 0, &zero);
                WriteVar(displacement, 0, &dh);
            }
            if (gAnimDrive.load(std::memory_order_relaxed)) {
                static DriveAddresses a;
                if (a.agent != agent) {
                    a       = {};
                    a.agent = agent;
                    a.speed = NpcVariableAddress(agent, "MovementSpeed");
                    a.turn  = NpcVariableAddress(agent, "RateOfTurn");
                    a.accel = NpcVariableAddress(agent, "Acceleration");
                    a.dir   = NpcVariableAddress(agent, "MovementDirection");
                    a.ahead = NpcVariableAddress(agent, "MovementDirectionLookAhead");
                }
                const float speed = gDriveSpeed.load(std::memory_order_relaxed);
                const float turn  = gDriveTurn.load(std::memory_order_relaxed) * gTurnSign.load(std::memory_order_relaxed);
                const float accel = gDriveAccel.load(std::memory_order_relaxed);
                const float dir[3] {gDriveDirX.load(std::memory_order_relaxed), 0.0f, gDriveDirZ.load(std::memory_order_relaxed)};
                WriteVar(a.speed, 0, &speed);
                WriteVar(a.turn, 0, &turn);
                WriteVar(a.accel, 0, &accel);
                WriteVar(a.dir, 2, dir);
                WriteVar(a.ahead, 2, dir);
            }
            if (gAnimAnyOverride.load(std::memory_order_relaxed)) {
                std::lock_guard lock(gAnimMutex);
                for (auto &o : gAnimOverrides) {
                    if (o.agent != agent) {
                        o.agent   = agent;
                        o.address = NpcVariableAddress(agent, o.name);
                    }
                    WriteVar(o.address, o.type, o.v);
                }
            }
        }

        // The local player's physics character: pc = *(*(*(agent+0x1A8)+0x40)+0xA8) (docs/re/human_capsule.md 1.2).
        // PhysChar::SetPosition(pc, feet, keepVertical, syncBody) is what the game's own local snap calls
        // (old 0x14381A3D7: (pc, pos, 1, 1)); the agent slot 0x190 does not move the local player.
        constexpr uintptr_t kPhysCharVtableRva  = 0x60DBB48;
        constexpr uintptr_t kPhysCharSetPosRva  = 0x3436280;
        uintptr_t LocalPhysChar(uintptr_t agent) {
            __try {
                const uintptr_t base  = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
                const uintptr_t state = *reinterpret_cast<const uintptr_t *>(agent + 0x1A8);
                const uintptr_t comp  = state ? *reinterpret_cast<const uintptr_t *>(state + 0x40) : 0;
                const uintptr_t pc    = comp ? *reinterpret_cast<const uintptr_t *>(comp + 0xA8) : 0;
                return pc && *reinterpret_cast<const uintptr_t *>(pc) == base + kPhysCharVtableRva ? pc : 0;
            }
            __except (AVATARMP_EXCEPT) {
                return 0;
            }
        }

        bool PutAgent(uintptr_t agent, const float *at, float heading) {
            const uintptr_t pc = LocalPhysChar(agent);
            if (!pc) {
                return false;
            }
            __try {
                const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
                reinterpret_cast<void(__fastcall *)(uintptr_t, const float *, bool, bool)>(base + kPhysCharSetPosRva)(pc, at, true, true);
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
            return PlaceEntity(agent, at, heading);
        }

        // Main thread, every frame while piloting: the Na'vi's own move since we put it is the intent; then it is
        // put on the creature's replica again.
        std::atomic<float> gPilotNudge {0.0f};
        // `form @fakeintent:<m/s>:<deg>[:<s>]`: a scripted intent (deg from the Na'vi's heading) for a few seconds.
        std::atomic<float> gPilotBack {3.0f}, gPilotUp {0.0f};
        std::atomic<float> gFakeSpeed {0.0f}, gFakeDeg {0.0f}, gFakeSeconds {0.0f}; // `form @nudge:<m>`: one put that far ahead of the creature, to test the put

        void PilotFrame(uintptr_t navi, uintptr_t replica, float dt) {
            static float glued[3] {}, speed = 0.0f, dirX = 0.0f, dirZ = 1.0f;
            static bool known = false;
            static double tracedAt = 0.0;
            static float errSum = 0.0f;
            static int frames = 0;
            float at[3] {}, heading = 0.0f, rat[3] {}, rheading = 0.0f;
            if (!navi || !ReadPlace(navi, at, &heading) || !ReadPlace(replica, rat, &rheading)) {
                known = false;
                return;
            }
            static int failed = 0, nudgeCheck = 0;
            static double fakeUntil = 0.0, fakeTracedAt = 0.0;
            static float fakeX = 0.0f, fakeZ = 1.0f, fakeSpeed = 0.0f, fakeFrom[3] {}, fakeNaviFrom[3] {};
            const double clock = static_cast<double>(GetTickCount64()) / 1000.0;
            if (const float secs = gFakeSeconds.exchange(0.0f); secs > 0.0f) {
                const float h = heading + gFakeDeg.load() / 57.29578f;
                fakeX = std::sin(h);
                fakeZ = std::cos(h);
                fakeSpeed = gFakeSpeed.load();
                fakeUntil = clock + secs;
                fakeTracedAt = clock;
                std::memcpy(fakeFrom, rat, sizeof(rat));
                std::memcpy(fakeNaviFrom, at, sizeof(at));
                Core::Trace("form pilot fake: %.1f m/s way (%.2f, %.2f) for %.1f s, creature at (%.1f, %.1f)", fakeSpeed, fakeX, fakeZ, secs, rat[0], rat[2]);
            }
            const bool faking = clock < fakeUntil;
            if (fakeTracedAt > 0.0 && (clock - fakeTracedAt >= 0.5 || (!faking && fakeUntil > 0.0))) {
                Core::Trace("form pilot fake: creature replica moved %.2f m (%.1f, %.1f), the Na'vi %.2f m, %.2f m apart%s", std::sqrt((rat[0] - fakeFrom[0]) * (rat[0] - fakeFrom[0]) + (rat[2] - fakeFrom[2]) * (rat[2] - fakeFrom[2])),
                    rat[0], rat[2], std::sqrt((at[0] - fakeNaviFrom[0]) * (at[0] - fakeNaviFrom[0]) + (at[2] - fakeNaviFrom[2]) * (at[2] - fakeNaviFrom[2])),
                    std::sqrt((at[0] - rat[0]) * (at[0] - rat[0]) + (at[2] - rat[2]) * (at[2] - rat[2])), faking ? "" : " (fake over)");
                fakeTracedAt = faking ? clock : 0.0;
                if (!faking) {
                    fakeUntil = 0.0;
                    SetFormPilotIntent(dirX, dirZ, 0.0f);
                }
            }
            if (nudgeCheck > 0 && known) {
                Core::Trace("form pilot nudge: frame +%d, the Na'vi %.3f m from where it was put (%.2f, %.2f) at (%.2f, %.2f)", 3 - nudgeCheck,
                    std::sqrt((at[0] - glued[0]) * (at[0] - glued[0]) + (at[2] - glued[2]) * (at[2] - glued[2])), glued[0], glued[2], at[0], at[2]);
                --nudgeCheck;
            }
            const float nudge = gPilotNudge.exchange(0.0f);
            if (nudge != 0.0f) {
                const float target[3] {rat[0] + std::sin(rheading) * nudge, rat[1], rat[2] + std::cos(rheading) * nudge};
                const bool ok = PutAgent(navi, target, heading);
                float after[3] {}, h2 = 0.0f;
                ReadPlace(navi, after, &h2);
                Core::Trace("form pilot nudge: put %s %.2f m ahead of the creature: Na'vi was at (%.2f, %.2f), now (%.2f, %.2f), wanted (%.2f, %.2f)", ok ? "called" : "FAILED", nudge,
                    at[0], at[2], after[0], after[2], target[0], target[2]);
                std::memcpy(glued, target, sizeof(target));
                known      = true;
                nudgeCheck = 2;
                return;
            }
            const float moved = known ? std::sqrt((at[0] - glued[0]) * (at[0] - glued[0]) + (at[2] - glued[2]) * (at[2] - glued[2])) : 0.0f;
            if (known && moved > 0.5f) {
                // The last put did not hold: the gap is not the player's input, never use it as intent.
                speed = 0.0f;
                if (!faking) {
                    SetFormPilotIntent(dirX, dirZ, 0.0f);
                }
                ++failed;
            }
            else if (known) {
                const float vx = (at[0] - glued[0]) / dt, vz = (at[2] - glued[2]) / dt;
                const float v  = std::sqrt(vx * vx + vz * vz);
                const float k  = 1.0f - std::exp(-dt / 0.08f);
                speed += ((v < 40.0f ? v : speed) - speed) * k;
                if (v > 0.3f && v < 40.0f) {
                    dirX += (vx / v - dirX) * k;
                    dirZ += (vz / v - dirZ) * k;
                }
                if (!faking) {
                    SetFormPilotIntent(dirX, dirZ, speed < 0.1f ? 0.0f : speed);
                }
                errSum += std::sqrt((at[0] - glued[0]) * (at[0] - glued[0]) + (at[2] - glued[2]) * (at[2] - glued[2]));
                ++frames;
            }
            // `form @pilotback:<m>`: the Na'vi put that far behind the creature (test: its server body on the
            // creature's start may end each new order at once).
            // The Na'vi kept `back` m behind the creature on the way it is asked to go (not on the creature): on it
            // or ahead of it, the Na'vi's server body stalled the creature's orders (a new order toward it ended at
            // once, a running one stopped once the Na'vi caught up; 3 m behind, every order ran, 12-12 19:45).
            // The side swings round at most 540 deg/s when the way turns.
            const float back = gPilotBack.load(std::memory_order_relaxed);
            static float chase = 0.0f; // world yaw from the creature to the Na'vi
            static bool chaseKnown = false;
            {
                const float wantX = faking ? fakeX : dirX, wantZ = faking ? fakeZ : dirZ;
                const bool going  = faking || speed > 0.5f;
                if (!chaseKnown) {
                    chase      = rheading + 3.14159265f;
                    chaseKnown = true;
                }
                if (going && (wantX * wantX + wantZ * wantZ) > 0.01f) {
                    float d = std::atan2(-wantX, -wantZ) - chase;
                    while (d > 3.14159265f) {
                        d -= 6.2831853f;
                    }
                    while (d < -3.14159265f) {
                        d += 6.2831853f;
                    }
                    const float step = 9.42f * dt;
                    chase += std::clamp(d, -step, step);
                }
            }
            const float spot[3] {rat[0] + std::sin(chase) * back, rat[1] + gPilotUp.load(std::memory_order_relaxed), rat[2] + std::cos(chase) * back};
            const float dx = spot[0] - at[0], dz = spot[2] - at[2];
            const float apart = std::sqrt(dx * dx + dz * dz);
            if (faking) {
                SetFormPilotIntent(fakeX, fakeZ, fakeSpeed);
            }
            bool put = false;
            if (apart < 40.0f || !known) {
                put = PutAgent(navi, spot, heading);
            }
            std::memcpy(glued, spot, sizeof(spot));
            known = true;
            const double now = static_cast<double>(GetTickCount64()) / 1000.0;
            if (now - tracedAt >= 1.0) {
                float dh = (rheading - heading) * 57.29578f;
                while (dh > 180.0f) {
                    dh -= 360.0f;
                }
                while (dh < -180.0f) {
                    dh += 360.0f;
                }
                float after[3] {}, h2 = 0.0f;
                ReadPlace(navi, after, &h2);
                const float stuck = std::sqrt((after[0] - rat[0]) * (after[0] - rat[0]) + (after[2] - rat[2]) * (after[2] - rat[2]));
                Core::Trace("form pilot: intent %.2f m/s way (%.2f, %.2f) | Na'vi %.2f m from the creature before, %.2f after the put | creature heading %+.0f deg from the Na'vi's | Na'vi own move %.3f m a frame | put %s, %d frames the put did not hold",
                    speed, dirX, dirZ, apart, stuck, dh, frames ? errSum / static_cast<float>(frames) : 0.0f, put ? "called" : "NOT called (no physics character)", failed);
                tracedAt = now;
                failed   = 0;
                errSum   = 0.0f;
                frames   = 0;
            }
        }

        // Main thread, every frame: the player's motion for the drive (its Na'vi's client agent, which is what
        // the player moves), and the probe on the target.
        void UpdateFormAnimation(uintptr_t player) {
            static LARGE_INTEGER frequency {}, last {};
            static float lastAt[3] {}, lastHeading = 0.0f, speed = 0.0f, turn = 0.0f, dirX = 0.0f, dirZ = 0.0f;
            static bool known = false;
            static double probeSum = 0.0, probeTime = 0.0, tracedAt = 0.0;
            if (!frequency.QuadPart) {
                QueryPerformanceFrequency(&frequency);
            }
            LARGE_INTEGER nowCounter;
            QueryPerformanceCounter(&nowCounter);
            const float dt = last.QuadPart ? static_cast<float>(static_cast<double>(nowCounter.QuadPart - last.QuadPart) / static_cast<double>(frequency.QuadPart)) : 0.0f;
            last = nowCounter;
            float at[3] {}, heading = 0.0f;
            if (player && ReadPlace(player, at, &heading) && dt > 0.0005f && dt < 0.25f) {
                if (known) {
                    const float vx = (at[0] - lastAt[0]) / dt, vz = (at[2] - lastAt[2]) / dt;
                    float dh = heading - lastHeading;
                    while (dh > 3.14159265f) {
                        dh -= 6.2831853f;
                    }
                    while (dh < -3.14159265f) {
                        dh += 6.2831853f;
                    }
                    const float k      = 1.0f - std::exp(-dt / 0.12f);
                    const float before = speed;
                    const float v      = std::sqrt(vx * vx + vz * vz);
                    speed += ((v < 40.0f ? v : speed) - speed) * k;
                    turn += (dh / dt * 57.29578f - turn) * k;
                    if (v > 0.2f) {
                        dirX += (vx / v - dirX) * k;
                        dirZ += (vz / v - dirZ) * k;
                        const float n = std::sqrt(dirX * dirX + dirZ * dirZ);
                        if (n > 0.01f) {
                            dirX /= n;
                            dirZ /= n;
                        }
                    }
                    else if (speed < 0.2f) {
                        // Standing: the way it faces.
                        dirX = std::sin(heading);
                        dirZ = std::cos(heading);
                    }
                    gDriveSpeed = speed < 0.05f ? 0.0f : speed;
                    gDriveTurn  = std::fabs(turn) < 1.0f ? 0.0f : turn;
                    gDriveAccel = (speed - before) / dt;
                    gDriveDirX  = dirX;
                    gDriveDirZ  = dirZ;
                }
                std::memcpy(lastAt, at, sizeof(at));
                lastHeading = heading;
                known       = true;
            }
            else if (!player) {
                known = false;
            }
            const uintptr_t target = AnimTarget();
            if (!target || dt <= 0.0f) {
                return;
            }
            if (gPilot.load(std::memory_order_relaxed)) {
                PilotFrame(player, target, dt);
            }
            if (gAnimDrive.load(std::memory_order_relaxed)) {
                static bool moving = false, followed = true;
                static double changedAt = 0.0;
                static uintptr_t drivenTarget = 0;
                const double t   = static_cast<double>(GetTickCount64()) / 1000.0;
                const float v    = gDriveSpeed.load(std::memory_order_relaxed);
                const bool now   = moving ? v >= 0.35f : v > 0.7f;
                std::string request;
                {
                    std::lock_guard lock(gStateMutex);
                    if (target != drivenTarget) {
                        drivenTarget = target;
                        moving       = false;
                        followed     = true;
                    }
                    if (now != moving) {
                        moving    = now;
                        changedAt = t;
                        followed  = false;
                        request   = moving ? gStartState : gStopState;
                    }
                    else if (!followed && t - changedAt >= (moving ? gLoopDelay : gIdleDelay)) {
                        followed = true;
                        request  = moving ? gLoopState : gIdleState;
                    }
                }
                if (!request.empty()) {
                    // Which segment it is now (start, loop, stop, idle), for the values written with it.
                    gSegment      = moving ? (followed ? 1 : 0) : (followed ? 3 : 2);
                    gSegmentSpeed = moving ? v : gSegmentSpeed.load();
                }
                if (!request.empty() && request != "-") {
                    if (gRequestOnUpdate.load()) {
                        std::lock_guard lock(gStateMutex);
                        gPendingState = request;
                    }
                    else {
                        RequestClientAnimState(target, request);
                    }
                    Core::Trace("form anim: %s asked (%s, player %.2f m/s, segment %d)", request.c_str(), gRequestOnUpdate.load() ? "on its update" : "main thread", v, gSegment.load());
                }
            }
            const float moved = DrawnPoseChange(target);
            if (moved >= 0.0f) {
                probeSum += moved;
                probeTime += dt;
            }
            const double now = static_cast<double>(GetTickCount64()) / 1000.0;
            if (now - tracedAt >= 1.0 && probeTime > 0.2) {
                gProbePose = static_cast<float>(probeSum / probeTime);
                const float m = ReadVarF(target, "MovementSpeed"), r = ReadVarF(target, "RateOfTurn"), ac = ReadVarF(target, "Acceleration");
                const float cd = ReadVarF(target, "MotionEventCountDown"), en = ReadVarF(target, "EntrySpeed"), ex = ReadVarF(target, "ExitSpeed");
                const float du = ReadVarF(target, "AnimationDuration");
                const int ev = ReadVarI(target, "MotionEventType"), st = ReadVarI(target, "NPCState");
                Core::Trace("form anim probe: replica %p pose %.3f m/s | MovementSpeed %.2f RateOfTurn %.1f Acceleration %.2f | event %d countdown %.2f entry %.2f exit %.2f duration %.2f NPCState %d | drive %s: player %.2f m/s, turn %.1f deg/s",
                    reinterpret_cast<void *>(target), gProbePose, m, r, ac, ev, cd, en, ex, du, st, gAnimDrive.load() ? "on" : "off", gDriveSpeed.load(), gDriveTurn.load());
                probeSum = probeTime = 0.0;
                tracedAt             = now;
            }
        }

        // "form @..." (the console's form command, one word): test switches of the direct animation.
        std::string FormAnimationCommand(const std::string &word) {
            std::vector<std::string> parts;
            size_t from = 1;
            while (from <= word.size()) {
                const size_t to = word.find(':', from);
                parts.push_back(word.substr(from, to == std::string::npos ? std::string::npos : to - from));
                if (to == std::string::npos) {
                    break;
                }
                from = to + 1;
            }
            const std::string what = parts.empty() ? std::string() : parts[0];
            char line[256];
            if ((what == "f" || what == "i" || what == "v") && parts.size() >= 3) {
                AnimOverride o;
                std::snprintf(o.name, sizeof(o.name), "%s", parts[1].c_str());
                o.type = what == "f" ? 0 : what == "i" ? 1 : 2;
                for (size_t k = 0; k < 3 && k + 2 < parts.size(); ++k) {
                    o.v[k] = std::strtof(parts[k + 2].c_str(), nullptr);
                }
                std::lock_guard lock(gAnimMutex);
                gAnimOverrides.erase(std::remove_if(gAnimOverrides.begin(), gAnimOverrides.end(), [&](const AnimOverride &x) { return std::strcmp(x.name, o.name) == 0; }), gAnimOverrides.end());
                gAnimOverrides.push_back(o);
                gAnimAnyOverride = true;
                std::snprintf(line, sizeof(line), "anim: %s held at %g %g %g (%zu held)", o.name, o.v[0], o.v[1], o.v[2], gAnimOverrides.size());
                return line;
            }
            if (what == "clear") {
                std::lock_guard lock(gAnimMutex);
                gAnimOverrides.clear();
                gAnimAnyOverride = false;
                return "anim: nothing held";
            }
            if (what == "drive" && parts.size() >= 2) {
                gAnimDrive = parts[1] == "on";
                return std::string("anim: drive ") + (gAnimDrive.load() ? "on" : "off");
            }
            if (what == "direct" && parts.size() >= 2) {
                SetFormDirectAnimation(parts[1] == "on");
                return std::string("anim: server orders ") + (FormDirectAnimation() ? "off (placed on the player)" : "on (DriveForm)");
            }
            if (what == "turnsign" && parts.size() >= 2) {
                gTurnSign = std::strtof(parts[1].c_str(), nullptr) < 0.0f ? -1.0f : 1.0f;
                std::snprintf(line, sizeof(line), "anim: turn sign %g", gTurnSign.load());
                return line;
            }
            if (what == "target" && parts.size() >= 2) {
                gAnimTarget = static_cast<uintptr_t>(std::strtoull(parts[1].c_str(), nullptr, 0));
                std::snprintf(line, sizeof(line), "anim: target %p (0: our form's replica %p)", reinterpret_cast<void *>(gAnimTarget.load()), reinterpret_cast<void *>(gLocalGroundReplica.load()));
                return line;
            }
            if (what == "state" && parts.size() >= 2) {
                if (gRequestOnUpdate.load()) {
                    std::lock_guard lock(gStateMutex);
                    gPendingState = parts[1];
                    return "anim: state " + parts[1] + " asked (on the target's next update)";
                }
                const bool ok = RequestClientAnimState(AnimTarget(), parts[1]);
                return "anim: state " + parts[1] + (ok ? " requested (main thread)" : " FAILED");
            }
            if (what == "plan" && parts.size() >= 2) {
                // The native plan kept on the player (server), the player's speed and turn rate over its
                // values (client); no state requests or segment values of ours: the plan's segments make them.
                const bool on = parts[1] == "on";
                SetFormPlanAnimation(on);
                SetFormDirectAnimation(false);
                gAnimDrive   = on;
                gSegmentVars = false;
                {
                    std::lock_guard lock(gStateMutex);
                    gStartState = gLoopState = gStopState = gIdleState = on ? "-" : "";
                    if (!on) {
                        gStartState = "WalkStart";
                        gLoopState  = "Ready";
                        gStopState  = "Walk_Stop";
                        gIdleState  = "Ready";
                    }
                }
                return on ? "anim: plan on (native plan on the player, our speed/turn over it)" : "anim: plan off (DriveForm, drive off)";
            }
            if (what == "pilot" && parts.size() >= 2) {
                const bool on = parts[1] == "on";
                SetFormPlanAnimation(false);
                SetFormDirectAnimation(false);
                gAnimDrive   = false;
                gSegmentVars = false;
                SetFormPilot(on);
                SetRetargetSwitch("formpilot", on);
                gPilot = on;
                SetFormPilotIntent(0.0f, 1.0f, 0.0f);
                return on ? "anim: pilot on (the creature walks natively where the input points; the Na'vi is put on it)" : "anim: pilot off";
            }
            if (what == "fakeintent" && parts.size() >= 3) {
                gFakeSpeed = std::strtof(parts[1].c_str(), nullptr);
                gFakeDeg   = std::strtof(parts[2].c_str(), nullptr);
                gFakeSeconds = parts.size() >= 4 ? std::strtof(parts[3].c_str(), nullptr) : 3.0f;
                return "anim: a scripted pilot intent (trace: form pilot fake, form pilot server)";
            }
            if (what == "pilotstop" && parts.size() >= 2) {
                SetFormPilotStopMode(parts[1] == "release" ? 1 : 0);
                return "anim: pilot stop " + std::string(parts[1] == "release" ? "lets the order go" : "is the native stop");
            }
            if (what == "pilotup" && parts.size() >= 2) {
                gPilotUp = std::strtof(parts[1].c_str(), nullptr);
                return "anim: the Na'vi put " + parts[1] + " m above the creature";
            }
            if (what == "pilotback" && parts.size() >= 2) {
                gPilotBack = std::strtof(parts[1].c_str(), nullptr);
                return "anim: the Na'vi put " + parts[1] + " m behind the creature";
            }
            if (what == "nudge" && parts.size() >= 2) {
                gPilotNudge = std::strtof(parts[1].c_str(), nullptr);
                return "anim: the next pilot frame puts the Na'vi that far ahead of the creature (trace: form pilot nudge)";
            }
            if (what == "heading" && parts.size() >= 2) {
                // The replica drawn on the player with its own heading (the plan's) or the player's.
                SetRetargetSwitch("formheading", parts[1] == "plan");
                return std::string("anim: the form drawn with ") + (parts[1] == "plan" ? "its plan's heading" : "the player's heading");
            }
            if (what == "reqthread" && parts.size() >= 2) {
                gRequestOnUpdate = parts[1] != "main";
                return std::string("anim: states requested ") + (gRequestOnUpdate.load() ? "on the target's update" : "from the main thread");
            }
            if (what == "segvars" && parts.size() >= 2) {
                gSegmentVars = parts[1] == "on";
                return std::string("anim: segment values ") + (gSegmentVars.load() ? "written" : "not written");
            }
            if (what == "states" && parts.size() >= 5) {
                std::lock_guard lock(gStateMutex);
                gStartState = parts[1];
                gLoopState  = parts[2];
                gStopState  = parts[3];
                gIdleState  = parts[4];
                if (parts.size() >= 7) {
                    gLoopDelay = std::strtof(parts[5].c_str(), nullptr);
                    gIdleDelay = std::strtof(parts[6].c_str(), nullptr);
                }
                std::snprintf(line, sizeof(line), "anim: states start %s, then %s after %.2f s; stop %s, then %s after %.2f s (\"-\": none)", gStartState.c_str(), gLoopState.c_str(), gLoopDelay,
                    gStopState.c_str(), gIdleState.c_str(), gIdleDelay);
                return line;
            }
            if (what == "probe") {
                std::snprintf(line, sizeof(line), "anim: target %p, pose %.3f m/s (last second), drive %s, %zu held, server orders %s", reinterpret_cast<void *>(AnimTarget()), gProbePose,
                    gAnimDrive.load() ? "on" : "off", gAnimOverrides.size(), FormDirectAnimation() ? "off" : "on");
                return line;
            }
            return "form @f|i|v:<variable>:<value...> | @clear | @drive:on|off | @direct:on|off | @turnsign:1|-1 | @target:<agent>|0 | @probe | @state:<name> | @states:<start>:<loop>:<stop>:<idle>[:<loop s>:<idle s>]";
        }

        // Flight (docs/design/forms.md 3, static RE 2026-12-10; new-build RVAs).
        constexpr uintptr_t kAgentFlightState = 0x1A0; // *(agent+0x1A0)+2: u8 flying (replicated to the client)
        constexpr uintptr_t kFlightFlag       = 2;
        constexpr uintptr_t kAgentNpc         = 0x690; // server NPC object
        constexpr uintptr_t kNpcNavQuery      = 0x370; // its nav query: layer at +0x2438 (0 ground, 1 flying)
        constexpr uintptr_t kRecordNavLayer   = 0xF8;  // the spawn record's layer, read by the move order
        constexpr uintptr_t kSetNavLayerRva   = 0x1F658E0; // (navq, const int *layer)
        constexpr uintptr_t kAgentToRecordRva = 0xD7A420;  // (agent) -> record

        // The client replica's flight flag held on every frame: replication may write it back to 0 for a
        // frame, and the client controller then leaves its "NPCFlyingUnMounted" context (TODO(live): needed?).
        void HoldReplicaFlying(uintptr_t replica) {
            __try {
                const uintptr_t state = *reinterpret_cast<const uintptr_t *>(replica + kAgentFlightState);
                if (state) {
                    *reinterpret_cast<uint8_t *>(state + kFlightFlag) = 1;
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
            }
        }
        std::atomic<uintptr_t> gLocalFlyingReplica {0}; // our flying form's replica

        double Seconds() {
            return static_cast<double>(GetTickCount64()) / 1000.0;
        }

        // --- The local player's form (main thread) ---
        enum class Phase { Off, Spawning, Attached };
        struct LocalForm {
            Phase phase = Phase::Off;
            FormSpec spec;
            double since           = 0.0;
            uintptr_t serverAgent  = 0; // the form's, once attached
            uintptr_t replica      = 0;
            bool humanoidScriptRun = false;
            // The camera from the form's size (section 8): measured on its drawn pose for a few seconds
            // after it is attached (the largest kept), and the Na'vi's once.
            float formHeight    = 0.0f;
            float naviHeight    = 0.0f;
            double measureUntil = 0.0;
        } gLocal;
        constexpr float kNaviHeight = 2.8f; // the Na'vi's standing capsule (human capsule trace: stand 2.80)

        // A non-humanoid form's camera from its drawn height (the replica's highest bone over its lowest).
        void MeasureLocalForm() {
            const float h = DrawnHeight(gLocal.replica);
            if (h < 0.3f || h > 30.0f || h < gLocal.formHeight + 0.05f) {
                return;
            }
            gLocal.formHeight = h;
            SetHumanCameraFormSize(gLocal.formHeight, gLocal.naviHeight);
        }
        uintptr_t gHiddenMount = 0; // our mount's client agent, hidden under a flying form
        std::mutex gLocalFormMutex; // gLocalForm: read by the core's replication (GetLocalForm)
        PlayerForm gLocalForm;

        void PublishLocal() {
            PlayerForm form;
            if (gLocal.phase != Phase::Off) {
                std::snprintf(form.config, sizeof(form.config), "%s", gLocal.spec.config.c_str());
                form.flags = gLocal.spec.flying ? PlayerForm::kFlying : 0;
                form.scale = gLocal.spec.capsuleHeight;
            }
            std::lock_guard lock(gLocalFormMutex);
            gLocalForm = form;
        }

        // The follow, capsule and camera of the form let go (the NPC itself stays: the caller decides).
        void DetachLocal() {
            if (gLocal.phase == Phase::Attached || FormFollowing()) {
                SetFormFollow(0, 0, 0);
            }
            SetFormFollowLift(0.0f);
            std::string why;
            if (HumanCapsuleOn()) {
                SetHumanCapsule(false, 1.0f, 1.0f, why);
            }
            SetHumanCameraScale(0.0f, 0.0f, 0.0f);
            SetHumanCameraFormSize(0.0f, 0.0f);
            gLocal.formHeight = gLocal.naviHeight = 0.0f;
            gLocal.measureUntil                   = 0.0;
            gLocal.serverAgent = gLocal.replica = 0;
            gLocal.humanoidScriptRun = false;
            gLocalFlyingReplica      = 0;
            gLocalGroundReplica      = 0;
        }

        // --- Remote players' forms ---
        struct RemoteWanted {
            PlayerForm form;
            FormSpec spec;
            std::vector<std::string> look; // Human.play clothes (short names, known here), empty: the config's own
        };
        std::mutex gRemoteMutex;
        std::map<uint64_t, RemoteWanted> gRemoteWanted;   // main thread writes (SetNativeForms)
        std::map<uint64_t, uintptr_t> gRemoteServerAgents; // the server thread publishes its form agents

        // Server thread only.
        struct RemoteServer {
            std::string config;
            std::vector<std::string> look; // what it was built wearing
            EntityGuid lookGuid;           // its entity, while a look is registered for it
            uintptr_t record = 0;
            uint64_t group[2] {};
            double failedAt  = 0.0;
        };
        std::map<uint64_t, RemoteServer> gRemoteServer;
        constexpr uint64_t kDriverKeyTag = 0xF0A0000000000000ull; // DriveNpcTo keys of form NPCs

        // Main thread only: what is laid over which player.
        struct RemoteShown {
            uintptr_t serverAgent   = 0;
            uintptr_t replica       = 0;
            uintptr_t hiddenReplica = 0; // the player's own character, hidden under the form
        };
        std::map<uint64_t, RemoteShown> gRemoteShown;

        // The replicas laid over another agent every frame, read by the animation hook (any client thread).
        struct Follower {
            std::atomic<uintptr_t> replica {0};
            std::atomic<uintptr_t> source {0};
            std::atomic<float> lift {0.0f};
            std::atomic<bool> flying {false};
        };
        std::array<Follower, 32> gFollowers;

        void SetFollower(uintptr_t replica, uintptr_t source, float lift, bool flying) {
            Follower *free = nullptr;
            for (auto &f : gFollowers) {
                if (f.replica.load() == replica) {
                    f.lift   = lift;
                    f.source = source;
                    f.flying = flying;
                    return;
                }
                if (!free && !f.replica.load()) {
                    free = &f;
                }
            }
            if (free) {
                free->flying  = flying;
                free->lift    = lift;
                free->source  = source;
                free->replica = replica;
            }
        }

        void DropFollower(uintptr_t replica) {
            for (auto &f : gFollowers) {
                if (replica && f.replica.load() == replica) {
                    f.replica = 0;
                    f.source  = 0;
                }
            }
        }

        void DespawnRemote(uint64_t playerId, RemoteServer &state) {
            ForgetNpcDriver(kDriverKeyTag | playerId);
            if (state.lookGuid.lo || state.lookGuid.hi) {
                SetEntityLook(state.lookGuid, {});
                state.lookGuid = {};
            }
            state.look.clear();
            if (state.record) {
                DespawnNpcGroup(state.group);
                Core::Trace("forms: player %llu's %s despawned", static_cast<unsigned long long>(playerId), state.config.c_str());
            }
            state.record = 0;
            state.config.clear();
        }
    } // namespace

    FormSpec FormSpecFor(const std::string &config, int flying, float scale) {
        FormSpec s;
        s.config = config;
        const bool amp       = Has(config, "ampsuit") || Has(config, "prototype_amp");
        const bool aircraft  = Has(config, "samson") || Has(config, "scorpion") || Has(config, "dragon") || Has(config, "helicopter") || Has(config, "wyvern") || Has(config, "valkyrie")
                              || Has(config, "human_flying");
        const bool flyer     = Has(config, "banshee") || Has(config, "ikran") || Has(config, "aerialpredator") || Has(config, "tetrapteron") || Has(config, "windray") || Has(config, "chiroptera")
                           || Has(config, "medusa") || Has(config, "stingbat");
        const bool human     = (Starts(config, "human_") || Starts(config, "rda_soldier")) && !amp && !aircraft && !Has(config, "turret");
        const bool small     = Has(config, "hexapede") || Has(config, "viperwolf") || Has(config, "meerdeer") || Has(config, "hyperdeer") || Has(config, "landbat") || Has(config, "crawler")
                           || Has(config, "hovercheetah") || Has(config, "_young");
        const bool big       = Has(config, "thanator") || Has(config, "direhorse") || Has(config, "hammerhead") || Has(config, "sturmbeest") || Has(config, "mastodon") || Has(config, "soundcolossus")
                         || Has(config, "gentlegiant") || Has(config, "armoredprey") || Has(config, "bully") || Has(config, "zakru");
        s.humanoid = human;
        s.flying   = flying >= 0 ? flying != 0 : (flyer || aircraft);
        if (human) {
            // The human path's own values (human_look.cpp: capsule human on, human_camera.cpp).
            s.capsuleHeight = 0.667f;
            s.capsuleRadius = 0.75f;
            s.cameraDistance = 1.0f;
            s.cameraHeight   = 0.65f;
            s.cameraShoulder = 0.85f;
            s.maxSpeed       = 6.5f;
            s.behind         = 1.0f;
        }
        else if (amp) {
            s.capsuleHeight = 1.15f;
            s.capsuleRadius = 1.6f;
            s.cameraDistance = 1.35f;
            s.cameraHeight   = 1.2f;
            s.cameraShoulder = 1.2f;
            s.maxSpeed       = 8.0f;
            s.behind         = 2.0f;
        }
        else if (aircraft) {
            s.capsuleHeight = 1.0f;
            s.capsuleRadius = 1.6f;
            s.cameraDistance = 2.6f;
            s.cameraHeight   = 1.8f;
            s.cameraShoulder = 0.0f;
            s.maxSpeed       = 25.0f;
            s.behind         = 4.0f;
            s.hover          = 5.0f;
        }
        else if (flyer) {
            s.capsuleHeight = 1.0f;
            s.capsuleRadius = 1.3f;
            s.cameraDistance = 1.7f;
            s.cameraHeight   = 1.25f;
            s.cameraShoulder = 0.5f;
            s.maxSpeed       = 20.0f;
            s.behind         = 2.5f;
            s.hover          = 2.5f;
        }
        else if (small) {
            s.capsuleHeight = 0.55f;
            s.capsuleRadius = 0.9f;
            s.cameraDistance = 0.8f;
            s.cameraHeight   = 0.45f;
            s.cameraShoulder = 0.4f;
            s.maxSpeed       = 12.0f;
            s.behind         = 1.2f;
        }
        else if (big) {
            s.capsuleHeight = 1.0f;
            s.capsuleRadius = 1.8f;
            s.cameraDistance = 1.6f;
            s.cameraHeight   = 1.1f;
            s.cameraShoulder = 0.9f;
            s.maxSpeed       = 15.0f;
            s.behind         = 3.0f;
        }
        if (scale > 0.0f) {
            // By hand: one size factor for the capsule and the camera.
            s.cameraFromSize = false;
            s.capsuleHeight  = scale;
            s.capsuleRadius  = scale;
            s.cameraDistance = std::max(0.6f, scale);
            s.cameraHeight   = scale;
            s.behind         = std::max(1.0f, scale * 1.5f);
        }
        // Sensible limits: a capsule much larger than the Na'vi's sticks in doors and cave mouths, one
        // much smaller lets the camera into walls.
        s.capsuleHeight  = Clamp(s.capsuleHeight, 0.35f, 1.3f);
        s.capsuleRadius  = Clamp(s.capsuleRadius, 0.5f, 2.0f);
        s.cameraDistance = Clamp(s.cameraDistance, 0.5f, 3.0f);
        s.cameraHeight   = Clamp(s.cameraHeight, 0.3f, 2.5f);
        s.cameraShoulder = Clamp(s.cameraShoulder, 0.0f, 1.5f);
        if (!s.flying) {
            s.hover = 0.0f;
        }
        else if (s.hover <= 0.0f) {
            s.hover = 2.0f; // flying forced on a ground config
        }
        return s;
    }

    std::string ResolveFormConfig(const std::string &name) {
        std::string lower;
        for (const char c : name) {
            lower += static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
        }
        for (const auto &[alias, config] : kAliases) {
            if (lower == alias) {
                return IsKnown(config) ? config : std::string();
            }
        }
        if (!ValidName(lower.c_str(), PlayerForm::kMaxConfig + 1)) {
            return {};
        }
        if (IsKnown(lower)) {
            return lower;
        }
        for (const char *prefix : {"wildlife_", "rda_", "human_"}) {
            if (IsKnown(prefix + lower)) {
                return prefix + lower;
            }
        }
        return {};
    }

    std::string PlayForm(const std::string &name, int flying, float scale) {
        if (!name.empty() && name[0] == '@') {
            return FormAnimationCommand(name);
        }
        const std::string config = ResolveFormConfig(name);
        if (config.empty()) {
            return "no NPC config '" + name + "' (form list: docs/design/forms.md)";
        }
        LocalPlayerState local;
        if (!ReadLocalPlayer(local)) {
            return "not in the world";
        }
        const FormSpec spec = FormSpecFor(config, flying, scale);
        // What was played before goes: a human (its follow and retarget), or another form.
        const bool hadHuman = ReleaseHumanForForm();
        if (hadHuman || RetargetFollowing()) {
            SetFormFollow(0, 0, 0); // follow off and retarget off, as "s rfollow off" + "retarget off"
        }
        DetachLocal();
        SetHumanPlayerLook({}, false); // no human parts on a creature (a human form wears its config's own look)
        SetHumanPlayerMotion(!spec.humanoid || spec.flying, spec.flying, spec.maxSpeed, spec.behind, spec.hover);
        SetHumanPlayerTame(true); // brain off, DoNothing, our faction (section 7)
        SetHumanPlayer(true, config);
        RespawnHumanPlayer(); // made again with this config (no effect when none is up)
        gLocal.phase = Phase::Spawning;
        gLocal.spec  = spec;
        gLocal.since = Seconds();
        PublishLocal();
        char line[256];
        std::snprintf(line, sizeof(line), "playing %s (%s%s; capsule x%.2f/%.2f, camera x%.2f/%.2f%s)", config.c_str(), spec.humanoid ? "humanoid, retargeted" : "own animation",
            spec.flying ? ", flying" : "", spec.capsuleHeight, spec.capsuleRadius, spec.cameraDistance, spec.cameraHeight, hadHuman ? "; the human goes" : "");
        Core::Trace("forms: %s", line);
        return line;
    }

    void StopForm() {
        if (gLocal.phase == Phase::Off) {
            return;
        }
        DetachLocal();
        SetHumanPlayerMotion(false, false, 0.0f, 0.0f, 0.0f);
        SetHumanPlayerTame(false);
        SetHumanPlayer(false, std::string());
        gLocal.phase = Phase::Off;
        PublishLocal();
        Core::Trace("forms: back to the Na'vi");
    }

    bool FormActive() {
        return gLocal.phase != Phase::Off;
    }

    std::string CurrentFormConfig() {
        return gLocal.phase != Phase::Off ? gLocal.spec.config : std::string();
    }

    Shared::Entities::PlayerForm GetLocalForm() {
        PlayerForm form;
        {
            std::lock_guard lock(gLocalFormMutex);
            form = gLocalForm;
        }
        // The human of Human.play is shown to the others as its config (its clothes: GetLocalHumanLook).
        if (!form.config[0]) {
            const std::string human = PlayedHumanConfig();
            std::snprintf(form.config, sizeof(form.config), "%s", human.c_str());
        }
        return form;
    }

    bool YieldFormToHuman() {
        if (gLocal.phase == Phase::Off) {
            return false;
        }
        DetachLocal();
        SetHumanPlayerMotion(false, false, 0.0f, 0.0f, 0.0f);
        SetHumanPlayerTame(false); // the Human.play human keeps its own brain, as before forms
        gLocal.phase = Phase::Off;
        PublishLocal();
        Core::Trace("forms: the human takes over from %s", gLocal.spec.config.c_str());
        return true;
    }

    void FormsFrame() {
        LocalPlayerState local;
        const bool inWorld = ReadLocalPlayer(local);
        UpdateFormAnimation(inWorld ? local.entity : 0);
        // --- Ours ---
        if (gLocal.phase != Phase::Off && inWorld) {
            const uintptr_t agent = HumanPlayerAgent();
            char name[128] {};
            const bool ours = agent && ReadAgentConfigName(agent, name, sizeof(name)) && gLocal.spec.config == name;
            if (gLocal.phase == Phase::Attached && (!ours || agent != gLocal.serverAgent)) {
                // Made again (its agent was lost, or it fell behind and the game replaced it): attached anew.
                Core::Trace("forms: %s's agent changed: attached again", gLocal.spec.config.c_str());
                DetachLocal();
                gLocal.phase = Phase::Spawning;
                gLocal.since = Seconds();
            }
            if (gLocal.phase == Phase::Spawning) {
                const uintptr_t replica = ours ? AnimatedAgentOfEntity(agent, local.entity) : 0;
                if (replica && (!gLocal.spec.humanoid || RetargetSkeletonReady(replica))) {
                    gLocal.serverAgent = agent;
                    gLocal.replica     = replica;
                    gLocal.phase       = Phase::Attached;
                    if (gLocal.spec.humanoid) {
                        // The human path as Human.play runs it (human_look.cpp AttachScript), on this replica.
                        char script[512];
                        std::snprintf(script, sizeof(script),
                            "let hum_c 0x%llx\n"
                            "retarget hum_c local 0.72\n"
                            "s rfollow human me\n"
                            "retarget switch weaponhand on\n"
                            "capsule human on %.3f %.3f\n",
                            static_cast<unsigned long long>(replica), gLocal.spec.capsuleHeight, gLocal.spec.capsuleRadius);
                        Core::LiveConsole::Submit(script);
                        gLocal.humanoidScriptRun = true;
                    }
                    else {
                        // The Na'vi's height while it is still drawn (hidden by the follow from now on).
                        const float navi    = DrawnHeight(local.entity);
                        gLocal.naviHeight   = navi > 1.5f && navi < 4.0f ? navi : kNaviHeight;
                        gLocal.formHeight   = 0.0f;
                        gLocal.measureUntil = Seconds() + 3.0;
                        SetFormFollow(replica, local.entity, agent);
                        gLocalGroundReplica = gLocal.spec.flying ? 0 : replica;
                        std::string why;
                        if (!SetHumanCapsule(true, gLocal.spec.capsuleHeight, gLocal.spec.capsuleRadius, why)) {
                            Core::Trace("forms: capsule not set: %s", why.c_str());
                        }
                    }
                    SetHumanCameraScale(gLocal.spec.cameraDistance, gLocal.spec.cameraHeight, gLocal.spec.cameraShoulder);
                    if (!gLocal.spec.humanoid && gLocal.spec.cameraFromSize) {
                        MeasureLocalForm(); // over the ratios above once read
                    }
                    gLocalFlyingReplica = gLocal.spec.flying ? replica : 0;
                    Core::Trace("forms: %s attached (server %p, replica %p)", gLocal.spec.config.c_str(), reinterpret_cast<void *>(agent), reinterpret_cast<void *>(replica));
                }
                else if (Seconds() - gLocal.since > 25.0) {
                    Core::Trace("forms: %s: no replica in 25 s (%s): back to the Na'vi", gLocal.spec.config.c_str(), agent ? "spawned, not drawn" : "not spawned");
                    StopForm();
                }
            }
            if (gLocal.phase == Phase::Attached && !gLocal.spec.humanoid && gLocal.spec.cameraFromSize && Seconds() < gLocal.measureUntil) {
                MeasureLocalForm();
            }
            if (gLocal.phase == Phase::Attached && !gLocal.spec.humanoid && !gLocal.spec.flying && gLocal.replica) {
                TraceReplicaAnimation(gLocal.replica, gLocal.spec.config.c_str());
            }
            if (gLocal.phase == Phase::Attached && gLocal.spec.flying) {
                // On foot it hovers above the Na'vi; riding (an ikran) it is where the Na'vi flies.
                SetFormFollowLift(GetLocalMount().mounted ? 0.0f : gLocal.spec.hover);
            }
        }
        // Riding with a flying form: our own ikran hidden under it (the hook that hides parked replicas).
        {
            const bool hide       = inWorld && gLocal.phase == Phase::Attached && gLocal.spec.flying && GetLocalMount().mounted;
            const uintptr_t mount = hide ? LocalMountAgent() : 0;
            if (gHiddenMount && gHiddenMount != mount) {
                SetReplicaHidden(gHiddenMount, false);
                gHiddenMount = 0;
            }
            if (mount && gHiddenMount != mount && SetReplicaHidden(mount, true)) {
                gHiddenMount = mount;
            }
        }
        // --- The others' ---
        std::map<uint64_t, uintptr_t> agents;
        {
            std::lock_guard lock(gRemoteMutex);
            agents = gRemoteServerAgents;
        }
        for (auto it = gRemoteShown.begin(); it != gRemoteShown.end();) {
            const auto found = agents.find(it->first);
            if (found == agents.end() || found->second != it->second.serverAgent) {
                DropFollower(it->second.replica);
                if (it->second.hiddenReplica) {
                    SetReplicaHidden(it->second.hiddenReplica, false);
                }
                it = gRemoteShown.erase(it);
                continue;
            }
            ++it;
        }
        for (const auto &[playerId, serverAgent] : agents) {
            RemoteShown &shown = gRemoteShown[playerId];
            shown.serverAgent  = serverAgent;
            uint64_t age       = 0;
            const uintptr_t player = ReplicaOfPlayer(playerId, &age);
            if (!player || age > 2000) {
                continue;
            }
            if (!shown.replica) {
                shown.replica = AnimatedAgentOfEntity(serverAgent, player);
                if (!shown.replica) {
                    continue;
                }
                Core::Trace("forms: player %llu's form drawn by %p over %p", static_cast<unsigned long long>(playerId), reinterpret_cast<void *>(shown.replica), reinterpret_cast<void *>(player));
            }
            float lift  = 0.0f;
            bool flying = false;
            {
                std::lock_guard lock(gRemoteMutex);
                const auto w = gRemoteWanted.find(playerId);
                flying       = w != gRemoteWanted.end() && w->second.spec.flying;
                lift         = flying && !RemoteMounted(playerId) ? w->second.spec.hover : 0.0f;
            }
            SetFollower(shown.replica, player, lift, flying);
            if (shown.hiddenReplica != player) {
                if (shown.hiddenReplica) {
                    SetReplicaHidden(shown.hiddenReplica, false);
                }
                SetReplicaHidden(player, true);
                shown.hiddenReplica = player;
            }
        }
    }

    std::vector<std::string> FormsInfo() {
        std::vector<std::string> lines;
        char line[256];
        if (gLocal.phase == Phase::Off) {
            lines.emplace_back("ours: the Na'vi");
        }
        else {
            const FormSpec &s = gLocal.spec;
            std::snprintf(line, sizeof(line), "ours: %s, %s; %s%s; capsule x%.2f/%.2f, camera x%.2f/%.2f/%.2f, %.0f m/s, %.1f m behind, hover %.1f m", s.config.c_str(),
                gLocal.phase == Phase::Attached ? "attached" : "spawning", s.humanoid ? "humanoid" : "own animation", s.flying ? ", flying" : "", s.capsuleHeight, s.capsuleRadius, s.cameraDistance,
                s.cameraHeight, s.cameraShoulder, s.maxSpeed, s.behind, s.hover);
            lines.emplace_back(line);
            if (gLocal.formHeight > 0.0f) {
                std::snprintf(line, sizeof(line), "ours: drawn height %.2f m (Na'vi %.2f m): camera from size", gLocal.formHeight, gLocal.naviHeight);
                lines.emplace_back(line);
            }
        }
        std::lock_guard lock(gRemoteMutex);
        for (const auto &[playerId, wanted] : gRemoteWanted) {
            const auto agent = gRemoteServerAgents.find(playerId);
            std::snprintf(line, sizeof(line), "player %llu: %s%s, agent %p", static_cast<unsigned long long>(playerId), wanted.form.config, wanted.spec.flying ? " (flying)" : "",
                reinterpret_cast<void *>(agent != gRemoteServerAgents.end() ? agent->second : 0));
            lines.emplace_back(line);
        }
        return lines;
    }

    bool SanitizeForm(PlayerForm &form) {
        form.config[PlayerForm::kMaxConfig] = '\0';
        if (!form.config[0]) {
            form = PlayerForm {};
            return true;
        }
        if (!ValidName(form.config, sizeof(form.config)) || !IsKnown(form.config)) {
            form = PlayerForm {};
            return false;
        }
        form.flags &= PlayerForm::kFlying;
        if (!std::isfinite(form.scale) || form.scale < 0.0f || form.scale > 4.0f) {
            form.scale = 0.0f;
        }
        return true;
    }

    void SetNativeForms(std::vector<std::pair<uint64_t, PlayerForm>> forms) {
        SetNativeForms(std::move(forms), {});
    }

    void SetNativeForms(std::vector<std::pair<uint64_t, PlayerForm>> forms, std::vector<std::pair<uint64_t, Shared::Entities::PlayerHumanLook>> humanLooks) {
        std::map<uint64_t, Shared::Entities::PlayerHumanLook> looks;
        for (auto &[playerId, look] : humanLooks) {
            if (look.count) {
                looks[playerId] = look;
            }
        }
        std::map<uint64_t, RemoteWanted> wanted;
        for (auto &[playerId, form] : forms) {
            if (!SanitizeForm(form)) {
                static int traces = 0;
                if (traces++ < 8) {
                    Core::Trace("forms: player %llu's form refused (not a known config)", static_cast<unsigned long long>(playerId));
                }
            }
            if (form.config[0]) {
                RemoteWanted &w = wanted[playerId];
                w.form          = form;
                w.spec          = FormSpecFor(form.config, (form.flags & PlayerForm::kFlying) ? 1 : 0, 0.0f);
                // Clothes on humans only (a look sent with a creature is ignored).
                if (const auto look = looks.find(playerId); look != looks.end() && w.spec.humanoid) {
                    if (!look->second.Sanitize()) {
                        static int traces = 0;
                        if (traces++ < 8) {
                            Core::Trace("forms: player %llu's human look had invalid part names (dropped)", static_cast<unsigned long long>(playerId));
                        }
                    }
                    w.look = KnownLookParts(look->second);
                }
            }
        }
        std::lock_guard lock(gRemoteMutex);
        gRemoteWanted.swap(wanted);
    }

    void FormsServerTick(uintptr_t worldOwner) {
        std::map<uint64_t, RemoteWanted> wanted;
        {
            std::lock_guard lock(gRemoteMutex);
            wanted = gRemoteWanted;
        }
        const double now = Seconds();
        for (auto it = gRemoteServer.begin(); it != gRemoteServer.end();) {
            const auto w = wanted.find(it->first);
            // A new config or new clothes: made again (a look is read when the replica is built). A spawn
            // that failed keeps what it tried, so that the same is retried after 10 s, not every tick.
            if (w == wanted.end() || it->second.config != w->second.form.config || it->second.look != w->second.look) {
                DespawnRemote(it->first, it->second);
                it = gRemoteServer.erase(it);
                continue;
            }
            ++it;
        }
        std::map<uint64_t, uintptr_t> agents;
        for (const auto &[playerId, w] : wanted) {
            RemotePlayerPose pose;
            if (!PoseOfPlayer(playerId, pose)) {
                continue;
            }
            RemoteServer &state = gRemoteServer[playerId];
            uintptr_t agent     = state.record ? NpcAgent(state.record) : 0;
            if (state.record && !agent) {
                Core::Trace("forms: player %llu's %s is gone: spawned again", static_cast<unsigned long long>(playerId), state.config.c_str());
                DespawnRemote(playerId, state);
            }
            if (!state.record) {
                if (state.failedAt > 0.0 && now - state.failedAt < 10.0) {
                    continue;
                }
                uintptr_t record      = 0;
                const uintptr_t spawned = SpawnNpcAt(w.form.config, pose.position, pose.heading, &record);
                if (!record || !ReadNpcGroup(record, state.group)) {
                    state.failedAt = now;
                    state.config   = w.form.config;
                    state.look     = w.look;
                    Core::Trace("forms: player %llu's %s could not be spawned", static_cast<unsigned long long>(playerId), w.form.config);
                    continue;
                }
                state.record   = record;
                state.config   = w.form.config;
                state.look     = w.look;
                state.failedAt = 0.0;
                // Its clothes in the same server tick, before the client builds the replica (as our own
                // human's: server_world.cpp, human player spawn).
                const char *dressed = "";
                if (!w.look.empty()) {
                    EntityGuid guid;
                    if (spawned && ReadEntityGuid(spawned, &guid) && SetEntityLook(guid, ExpandLookParts(w.look))) {
                        state.lookGuid = guid;
                        dressed        = " (with its player's clothes)";
                    }
                    else {
                        dressed = " (its player's clothes NOT set)";
                    }
                }
                Core::Trace("forms: player %llu shown as %s%s", static_cast<unsigned long long>(playerId), state.config.c_str(), dressed);
                continue; // its agent on the next tick
            }
            DisableFollowerPhantoms(agent);
            // Under our control and friendly, as our own form (no wandering, fleeing or shooting).
            TameFormNpc(agent, state.record, worldOwner);
            if (w.spec.flying) {
                ForgetNpcDriver(kDriverKeyTag | playerId);
                const float at[3] {pose.position[0], pose.position[1] + (RemoteMounted(playerId) ? 0.0f : w.spec.hover), pose.position[2]};
                PlaceAgent(agent, at, pose.heading);
                DriveFormFlight(agent, at, pose.heading);
            }
            else {
                NpcPose target;
                std::memcpy(target.position, pose.position, sizeof(target.position));
                target.heading     = pose.heading;
                target.velocity[0] = pose.velocity[0];
                target.velocity[1] = pose.velocity[1];
                DriveFormNpcTo(kDriverKeyTag | playerId, state.record, target, w.spec.behind, w.spec.maxSpeed);
            }
            agents[playerId] = agent;
        }
        std::lock_guard lock(gRemoteMutex);
        gRemoteServerAgents.swap(agents);
    }

    void DriveFormFlight(uintptr_t agent, const float at[3], float heading) {
        (void)at;
        (void)heading;
        // As the take-off action's Update (0x141344050 old) switches an NPC to flight: the flight flag,
        // the nav layer 1 and the record's layer (docs/design/forms.md 3). Again whenever the flag dropped.
        const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        __try {
            const uintptr_t state = *reinterpret_cast<const uintptr_t *>(agent + kAgentFlightState);
            if (!state || *reinterpret_cast<const uint8_t *>(state + kFlightFlag) == 1) {
                return;
            }
            *reinterpret_cast<uint8_t *>(state + kFlightFlag) = 1;
            const int layer     = 1;
            const uintptr_t npc = *reinterpret_cast<const uintptr_t *>(agent + kAgentNpc);
            if (npc) {
                reinterpret_cast<void(__fastcall *)(uintptr_t, const int *)>(base + kSetNavLayerRva)(npc + kNpcNavQuery, &layer);
            }
            const uintptr_t record = reinterpret_cast<uintptr_t(__fastcall *)(uintptr_t)>(base + kAgentToRecordRva)(agent);
            if (record) {
                *reinterpret_cast<int *>(record + kRecordNavLayer) = layer;
            }
            static int traces = 0;
            if (traces++ < 16) {
                Core::Trace("forms: %p put in flight (npc %p, record %p)", reinterpret_cast<void *>(agent), reinterpret_cast<void *>(npc), reinterpret_cast<void *>(record));
            }
        }
        __except (AVATARMP_EXCEPT) {
        }
    }

    void FormsBeforeUpdate(uintptr_t agent) {
        if (!agent) {
            return;
        }
        if (agent == AnimTarget()) {
            ApplyFormAnimation(agent);
        }
        if (agent == gLocalFlyingReplica.load(std::memory_order_relaxed)) {
            HoldReplicaFlying(agent);
            return;
        }
        for (auto &f : gFollowers) {
            if (f.replica.load(std::memory_order_relaxed) != agent) {
                continue;
            }
            if (f.flying.load(std::memory_order_relaxed)) {
                HoldReplicaFlying(agent);
            }
            float at[3] {}, heading = 0.0f;
            if (ReadPlace(f.source.load(), at, &heading)) {
                at[1] += f.lift.load(std::memory_order_relaxed);
                PlaceEntity(agent, at, heading);
            }
            return;
        }
    }

    void FormsAfterUpdate(uintptr_t agent) {
        if (!agent) {
            return;
        }
        for (auto &f : gFollowers) {
            if (f.replica.load(std::memory_order_relaxed) != agent) {
                continue;
            }
            float at[3] {}, heading = 0.0f;
            if (ReadPlace(f.source.load(), at, &heading)) {
                at[1] += f.lift.load(std::memory_order_relaxed);
                PlaceEntity(agent, at, heading);
            }
            DisableFollowerPhantoms(agent);
            return;
        }
    }
} // namespace AvatarMP::Game
