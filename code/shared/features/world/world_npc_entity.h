#pragma once

#include <networking/replication/delegation.h>
#include <networking/replication/network_entity.h>

#include <logging/logger.h>
#include <mafianet/string.h>

#include <string>

namespace AvatarMP::Shared::Entities {
    namespace Replication = Framework::Networking::Replication;

    // An NPC the server puts in the world (server.json "world_npcs", docs/design/world_sync.md): each
    // client within range spawns one of its NPC config there on its game's server, and removes it out
    // of range. One client simulates it (the Framework's delegation: the nearest player within
    // 100 m): its game runs the NPC, and it sends the pose (position, velocity, rotation) the others
    // drive their copy to.
    class WorldNpcEntity : public Replication::NetworkEntity {
      public:
        static constexpr const char *kTypeName = "AvatarMP::WorldNpc";
        static constexpr float kStreamRange    = 300.0f;

        std::string config; // NPC config name (docs/re/npc_configs.txt)
        float heading = 0.0f; // radians, where the server placed it (its live heading: rotation)
        // Raised by the server when it places the NPC anew (the world editor): every client spawns
        // it again there, where a pose change alone is the simulator moving it.
        uint16_t revision = 0;
        // As its simulator's game has it; negative: not known yet, 0: dead (the server brings it
        // back where it placed it, server.json "npc_respawn_seconds" later).
        float health = -1.0f;

        void SerializeFields(Replication::FieldSerializer &fields) override {
            fields.Field(heading);
            fields.Field(revision);
            fields.Field(health);
        }

        // The server placing it anew (editor, respawn) reaches its simulator too, whose own fields
        // otherwise win: the new place, revision and health.
        void SerializeForcedState(Replication::FieldSerializer &fields) override {
            NetworkEntity::SerializeForcedState(fields);
            fields.Field(heading);
            fields.Field(revision);
            fields.Field(health);
        }

        const Replication::DelegationPolicy *GetDelegationPolicy() const override {
            // No stealing by a nearer player: the NPC's state (its walk, its activity) lives in the
            // simulator's game, which a handover restarts.
            static const Replication::DelegationPolicy policy {100.0f, 140.0f, 1, 5000, true, false};
            return &policy;
        }

        // Server: who runs it now (shown in the server's log).
        void OnSimulatorChanged(MafiaNet::PeerGuid previous, MafiaNet::PeerGuid current) override {
            Framework::Logging::GetLogger("AvatarMP")->info("World NPC {} ({}): simulated by {} (was {})", GetNetworkID(), config, current == MafiaNet::UNASSIGNED_PEER_GUID ? std::string("nobody") : std::to_string(static_cast<uint64_t>(current)),
                previous == MafiaNet::UNASSIGNED_PEER_GUID ? std::string("nobody") : std::to_string(static_cast<uint64_t>(previous)));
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
