#pragma once

#include "population.h"

#include <networking/rpc/rpc.h>

#include <cstdint>
#include <string>

namespace AvatarMP::Shared::RPC {
    // The server's rules for a session (server.json "mod" object), sent to each player once in the
    // world and whenever they change: the server decides, as on FiveM. Server -> client.
    struct GameRules {
        static constexpr auto kIdentifier  = FW_RPC_IDENTIFIER("AvatarMP::GameRules");
        static constexpr uint32_t kMaxText = 4096;

        uint8_t pvp         = 1;     // shots and arrows hurt other players
        float shotScale     = 0.3f;  // share of a gun's normal damage between players
        float arrowDamage   = 20.0f; // health an arrow takes from another player
        uint8_t hud         = 1;     // the game's HUD shown
        float timeHour      = -1.0f; // the world's time of day (0..24), negative: left to each game
        uint8_t timeFrozen  = 0;     // time stopped at timeHour
        uint8_t ambient     = 1;     // the game's ambient NPCs
        uint8_t hasSpawn    = 0;     // players are put at spawn on entering the world
        float spawn[4] {};           // x, y, z, heading
        uint8_t population  = Population::kAll; // the kinds of the game's own population let in (0: the server's NPCs only)
        // Other players' characters to a player's reticle (server.json "pvp_hostile", docs/re/friendly_reticle.md):
        // kHostileNever friends (green, the game's own), kHostileAlways enemies (red; needs pvp).
        static constexpr uint8_t kHostileNever  = 0;
        static constexpr uint8_t kHostileAlways = 1;
        static constexpr uint8_t kHostileTeams  = 2; // reserved: enemies unless on the same team (no teams yet)
        uint8_t pvpHostile  = kHostileNever;
        std::string loadout;         // weapon item names given on entering the world, one per line

        void Serialize(MafiaNet::BitStream *bs, bool write) {
            bs->Serialize(write, pvp);
            bs->Serialize(write, shotScale);
            bs->Serialize(write, arrowDamage);
            bs->Serialize(write, hud);
            bs->Serialize(write, timeHour);
            bs->Serialize(write, timeFrozen);
            bs->Serialize(write, ambient);
            bs->Serialize(write, hasSpawn);
            for (float &value : spawn) {
                bs->Serialize(write, value);
            }
            bs->Serialize(write, population);
            bs->Serialize(write, pvpHostile);
            uint32_t size = static_cast<uint32_t>(loadout.size());
            bs->Serialize(write, size);
            if (write) {
                bs->AlignWriteToByteBoundary();
                bs->WriteAlignedBytes(reinterpret_cast<const unsigned char *>(loadout.data()), size);
                return;
            }
            if (size > kMaxText) {
                loadout.clear();
                return;
            }
            loadout.resize(size);
            bs->AlignReadToByteBoundary();
            if (!bs->ReadAlignedBytes(reinterpret_cast<unsigned char *>(loadout.data()), size)) {
                loadout.clear();
            }
        }
    };
} // namespace AvatarMP::Shared::RPC
