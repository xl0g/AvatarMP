#include <utils/safe_win32.h>

#include "pvp.h"

#include "patterns.h"

#include "core/trace.h"

#include <MinHook.h>

#include <atomic>
#include <cmath>
#include <mutex>
#include <unordered_map>

namespace AvatarMP::Game {
    namespace {
        uintptr_t gBase = 0;
        using SetHealth_t = void(__fastcall *)(uintptr_t, float, uint8_t);
        using Kill_t      = void(__fastcall *)(uintptr_t);
        SetHealth_t gSetHealth = nullptr;
        Kill_t gKill           = nullptr;

        std::mutex gMutex;
        float gLocalHealth = -1.0f;
        float gLocalMax    = 0.0f;
        float gTaken       = 0.0f;
        std::vector<std::pair<uint64_t, float>> gDealt;
        // Per character: the health we last set it to (what its player reported).
        std::unordered_map<uintptr_t, float> gMirrored;
        std::unordered_map<uint64_t, ULONGLONG> gHitAt;
        // Players whose character is dead here (until they report health again).
        std::unordered_map<uint64_t, bool> gDead;

        // Our server agent and our characters of other players, for the relation hooks below.
        std::atomic<uintptr_t> gLocalAgent {0};
        std::mutex gAgentsMutex;
        std::vector<uintptr_t> gCharacterAgents;

        bool IsPvpPair(uintptr_t a, uintptr_t b) {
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

        bool __fastcall IsHostile(uintptr_t self, uintptr_t other) {
            if (IsPvpPair(self, other)) {
                return true;
            }
            return IsHostile_original(self, other);
        }

        // Hitscan hit -> damage event (0x1409A5E60): traced, to see hits on our characters of others.
        using HitDamage_t = void(__fastcall *)(uintptr_t, uintptr_t, uintptr_t, uintptr_t, uint8_t, uint8_t);
        HitDamage_t HitDamage_original = nullptr;
        std::atomic<int> gHitTraces {0};

        void __fastcall HitDamage(uintptr_t pool, uintptr_t attacker, uintptr_t weapon, uintptr_t shot, uint8_t a, uint8_t b) {
            if (attacker == gLocalAgent.load() && gHitTraces.fetch_add(1) < 20) {
                Core::Trace("pvp: our hit damage (shot %p)", reinterpret_cast<void *>(shot));
            }
            HitDamage_original(pool, attacker, weapon, shot, a, b);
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
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        bool Kill(uintptr_t agent) {
            __try {
                gKill(agent);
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
        gSetHealth        = health == gBase + 0x9D7A80 ? reinterpret_cast<SetHealth_t>(health) : nullptr;
        gKill             = kill == gBase + 0xD13CB0 ? reinterpret_cast<Kill_t>(kill) : nullptr;
        Core::Trace("pvp: SetHealth %p, Kill %p", reinterpret_cast<void *>(gSetHealth), reinterpret_cast<void *>(gKill));
        const auto friendly = FindPattern("48 89 5C 24 08 57 48 83 EC 20 48 8B FA 48 8B D9 E8 ? ? ? ? 84 C0 75 35 48 8B 8B 90 06 00 00");
        const auto hostile  = FindPattern("48 89 5C 24 08 57 48 83 EC 20 48 8B FA 48 8B D9 E8 ? ? ? ? 84 C0 74 35 48 8B 8B 90 06 00 00");
        const auto hit      = FindPattern("4C 89 4C 24 20 4C 89 44 24 18 48 89 4C 24 08 55 56 57 41 54 41 55 48 8D AC 24 50 C0 FF FF");
        const bool friendlyOk = friendly == gBase + 0xD130A0
                                && MH_CreateHook(reinterpret_cast<void *>(friendly), reinterpret_cast<LPVOID>(&IsFriendly), reinterpret_cast<void **>(&IsFriendly_original)) == MH_OK;
        const bool hostileOk = hostile == gBase + 0xD13100
                               && MH_CreateHook(reinterpret_cast<void *>(hostile), reinterpret_cast<LPVOID>(&IsHostile), reinterpret_cast<void **>(&IsHostile_original)) == MH_OK;
        const bool hitOk = hit == gBase + 0x9A5E60
                           && MH_CreateHook(reinterpret_cast<void *>(hit), reinterpret_cast<LPVOID>(&HitDamage), reinterpret_cast<void **>(&HitDamage_original)) == MH_OK;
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
            gLocalMax    = max;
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
            if (found != gMirrored.end() && now < found->second - 0.5f && found->second > 0.0f) {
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
            {
                std::lock_guard lock(gMutex);
                gDead[character.playerId] = character.health <= 0.0f;
            }
            if (character.health <= 0.0f) {
                if (now > 0.0f) {
                    Kill(character.agent);
                    Core::Trace("pvp: player %llu died", static_cast<unsigned long long>(character.playerId));
                }
            }
            else if (std::abs(now - character.health) > 0.5f) {
                SetHealth(character.agent, character.health, true);
            }
            gMirrored[character.agent] = character.health;
        }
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
