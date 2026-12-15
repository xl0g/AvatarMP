#pragma once

#include <cstdint>
#include <cstring>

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

        // The kind of an NPC config by its name (decor and ambient are told by where they come from).
        inline uint8_t KindOfName(const char *name) {
            const auto starts = [&](const char *prefix) {
                return std::strncmp(name, prefix, std::strlen(prefix)) == 0;
            };
            return starts("wildlife_") ? kWildlife : starts("navi_") ? kNavi : starts("human_resistance") ? kResistance : starts("rda_") ? kRda : kOther;
        }

        // Whether a world's mask lets that kind in.
        constexpr bool LetsIn(uint8_t mask, uint8_t kind) {
            return (mask & kind) != 0;
        }
    } // namespace Population
} // namespace AvatarMP::Shared::RPC
