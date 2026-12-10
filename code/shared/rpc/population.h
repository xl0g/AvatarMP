#pragma once

#include <cstdint>

namespace AvatarMP::Shared::RPC {
    // The kinds of the game's own population a world lets in (GameRules::population, server.json
    // "native_population"). By the NPC config's name; decor: the level's ghost CAPs (a base's coffee
    // drinkers); ambient: the game's ambient system (amb+0x1D6, also under "ambient_npcs").
    namespace Population {
        constexpr uint8_t kWildlife   = 1 << 0; // wildlife_*
        constexpr uint8_t kNavi       = 1 << 1; // navi_*
        constexpr uint8_t kResistance = 1 << 2; // human_resistance_*
        constexpr uint8_t kRda        = 1 << 3; // rda_*
        constexpr uint8_t kOther      = 1 << 4; // any other config
        constexpr uint8_t kDecor      = 1 << 5;
        constexpr uint8_t kAmbient    = 1 << 6;
        constexpr uint8_t kAll        = 0x7F;
        struct Kind {
            const char *name;
            uint8_t bit;
        };
        constexpr Kind kKinds[] = {{"wildlife", kWildlife}, {"navi", kNavi}, {"resistance", kResistance}, {"rda", kRda}, {"other", kOther}, {"decor", kDecor}, {"ambient", kAmbient}};
    } // namespace Population
} // namespace AvatarMP::Shared::RPC
