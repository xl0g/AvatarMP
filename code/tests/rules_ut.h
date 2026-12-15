#pragma once

#include "features/rules/rules_policy.h"
#include "shared/rpc/population.h"

#include <nlohmann/json.hpp>

// The game's own population a world lets in (Shared::RPC::Population): the kinds by config name,
// server.json's lists and the /population command.
MODULE(population, {
    using namespace AvatarMP::Shared::RPC::Population;
    using namespace AvatarMP::Features::Rules::Policy;

    IT("has one distinct bit per kind, all of them in kAll", {
        uint8_t seen = 0;
        for (const Kind &kind : kKinds) {
            EQUALS(int(seen & kind.bit), 0);
            seen |= kind.bit;
        }
        EQUALS(int(seen), int(kAll));
    });

    IT("tells an NPC config's kind by its name", {
        EQUALS(int(KindOfName("wildlife_viperwolf")), int(kWildlife));
        EQUALS(int(KindOfName("navi_hunter_01")), int(kNavi));
        EQUALS(int(KindOfName("human_resistance_male")), int(kResistance));
        EQUALS(int(KindOfName("rda_soldier")), int(kRda));
        EQUALS(int(KindOfName("amp_suit")), int(kOther));
        EQUALS(int(KindOfName("")), int(kOther));
        EQUALS(int(KindOfName("wildlife")), int(kOther)); // the prefix includes its '_'
    });

    IT("lets a kind in only when its bit is set", {
        CHECK(LetsIn(kAll, kRda));
        CHECK_NOT(LetsIn(0, kRda));
        CHECK(LetsIn(kNavi | kDecor, kDecor));
        CHECK_NOT(LetsIn(kNavi | kDecor, kWildlife));
    });

    IT("reads server.json's population", {
        EQUALS(int(PopulationMaskOf("server", nlohmann::json::array({"navi"}))), 0);
        EQUALS(int(PopulationMaskOf("", nlohmann::json::array({"navi", "rda", "unknown", 3}))), int(kNavi | kRda));
        EQUALS(int(PopulationMaskOf("native", nlohmann::json())), 0); // no list: none
    });

    IT("runs /population", {
        int override = 5;
        CHECK_NOT(PopulationCommand({}, kAll, override));
        CHECK_NOT(PopulationCommand({"dragons"}, kAll, override));
        EQUALS(override, 5);
        CHECK(PopulationCommand({"none"}, kAll, override));
        EQUALS(override, 0);
        CHECK(PopulationCommand({"all"}, 0, override));
        EQUALS(override, int(kAll));
        CHECK(PopulationCommand({"config"}, 0, override));
        EQUALS(override, -1);
        CHECK(PopulationCommand({"rda", "off"}, kAll, override));
        EQUALS(override, int(kAll & ~kRda));
        CHECK(PopulationCommand({"rda", "on"}, 0, override));
        EQUALS(override, int(kRda));
        CHECK(PopulationCommand({"navi"}, kNavi, override)); // toggles
        EQUALS(override, 0);
        CHECK(PopulationCommand({"navi"}, 0, override));
        EQUALS(override, int(kNavi));
    });
})

// The rest of server.json and the admin commands of RulesModule.
MODULE(game_rules_config, {
    using namespace AvatarMP::Features::Rules::Policy;
    using Rules = AvatarMP::Shared::RPC::GameRules;

    IT("reads weather names and numbers", {
        EQUALS(WeatherByName("free"), 0);
        EQUALS(WeatherByName("good"), 1);
        EQUALS(WeatherByName("storm"), 5);
        EQUALS(WeatherByName("3"), 3);
        EQUALS(WeatherByName("0"), -1);
        EQUALS(WeatherByName("6"), -1);
        EQUALS(WeatherByName("snow"), -1);
        EQUALS(WeatherByName(""), -1);
    });

    IT("reads pvp_hostile, teams being reserved", {
        EQUALS(int(PvpHostileOf("always")), int(Rules::kHostileAlways));
        EQUALS(int(PvpHostileOf("never")), int(Rules::kHostileNever));
        EQUALS(int(PvpHostileOf("teams")), int(Rules::kHostileNever));
        EQUALS(PvpHostileOverride(-3), -1);
        EQUALS(PvpHostileOverride(Rules::kHostileAlways), int(Rules::kHostileAlways));
        EQUALS(PvpHostileOverride(Rules::kHostileTeams), int(Rules::kHostileNever));
    });

    IT("reads a spawn of 3 or 4 numbers", {
        float spawn[4] {9.0f, 9.0f, 9.0f, 9.0f};
        CHECK_NOT(SpawnOf(nlohmann::json::array({1.0, 2.0}), spawn));
        CHECK_NOT(SpawnOf(nlohmann::json("here"), spawn));
        EQUALS(spawn[0], 9.0f);
        CHECK(SpawnOf(nlohmann::json::array({1.0, 2.0, 3.0}), spawn));
        EQUALS(spawn[2], 3.0f);
        EQUALS(spawn[3], 9.0f); // no heading: left as it was
        CHECK(SpawnOf(nlohmann::json::array({1.0, "x", 3.0, 1.5, 99.0}), spawn));
        EQUALS(spawn[1], 0.0f);
        EQUALS(spawn[3], 1.5f);
    });

    IT("reads the loadout as lines", {
        EQUALS(LoadoutOf(nlohmann::json::array({"bow", 3, "rifle"})), std::string("bow\nrifle\n"));
        EQUALS(LoadoutOf(nlohmann::json()), std::string());
    });

    IT("clamps /time", {
        EQUALS(TimeHourOf("12.5"), 12.5f);
        EQUALS(TimeHourOf("30"), 23.99f);
        EQUALS(TimeHourOf("-4"), 0.0f);
        EQUALS(TimeHourOf("noon"), 0.0f);
    });
})
