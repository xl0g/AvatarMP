#pragma once

#include <cstdint>
#include <utility>
#include <vector>

namespace AvatarMP::Game {
    // Player versus player (docs/re/weapons.md section 6.2, player_state.md section 2): the
    // shooter's game lets its player hurt other players' characters, reads what they lost and sends
    // it; the victim's game takes it off its own player. Characters mirror their player's health.
    bool InitPvp();
    // The server's rules (Shared::RPC::GameRules): PvP on, the share of gun damage between players,
    // an arrow's damage.
    void SetPvpRules(bool on, float shotScale, float arrowDamage);
    // The server's pvp_hostile (GameRules::pvpHostile): 1 other players' characters are enemies to
    // our player's reticle (red, with PvP on), 0 they stay friends (the game's own: green). Other
    // values (2 teams, reserved) count as 0.
    void SetPvpHostile(int mode);

    // Game's server thread, every tick. localAgent: our server agent. characters: (player id,
    // their character's server agent, the health they report; negative when unknown).
    struct PvpCharacter {
        uint64_t playerId;
        uintptr_t agent;
        float health;
    };
    void ProcessPvp(uintptr_t localAgent, const std::vector<PvpCharacter> &characters);

    // Our player's health now (negative until known), for PlayerEntity.
    float GetLocalHealth();
    float GetLocalMaxHealth();
    // Damage our characters of others took (player id, amount), to send.
    std::vector<std::pair<uint64_t, float>> TakeDealtDamage();
    // Whether that player's character plays the game's own animations here: just hit by us (hit
    // reaction) or dead (death).
    bool RecentlyHit(uint64_t playerId);
    // Client (animation) thread: our player's client agent and the replicas of other players'
    // characters, which the game's client then treats as enemies of each other (blood, impacts).
    void SetClientPlayer(uintptr_t agent);
    void SetClientCharacter(uint64_t playerId, uintptr_t replica);
    // Whether that character died here (game's server thread): it is then replaced, never reused.
    bool HasDied(uintptr_t agent);
    // The character of that player is going (native leave): every pointer to it and its replica
    // forgotten, server and client side.
    void ForgetPvpCharacter(uint64_t playerId, uintptr_t agent, uintptr_t replica);
    // That character was brought back to life (its death forgotten).
    void ForgetDeath(uintptr_t agent);
    // Game's server thread: health back to the agent's maximum; whether it is dead.
    bool HealFully(uintptr_t agent);
    bool IsDeadAgent(uintptr_t agent);
    // Game's server thread: an agent's health (false when unreadable), and set (<= 0: killed the
    // game's way; a dead agent is not brought back).
    bool ReadAgentHealth(uintptr_t agent, float &health);
    bool SetAgentHealth(uintptr_t agent, float health);
    // Whether that player's character is dead here (its body is then left where it fell).
    bool IsDeadHere(uint64_t playerId);
    // Damage we take from another player, applied on the next server tick.
    void QueueDamageTaken(float amount);
    // Test (live console "dealt"): damage to another player sent as if our player hit them.
    void QueueDamageDealt(uint64_t playerId, float amount);
} // namespace AvatarMP::Game
