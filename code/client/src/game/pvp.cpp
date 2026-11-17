#include <utils/safe_win32.h>

#include "pvp.h"

#include "patterns.h"

#include "core/trace.h"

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
        return gSetHealth && gKill;
    }

    void ProcessPvp(uintptr_t localAgent, const std::vector<PvpCharacter> &characters) {
        if (!gSetHealth || !gKill || !localAgent) {
            return;
        }
        AllowFriendlyDamage(localAgent);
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
                }
                Core::Trace("pvp: player %llu's character lost %.1f here: sent", static_cast<unsigned long long>(character.playerId), lost);
            }
            if (character.health < 0.0f) {
                gMirrored[character.agent] = now;
                continue;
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
