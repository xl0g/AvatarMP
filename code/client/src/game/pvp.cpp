#include <utils/safe_win32.h>

#include "pvp.h"

#include "patterns.h"

#include "core/trace.h"

#include <MinHook.h>

#include <algorithm>
#include <atomic>
#include <intrin.h>
#include <cmath>
#include <mutex>
#include <unordered_map>

namespace AvatarMP::Game {
    namespace {
        uintptr_t gBase = 0;
        using SetHealth_t = void(__fastcall *)(uintptr_t, float, uint8_t);
        using Kill_t      = void(__fastcall *)(uintptr_t);
        SetHealth_t gSetHealth = nullptr;
        // Set around our own health writes (not scaled as damage).
        thread_local bool tOwnHealthWrite = false;
        // Inside a client projectile cast/sweep/hit: other players' characters are enemies there.
        thread_local bool tInSweep = false;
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
        Relation_t IsHostile_original  = nullptr;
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

        // (Not changed: answering "hostile" between players made every hit do 0 damage, 2026-11-17.
        // Hooked for the trace only.)
        bool __fastcall IsHostile(uintptr_t self, uintptr_t other) {
            return IsHostile_original(self, other);
        }

        // Projectile hit -> damage event (0x140A94330, docs/re/pvp_projectiles.md): it asks the raw
        // faction relation (0x141D2D670, through a stub) and drops the hit between same-faction
        // agents. While it runs for our projectile on another player's character (or theirs on
        // ours), that one answer is "hostile".
        using ProjectileDamage_t                     = uintptr_t(__fastcall *)(uintptr_t, uintptr_t, uintptr_t, uintptr_t);
        ProjectileDamage_t ProjectileDamage_original = nullptr;
        using FactionRelation_t                      = int *(__fastcall *)(int *, uintptr_t, uintptr_t);
        FactionRelation_t FactionRelation_original   = nullptr;
        thread_local bool tPvpProjectile             = false;
        std::atomic<int> gProjectileTraces {0};

        uintptr_t AgentOfHandle(uintptr_t holder) {
            __try {
                const uintptr_t handle = *reinterpret_cast<const uintptr_t *>(holder);
                return handle ? *reinterpret_cast<const uintptr_t *>(handle + 0x28) : 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return 0;
            }
        }

        uintptr_t __fastcall ProjectileDamage(uintptr_t manager, uintptr_t projectile, uintptr_t hit, uintptr_t a4) {
            uintptr_t instigator = projectile ? AgentOfHandle(projectile + 0x28) : 0;
            if (!instigator && projectile) {
                instigator = AgentOfHandle(projectile + 0x20);
            }
            const bool pvp = instigator && hit && IsPvpPair(instigator, hit);
            if (gProjectileTraces.fetch_add(1) < 40) {
                Core::Trace("pvp: projectile %p of %p hit %p (we are %p): %s", reinterpret_cast<void *>(projectile), reinterpret_cast<void *>(instigator), reinterpret_cast<void *>(hit),
                    reinterpret_cast<void *>(gLocalAgent.load()), pvp ? "player hit, damage allowed" : "not between players");
            }
            if (pvp && instigator == gLocalAgent.load()) {
                NoteHitOn(hit);
            }
            tPvpProjectile         = pvp;
            const uintptr_t result = ProjectileDamage_original(manager, projectile, hit, a4);
            tPvpProjectile         = false;
            return result;
        }

        // Diagnostics: where an arrow's hit stops (SetHit 0x14291B4F0, OnHit 0x140B95150).
        using Pass12_t = uintptr_t(__fastcall *)(uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t);
        Pass12_t SetHit_original = nullptr;
        Pass12_t OnHit_original  = nullptr;
        std::atomic<int> gSetHitTraces {0}, gOnHitTraces {0};

        uintptr_t __fastcall SetHit(uintptr_t a1, uintptr_t a2, uintptr_t a3, uintptr_t a4, uintptr_t a5, uintptr_t a6, uintptr_t a7, uintptr_t a8, uintptr_t a9, uintptr_t a10, uintptr_t a11, uintptr_t a12) {
            if (gSetHitTraces.fetch_add(1) < 30) {
                Core::Trace("pvp: projectile SetHit(%p, %p, %p, %p)", reinterpret_cast<void *>(a1), reinterpret_cast<void *>(a2), reinterpret_cast<void *>(a3), reinterpret_cast<void *>(a4));
            }
            const bool outer       = !tInSweep;
            tInSweep               = true;
            const uintptr_t result = SetHit_original(a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12);
            if (outer) {
                tInSweep = false;
            }
            return result;
        }

        uintptr_t __fastcall OnHit(uintptr_t a1, uintptr_t a2, uintptr_t a3, uintptr_t a4, uintptr_t a5, uintptr_t a6, uintptr_t a7, uintptr_t a8, uintptr_t a9, uintptr_t a10, uintptr_t a11, uintptr_t a12) {
            if (gOnHitTraces.fetch_add(1) < 30) {
                Core::Trace("pvp: projectile OnHit(%p, %p, %p, %p)", reinterpret_cast<void *>(a1), reinterpret_cast<void *>(a2), reinterpret_cast<void *>(a3), reinterpret_cast<void *>(a4));
            }
            return OnHit_original(a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12);
        }

        // Diagnostic (docs/re/pvp_projectiles.md 7.5): what our arrows' cast finds, and where the
        // characters' hitboxes are.
        Pass12_t Filter_original = nullptr;
        std::atomic<int> gFilterTraces {0};

        void TraceBodies(const char *who, uintptr_t agent) {
            __try {
                const float *pos   = reinterpret_cast<const float *>(agent + 0x94);
                const float *row   = reinterpret_cast<const float *>(agent + 0x70);
                const uintptr_t ctrl = *reinterpret_cast<const uintptr_t *>(agent + 0x380);
                const uintptr_t sub  = ctrl ? *reinterpret_cast<const uintptr_t *>(ctrl + 0x70) : 0;
                const uint32_t count = sub ? *reinterpret_cast<const uint32_t *>(sub + 0x70) : 0;
                Core::Trace("pvp:   %s %p at %.2f %.2f %.2f (matrix %.2f %.2f %.2f): hitbox controller %p (vt +%llx, no bodies %u), set %p, %u bodies", who, reinterpret_cast<void *>(agent), pos[0], pos[1], pos[2], row[0], row[1], row[2],
                    reinterpret_cast<void *>(ctrl), ctrl ? static_cast<unsigned long long>(*reinterpret_cast<const uintptr_t *>(ctrl) - gBase) : 0ULL, ctrl ? *reinterpret_cast<const uint8_t *>(ctrl + 0x88) : 0, reinterpret_cast<void *>(sub), count);
                const uintptr_t *bodies = sub ? *reinterpret_cast<uintptr_t *const *>(sub + 0x68) : nullptr;
                for (uint32_t i = 0; bodies && i < count && i < 4; ++i) {
                    const uintptr_t b = bodies[i];
                    if (!b) {
                        continue;
                    }
                    uint32_t mask = 0;
                    using Mask_t = void(__fastcall *)(uintptr_t, uint32_t *);
                    reinterpret_cast<Mask_t>((*reinterpret_cast<void ***>(b))[0x40 / sizeof(void *)])(b, &mask);
                    alignas(16) float m[16] {};
                    using Matrix_t = void(__fastcall *)(uintptr_t, float *);
                    reinterpret_cast<Matrix_t>((*reinterpret_cast<void ***>(b))[0x18 / sizeof(void *)])(b, m);
                    Core::Trace("pvp:     body %u %p (vt +%llx) mask %08x at %.2f %.2f %.2f", i, reinterpret_cast<void *>(b), static_cast<unsigned long long>(*reinterpret_cast<const uintptr_t *>(b) - gBase), mask, m[12], m[13], m[14]);
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                Core::Trace("pvp:   %s %p: reading hitboxes CRASHED (caught)", who, reinterpret_cast<void *>(agent));
            }
        }

        void TraceCast(uintptr_t results, uintptr_t outIndex) {
            __try {
                const int n             = *reinterpret_cast<const int *>(results + 0x48);
                const uintptr_t hits    = *reinterpret_cast<const uintptr_t *>(results + 0x40);
                const uintptr_t *ents   = *reinterpret_cast<uintptr_t *const *>(results + 0x140);
                Core::Trace("pvp: our arrow cast: %d hit(s), closest %u, closest entity %p, chosen %d", n, *reinterpret_cast<const uint8_t *>(results), reinterpret_cast<void *>(*reinterpret_cast<const uintptr_t *>(results + 0x138)),
                    outIndex ? *reinterpret_cast<const int *>(outIndex) : -2);
                for (int i = 0; i < n && i < 8; ++i) {
                    const uintptr_t rec  = hits + static_cast<uintptr_t>(i) * 0x38;
                    const uintptr_t body = *reinterpret_cast<const uintptr_t *>(rec + 0x18);
                    const uintptr_t ent  = ents ? ents[i] : 0;
                    uint32_t mask        = 0;
                    if (body) {
                        using Mask_t = void(__fastcall *)(uintptr_t, uint32_t *);
                        reinterpret_cast<Mask_t>((*reinterpret_cast<void ***>(body))[0x40 / sizeof(void *)])(body, &mask);
                    }
                    Core::Trace("pvp:   hit %d: entity %p (kind %d), body vt +%llx, mask %08x", i, reinterpret_cast<void *>(ent), ent ? *reinterpret_cast<const int *>(ent + 0x514) : -1,
                        body ? static_cast<unsigned long long>(*reinterpret_cast<const uintptr_t *>(body) - gBase) : 0ULL, mask);
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                Core::Trace("pvp: our arrow cast: reading results CRASHED (caught)");
            }
        }

        void CheckArrowHit(uintptr_t projectile, uintptr_t results, uintptr_t outIndex);

        uintptr_t __fastcall Filter(uintptr_t a1, uintptr_t a2, uintptr_t a3, uintptr_t a4, uintptr_t a5, uintptr_t a6, uintptr_t a7, uintptr_t a8, uintptr_t a9, uintptr_t a10, uintptr_t a11, uintptr_t a12) {
            const bool outer       = !tInSweep;
            tInSweep               = true;
            const uintptr_t result = Filter_original(a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12);
            if (outer) {
                tInSweep = false;
            }
            const uintptr_t first  = a2 ? AgentOfHandle(a2 + 0x28) : 0;
            const uintptr_t second = a2 ? AgentOfHandle(a2 + 0x20) : 0;
            const uintptr_t local  = gLocalAgent.load();
            CheckArrowHit(a2, a5, a7);
            static std::atomic<int> any {0};
            if (any.fetch_add(1) < 3) {
                Core::Trace("pvp: a projectile cast (projectile %p, +0x28 %p, +0x20 %p, we are %p)", reinterpret_cast<void *>(a2), reinterpret_cast<void *>(first), reinterpret_cast<void *>(second), reinterpret_cast<void *>(local));
            }
            const uintptr_t instigator = first == local || second == local ? local : 0;
            if (instigator && gFilterTraces.fetch_add(1) < 6) {
                TraceCast(a5, a7);
                TraceBodies("us", instigator);
                std::vector<uintptr_t> characters;
                {
                    std::lock_guard lock(gAgentsMutex);
                    characters = gCharacterAgents;
                }
                for (const auto agent : characters) {
                    TraceBodies("character", agent);
                }
            }
            return result;
        }

        uintptr_t gRelationCallSite = 0;

        int *__fastcall FactionRelation(int *out, uintptr_t a, uintptr_t b) {
            if (tPvpProjectile && reinterpret_cast<uintptr_t>(_ReturnAddress()) == gRelationCallSite) {
                *out = 3; // hostile
                return out;
            }
            return FactionRelation_original(out, a, b);
        }

        // Client agents (vtable 0x146193A80) use the plain faction checks (0x141DABA10 friendly,
        // 0x141DABA90 hostile): between our replica and another player's, the shooter's game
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
        // as an enemy on the client crashed the game (0x1415A1B85, 2026-11-17).
        thread_local bool tInImpactFx = false;

        std::atomic<int> gImpactTraces {0};

        // Also inside the client projectile sweeps (0x143E1AD30, 0x14295FAE0): our arrows are
        // simulated on our client, which skipped a friendly replica (the arrow went through).
        std::atomic<int> gSweepTraces {0};

        bool __fastcall ClientFriendly(uintptr_t self, uintptr_t other) {
            // (Off: our arrow then hit the replica on our client, and handling that hit crashed the
            // game at 0x1415A1B85. Arrow hits on characters are found by CheckArrowHit instead.)
            constexpr bool kSweepEnemies = false;
            if (kSweepEnemies && tInSweep && IsClientPvpPair(self, other)) {
                if (gSweepTraces.fetch_add(1) < 10) {
                    Core::Trace("pvp: our projectile meets another player's character on the client: an enemy");
                }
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
            return tInImpactFx && IsClientPvpPair(self, other) ? true : ClientHostile_original(self, other);
        }

        Pass12_t Sweep_original    = nullptr;
        Pass12_t PreSweep_original = nullptr;

        uintptr_t __fastcall Sweep(uintptr_t a1, uintptr_t a2, uintptr_t a3, uintptr_t a4, uintptr_t a5, uintptr_t a6, uintptr_t a7, uintptr_t a8, uintptr_t a9, uintptr_t a10, uintptr_t a11, uintptr_t a12) {
            const bool outer = !tInSweep;
            tInSweep         = true;
            const uintptr_t result = Sweep_original(a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12);
            if (outer) {
                tInSweep = false;
            }
            return result;
        }

        uintptr_t __fastcall PreSweep(uintptr_t a1, uintptr_t a2, uintptr_t a3, uintptr_t a4, uintptr_t a5, uintptr_t a6, uintptr_t a7, uintptr_t a8, uintptr_t a9, uintptr_t a10, uintptr_t a11, uintptr_t a12) {
            const bool outer = !tInSweep;
            tInSweep         = true;
            const uintptr_t result = PreSweep_original(a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12);
            if (outer) {
                tInSweep = false;
            }
            return result;
        }

        // Client ShotImpactFx 0x144006860 (stack arguments passed through).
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

        // Hitscan hit -> damage event (0x1409A5E60): traced, to see hits on our characters of others.
        using HitDamage_t = void(__fastcall *)(uintptr_t, uintptr_t, uintptr_t, uintptr_t, uint8_t, uint8_t);
        HitDamage_t HitDamage_original = nullptr;
        std::atomic<int> gHitTraces {0};

        // The amount of a hitscan hit (0x140909700, or 0x140909650 for another kind of weapon),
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
                tOwnHealthWrite = true;
                gSetHealth(hc, value, force ? 1 : 0);
                tOwnHealthWrite = false;
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        bool Kill(uintptr_t agent) {
            __try {
                tOwnHealthWrite = true;
                gKill(agent);
                tOwnHealthWrite = false;
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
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
                tOwnHealthWrite = true;
                if (gSetDowned) {
                    gSetDowned(hc, 1.0f);
                }
                gSetHealth(hc, value, 1);
                tOwnHealthWrite = false;
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        // Damage between players scaled where it lands: the health (and downed health) of other
        // players' characters drops by kPvpScale of what the game takes off. Our own writes
        // (mirroring, Kill, Revive) pass unscaled.
        constexpr float kPvpScale = 0.3f;
        constexpr int kHealthSlots = 32;
        std::atomic<uintptr_t> gCharacterHealth[kHealthSlots] {};
        using HealthWrite_t           = void(__fastcall *)(uintptr_t, float, uint8_t);
        using DownedWrite_t           = void(__fastcall *)(uintptr_t, float);
        HealthWrite_t HealthWrite_original = nullptr;
        DownedWrite_t DownedWrite_original = nullptr;
        std::atomic<int> gScaleTraces {0};

        uintptr_t HealthOf(uintptr_t agent) {
            __try {
                return *reinterpret_cast<const uintptr_t *>(agent + 0x6F0);
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return 0;
            }
        }

        bool IsCharacterHealth(uintptr_t hc) {
            for (const auto &slot : gCharacterHealth) {
                if (slot.load(std::memory_order_relaxed) == hc) {
                    return true;
                }
            }
            return false;
        }

        float Scaled(float current, float value) {
            return value < current ? current - (current - value) * kPvpScale : value;
        }

        void __fastcall HealthWrite(uintptr_t hc, float value, uint8_t force) {
            if (!tOwnHealthWrite && hc && IsCharacterHealth(hc)) {
                const float current = static_cast<float>(*reinterpret_cast<const int *>(hc + 0x78)) + *reinterpret_cast<const float *>(hc + 0x130);
                const float scaled  = Scaled(current, value);
                if (gScaleTraces.fetch_add(1) < 20) {
                    Core::Trace("pvp: character health %.1f -> %.1f, scaled to %.1f", current, value, scaled);
                }
                value = scaled;
            }
            HealthWrite_original(hc, value, force);
        }

        void __fastcall DownedWrite(uintptr_t hc, float value) {
            if (!tOwnHealthWrite && hc && IsCharacterHealth(hc)) {
                const float current = static_cast<float>(*reinterpret_cast<const int *>(hc + 0x118)) + *reinterpret_cast<const float *>(hc + 0x13C);
                value               = Scaled(current, value);
            }
            DownedWrite_original(hc, value);
        }

        // Damage between players: our characters of others have kHealthFactor times their player's
        // health (and maximum), so a hit takes a kHealthFactor-th of it off the player.
        // (Off: 3 made them take no damage at all, the game keeps health at its own maximum.)
        constexpr float kHealthFactor = 1.0f;

        bool SetMaxHealth(uintptr_t agent, int max) {
            __try {
                const uintptr_t hc = *reinterpret_cast<const uintptr_t *>(agent + 0x6F0);
                if (!hc) {
                    return false;
                }
                if (*reinterpret_cast<const int *>(hc + 0x7C) != max) {
                    *reinterpret_cast<int *>(hc + 0x7C) = max;
                }
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        // agent+0x4D9: the game's "allow friendly damage" (players are friends to each other).
        bool AllowFriendlyDamage(uintptr_t agent) {
            __try {
                *reinterpret_cast<uint8_t *>(agent + 0x4D9) = 1;
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }
    } // namespace

    bool InitPvp() {
        gBase             = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        const auto health = FindPattern("48 89 5C 24 10 48 89 74 24 18 57 48 83 EC 40 4C 8B 51");
        const auto kill   = FindPattern("40 53 48 83 EC 20 48 8B D9 45 33 C0 48 8B 89");
        const auto downed = FindPattern("40 53 48 83 EC 30 48 8B D9 0F 29 74 24 20 48 8B 49 08 48 8D");
        gSetDowned        = downed == gBase + 0x9D76C0 ? reinterpret_cast<SetDowned_t>(downed) : nullptr;
        // (Health write hooks: off. Damage never went through them, and characters no longer came
        // back to life while they were on, 2026-11-17.)
        gSetHealth        = health == gBase + 0x9D7A80 ? reinterpret_cast<SetHealth_t>(health) : nullptr;
        gKill             = kill == gBase + 0xD13CB0 ? reinterpret_cast<Kill_t>(kill) : nullptr;
        Core::Trace("pvp: SetHealth %p, Kill %p", reinterpret_cast<void *>(gSetHealth), reinterpret_cast<void *>(gKill));
        const auto friendly = FindPattern("48 89 5C 24 08 57 48 83 EC 20 48 8B FA 48 8B D9 E8 ? ? ? ? 84 C0 75 35 48 8B 8B 90 06 00 00");
        // (Its pattern also matches 0x140D13040, found first: the bytes are checked in place.)
        const uintptr_t hostile = std::memcmp(reinterpret_cast<const void *>(gBase + 0xD13100), "\x48\x89\x5C\x24\x08\x57\x48\x83\xEC\x20\x48\x8B\xFA\x48\x8B\xD9\xE8", 17) == 0
                                          && std::memcmp(reinterpret_cast<const void *>(gBase + 0xD13100 + 21), "\x84\xC0\x74\x35", 4) == 0
                                      ? gBase + 0xD13100
                                      : 0;
        const auto hit      = FindPattern("4C 89 4C 24 20 4C 89 44 24 18 48 89 4C 24 08 55 56 57 41 54 41 55 48 8D AC 24 50 C0 FF FF");
        const bool friendlyOk = friendly == gBase + 0xD130A0
                                && MH_CreateHook(reinterpret_cast<void *>(friendly), reinterpret_cast<LPVOID>(&IsFriendly), reinterpret_cast<void **>(&IsFriendly_original)) == MH_OK;
        const bool hostileOk = hostile == gBase + 0xD13100
                               && MH_CreateHook(reinterpret_cast<void *>(hostile), reinterpret_cast<LPVOID>(&IsHostile), reinterpret_cast<void **>(&IsHostile_original)) == MH_OK;
        {
            // Prologues checked in place: sub rsp,48h / push rbx; sub rsp,30h.
            const bool amountOk = *reinterpret_cast<const uint32_t *>(gBase + 0x909700) == 0x48EC8348
                                  && *reinterpret_cast<const uint32_t *>(gBase + 0x909650) == 0x83485340
                                  && MH_CreateHook(reinterpret_cast<void *>(gBase + 0x909700), reinterpret_cast<LPVOID>(&Amount), reinterpret_cast<void **>(&Amount_original)) == MH_OK
                                  && MH_CreateHook(reinterpret_cast<void *>(gBase + 0x909650), reinterpret_cast<LPVOID>(&AmountB), reinterpret_cast<void **>(&AmountB_original)) == MH_OK;
            Core::Trace("pvp: shot damage scaling %s", amountOk ? "hooked" : "NOT hooked");
        }
        const bool hitOk = hit == gBase + 0x9A5E60
                           && MH_CreateHook(reinterpret_cast<void *>(hit), reinterpret_cast<LPVOID>(&HitDamage), reinterpret_cast<void **>(&HitDamage_original)) == MH_OK;
        {
            const auto projectile = FindPattern("48 8B C4 48 89 48 08 53 48 81 EC D0");
            const auto relation   = FindPattern("E9 ? ? ? ? 51 34 1D");
            const auto callSite   = FindPattern("4C 8B C7 48 8D 8C 24 F8 00 00 00 48 8B D0 E8 ? ? ? ? 83 38 00 0F 84");
            const auto cFriendly  = FindPattern("48 83 EC 28 48 3B CA 75 07 B0");
            const auto cHostile   = FindPattern("48 83 EC 28 48 3B CA 75 07 32 C0 48 83 C4 28 C3 48 8B 89 88 04 00 00 48 8B 92 88 04 00 00 48 85 C9 74 42");
            gRelationCallSite     = callSite == gBase + 0xA94403 ? callSite + 0x13 : 0;
            const bool projectileOk = projectile == gBase + 0xA94330 && relation == gBase + 0x1D2D670 && gRelationCallSite
                                      && MH_CreateHook(reinterpret_cast<void *>(projectile), reinterpret_cast<LPVOID>(&ProjectileDamage), reinterpret_cast<void **>(&ProjectileDamage_original)) == MH_OK
                                      && MH_CreateHook(reinterpret_cast<void *>(relation), reinterpret_cast<LPVOID>(&FactionRelation), reinterpret_cast<void **>(&FactionRelation_original)) == MH_OK;
            const auto setHit = FindPattern("48 89 4C 24 08 55 53 56 57 41 56 48 8D AC 24 70");
            const auto onHit  = FindPattern("48 8B C4 48 83 EC 68 48 89 58 18 48 89 68 20");
            const bool diagOk = setHit == gBase + 0x291B4F0 && onHit == gBase + 0xB95150
                                && MH_CreateHook(reinterpret_cast<void *>(setHit), reinterpret_cast<LPVOID>(&SetHit), reinterpret_cast<void **>(&SetHit_original)) == MH_OK
                                && MH_CreateHook(reinterpret_cast<void *>(onHit), reinterpret_cast<LPVOID>(&OnHit), reinterpret_cast<void **>(&OnHit_original)) == MH_OK;
            const auto filter  = FindPattern("48 8B C4 4C 89 40 18 48 89 48 08 55 57 48 8D A8 C8 FC FF FF");
            const bool filterOk = filter == gBase + 0x28BE480
                                  && MH_CreateHook(reinterpret_cast<void *>(filter), reinterpret_cast<LPVOID>(&Filter), reinterpret_cast<void **>(&Filter_original)) == MH_OK;
            Core::Trace("pvp: projectile hit diagnostics %s, cast %s", diagOk ? "hooked" : "NOT hooked", filterOk ? "hooked" : "NOT hooked");
            {
                const auto sweep    = FindPattern("4C 8B DC 55 41 55 41 56 41 57 49 8D AB 48");
                const bool sweepOk  = sweep == gBase + 0x3E1AD30
                                     && MH_CreateHook(reinterpret_cast<void *>(sweep), reinterpret_cast<LPVOID>(&Sweep), reinterpret_cast<void **>(&Sweep_original)) == MH_OK;
                const bool pre2Ok   = std::memcmp(reinterpret_cast<const void *>(gBase + 0x295FAE0), "\x48\x89\x5C\x24\x08\x48\x89\x74\x24\x10\x48\x89\x7C\x24\x18\x41\x56", 17) == 0
                                     && MH_CreateHook(reinterpret_cast<void *>(gBase + 0x295FAE0), reinterpret_cast<LPVOID>(&PreSweep), reinterpret_cast<void **>(&PreSweep_original)) == MH_OK;
                Core::Trace("pvp: client projectile sweeps: %s, %s", sweepOk ? "hooked" : "NOT hooked", pre2Ok ? "hooked" : "NOT hooked");
            }
            const auto impact   = FindPattern("48 8B C4 48 89 50 10 48 89 48 08 55 53 56 57 41 54 41 55 41 56 41 57 48 8D A8 28");
            const bool clientOk = cFriendly == gBase + 0x1DABA10 && cHostile == gBase + 0x1DABA90 && impact == gBase + 0x4006860
                                  && MH_CreateHook(reinterpret_cast<void *>(impact), reinterpret_cast<LPVOID>(&ImpactFx), reinterpret_cast<void **>(&ImpactFx_original)) == MH_OK
                                  && MH_CreateHook(reinterpret_cast<void *>(cFriendly), reinterpret_cast<LPVOID>(&ClientFriendly), reinterpret_cast<void **>(&ClientFriendly_original)) == MH_OK
                                  && MH_CreateHook(reinterpret_cast<void *>(cHostile), reinterpret_cast<LPVOID>(&ClientHostile), reinterpret_cast<void **>(&ClientHostile_original)) == MH_OK;
            Core::Trace("pvp: projectile damage %p, relation %p, call site %p: %s; client relations %p %p: %s", reinterpret_cast<void *>(projectile), reinterpret_cast<void *>(relation),
                reinterpret_cast<void *>(callSite), projectileOk ? "hooked" : "NOT hooked", reinterpret_cast<void *>(cFriendly), reinterpret_cast<void *>(cHostile), clientOk ? "hooked" : "NOT hooked");
        }
        Core::Trace("pvp: friendly check %p (%s), hostile check %p (%s), hit damage %p (%s)", reinterpret_cast<void *>(friendly), friendlyOk ? "hooked" : "NOT hooked",
                    reinterpret_cast<void *>(hostile), hostileOk ? "hooked" : "NOT hooked", reinterpret_cast<void *>(hit), hitOk ? "hooked" : "NOT hooked");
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
            int slot = 0;
            for (const auto &character : characters) {
                gCharacterAgents.push_back(character.agent);
                const uintptr_t hc = HealthOf(character.agent);
                if (slot < kHealthSlots) {
                    gCharacterHealth[slot++].store(hc, std::memory_order_relaxed);
                }
            }
            while (slot < kHealthSlots) {
                gCharacterHealth[slot++].store(0, std::memory_order_relaxed);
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
            // Its player's health as this character has it: never above its own maximum (the game
            // brings it back down, which looked like damage).
            float ownMax = 0.0f;
            ReadMaxHealth(character.agent, &ownMax);
            float target = character.health * kHealthFactor;
            if (ownMax > 0.0f && target > ownMax) {
                target = ownMax;
            }
            // Below 1 the game kills it outright (and it no longer comes back).
            if (character.health > 0.0f && target < 1.0f) {
                target = 1.0f;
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
                const float lost = (found->second - now) / kHealthFactor;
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
            {
                std::lock_guard lock(gMutex);
                // Dead for its player, or still dead here (not brought back yet): left where it fell.
                gDead[character.playerId] = character.health <= 0.0f || now <= 0.0f;
                if (now <= 0.0f && std::find(gDiedAgents.begin(), gDiedAgents.end(), character.agent) == gDiedAgents.end()) {
                    gDiedAgents.push_back(character.agent);
                }
            }
            if (character.health <= 0.0f) {
                if (now > 0.0f) {
                    Kill(character.agent);
                    Core::Trace("pvp: player %llu died", static_cast<unsigned long long>(character.playerId));
                }
            }
            else if (now <= 0.0f) {
                // Dead here, alive for its player: brought back, at most every 2 s.
                // (Not brought back to life: its body stays gone on the client. It is replaced by a
                // new character instead, see HasDied.)
                // What it has now (the game may give it less than asked): not a loss to report.
                float current = 0.0f;
                ReadHealth(character.agent, &current);
                gMirrored[character.agent] = current;
                continue;
            }
            else if (std::abs(now - target) > 0.5f) {
                SetHealth(character.agent, target, true);
                float after = 0.0f;
                ReadHealth(character.agent, &after);
                static int traces = 0;
                if (traces++ < 10) {
                    Core::Trace("pvp: player %llu's character health %.1f -> %.1f (asked %.1f)", static_cast<unsigned long long>(character.playerId), now, after, target);
                }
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
