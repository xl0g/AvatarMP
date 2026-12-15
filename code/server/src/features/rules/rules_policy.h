#pragma once

#include "shared/rpc/game_rules.h"
#include "shared/rpc/population.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <iterator>
#include <string>
#include <vector>

// The pure rules of RulesModule: server.json values and admin command arguments to what the
// server sends. No Framework state: tested in AvatarMPTests (code/tests/rules_ut.h).
namespace AvatarMP::Features::Rules::Policy {
    // The game's weather states by name (docs/re/world.md 1c), 0: free; a number 1..5 too; -1: unknown.
    inline int WeatherByName(const std::string &name) {
        static const char *const kNames[] = {"free", "good", "overcast", "clearing", "rain", "storm"};
        for (int i = 0; i < 6; ++i) {
            if (name == kNames[i]) {
                return i;
            }
        }
        const int n = std::atoi(name.c_str());
        return n >= 1 && n <= 5 ? n : -1;
    }

    // server.json "world_population" ("server": none of the game's own) and "native_population"
    // (the kinds let in, by name).
    inline uint8_t PopulationMaskOf(const std::string &worldPopulation, const nlohmann::json &kinds) {
        if (worldPopulation == "server") {
            return 0;
        }
        uint8_t mask = 0;
        for (const auto &item : kinds) {
            for (const auto &kind : Shared::RPC::Population::kKinds) {
                if (item.is_string() && item.get<std::string>() == kind.name) {
                    mask |= kind.bit;
                }
            }
        }
        return mask;
    }

    // /population all|none|config|<kind> [on|off] with the mask in force: false on bad arguments;
    // else `override` is the new override (-1: back to server.json). A kind without on/off toggles.
    inline bool PopulationCommand(const std::vector<std::string> &args, uint8_t mask, int &override) {
        using namespace Shared::RPC::Population;
        if (args.empty()) {
            return false;
        }
        if (args[0] == "config") {
            override = -1;
            return true;
        }
        if (args[0] == "all" || args[0] == "none") {
            override = args[0] == "all" ? kAll : 0;
            return true;
        }
        const auto kind = std::find_if(std::begin(kKinds), std::end(kKinds), [&](const Kind &k) {
            return args[0] == k.name;
        });
        if (kind == std::end(kKinds)) {
            return false;
        }
        const bool on = args.size() < 2 ? !(mask & kind->bit) : args[1] == "on";
        override      = on ? (mask | kind->bit) : (mask & ~kind->bit);
        return true;
    }

    // server.json "pvp_hostile": "always", else never ("teams" is reserved: no team ids yet).
    inline uint8_t PvpHostileOf(const std::string &text) {
        using Rules = Shared::RPC::GameRules;
        return text == "always" ? Rules::kHostileAlways : Rules::kHostileNever;
    }

    // RulesModule::SetPvpHostile's mode: -1 back to server.json, kHostileAlways, anything else never.
    inline int PvpHostileOverride(int mode) {
        using Rules = Shared::RPC::GameRules;
        return mode < 0 ? -1 : (mode == Rules::kHostileAlways ? Rules::kHostileAlways : Rules::kHostileNever);
    }

    // server.json "spawn": [x, y, z, heading?]; false when it has fewer than 3 values. Non-numbers read 0.
    inline bool SpawnOf(const nlohmann::json &spawn, float (&out)[4]) {
        if (!spawn.is_array() || spawn.size() < 3) {
            return false;
        }
        for (size_t i = 0; i < 4 && i < spawn.size(); ++i) {
            out[i] = spawn[i].is_number() ? spawn[i].get<float>() : 0.0f;
        }
        return true;
    }

    // server.json "loadout": the item names, one per line (non-strings skipped).
    inline std::string LoadoutOf(const nlohmann::json &items) {
        std::string out;
        for (const auto &item : items) {
            if (item.is_string()) {
                out += item.get<std::string>() + "\n";
            }
        }
        return out;
    }

    // /time <hour>: clamped to 0..23.99 (a non-number reads 0).
    inline float TimeHourOf(const std::string &arg) {
        return std::clamp(static_cast<float>(std::atof(arg.c_str())), 0.0f, 23.99f);
    }
} // namespace AvatarMP::Features::Rules::Policy
