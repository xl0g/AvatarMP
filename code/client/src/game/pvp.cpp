#include <utils/safe_win32.h>

#include "pvp.h"

#include "patterns.h"

#include "core/crash.h"
#include "core/trace.h"

#include <MinHook.h>

#include <algorithm>
#include <atomic>
#include <intrin.h>
#include <cmath>
#include <cstring>
#include <mutex>
#include <unordered_map>

namespace AvatarMP::Game {
    namespace {
        uintptr_t gBase = 0;
        using SetHealth_t = void(__fastcall *)(uintptr_t, float, uint8_t);
        using Kill_t      = void(__fastcall *)(uintptr_t);
        SetHealth_t gSetHealth = nullptr;
        using SetDowned_t      = void(__fastcall *)(uintptr_t, float);
        SetDowned_t gSetDowned = nullptr;
        // When we last hit another player's character (any hit by our player: hitscan or projectile).
        // Per character agent: when our player last hit it (hitscan target or projectile hit).
        std::mutex gHitOnMutex;
        std::unordered_map<uintptr_t, ULONGLONG> gHitOn;
        void NoteHitOn(uintptr_t agent) {
            if (agent) {
                std::lock_guard lock(gHitOnMutex);
                gHitOn[agent] = GetTickCount64();
            }
        }
        bool HitFlag(uintptr_t shot) {
            __try {
                return *reinterpret_cast<const uint8_t *>(shot + 0x189) != 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }
        uintptr_t AgentOfHandle(uintptr_t holder);
        bool HitLatelyBy(uintptr_t agent) {
            std::lock_guard lock(gHitOnMutex);
            const auto it = gHitOn.find(agent);
            return it != gHitOn.end() && GetTickCount64() - it->second < 1500;
        }
        // Per character: when it was last brought back to life.
        std::unordered_map<uintptr_t, ULONGLONG> gRevivedAt;
        Kill_t gKill           = nullptr;

        std::mutex gMutex;
        float gLocalHealth = -1.0f;
        float gLocalMax    = 0.0f;
        float gTaken       = 0.0f;
        std::vector<std::pair<uint64_t, float>> gDealt;
        // Per character: the health we last set it to (what its player reported).
        std::unordered_map<uintptr_t, float> gMirrored;
        std::unordered_map<uint64_t, ULONGLONG> gHitAt;
        // Characters that died here (their body is gone on the client: never used again).
        std::vector<uintptr_t> gDiedAgents;
        // Players whose character is dead here (until they report health again).
        std::unordered_map<uint64_t, bool> gDead;

        // Our server agent and our characters of other players, for the relation hooks below.
        std::atomic<uintptr_t> gLocalAgent {0};
        std::mutex gAgentsMutex;
        std::vector<uintptr_t> gCharacterAgents;

        std::atomic_bool gPvpOn {true}; // the server's rules (SetPvpRules)

        bool IsPvpPair(uintptr_t a, uintptr_t b) {
            if (!gPvpOn.load(std::memory_order_relaxed)) {
                return false;
            }
            const uintptr_t local = gLocalAgent.load();
            if (!local || a == b || (a != local && b != local)) {
                return false;
            }
            const uintptr_t other = a == local ? b : a;
            std::lock_guard lock(gAgentsMutex);
            for (const auto agent : gCharacterAgents) {
                if (agent == other) {
                    return true;
                }
            }
            return false;
        }

        // Server agent relations (vtable 0x145975C38, docs/re/weapons.md 6.1): players are friends
        // (same faction, and our characters of others share our party), which skips the damage of
        // a hit. Between us and another player's character they are enemies instead.
        using Relation_t = bool(__fastcall *)(uintptr_t, uintptr_t);
        Relation_t IsFriendly_original = nullptr;
        std::atomic<int> gRelationTraces {0};

        bool __fastcall IsFriendly(uintptr_t self, uintptr_t other) {
            if (IsPvpPair(self, other)) {
                if (gRelationTraces.fetch_add(1) < 5) {
                    Core::Trace("pvp: %p and %p are enemies (friendly check)", reinterpret_cast<void *>(self), reinterpret_cast<void *>(other));
                }
                return false;
            }
            return IsFriendly_original(self, other);
        }

        // (Hostile between players: not answered, every hit then did 0 damage, 2026-11-17.)

        // A handle holder's agent (handle at the holder, agent at handle+0x28).
        uintptr_t AgentOfHandle(uintptr_t holder) {
            __try {
                const uintptr_t handle = *reinterpret_cast<const uintptr_t *>(holder);
                return handle ? *reinterpret_cast<const uintptr_t *>(handle + 0x28) : 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return 0;
            }
        }

        using Pass12_t = uintptr_t(__fastcall *)(uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t);
        // The cast of a projectile (0x1428BE4A0): our arrows' end checked against the characters.
        Pass12_t Filter_original = nullptr;

        void CheckArrowHit(uintptr_t projectile, uintptr_t results, uintptr_t outIndex);

        uintptr_t __fastcall Filter(uintptr_t a1, uintptr_t a2, uintptr_t a3, uintptr_t a4, uintptr_t a5, uintptr_t a6, uintptr_t a7, uintptr_t a8, uintptr_t a9, uintptr_t a10, uintptr_t a11, uintptr_t a12) {
            const uintptr_t result = Filter_original(a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12);
            CheckArrowHit(a2, a5, a7);
            return result;
        }

        // Client agents (vtable 0x146193A80) use the plain faction checks (0x141DABA30 friendly,
        // 0x141DABAB0 hostile): between our replica and another player's, the shooter's game
        // skipped blood, impacts and arrow hits. Pointers only, no lock: called very often.
        constexpr int kClientSlots = 32;
        std::atomic<uintptr_t> gClientLocal {0};
        std::atomic<uintptr_t> gClientCharacters[kClientSlots] {};
        std::atomic<uint64_t> gClientPlayerIds[kClientSlots] {};
        std::atomic<int> gClientNext {0};

        bool IsClientPvpPair(uintptr_t a, uintptr_t b) {
            const uintptr_t local = gClientLocal.load(std::memory_order_relaxed);
            if (!local || a == b || (a != local && b != local)) {
                return false;
            }
            const uintptr_t other = a == local ? b : a;
            for (const auto &slot : gClientCharacters) {
                if (slot.load(std::memory_order_relaxed) == other) {
                    return true;
                }
            }
            return false;
        }

        // Our arrows and other players' characters (the game's own hit there crashed): when a cast of
        // our client's projectile ends on the world (no character hit), its path from our player to
        // that point is checked against the characters; one within reach is hit, once per arrow.
        std::atomic<float> gArrowDamage {20.0f}; // the server's rules (SetPvpRules)
        constexpr float kArrowReach  = 0.7f;
        std::atomic<uintptr_t> gArrowsDone[16] {};
        std::atomic<int> gArrowsNext {0};

        float SegmentDistance(const float *a, const float *b, const float *p) {
            const float ab[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
            const float ap[3] = {p[0] - a[0], p[1] - a[1], p[2] - a[2]};
            const float len2  = ab[0] * ab[0] + ab[1] * ab[1] + ab[2] * ab[2];
            float t           = len2 > 1e-6f ? (ap[0] * ab[0] + ap[1] * ab[1] + ap[2] * ab[2]) / len2 : 0.0f;
            t                 = t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t);
            const float d[3]  = {a[0] + ab[0] * t - p[0], a[1] + ab[1] * t - p[1], a[2] + ab[2] * t - p[2]};
            return std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        }

        // Returns the player hit (0: none), reading the game's memory safely.
        uint64_t FindArrowVictim(uintptr_t projectile, uintptr_t results, uintptr_t outIndex, float *distance) {
            __try {
                const uintptr_t local = gClientLocal.load(std::memory_order_relaxed);
                if (!local || !projectile || !results || !outIndex || *reinterpret_cast<const int *>(outIndex) != -1 || !*reinterpret_cast<const uint8_t *>(results)) {
                    return 0;
                }
                if (AgentOfHandle(projectile + 0x20) != local && AgentOfHandle(projectile + 0x28) != local) {
                    return 0;
                }
                const float *end   = reinterpret_cast<const float *>(results + 0x08);
                const float *start = reinterpret_cast<const float *>(local + 0x94);
                const float from[3] = {start[0], start[1] + 1.5f, start[2]};
                uint64_t best       = 0;
                float bestDistance  = kArrowReach;
                for (int i = 0; i < kClientSlots; ++i) {
                    const uintptr_t replica = gClientCharacters[i].load(std::memory_order_relaxed);
                    const uint64_t player   = gClientPlayerIds[i].load(std::memory_order_relaxed);
                    if (!replica || !player) {
                        continue;
                    }
                    const float *pos = reinterpret_cast<const float *>(replica + 0x94);
                    for (float up = 0.3f; up <= 1.8f; up += 0.5f) {
                        const float p[3] = {pos[0], pos[1] + up, pos[2]};
                        const float d    = SegmentDistance(from, end, p);
                        if (d < bestDistance) {
                            bestDistance = d;
                            best         = player;
                        }
                    }
                }
                static int traces = 0;
                if (traces < 8) {
                    ++traces;
                    Core::Trace("pvp: our arrow ended at %.1f %.1f %.1f (we are at %.1f %.1f %.1f): nearest character %.2f m", end[0], end[1], end[2], start[0], start[1], start[2], bestDistance);
                }
                *distance = bestDistance;
                return best;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return 0;
            }
        }

        void CheckArrowHit(uintptr_t projectile, uintptr_t results, uintptr_t outIndex) {
            if (!gPvpOn.load(std::memory_order_relaxed)) {
                return;
            }
            float distance        = 0.0f;
            const uint64_t victim = FindArrowVictim(projectile, results, outIndex, &distance);
            if (!victim) {
                return;
            }
            for (const auto &done : gArrowsDone) {
                if (done.load() == projectile) {
                    return;
                }
            }
            gArrowsDone[gArrowsNext.fetch_add(1) % 16].store(projectile);
            Core::Trace("pvp: our arrow passed %.2f m from player %llu's character: hit for %.0f", distance, static_cast<unsigned long long>(victim), gArrowDamage.load());
            std::lock_guard lock(gMutex);
            gDealt.emplace_back(victim, gArrowDamage.load());
            gHitAt[victim] = GetTickCount64();
        }

        Relation_t ClientFriendly_original = nullptr;
        Relation_t ClientHostile_original  = nullptr;
        // Only inside the shot impact effects (blood, impacts): an arrow of ours meeting a replica
        // as an enemy on the client crashed the game (0x1415A1BA5, 2026-11-17).
        thread_local bool tInImpactFx = false;

        std::atomic<int> gImpactTraces {0};

        // The server's pvp_hostile rule (Shared::RPC::GameRules::pvpHostile): other players' characters
        // shown as enemies (red reticle) to our player. Only with PvP on.
        std::atomic<int> gHostileMode {0};
        bool HostileOn() {
            return gHostileMode.load(std::memory_order_relaxed) == 1 && gPvpOn.load(std::memory_order_relaxed);
        }
        // Only inside the Blue nodes the reticle reads (docs/re/friendly_reticle.md 2): a relation
        // answered "enemy" everywhere on the client made our arrows hit the replicas there (crash).
        thread_local bool tInReticle = false;

        bool __fastcall ClientFriendly(uintptr_t self, uintptr_t other) {
            // (Not inside our arrows' sweeps: our arrow then hit the replica on our client, and
            // handling that hit crashed the game at 0x1415A1BA5; see CheckArrowHit.)
            if (tInReticle && HostileOn() && IsClientPvpPair(self, other)) {
                return false;
            }
            if (tInImpactFx && IsClientPvpPair(self, other)) {
                if (gImpactTraces.fetch_add(1) < 10) {
                    Core::Trace("pvp: shot impact on another player's character: shown as an enemy's");
                }
                return false;
            }
            return ClientFriendly_original(self, other);
        }

        bool __fastcall ClientHostile(uintptr_t self, uintptr_t other) {
            return (tInImpactFx || (tInReticle && HostileOn())) && IsClientPvpPair(self, other) ? true : ClientHostile_original(self, other);
        }

        // Blue nodes "Client/Player/Agent Is Hostile To Player" (0x143570860) and "Player Is Hostile
        // To Agent" (0x143572990): client IsHostile (vf+0x268) between our player and the agent.
        using BlueExec_t                  = void(__fastcall *)(uintptr_t, uintptr_t);
        BlueExec_t AgentHostile_original  = nullptr;
        BlueExec_t PlayerHostile_original = nullptr;
        BlueExec_t FactionNode_original   = nullptr;

        void __fastcall AgentHostileNode(uintptr_t self, uintptr_t ctx) {
            const bool outer = !tInReticle;
            tInReticle       = true;
            AgentHostile_original(self, ctx);
            if (outer) {
                tInReticle = false;
            }
        }

        void __fastcall PlayerHostileNode(uintptr_t self, uintptr_t ctx) {
            const bool outer = !tInReticle;
            tInReticle       = true;
            PlayerHostile_original(self, ctx);
            if (outer) {
                tInReticle = false;
            }
        }

        // Blue node "Entity/Agent/Agent Faction Relation" (0x141C74DE0): reads the faction table
        // itself (no relation vfunc). Out enum RShared:FactionRelation 0 neutral, 1 friendly (also
        // same or unknown faction: two players), 2 hostile; set to hostile between our player and
        // another player's character. Inputs: entity handles from the node's pin getter 0x1408A1DD0
        // (agent at handle+0x28); output: the int at *(ctx+0x20) when that pin is a single value.
        using PinHandle_t      = uintptr_t *(__fastcall *)(uintptr_t, int);
        PinHandle_t gPinHandle = nullptr;
        std::atomic<int> gReticleTraces {0};

        void PatchFactionNode(uintptr_t ctx) {
            __try {
                const uintptr_t *a     = gPinHandle(ctx, 1);
                const uintptr_t *b     = gPinHandle(ctx, 2);
                const uintptr_t agentA = a && *a ? *reinterpret_cast<const uintptr_t *>(*a + 0x28) : 0;
                const uintptr_t agentB = b && *b ? *reinterpret_cast<const uintptr_t *>(*b + 0x28) : 0;
                const uintptr_t out    = *reinterpret_cast<const uintptr_t *>(ctx + 0x20);
                if (!agentA || !agentB || !out || (*reinterpret_cast<const uint32_t *>(out + 0x1C) & 0x1000FFFF) != 1 || !IsClientPvpPair(agentA, agentB)) {
                    return;
                }
                *reinterpret_cast<int *>(out) = 2;
                if (gReticleTraces.fetch_add(1) < 5) {
                    Core::Trace("pvp: faction relation of another player's character answered hostile (reticle)");
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
            }
        }

        void __fastcall FactionNode(uintptr_t self, uintptr_t ctx) {
            FactionNode_original(self, ctx);
            if (ctx && gPinHandle && HostileOn()) {
                PatchFactionNode(ctx);
            }
        }

        // Client ShotImpactFx 0x144006840 (stack arguments passed through).
        using ImpactFx_t           = uintptr_t(__fastcall *)(uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t);
        ImpactFx_t ImpactFx_original = nullptr;

        uintptr_t __fastcall ImpactFx(uintptr_t a1, uintptr_t a2, uintptr_t a3, uintptr_t a4, uintptr_t a5, uintptr_t a6, uintptr_t a7, uintptr_t a8, uintptr_t a9, uintptr_t a10, uintptr_t a11, uintptr_t a12) {
            static std::atomic<int> calls {0};
            if (calls.fetch_add(1) < 5) {
                Core::Trace("pvp: shot impact effects (%p, %p)", reinterpret_cast<void *>(a1), reinterpret_cast<void *>(a2));
            }
            const bool outer = !tInImpactFx;
            tInImpactFx      = true;
            const uintptr_t result = ImpactFx_original(a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12);
            if (outer) {
                tInImpactFx = false;
            }
            return result;
        }

        // Hitscan hit -> damage event (0x1409A5E80): traced, to see hits on our characters of others.
        using HitDamage_t = void(__fastcall *)(uintptr_t, uintptr_t, uintptr_t, uintptr_t, uint8_t, uint8_t);
        HitDamage_t HitDamage_original = nullptr;
        std::atomic<int> gHitTraces {0};

        // The amount of a hitscan hit (0x140909720, or 0x140909670 for another kind of weapon),
        // stored at event+0x64: scaled while HitDamage runs for our shot on another player's character.
        std::atomic<float> gShotScale {0.3f}; // the server's rules (SetPvpRules)
        thread_local bool tScaleShot = false;
        // (Stack arguments passed through: without them the amount came out 0.)
        using Amount_t      = float(__fastcall *)(uintptr_t, uintptr_t, uintptr_t, float, uintptr_t, uintptr_t, uintptr_t, uintptr_t);
        using AmountB_t     = float(__fastcall *)(uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t);
        Amount_t Amount_original   = nullptr;
        AmountB_t AmountB_original = nullptr;
        std::atomic<int> gAmountTraces {0};

        float __fastcall Amount(uintptr_t a, uintptr_t b, uintptr_t c, float d, uintptr_t e, uintptr_t f, uintptr_t g, uintptr_t h) {
            float value = Amount_original(a, b, c, d, e, f, g, h);
            if (tScaleShot) {
                if (gAmountTraces.fetch_add(1) < 10) {
                    Core::Trace("pvp: shot damage %.1f scaled to %.1f", value, value * gShotScale.load());
                }
                value *= gShotScale.load();
            }
            return value;
        }

        float __fastcall AmountB(uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d, uintptr_t e, uintptr_t f, uintptr_t g, uintptr_t h) {
            float value = AmountB_original(a, b, c, d, e, f, g, h);
            if (tScaleShot) {
                if (gAmountTraces.fetch_add(1) < 10) {
                    Core::Trace("pvp: shot damage (b) %.1f scaled to %.1f", value, value * gShotScale.load());
                }
                value *= gShotScale.load();
            }
            return value;
        }

        bool IsCharacterAgent(uintptr_t agent) {
            std::lock_guard lock(gAgentsMutex);
            return std::find(gCharacterAgents.begin(), gCharacterAgents.end(), agent) != gCharacterAgents.end();
        }

        void __fastcall HitDamage(uintptr_t pool, uintptr_t attacker, uintptr_t weapon, uintptr_t shot, uint8_t a, uint8_t b) {
            if (attacker == gLocalAgent.load() && shot) {
                // The shot's target: handle at shot+0x50 (agent at handle+0x28), hit flag shot+0x189.
                if (HitFlag(shot)) {
                    NoteHitOn(AgentOfHandle(shot + 0x50));
                }
            }
            if (attacker == gLocalAgent.load() && gHitTraces.fetch_add(1) < 20) {
                Core::Trace("pvp: our hit damage (shot %p, hit %d, target %p)", reinterpret_cast<void *>(shot), HitFlag(shot) ? 1 : 0, reinterpret_cast<void *>(AgentOfHandle(shot + 0x50)));
            }
            tScaleShot = attacker == gLocalAgent.load() && shot && HitFlag(shot) && IsCharacterAgent(AgentOfHandle(shot + 0x50));
            HitDamage_original(pool, attacker, weapon, shot, a, b);
            tScaleShot = false;
        }

        bool ReadHealth(uintptr_t agent, float *health) {
            __try {
                const uintptr_t hc = *reinterpret_cast<const uintptr_t *>(agent + 0x6F0);
                if (!hc) {
                    return false;
                }
                *health = static_cast<float>(*reinterpret_cast<const int *>(hc + 0x78)) + *reinterpret_cast<const float *>(hc + 0x130);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        bool ReadMaxHealth(uintptr_t agent, float *health) {
            __try {
                const uintptr_t hc = *reinterpret_cast<const uintptr_t *>(agent + 0x6F0);
                if (!hc) {
                    return false;
                }
                *health = static_cast<float>(*reinterpret_cast<const int *>(hc + 0x7C));
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        bool SetHealth(uintptr_t agent, float value, bool force) {
            __try {
                const uintptr_t hc = *reinterpret_cast<const uintptr_t *>(agent + 0x6F0);
                if (!hc) {
                    return false;
                }
                gSetHealth(hc, value, force ? 1 : 0);
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        bool Kill(uintptr_t agent) {
            __try {
                gKill(agent);
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        // Back to life after Kill (which zeroes health then downed health): downed health first,
        // then health, so its state goes dead -> downed -> alive.
        bool Revive(uintptr_t agent, float value) {
            __try {
                const uintptr_t hc = *reinterpret_cast<const uintptr_t *>(agent + 0x6F0);
                if (!hc) {
                    return false;
                }
                if (gSetDowned) {
                    gSetDowned(hc, 1.0f);
                }
                gSetHealth(hc, value, 1);
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        // agent+0x4D9: the game's "allow friendly damage" (players are friends to each other).
        bool AllowFriendlyDamage(uintptr_t agent) {
            __try {
                *reinterpret_cast<uint8_t *>(agent + 0x4D9) = 1;
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        // --- Down instead of dead (docs/re/respawn.md 3) ---
        // A character of ours never dies: a dead character's body does not come back on the client, and
        // bringing it back crashed the game. It goes down (the game's "second wind" state, no component
        // shut down) while its player is dead, and is revived when they live again.
        constexpr uintptr_t kReviveVf = 0x238; // PlayerAgent::Revive(agent, const ReviveInfo*)

        bool IsOurCharacter(uintptr_t agent) {
            std::lock_guard lock(gAgentsMutex);
            return std::find(gCharacterAgents.begin(), gCharacterAgents.end(), agent) != gCharacterAgents.end();
        }

        // SkipDowned(agent) 0x141F6E430: false lets an agent at zero health go down instead of dying.
        using SkipDowned_t                = bool(__fastcall *)(uintptr_t);
        SkipDowned_t SkipDowned_original  = nullptr;
        // Only for the server character: the replica is let die on its side (player_clone.cpp), the
        // player's down state only staggers.
        bool __fastcall SkipDowned(uintptr_t agent) {
            if (agent && IsOurCharacter(agent)) {
                return false;
            }
            return SkipDowned_original(agent);
        }

        // 0 alive, 1 down, 2 dead, -1 unreadable.
        int HealthStateOf(uintptr_t agent) {
            __try {
                const uintptr_t hc = *reinterpret_cast<const uintptr_t *>(agent + 0x6F0);
                if (!hc) {
                    return -1;
                }
                const float health = static_cast<float>(*reinterpret_cast<const int *>(hc + 0x78)) + *reinterpret_cast<const float *>(hc + 0x130);
                const float downed = static_cast<float>(*reinterpret_cast<const int *>(hc + 0x118)) + *reinterpret_cast<const float *>(hc + 0x13C);
                return health > 0.0f ? 0 : downed > 0.0f ? 1 : 2;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return -1;
            }
        }

        // Its player dead: down here, so its replica falls (the down state reaches the replica; death
        // does not come back on it, and the game's Death anim state is not in the player graph). Held
        // down: the bleed-out timer (hc+0x1D8, server timer when it went down) moved back once old.
        bool HoldDown(uintptr_t agent, bool knockDown) {
            if (!gSetDowned) {
                return false;
            }
            __try {
                const uintptr_t hc = *reinterpret_cast<const uintptr_t *>(agent + 0x6F0);
                if (!hc) {
                    return false;
                }
                if (knockDown) {
                    gSetDowned(hc, 1.0f);
                    gSetHealth(hc, 0.0f, 1);
                    return true;
                }
                const uint64_t now = **reinterpret_cast<const uint64_t *const *>(gBase + 0x99A1590);
                auto *downAt       = reinterpret_cast<uint64_t *>(hc + 0x1D8);
                if (now > *downAt && now - *downAt > 8000) {
                    *downAt += 6000;
                }
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        // The character's health pool here: its maximum raised once, refilled when well used.
        constexpr int kPool = 100000;
        bool RaisePool(uintptr_t agent, float now) {
            __try {
                const uintptr_t hc = *reinterpret_cast<const uintptr_t *>(agent + 0x6F0);
                if (!hc) {
                    return false;
                }
                auto *max = reinterpret_cast<int *>(hc + 0x7C);
                if (*max != kPool) {
                    *max = kPool;
                }
                if (now < static_cast<float>(kPool) - 1000.0f) {
                    gSetHealth(hc, static_cast<float>(kPool), 1);
                    return true;
                }
                return false;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        bool ReviveFromDown(uintptr_t agent) {
            __try {
                alignas(16) uint8_t info[0x20] {};
                const auto revive = reinterpret_cast<void(__fastcall *)(uintptr_t, void *)>((*reinterpret_cast<const uintptr_t *const *>(agent))[kReviveVf / 8]);
                revive(agent, info);
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }
    } // namespace

    bool InitPvp() {
        gBase             = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        const auto health = FindPattern("48 89 5C 24 10 48 89 74 24 18 57 48 83 EC 40 4C 8B 51");
        const auto kill   = FindPattern("40 53 48 83 EC 20 48 8B D9 45 33 C0 48 8B 89");
        const auto downed = FindPattern("40 53 48 83 EC 30 48 8B D9 0F 29 74 24 20 48 8B 49 08 48 8D");
        gSetDowned        = downed == gBase + 0x9D76E0 ? reinterpret_cast<SetDowned_t>(downed) : nullptr;
        gSetHealth        = health == gBase + 0x9D7AA0 ? reinterpret_cast<SetHealth_t>(health) : nullptr;
        gKill             = kill == gBase + 0xD13CD0 ? reinterpret_cast<Kill_t>(kill) : nullptr;
        Core::Trace("pvp: SetHealth %p, Kill %p", reinterpret_cast<void *>(gSetHealth), reinterpret_cast<void *>(gKill));
        // Our characters go down instead of dying (docs/re/respawn.md 3.1).
        const auto skipDowned = FindPattern("48 89 5C 24 08 48 89 74 24 10 48 89 7C 24 18 55 48 8B EC 48 83 EC 60 83");
        const bool downOk     = skipDowned == gBase + 0x1F6E430 && gSetDowned
                            && MH_CreateHook(reinterpret_cast<void *>(skipDowned), reinterpret_cast<LPVOID>(&SkipDowned), reinterpret_cast<void **>(&SkipDowned_original)) == MH_OK
                            && MH_EnableHook(reinterpret_cast<void *>(skipDowned)) == MH_OK;
        Core::Trace("pvp: characters go down instead of dying: %s", downOk ? "hooked" : "NOT hooked");
        // Server relations: our character and another player's are not friends (damage allowed).
        const auto friendly   = FindPattern("48 89 5C 24 08 57 48 83 EC 20 48 8B FA 48 8B D9 E8 ? ? ? ? 84 C0 75 35 48 8B 8B 90 06 00 00");
        const bool friendlyOk = friendly == gBase + 0xD130C0
                                && MH_CreateHook(reinterpret_cast<void *>(friendly), reinterpret_cast<LPVOID>(&IsFriendly), reinterpret_cast<void **>(&IsFriendly_original)) == MH_OK;
        // Gun hits: who we hit, and their damage scaled between players. Prologues checked in place:
        // sub rsp,48h / push rbx; sub rsp,30h.
        const auto hit   = FindPattern("4C 89 4C 24 20 4C 89 44 24 18 48 89 4C 24 08 55 56 57 41 54 41 55 48 8D AC 24 50 C0 FF FF");
        const bool hitOk = hit == gBase + 0x9A5E80
                           && MH_CreateHook(reinterpret_cast<void *>(hit), reinterpret_cast<LPVOID>(&HitDamage), reinterpret_cast<void **>(&HitDamage_original)) == MH_OK;
        const bool amountOk = *reinterpret_cast<const uint32_t *>(gBase + 0x909720) == 0x48EC8348 && *reinterpret_cast<const uint32_t *>(gBase + 0x909670) == 0x83485340
                              && MH_CreateHook(reinterpret_cast<void *>(gBase + 0x909720), reinterpret_cast<LPVOID>(&Amount), reinterpret_cast<void **>(&Amount_original)) == MH_OK
                              && MH_CreateHook(reinterpret_cast<void *>(gBase + 0x909670), reinterpret_cast<LPVOID>(&AmountB), reinterpret_cast<void **>(&AmountB_original)) == MH_OK;
        // Arrows: the cast of our client's projectiles (CheckArrowHit).
        const auto filter   = FindPattern("48 8B C4 4C 89 40 18 48 89 48 08 55 57 48 8D A8 C8 FC FF FF");
        const bool filterOk = filter == gBase + 0x28BE4A0
                              && MH_CreateHook(reinterpret_cast<void *>(filter), reinterpret_cast<LPVOID>(&Filter), reinterpret_cast<void **>(&Filter_original)) == MH_OK;
        // Blood and impacts on other players' characters: enemies on the client, inside the shot
        // impact effects only.
        const auto cFriendly = FindPattern("48 83 EC 28 48 3B CA 75 07 B0");
        const auto cHostile  = FindPattern("48 83 EC 28 48 3B CA 75 07 32 C0 48 83 C4 28 C3 48 8B 89 88 04 00 00 48 8B 92 88 04 00 00 48 85 C9 74 42");
        const auto impact    = FindPattern("48 8B C4 48 89 50 10 48 89 48 08 55 53 56 57 41 54 41 55 41 56 41 57 48 8D A8 28");
        const bool impactOk  = cFriendly == gBase + 0x1DABA30 && cHostile == gBase + 0x1DABAB0 && impact == gBase + 0x4006840
                              && MH_CreateHook(reinterpret_cast<void *>(impact), reinterpret_cast<LPVOID>(&ImpactFx), reinterpret_cast<void **>(&ImpactFx_original)) == MH_OK
                              && MH_CreateHook(reinterpret_cast<void *>(cFriendly), reinterpret_cast<LPVOID>(&ClientFriendly), reinterpret_cast<void **>(&ClientFriendly_original)) == MH_OK
                              && MH_CreateHook(reinterpret_cast<void *>(cHostile), reinterpret_cast<LPVOID>(&ClientHostile), reinterpret_cast<void **>(&ClientHostile_original)) == MH_OK;
        Core::Trace("pvp: relations %s, gun hits %s, gun damage %s, arrows %s, impacts %s", friendlyOk ? "ok" : "NOT hooked", hitOk ? "ok" : "NOT hooked", amountOk ? "ok" : "NOT hooked",
            filterOk ? "ok" : "NOT hooked", impactOk ? "ok" : "NOT hooked");
        // The reticle's relation to other players' characters (pvp_hostile, docs/re/friendly_reticle.md):
        // the two hostility nodes share their prologue, checked in place; they go through the client
        // relation hooks above.
        static constexpr uint8_t kHostileNodeStart[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xCA, 0x48, 0x8B, 0xFA, 0x40, 0x32, 0xF6};
        static constexpr uint8_t kPinGetterStart[]   = {0x48, 0x83, 0xEC, 0x48, 0x48, 0x63, 0xC2, 0x4C, 0x8D, 0x04, 0xC1, 0x48, 0x8B, 0x44, 0xC1, 0x20};
        const auto agentNode   = gBase + 0x3570860;
        const auto playerNode  = gBase + 0x3572990;
        const auto factionNode = FindPattern("48 89 74 24 18 41 56 48 83 EC 20 4C 8B 72 20 48 8B F2 4D 85 F6");
        const bool reticleOk   = impactOk && std::memcmp(reinterpret_cast<const void *>(agentNode), kHostileNodeStart, sizeof(kHostileNodeStart)) == 0
                              && std::memcmp(reinterpret_cast<const void *>(playerNode), kHostileNodeStart, sizeof(kHostileNodeStart)) == 0
                              && std::memcmp(reinterpret_cast<const void *>(gBase + 0x8A1DD0), kPinGetterStart, sizeof(kPinGetterStart)) == 0 && factionNode == gBase + 0x1C74DE0
                              && MH_CreateHook(reinterpret_cast<void *>(agentNode), reinterpret_cast<LPVOID>(&AgentHostileNode), reinterpret_cast<void **>(&AgentHostile_original)) == MH_OK
                              && MH_CreateHook(reinterpret_cast<void *>(playerNode), reinterpret_cast<LPVOID>(&PlayerHostileNode), reinterpret_cast<void **>(&PlayerHostile_original)) == MH_OK
                              && MH_CreateHook(reinterpret_cast<void *>(factionNode), reinterpret_cast<LPVOID>(&FactionNode), reinterpret_cast<void **>(&FactionNode_original)) == MH_OK;
        gPinHandle = reticleOk ? reinterpret_cast<PinHandle_t>(gBase + 0x8A1DD0) : nullptr;
        Core::Trace("pvp: reticle relation %s", reticleOk ? "ok" : "NOT hooked");
        return gSetHealth && gKill;
    }

    void ProcessPvp(uintptr_t localAgent, const std::vector<PvpCharacter> &characters) {
        if (!gSetHealth || !gKill || !localAgent) {
            return;
        }
        AllowFriendlyDamage(localAgent);
        gLocalAgent = localAgent;
        {
            std::lock_guard lock(gAgentsMutex);
            gCharacterAgents.clear();
            for (const auto &character : characters) {
                gCharacterAgents.push_back(character.agent);
            }
        }
        float mine = -1.0f, max = 0.0f;
        ReadHealth(localAgent, &mine);
        ReadMaxHealth(localAgent, &max);
        float taken = 0.0f;
        {
            std::lock_guard lock(gMutex);
            gLocalHealth = mine;
            // The maximum the game reports can be below the health it shows (health 97, maximum
            // 40): the highest health seen counts as the maximum then, for health bars.
            static float peak = 0.0f;
            if (mine > peak) {
                peak = mine;
            }
            gLocalMax = std::max(max, peak);
            taken        = gTaken;
            gTaken       = 0.0f;
        }
        // Hurt by another player: off our own health; dead at zero.
        if (taken > 0.0f && mine > 0.0f) {
            const float left = mine - taken;
            Core::Trace("pvp: we took %.1f damage (%.1f left)", taken, left);
            if (left <= 0.0f) {
                Kill(localAgent);
            }
            else {
                SetHealth(localAgent, left, false);
            }
        }
        // Characters of others: what they lost here was done by us; they then show their
        // player's own health.
        for (const auto &character : characters) {
            float now = 0.0f;
            if (!ReadHealth(character.agent, &now)) {
                continue;
            }
            auto found = gMirrored.find(character.agent);
            // Only what we did: a character just brought back to life can drop on its own.
            const bool ownHit = HitLatelyBy(character.agent);
            if (ownHit) {
                static int traces = 0;
                float maxNow = 0.0f;
                ReadMaxHealth(character.agent, &maxNow);
                if (traces++ < 30) {
                    Core::Trace("pvp: hit character: health %.1f (was %.1f), max %.0f", now, found != gMirrored.end() ? found->second : -1.0f, maxNow);
                }
            }
            // (Any drop: a rifle bullet is under 1 once scaled. Only real hits count, see ownHit.)
            if (ownHit && found != gMirrored.end() && now < found->second - 0.05f && found->second > 0.0f) {
                const float lost = found->second - now;
                {
                    std::lock_guard lock(gMutex);
                    gDealt.emplace_back(character.playerId, lost);
                    gHitAt[character.playerId] = GetTickCount64();
                }
                Core::Trace("pvp: player %llu's character lost %.1f here: sent", static_cast<unsigned long long>(character.playerId), lost);
            }
            if (character.health < 0.0f) {
                gMirrored[character.agent] = now;
                continue;
            }
            const int state = HealthStateOf(character.agent);
            {
                std::lock_guard lock(gMutex);
                // Dead for its player: left where it fell, its replica shows its death (player_clone.cpp
                // ShowReplica). Dead here (fallback only): replaced by a new character (HasDied).
                gDead[character.playerId] = character.health <= 0.0f || state == 2;
                if (state == 2 && std::find(gDiedAgents.begin(), gDiedAgents.end(), character.agent) == gDiedAgents.end()) {
                    gDiedAgents.push_back(character.agent);
                    Core::Trace("pvp: player %llu's character died here: replaced", static_cast<unsigned long long>(character.playerId));
                }
            }
            if (state == 2) {
                float current = 0.0f;
                ReadHealth(character.agent, &current);
                gMirrored[character.agent] = current;
                continue;
            }
            if (character.health <= 0.0f) {
                if (state == 0) {
                    const bool ok = HoldDown(character.agent, true);
                    Core::Trace("pvp: player %llu died: their character goes down (%s, now %d)", static_cast<unsigned long long>(character.playerId), ok ? "ok" : "FAILED", HealthStateOf(character.agent));
                }
                else {
                    HoldDown(character.agent, false);
                }
                gMirrored[character.agent] = 0.0f;
                continue;
            }
            if (state == 1) {
                // Its player lives again (or our hit emptied it before its pool was raised): up again. Its
                // replica is revived on its side (player_clone.cpp ShowReplica).
                const bool ok = ReviveFromDown(character.agent);
                Core::Trace("pvp: player %llu lives: their character revived (%s)", static_cast<unsigned long long>(character.playerId), ok ? "ok" : "FAILED");
            }
            // Its health here only measures our hits (reported above; the server decides its player's
            // health and death): a large pool, kept full. At its own maximum our hits emptied it, it went
            // down here while its player lived, and its replica stayed in the down state (a fall played in
            // a loop: the revive never reaches the replica). Lowering it plays a hit reaction.
            if (RaisePool(character.agent, now)) {
                float after = 0.0f;
                ReadHealth(character.agent, &after);
                gMirrored[character.agent] = after;
                continue;
            }
            gMirrored[character.agent] = now;
        }
    }

    void SetClientPlayer(uintptr_t agent) {
        gClientLocal.store(agent, std::memory_order_relaxed);
    }

    void SetClientCharacter(uint64_t playerId, uintptr_t replica) {
        for (int i = 0; i < kClientSlots; ++i) {
            if (gClientCharacters[i].load(std::memory_order_relaxed) == replica) {
                gClientPlayerIds[i].store(playerId, std::memory_order_relaxed);
                return;
            }
        }
        const int slot = gClientNext.fetch_add(1) % kClientSlots;
        gClientPlayerIds[slot].store(0, std::memory_order_relaxed);
        gClientCharacters[slot].store(replica, std::memory_order_relaxed);
        gClientPlayerIds[slot].store(playerId, std::memory_order_relaxed);
    }

    void SetPvpRules(bool on, float shotScale, float arrowDamage) {
        gPvpOn       = on;
        gShotScale   = shotScale > 0.0f && shotScale <= 10.0f ? shotScale : 0.3f;
        gArrowDamage = arrowDamage >= 0.0f && arrowDamage <= 1000.0f ? arrowDamage : 20.0f;
        Core::Trace("pvp: rules from the server: %s, shot scale %.2f, arrow damage %.0f", on ? "on" : "off", gShotScale.load(), gArrowDamage.load());
    }

    void SetPvpHostile(int mode) {
        const int value = mode == 1 ? 1 : 0;
        if (gHostileMode.exchange(value) != value) {
            Core::Trace("pvp: other players' characters shown as %s", value ? "enemies (pvp_hostile always)" : "friends (pvp_hostile never)");
        }
    }

    bool HealFully(uintptr_t agent) {
        float max = 0.0f;
        if (!gSetHealth || !ReadMaxHealth(agent, &max) || max <= 0.0f) {
            return false;
        }
        return SetHealth(agent, max, true);
    }

    bool ReadAgentHealth(uintptr_t agent, float &health) {
        return agent && ReadHealth(agent, &health);
    }

    bool SetAgentHealth(uintptr_t agent, float health) {
        if (!agent || !gSetHealth || !gKill) {
            return false;
        }
        return health > 0.0f ? SetHealth(agent, health, true) : Kill(agent);
    }

    bool IsDeadAgent(uintptr_t agent) {
        float health = 0.0f;
        return ReadHealth(agent, &health) && health <= 0.0f;
    }

    void ForgetPvpCharacter(uint64_t playerId, uintptr_t agent, uintptr_t replica) {
        {
            std::lock_guard lock(gHitOnMutex);
            gHitOn.erase(agent);
        }
        {
            std::lock_guard lock(gAgentsMutex);
            gCharacterAgents.erase(std::remove(gCharacterAgents.begin(), gCharacterAgents.end(), agent), gCharacterAgents.end());
        }
        {
            std::lock_guard lock(gMutex);
            gDiedAgents.erase(std::remove(gDiedAgents.begin(), gDiedAgents.end(), agent), gDiedAgents.end());
            gMirrored.erase(agent);
            gRevivedAt.erase(agent);
            gDead.erase(playerId);
            gHitAt.erase(playerId);
        }
        for (int i = 0; i < kClientSlots; ++i) {
            if (gClientPlayerIds[i].load(std::memory_order_relaxed) == playerId || (replica && gClientCharacters[i].load(std::memory_order_relaxed) == replica)) {
                gClientPlayerIds[i].store(0, std::memory_order_relaxed);
                gClientCharacters[i].store(0, std::memory_order_relaxed);
            }
        }
    }

    void ForgetDeath(uintptr_t agent) {
        std::lock_guard lock(gMutex);
        gDiedAgents.erase(std::remove(gDiedAgents.begin(), gDiedAgents.end(), agent), gDiedAgents.end());
        gMirrored.erase(agent);
    }

    void QueueDamageDealt(uint64_t playerId, float amount) {
        std::lock_guard lock(gMutex);
        gDealt.emplace_back(playerId, amount);
    }

    bool HasDied(uintptr_t agent) {
        std::lock_guard lock(gMutex);
        return std::find(gDiedAgents.begin(), gDiedAgents.end(), agent) != gDiedAgents.end();
    }

    bool IsDeadHere(uint64_t playerId) {
        std::lock_guard lock(gMutex);
        const auto dead = gDead.find(playerId);
        return dead != gDead.end() && dead->second;
    }

    bool RecentlyHit(uint64_t playerId) {
        std::lock_guard lock(gMutex);
        if (const auto dead = gDead.find(playerId); dead != gDead.end() && dead->second) {
            return true;
        }
        const auto it = gHitAt.find(playerId);
        return it != gHitAt.end() && GetTickCount64() - it->second < 700;
    }

    float GetLocalMaxHealth() {
        std::lock_guard lock(gMutex);
        return gLocalMax;
    }

    float GetLocalHealth() {
        std::lock_guard lock(gMutex);
        return gLocalHealth;
    }

    std::vector<std::pair<uint64_t, float>> TakeDealtDamage() {
        std::lock_guard lock(gMutex);
        std::vector<std::pair<uint64_t, float>> out;
        out.swap(gDealt);
        return out;
    }

    void QueueDamageTaken(float amount) {
        std::lock_guard lock(gMutex);
        gTaken += amount;
    }
} // namespace AvatarMP::Game
