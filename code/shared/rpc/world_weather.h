#pragma once

#include <networking/rpc/rpc.h>

#include <cstdint>

namespace AvatarMP::Shared::RPC {
    // The world's weather, decided by the server (/weather, server.json "weather"): every game puts all
    // of its weather areas in that state and locks them (docs/re/world.md 1c). States are the game's:
    // 1 good, 2 overcast (turning to rain), 3 clearing (rain to overcast), 4 rain, 5 storm (extreme).
    //   server -> client: `state` (0: left to each game, its areas unlocked), `immediate` (else blended).
    struct WorldWeather {
        static constexpr auto kIdentifier = FW_RPC_IDENTIFIER("AvatarMP::WorldWeather");

        uint8_t state     = 0;
        uint8_t immediate = 1;

        void Serialize(MafiaNet::BitStream *bs, bool write) {
            bs->Serialize(write, state);
            bs->Serialize(write, immediate);
        }
    };
} // namespace AvatarMP::Shared::RPC
