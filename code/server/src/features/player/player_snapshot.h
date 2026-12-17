#pragma once

#include "shared/features/player/player_entity.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cstdint>
#include <string>

namespace AvatarMP::Features::Player {
    // What the tick reads of a player, copied out of its handle: a handle is held by one scope
    // and the world is asked for nothing else meanwhile.
    struct PlayerSnapshot {
        uint64_t id = 0;
        std::string nickname;
        MafiaNet::PeerGuid owner = MafiaNet::UNASSIGNED_PEER_GUID;
        glm::vec3 position {0.0f};
        glm::vec3 velocity {0.0f};
        glm::quat rotation = glm::identity<glm::quat>();
        uint8_t crouched  = 0;
        uint8_t airType   = 0;
        uint8_t traversal = 0;
        uint8_t charged   = 0;
        uint16_t jumps    = 0;
        Shared::Entities::PlayerLook look;
        Shared::Entities::PlayerWeapon weapon;
        Shared::Entities::PlayerMount mount;
        float health    = -1.0f;
        float maxHealth = 0.0f;
        Shared::Entities::PlayerForm form;
        Shared::Entities::PlayerHumanLook humanLook;
        Shared::Entities::PlayerEmote emote;
        // The movement sample and when it was taken (server clock, ms).
        Shared::Entities::MovementSample movement;
        uint64_t movementTakenAt = 0;
    };

    inline PlayerSnapshot Snapshot(const Shared::Entities::PlayerEntity &player) {
        PlayerSnapshot snapshot;
        snapshot.id        = const_cast<Shared::Entities::PlayerEntity &>(player).GetNetworkID();
        snapshot.nickname  = player.nickname;
        snapshot.owner     = player.ownerGUID;
        snapshot.position  = player.position;
        snapshot.velocity  = player.velocity;
        snapshot.rotation  = player.rotation;
        snapshot.crouched  = player.crouched;
        snapshot.airType   = player.airType;
        snapshot.traversal = player.traversal;
        snapshot.charged   = player.charged;
        snapshot.jumps     = player.jumps;
        snapshot.look      = player.look;
        snapshot.weapon    = player.weapon;
        snapshot.mount     = player.mount;
        snapshot.health    = player.health;
        snapshot.maxHealth = player.maxHealth;
        snapshot.form      = player.form;
        snapshot.humanLook = player.humanLook;
        snapshot.emote     = player.emote;
        snapshot.movement  = player.movement;
        snapshot.movementTakenAt = player.movementTakenAt;
        return snapshot;
    }
} // namespace AvatarMP::Features::Player
