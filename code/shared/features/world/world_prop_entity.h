#pragma once

#include <networking/replication/network_entity.h>

#include <mafianet/string.h>

#include <cstddef>
#include <cstdint>
#include <string>

namespace AvatarMP::Shared::Entities {
    namespace Replication = Framework::Networking::Replication;

    // A prop carried by a player (World.attachProp, docs/design/scripting_api.md): each client places its
    // copy of the prop on that player's character, at the bone (its root when empty or not in the skeleton),
    // offset in the bone's space. The server keeps the entity's position on the carrier (for streaming).
    struct PropAttachment {
        static constexpr size_t kMaxBone = 47;
        uint64_t target = 0; // the carrier's PlayerEntity id; 0: not attached
        char bone[kMaxBone + 1] {};
        float offset[3] {};                         // metres, in the bone's axes
        float rotation[4] {0.0f, 0.0f, 0.0f, 1.0f}; // quaternion x, y, z, w, in the bone's axes

        bool operator==(const PropAttachment &) const = default;
    };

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
        PropAttachment attach;    // carried by a player (target != 0); a change comes with a new revision

        void SerializeFields(Replication::FieldSerializer &fields) override {
            fields.Field(heading);
            fields.Field(revision);
            fields.Field(scale);
            fields.Field(attach);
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
