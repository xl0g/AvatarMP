#pragma once

#include <networking/replication/network_entity.h>

#include <mafianet/get_time.h>
#include <mafianet/string.h>

#include "player_data.h"
#include "shared/sync/movement_layout.h"

#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>

// TODO: the namespace becomes AvatarMP::Shared::Features with the rest of the feature move; kept as
// Shared::Entities for now, because PlayerLook/PlayerWeapon/PlayerMount are named by about every file.
namespace AvatarMP::Shared::Entities {
    namespace Replication = Framework::Networking::Replication;

    // A player's movement block as their game wrote it (docs/design/sync.md): the active movement
    // context's value fields, packed (shared/sync/movement_layout.h). Travels on the entity's
    // transform tier with the pose, so the pose, the block and its time are one sample.
    struct MovementSample {
        uint8_t kind = 0; // Shared::Sync::MoveKind; 0: none (a bot standing, a replay: the pose alone)
        uint8_t seq  = 0; // one more per new sample: a refresh of the same sample is not a new one
        uint8_t size = 0; // packed bytes, the kind's layout size
        std::array<uint8_t, Sync::kMaxPackedMovement> packed {};
    };

    // Heading in radians about the up axis (the game is y-up) of a rotation, and back.
    inline float HeadingOf(const glm::quat &rotation) {
        return std::atan2(2.0f * (rotation.w * rotation.y + rotation.x * rotation.z), 1.0f - 2.0f * (rotation.x * rotation.x + rotation.y * rotation.y));
    }
    inline glm::quat RotationOfHeading(float heading) {
        return glm::angleAxis(heading, glm::vec3(0.0f, 1.0f, 0.0f));
    }

    // A connected player's avatar. The server creates one per connection and makes it the
    // connection's viewer; its transform is the player's character once the client drives it.
    class PlayerEntity : public Replication::NetworkEntity {
      public:
        static constexpr const char *kTypeName = "AvatarMP::Player";
        // How far (metres, on the ground plane) a player is streamed to the others, and how far a
        // player's own avatar sees them: a client shows exactly the players within it, each one
        // a native character that costs a spawn when it enters and a native leave when it goes.
        static constexpr float kStreamRange = 400.0f;
        // Hysteresis: a streamed player only goes past kStreamRange + this, so a player walking
        // along the edge does not spawn and despawn every few steps.
        static constexpr float kStreamOutMargin = 50.0f;

        std::string nickname;
        uint16_t playerIndex = 0xFFFF;

        // What the character is doing besides moving, as its owner's game has it (measured in
        // game, see docs/re/player_state.md section 1).
        uint8_t crouched  = 0; // 1 while crouching
        uint8_t airType   = 0; // 0 on the ground, 1 in the air, 5 taking off
        uint8_t traversal = 0; // 0 none, 1 step up, 2 vault/climb
        uint8_t charged   = 0; // the last jump was a charged (power) jump
        uint16_t jumps    = 0; // counts the owner's jumps: a change is a new jump
        PlayerLook look;
        PlayerWeapon weapon;
        PlayerMount mount;
        float health    = -1.0f; // as the owner's game has it; negative until known
        float maxHealth = 0.0f;
        PlayerForm form; // what the player plays instead of their Na'vi (empty: the Na'vi)
        PlayerHumanLook humanLook; // the clothes of their Human.play human (empty: none played)
        PlayerEmote emote; // the game emote they play (none: not emoting)

        void SerializeFields(Replication::FieldSerializer &fields) override {
            fields.Field(crouched);
            fields.Field(airType);
            fields.Field(traversal);
            fields.Field(charged);
            fields.Field(jumps);
            fields.ServerField(look); // the server keeps it; the owner applies its own choice
            fields.Field(weapon);
            fields.Field(mount);
            fields.Field(health);
            fields.Field(maxHealth);
            fields.Field(form); // owner-written, 72 bytes, sent when it changes (docs/design/forms.md 4)
            fields.Field(humanLook); // owner-written, 388 bytes, sent when it changes (forms.md 13)
            fields.Field(emote); // owner-written, 24 bytes, sent when it changes (docs/re/emotes.md)
        }

        // The movement sample (see MovementSample) and when it was taken, on this peer's network clock
        // (ms, MafiaNet::GetTime). The owner sets both; the server and the receivers get the time from
        // the transform's own (GetLastTransformTime, which MafiaNet shifts to the local clock) minus the
        // sample's age on the wire: on every hop the time is the owner's, not the relay's. A receiver's
        // OnDeserialized calls TakeReceivedMovement to learn of a new one.
        MovementSample movement;
        MafiaNet::Time movementTakenAt = 0;

        // Transform tier (docs/design/sync.md, P3): the pose quantized (positions 24/23/24 bits over the
        // world, about 4 mm; velocity in exact cm/s, so a body at rest is exactly 0; yaw only, 16
        // bits: a player's rotation is a heading) then the movement sample. About 17 bytes of pose
        // instead of 40, plus 5 + the block.
        void SerializeTransform(Replication::FieldSerializer &fields) override {
            const bool writing = fields.Writing();
            fields.FloatBits(position.x, -kPositionHalfRange, kPositionHalfRange, 24);
            fields.FloatBits(position.y, kPositionMinY, kPositionMaxY, 23);
            fields.FloatBits(position.z, -kPositionHalfRange, kPositionHalfRange, 24);
            int16_t v[3] {};
            if (writing) {
                for (int i = 0; i < 3; ++i) {
                    v[i] = static_cast<int16_t>(std::clamp(std::isfinite(velocity[i]) ? std::round(velocity[i] * 100.0f) : 0.0f, -32767.0f, 32767.0f));
                }
            }
            fields.Field(v[0]);
            fields.Field(v[1]);
            fields.Field(v[2]);
            float yaw = writing ? HeadingOf(rotation) : 0.0f;
            fields.FloatBits(yaw, -3.14159265f, 3.14159265f, 16);
            if (!writing && fields.Good()) {
                velocity = glm::vec3(v[0], v[1], v[2]) * 0.01f;
                rotation = RotationOfHeading(yaw);
            }
            SerializeMovement(fields);
        }

        // Receivers (OnDeserialized, transformUpdated): true once per new movement sample, with
        // movementTakenAt set from the transform's time.
        bool TakeReceivedMovement() {
            if (!_movementRead) {
                return false;
            }
            _movementRead = false;
            const MafiaNet::Time sentAt = GetLastTransformTime();
            movementTakenAt             = sentAt > _wireAge ? sentAt - _wireAge : sentAt;
            if (_anyReceived && movement.seq == _receivedSeq) {
                return false; // a refresh of the sample we have
            }
            _anyReceived = true;
            _receivedSeq = movement.seq;
            return movement.kind != 0;
        }

        // OnConstructed: what construction carried of a sample has no transform time; the first update
        // brings it again (as a new sample) with one.
        void DiscardReceivedMovement() {
            _movementRead = false;
        }

        void SerializeForcedState(Replication::FieldSerializer &fields) override {
            NetworkEntity::SerializeForcedState(fields);
            fields.Field(look);
        }

        static constexpr float kPositionHalfRange = 32768.0f; // |x|, |z| (ServerPlayer clamps to 30 km)
        static constexpr float kPositionMinY      = -4096.0f;
        static constexpr float kPositionMaxY      = 12288.0f;

        void OnSerializeConstruction(Replication::FieldSerializer &fields) override {
            MafiaNet::RakString name(nickname.c_str());
            fields.Field(name);
            fields.Field(playerIndex);
            if (!fields.Writing()) {
                nickname = name.C_String();
            }
        }

      private:
        // u8 kind; then u8 seq, u16 age (ms from when it was taken to this send), u8 size, the bytes.
        // The age is frozen per sample: the transform is deduplicated byte for byte, so an age
        // counting up would resend an unchanged sample every tick. A refresh of an unchanged sample
        // (lost packet repair) carries its first age and the same seq; receivers skip it.
        void SerializeMovement(Replication::FieldSerializer &fields) {
            if (fields.Writing()) {
                uint8_t kind = Sync::ValidKindSize(movement.kind, movement.size) ? movement.kind : 0;
                fields.Field(kind);
                if (!kind) {
                    return;
                }
                if (!_ageFrozen || _frozenSeq != movement.seq) {
                    const MafiaNet::Time now = MafiaNet::GetTime();
                    _frozenAge               = static_cast<uint16_t>(std::min<MafiaNet::Time>(now > movementTakenAt ? now - movementTakenAt : 0, 0xFFFF));
                    _frozenSeq               = movement.seq;
                    _ageFrozen               = true;
                }
                uint16_t age = _frozenAge;
                uint8_t seq  = movement.seq;
                uint8_t size = movement.size;
                fields.Field(seq);
                fields.Field(age);
                fields.Field(size);
                for (uint8_t i = 0; i < size; ++i) {
                    fields.Field(movement.packed[i]);
                }
                return;
            }
            uint8_t kind = 0;
            fields.Field(kind);
            if (!kind) {
                movement.kind = 0;
                return;
            }
            MovementSample read;
            uint16_t age = 0;
            uint8_t size = 0;
            fields.Field(read.seq);
            fields.Field(age);
            fields.Field(size);
            for (uint8_t i = 0; i < size; ++i) {
                uint8_t byte = 0;
                fields.Field(byte);
                if (i < read.packed.size()) {
                    read.packed[i] = byte;
                }
            }
            if (!fields.Good() || !Sync::ValidKindSize(kind, size)) {
                movement.kind = 0; // an unknown kind or a wrong size: read past, not kept
                return;
            }
            read.kind     = kind;
            read.size     = size;
            movement      = read;
            _wireAge      = age;
            _movementRead = true;
        }

        // Sender: the age written for the current sample.
        bool _ageFrozen     = false;
        uint8_t _frozenSeq  = 0;
        uint16_t _frozenAge = 0;
        // Receiver: the sample read by the last transform, its age, the last new one taken.
        bool _movementRead  = false;
        uint16_t _wireAge   = 0;
        bool _anyReceived   = false;
        uint8_t _receivedSeq = 0;
    };
} // namespace AvatarMP::Shared::Entities
