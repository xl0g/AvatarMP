#include <utils/safe_win32.h>

#include "puppet_animation.h"
#include "player_clone.h"

#include "patterns.h"
#include "server_world.h"

#include "core/profile.h"
#include "core/trace.h"

#include <MinHook.h>

#include <algorithm>
#include <atomic>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace AvatarMP::Game {
    namespace {
        // ClientNPCController::Update(controller); the controller's agent is at +0x5A0.
        using ControllerUpdate_t                  = void(__fastcall *)(uintptr_t);
        ControllerUpdate_t ControllerUpdate_original = nullptr;

        constexpr uintptr_t kControllerAgent   = 0x5A0;
        constexpr uintptr_t kNpcVarsVtableRva  = 0x633CB88;
        constexpr uintptr_t kEntityPosition    = 0x94;
        // Offsets in the NPC animation-variable object (docs/re/animation.md).
        constexpr uintptr_t kSpeedMode         = 0x1154; // int: 1 idle, 2 walk, 3 run, 4 sprint (candidate)
        constexpr uintptr_t kIdealSpeed        = 0x2354;
        constexpr uintptr_t kEntrySpeed        = 0x2314;
        constexpr uintptr_t kExitSpeed         = 0x2334;
        constexpr uintptr_t kMovementSpeed     = 0x2F4;
        constexpr uintptr_t kRateOfTurn        = 0x314;
        constexpr uintptr_t kAngularSpeed      = 0x28CC;
        constexpr uintptr_t kMovementDirection = 0x282C;
        constexpr uintptr_t kLookAhead         = 0x2854;
        constexpr uintptr_t kFacingDirection   = 0x287C;
        constexpr uintptr_t kTimeToAnimDriven  = 0x2394;
        constexpr uintptr_t kIsGrounded        = 0x28EC;
        constexpr uintptr_t kSpeedModeOther    = 0x24;
        constexpr uintptr_t kMotionType        = 0x4C;

        uintptr_t gBase = 0;
        std::atomic_bool gEnabled {true};
        // Movement only (speed, direction, turn): no crouch/jump state requests (human puppets
        // crouched and aimed with them).
        std::atomic_bool gMotionOnly {false};

        // Poses for the hook: two buffers, the one readers use is flipped after the other is
        // written. A reader racing a flip at worst sees a pose one frame old.
        constexpr size_t kMaxPoses = 32;
        struct PoseBuffer {
            RemotePlayerPose poses[kMaxPoses];
            size_t count = 0;
        };
        PoseBuffer gPoseBuffers[2];
        std::atomic<int> gActiveBuffer {0};
        std::atomic<size_t> gPoseCount {0};

        // A remote player's movement as this client sees it, smoothed.
        struct Motion {
            float lastPosition[3] {};
            float lastHeading = 0.0f;
            LARGE_INTEGER lastAt {};
            float velocity[2] {}; // x, z
            float speed   = 0.0f;
            float yawRate = 0.0f;
            bool known    = false;
        };
        // Guarded reads and writes: no C++ objects in these functions.
        uintptr_t NpcVars(uintptr_t agent) {
            __try {
                const uintptr_t anim    = *reinterpret_cast<const uintptr_t *>(agent + 0x1A8);
                const uintptr_t manager = anim ? *reinterpret_cast<const uintptr_t *>(anim + 0x508) : 0;
                const uintptr_t vars    = manager ? *reinterpret_cast<const uintptr_t *>(manager + 0x18) : 0;
                return vars && *reinterpret_cast<const uintptr_t *>(vars) == gBase + kNpcVarsVtableRva ? vars : 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return 0;
            }
        }

        bool ReadPointer(uintptr_t address, uintptr_t *out) {
            __try {
                *out = *reinterpret_cast<const uintptr_t *>(address);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        bool ReadAgentPosition(uintptr_t agent, float *out) {
            __try {
                std::memcpy(out, reinterpret_cast<const void *>(agent + kEntityPosition), sizeof(float) * 3);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        struct VarsSnapshot {
            int speedMode, speedModeOther, motionType;
            float ideal, entry, exit, movement, rateOfTurn, angular, toAnimDriven;
            float direction[3];
            uint8_t grounded;
        };

        bool ReadVars(uintptr_t vars, VarsSnapshot *out) {
            __try {
                const auto f = [vars](uintptr_t offset) {
                    return *reinterpret_cast<const float *>(vars + offset);
                };
                out->speedMode      = *reinterpret_cast<const int *>(vars + kSpeedMode);
                out->speedModeOther = *reinterpret_cast<const int *>(vars + kSpeedModeOther);
                out->motionType     = *reinterpret_cast<const int *>(vars + kMotionType);
                out->ideal          = f(kIdealSpeed);
                out->entry          = f(kEntrySpeed);
                out->exit           = f(kExitSpeed);
                out->movement       = f(kMovementSpeed);
                out->rateOfTurn     = f(kRateOfTurn);
                out->angular        = f(kAngularSpeed);
                out->toAnimDriven   = f(kTimeToAnimDriven);
                std::memcpy(out->direction, reinterpret_cast<const void *>(vars + kMovementDirection), sizeof(out->direction));
                out->grounded = *reinterpret_cast<const uint8_t *>(vars + kIsGrounded);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        bool WriteVars(uintptr_t vars, const Motion *motion, float heading) {
            __try {
                // As a walking game NPC has them: SpeedMode +0x24 = 2 and MotionType +0x4C = 1 while
                // it moves (0 and 0 at rest); the +0x1154 "NPC speed" stays 0.
                const float s     = motion->speed;
                const bool moving = s > 0.3f;
                float dir[3] {0.0f, 0.0f, 0.0f};
                if (s > 0.05f) {
                    dir[0] = motion->velocity[0] / s;
                    dir[2] = motion->velocity[1] / s;
                }
                const float facing[3] {std::sin(heading), 0.0f, std::cos(heading)};
                const float degrees = motion->yawRate * 57.29578f;
                *reinterpret_cast<int *>(vars + kSpeedModeOther)   = moving ? 2 : 0;
                // Human puppets (movement only): the NPC speed mode too (1 idle, 2 walk, 3 run, 4
                // sprint), which Na'vi NPCs leave at 0 but human ones may read.
                if (gMotionOnly.load(std::memory_order_relaxed)) {
                    *reinterpret_cast<int *>(vars + kSpeedMode) = !moving ? 1 : (s < 2.0f ? 2 : (s < 5.5f ? 3 : 4));
                }
                *reinterpret_cast<int *>(vars + kMotionType)       = moving ? 1 : 0;
                *reinterpret_cast<float *>(vars + kIdealSpeed)     = s;
                *reinterpret_cast<float *>(vars + kEntrySpeed)     = s;
                *reinterpret_cast<float *>(vars + kExitSpeed)      = s;
                *reinterpret_cast<float *>(vars + kMovementSpeed)  = s;
                std::memcpy(reinterpret_cast<void *>(vars + kMovementDirection), dir, sizeof(dir));
                std::memcpy(reinterpret_cast<void *>(vars + kLookAhead), dir, sizeof(dir));
                std::memcpy(reinterpret_cast<void *>(vars + kFacingDirection), facing, sizeof(facing));
                *reinterpret_cast<float *>(vars + kAngularSpeed)    = degrees;
                *reinterpret_cast<float *>(vars + kRateOfTurn)      = degrees;
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        // Actions on the NPC graph (docs/re/actions.md). Crouch: "NPC Position" +0x112C (1 Stand,
        // 2 Kneel) and NPCIsCrouching +0x292C. The NPC vars have no jump or air flag: a jump is tried
        // as a named state request, RequestAnimState(manager, name), as the script node "Agent Play
        // Animation State" does.
        constexpr uintptr_t kNpcPosition    = 0x112C;
        constexpr uintptr_t kNpcIsCrouching = 0x292C;
        constexpr uintptr_t kRequestAnimStateRva = 0x3D85E20;
        using RequestAnimState_t = void(__fastcall *)(uintptr_t, const char *);

        bool ReadCrouch(uintptr_t vars, int *position, uint8_t *crouching) {
            __try {
                *position  = *reinterpret_cast<const int32_t *>(vars + kNpcPosition);
                *crouching = *reinterpret_cast<const uint8_t *>(vars + kNpcIsCrouching);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }
        bool WriteCrouch(uintptr_t vars, bool crouched) {
            __try {
                *reinterpret_cast<int32_t *>(vars + kNpcPosition)    = crouched ? 2 : 1;
                *reinterpret_cast<uint8_t *>(vars + kNpcIsCrouching) = crouched ? 1 : 0;
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }
        bool RequestState(uintptr_t agent, const char *name) {
            __try {
                const uintptr_t anim    = *reinterpret_cast<const uintptr_t *>(agent + 0x1A8);
                const uintptr_t manager = anim ? *reinterpret_cast<const uintptr_t *>(anim + 0x508) : 0;
                if (!manager) {
                    return false;
                }
                reinterpret_cast<RequestAnimState_t>(gBase + kRequestAnimStateRva)(manager, name);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        void TraceVars(const char *who, uintptr_t agent, const VarsSnapshot &v) {
            Core::Trace("anim %s %p: mode %d (other %d, motion %d), ideal %.2f entry %.2f exit %.2f moving %.2f, turn %.1f/%.1f deg/s, dir %.2f %.2f %.2f, to-anim %.2f, grounded %u", who, reinterpret_cast<void *>(agent),
                v.speedMode, v.speedModeOther, v.motionType, v.ideal, v.entry, v.exit, v.movement, v.rateOfTurn, v.angular, v.direction[0], v.direction[1], v.direction[2], v.toAnimDriven, v.grounded);
        }

        std::mutex gPhantomMutex;
        std::string gPhantomless;
        std::atomic<int> gPhantomlessVersion {0};

        // 0x143DC1430(comp, false): the active key's phantom bodies out of the physics world.
        bool PhantomsOff(uintptr_t controller) {
            __try {
                const uintptr_t comp = *reinterpret_cast<const uintptr_t *>(controller + 0x588);
                if (!comp || *reinterpret_cast<const int *>(comp + 0xA0) == -1 || *reinterpret_cast<const uintptr_t *>(comp + 0xA8) != 0) {
                    return false;
                }
                using Enable_t = void(__fastcall *)(uintptr_t, bool);
                reinterpret_cast<Enable_t>(gBase + 0x3DC1430)(comp, false);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        void __fastcall ControllerUpdate(uintptr_t controller) {
            ControllerUpdate_original(controller);
            Core::ProfileScope scope(Core::ProfileSlot::NpcHook);
            // Every NPC the client updates, for the census (player_clone.h).
            if (uintptr_t agent = 0; ReadPointer(controller + kControllerAgent, &agent) && agent) {
                NoteAnimatedAgent(agent);
            }

            // Play as human: our puppet's phantoms off, every frame (the game puts them back).
            if (const int version = gPhantomlessVersion.load(std::memory_order_relaxed); version > 0) {
                static const bool enableOk = *reinterpret_cast<const uint64_t *>(gBase + 0x3DC1430) == 0x6C894818245C8948ULL;
                uintptr_t npc = 0;
                if (enableOk && ReadPointer(controller + kControllerAgent, &npc) && npc) {
                    thread_local std::unordered_map<uintptr_t, std::pair<int, bool>> phantomless;
                    auto &entry = phantomless[npc];
                    if (entry.first != version) {
                        char name[96] {};
                        std::string wanted;
                        {
                            std::lock_guard lock(gPhantomMutex);
                            wanted = gPhantomless;
                        }
                        entry = {version, ReadAgentConfigName(npc, name, sizeof(name)) && wanted == name};
                        if (entry.second) {
                            Core::Trace("human: puppet %p (%s): phantoms off every frame", reinterpret_cast<void *>(npc), name);
                        }
                    }
                    if (entry.second) {
                        PhantomsOff(controller);
                    }
                }
            }

            uintptr_t agent = 0;
            float where[3] {};
            if (!ReadPointer(controller + kControllerAgent, &agent) || !agent || !ReadAgentPosition(agent, where)) {
                return;
            }
            // No remote player: nothing to do, and nothing to slow the NPC update down.
            if (gPoseCount.load(std::memory_order_relaxed) == 0) {
                return;
            }
            const uintptr_t vars = NpcVars(agent);
            if (!vars) {
                return;
            }

            static std::atomic_bool threadTraced {false};
            if (!threadTraced.exchange(true)) {
                Core::Trace("anim: NPC controller update on thread %lu", GetCurrentThreadId());
            }

            // Is this one of ours? The character of a remote player stands on that player's pose.
            // Which player this character shows: remembered per character once found (each thread
            // that updates NPCs keeps its own table), found by standing on a player's pose.
            thread_local std::unordered_map<uintptr_t, uint64_t> known;
            RemotePlayerPose found {};
            const RemotePlayerPose *mine = nullptr;
            const PoseBuffer &buffer     = gPoseBuffers[gActiveBuffer.load(std::memory_order_acquire)];
            const auto close             = [&where](const RemotePlayerPose &pose, float metres) {
                const float dx = pose.position[0] - where[0], dz = pose.position[2] - where[2];
                return dx * dx + dz * dz < metres * metres;
            };
            if (const auto it = known.find(agent); it != known.end()) {
                for (size_t i = 0; i < buffer.count && i < kMaxPoses; ++i) {
                    if (buffer.poses[i].playerId == it->second && close(buffer.poses[i], 5.0f)) {
                        found = buffer.poses[i];
                        mine  = &found;
                    }
                }
                if (!mine) {
                    known.erase(it); // gone, or this agent is now something else
                }
            }
            if (!mine) {
                for (size_t i = 0; i < buffer.count && i < kMaxPoses; ++i) {
                    if (close(buffer.poses[i], 1.5f)) {
                        found        = buffer.poses[i];
                        mine         = &found;
                        known[agent] = found.playerId;
                        break;
                    }
                }
            }

            static ULONGLONG lastPuppetTrace = 0, lastReferenceTrace = 0;
            static int puppetTraces = 0, referenceTraces = 0;
            const ULONGLONG now = GetTickCount64();
            VarsSnapshot snapshot {};
            if (!mine) {
                // A game NPC: one walking nearby is the reference for what a real walk looks like.
                if (referenceTraces < 40 && now - lastReferenceTrace >= 1000 && ReadVars(vars, &snapshot) && snapshot.movement > 0.5f) {
                    lastReferenceTrace = now;
                    ++referenceTraces;
                    TraceVars("game NPC", agent, snapshot);
                }
                return;
            }
            // The motion of the pose as shown, worked out once a frame where the pose is sampled.
            Motion motion;
            motion.velocity[0] = mine->velocity[0];
            motion.velocity[1] = mine->velocity[1];
            motion.speed       = std::sqrt(motion.velocity[0] * motion.velocity[0] + motion.velocity[1] * motion.velocity[1]);
            motion.yawRate     = mine->yawRate;
            if (puppetTraces < 60 && now - lastPuppetTrace >= 1000 && ReadVars(vars, &snapshot)) {
                lastPuppetTrace = now;
                ++puppetTraces;
                TraceVars("puppet before", agent, snapshot);
                Core::Trace("anim puppet %llu: pose %.2f %.2f %.2f, character %.2f %.2f %.2f, speed %.2f, velocity %.2f %.2f, yaw rate %.2f rad/s, driving %s", static_cast<unsigned long long>(mine->playerId), mine->position[0],
                    mine->position[1], mine->position[2], where[0], where[1], where[2], motion.speed, motion.velocity[0], motion.velocity[1], motion.yawRate, gEnabled ? "on" : "off");
            }
            // What is shown: the replica the client draws stands on the pose itself, rather than
            // wherever the game's own copy from its server has got to.
            // The walk itself moves the character (root motion); it is brought back onto the pose
            // gradually, so walk and correction do not take turns. Far off, it is put there at once.
            float target[3] {mine->position[0], mine->position[1], mine->position[2]};
            const float ex = target[0] - where[0], ey = target[1] - where[1], ez = target[2] - where[2];
            // (Our own human puppet: exactly on our pose, which is exact here; easing it in fought the
            // server's replicated position and stuttered.)
            if (!gMotionOnly.load(std::memory_order_relaxed) && ex * ex + ey * ey + ez * ez < 2.0f * 2.0f) {
                constexpr float kCorrection = 0.25f; // of the remaining gap, per update
                target[0] = where[0] + ex * kCorrection;
                target[1] = where[1] + ey * kCorrection;
                target[2] = where[2] + ez * kCorrection;
            }
            static std::atomic_bool placeFailed {false};
            if (!PlaceEntity(agent, target, mine->heading) && !placeFailed.exchange(true)) {
                Core::Trace("anim: placing the replica %p failed", reinterpret_cast<void *>(agent));
            }
            if (gEnabled.load(std::memory_order_relaxed)) {
                WriteVars(vars, &motion, mine->heading);
                // Crouch, and the jump as named states on each change of the player's air state.
                thread_local std::unordered_map<uintptr_t, uint32_t> lastState;
                const uint32_t state = mine->crouched | (mine->airType << 8) | (mine->traversal << 16) | (static_cast<uint32_t>(mine->jumps & 0xFF) << 24);
                auto &last           = lastState[agent];
                if (last != state && !gMotionOnly.load(std::memory_order_relaxed)) {
                    const uint8_t lastAir = static_cast<uint8_t>(last >> 8);
                    int position          = -1;
                    uint8_t crouching     = 0;
                    ReadCrouch(vars, &position, &crouching);
                    const char *request = nullptr;
                    if (lastAir == 0 && mine->airType != 0) {
                        request = "Falling";
                    }
                    else if (lastAir != 0 && mine->airType == 0) {
                        request = "Landing";
                    }
                    const bool sent = request && RequestState(agent, request);
                    Core::Trace("anim actions %p: player crouched %u air %u traversal %u jump #%u; character position %d crouching %u; state %s %s", reinterpret_cast<void *>(agent), mine->crouched, mine->airType,
                        mine->traversal, mine->jumps, position, crouching, request ? request : "-", request ? (sent ? "requested" : "failed") : "");
                    last = state;
                }
                WriteCrouch(vars, mine->crouched != 0);
            }
        }
    } // namespace

    bool InitPuppetAnimation() {
        gBase             = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        const auto target = FindPattern("48 8B C4 53 56 48 81 EC 98 00 00 00 8B");
        if (target != gBase + 0x3AEA670) {
            Core::Trace("anim: ClientNPCController::Update found at %p, expected %p: not hooked", reinterpret_cast<void *>(target), reinterpret_cast<void *>(gBase + 0x3AEA670));
            return false;
        }
        const auto status = MH_CreateHook(reinterpret_cast<void *>(target), reinterpret_cast<LPVOID>(&ControllerUpdate), reinterpret_cast<void **>(&ControllerUpdate_original));
        if (status == MH_OK) {
            MH_EnableHook(reinterpret_cast<void *>(target));
        }
        Core::Trace("anim: ClientNPCController::Update at %p hooked: %s", reinterpret_cast<void *>(target), status == MH_OK ? "yes" : "no");
        return status == MH_OK;
    }

    void SetPhantomlessConfig(const std::string &config) {
        {
            std::lock_guard lock(gPhantomMutex);
            if (gPhantomless == config) {
                return;
            }
            gPhantomless = config;
        }
        static int version = 0;
        gPhantomlessVersion = config.empty() ? 0 : ++version;
    }

    void PublishAnimationPoses(const RemotePlayerPose *poses, size_t count) {
        const int next      = 1 - gActiveBuffer.load(std::memory_order_relaxed);
        PoseBuffer &buffer  = gPoseBuffers[next];
        buffer.count        = std::min(count, kMaxPoses);
        for (size_t i = 0; i < buffer.count; ++i) {
            buffer.poses[i] = poses[i];
        }
        gActiveBuffer.store(next, std::memory_order_release);
        gPoseCount.store(buffer.count, std::memory_order_relaxed);
    }

    void SetPuppetAnimation(bool enabled) {
        gEnabled = enabled;
    }

    void SetPuppetMotionOnly(bool motionOnly) {
        gMotionOnly = motionOnly;
    }
} // namespace AvatarMP::Game
