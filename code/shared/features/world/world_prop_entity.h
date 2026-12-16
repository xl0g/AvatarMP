#pragma once

#include <networking/replication/network_entity.h>

#include <mafianet/string.h>

#include <cstdint>
#include <string>

namespace AvatarMP::Shared::Entities {
    namespace Replication = Framework::Networking::Replication;

    // A prop the server puts in the world (server.json "world_props", world.json "props", the world
    // editor; docs/design/world_sync.md): each client within range spawns that prop (its spawn info's
    // name, AvatarMP/props.txt) there on its game's server, and removes it out of range. Static: nobody
    // simulates it, the server alone moves it.
    class WorldPropEntity : public Replication::NetworkEntity {
      public:
        static constexpr const char *kTypeName = "AvatarMP::WorldProp";
        static constexpr float kStreamRange    = 300.0f;

        std::string name;     // prop spawn info (its asset path, or the end of it)
        float heading = 0.0f; // radians
        // Raised by the server when it places the prop anew (the world editor): every client spawns
        // it again there.
        uint16_t revision = 0;
        float scale       = 1.0f; // uniform, in the prop's spawn matrix (whether the game honours it: to see)

        void SerializeFields(Replication::FieldSerializer &fields) override {
            fields.Field(heading);
            fields.Field(revision);
            fields.Field(scale);
        }

        void OnSerializeConstruction(Replication::FieldSerializer &fields) override {
            MafiaNet::RakString text(name.c_str());
            fields.Field(text);
            if (!fields.Writing()) {
                name = text.C_String();
            }
        }
    };
} // namespace AvatarMP::Shared::Entities
