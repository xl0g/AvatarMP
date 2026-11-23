#pragma once

#include <networking/replication/network_entity.h>

#include <mafianet/string.h>

#include <string>

namespace AvatarMP::Shared::Entities {
    namespace Replication = Framework::Networking::Replication;

    // An NPC the server puts in the world (server.json "world_npcs", docs/design/world_sync.md): each
    // client within range spawns one of its NPC config there on its game's server, and removes it out
    // of range. Its position is the entity's.
    class WorldNpcEntity : public Replication::NetworkEntity {
      public:
        static constexpr const char *kTypeName = "AvatarMP::WorldNpc";
        static constexpr float kStreamRange    = 300.0f;

        std::string config; // NPC config name (docs/re/npc_configs.txt)
        float heading = 0.0f; // radians

        void SerializeFields(Replication::FieldSerializer &fields) override {
            fields.Field(heading);
        }

        void OnSerializeConstruction(Replication::FieldSerializer &fields) override {
            MafiaNet::RakString name(config.c_str());
            fields.Field(name);
            if (!fields.Writing()) {
                config = name.C_String();
            }
        }
    };
} // namespace AvatarMP::Shared::Entities
