#pragma once

#include "shared/rpc/animation_state.h"
#include "shared/rpc/arrows.h"
#include "shared/rpc/damage.h"
#include "shared/rpc/entity_states.h"
#include "shared/rpc/game_rules.h"
#include "shared/rpc/player_action.h"
#include "shared/rpc/script_command.h"
#include "shared/rpc/set_look.h"
#include "shared/rpc/shots.h"
#include "shared/rpc/world_edit.h"

#include <mafianet/bit_stream.h>

#include <cstring>
#include <string>

namespace ProtocolTests {
    // A message written then read back, as the RPC layer does.
    template <typename T>
    T RoundTrip(T message) {
        MafiaNet::BitStream bs;
        message.Serialize(&bs, true);
        bs.ResetReadPointer();
        T out {};
        out.Serialize(&bs, false);
        return out;
    }

} // namespace ProtocolTests

// The client <-> server messages of code/shared/rpc: a write then a read gives the message back;
// oversized or malformed input reads as empty, never as a buffer past its bounds.
MODULE(protocol, {
    using namespace AvatarMP::Shared::RPC;
    using ProtocolTests::RoundTrip;

    IT("round-trips GameRules", {
        GameRules rules;
        rules.pvp         = 0;
        rules.shotScale   = 0.75f;
        rules.arrowDamage = 33.0f;
        rules.hud         = 0;
        rules.timeHour    = 13.5f;
        rules.timeFrozen  = 1;
        rules.ambient     = 0;
        rules.hasSpawn    = 1;
        rules.spawn[0]    = 1.0f;
        rules.spawn[3]    = -2.0f;
        rules.population  = Population::kNavi | Population::kDecor;
        rules.pvpHostile  = GameRules::kHostileAlways;
        rules.loadout     = "bow\nrifle\n";
        const GameRules out = RoundTrip(rules);
        EQUALS(out.pvp, rules.pvp);
        EQUALS(out.shotScale, rules.shotScale);
        EQUALS(out.arrowDamage, rules.arrowDamage);
        EQUALS(out.hud, rules.hud);
        EQUALS(out.timeHour, rules.timeHour);
        EQUALS(out.timeFrozen, rules.timeFrozen);
        EQUALS(out.ambient, rules.ambient);
        EQUALS(out.hasSpawn, rules.hasSpawn);
        EQUALS(out.spawn[0], 1.0f);
        EQUALS(out.spawn[3], -2.0f);
        EQUALS(out.population, rules.population);
        EQUALS(out.pvpHostile, rules.pvpHostile);
        EQUALS(out.loadout, rules.loadout);
    });

    IT("reads an oversized GameRules loadout as empty", {
        GameRules rules;
        rules.loadout = std::string(GameRules::kMaxText + 1, 'a');
        CHECK(RoundTrip(rules).loadout.empty());
        rules.loadout = std::string(GameRules::kMaxText, 'a');
        EQUALS(RoundTrip(rules).loadout.size(), size_t(GameRules::kMaxText));
    });

    IT("round-trips ScriptCommand and bounds its op and args", {
        ScriptCommand command;
        command.op   = "ui.notify";
        command.args = R"(["hello", 5])";
        const ScriptCommand out = RoundTrip(command);
        EQUALS(out.op, command.op);
        EQUALS(out.args, command.args);
        command.op = std::string(ScriptCommand::kMaxOp + 1, 'x');
        CHECK(RoundTrip(command).op.empty());
    });

    IT("reads a length past the end of the message as empty", {
        MafiaNet::BitStream bs;
        uint32_t size = 100; // and only 3 bytes follow
        bs.Serialize(true, size);
        bs.AlignWriteToByteBoundary();
        bs.WriteAlignedBytes(reinterpret_cast<const unsigned char *>("abc"), 3);
        uint32_t empty = 0;
        bs.Serialize(true, empty);
        bs.ResetReadPointer();
        ScriptCommand out;
        out.Serialize(&bs, false);
        CHECK(out.op.empty());
    });

    IT("round-trips AnimationState and refuses one past kMaxSize", {
        AnimationState state;
        state.playerId = 0x1122334455667788ull;
        state.part     = 2;
        state.data     = std::string("\x01\x02\x00\xff", 4);
        const AnimationState out = RoundTrip(state);
        EQUALS(out.playerId, state.playerId);
        EQUALS(out.part, state.part);
        EQUALS(out.data, state.data);
        state.data.assign(AnimationState::kMaxSize + 1, 'a');
        CHECK(RoundTrip(state).data.empty());
    });

    IT("round-trips Shots and Arrows of whole entries only", {
        Shots shots;
        shots.playerId = 7;
        shots.entries.assign(2 * 0x120, 'b');
        EQUALS(RoundTrip(shots).entries, shots.entries);
        shots.entries.assign(0x120 + 1, 'b');
        CHECK(RoundTrip(shots).entries.empty());
        shots.entries.assign(17 * 0x120, 'b');
        CHECK(RoundTrip(shots).entries.empty());
        Arrows arrows;
        arrows.entries.assign(3 * 0xD0, 'c');
        EQUALS(RoundTrip(arrows).entries, arrows.entries);
        arrows.entries.assign(0xD0 - 1, 'c');
        CHECK(RoundTrip(arrows).entries.empty());
    });

    IT("round-trips EntityStates and refuses a count past kMax", {
        EntityStates states;
        states.changes.push_back({42, -3, 1});
        states.changes.push_back({7, 12, 0});
        const EntityStates out = RoundTrip(states);
        EQUALS(out.changes.size(), size_t(2));
        EQUALS(out.changes[0].uid, 42u);
        EQUALS(out.changes[0].bit, -3);
        EQUALS(out.changes[1].on, uint8_t(0));
        states.changes.resize(EntityStates::kMax + 1);
        CHECK(RoundTrip(states).changes.empty());
    });

    IT("round-trips WorldEdit and bounds its config", {
        WorldEdit edit;
        edit.action      = WorldEdit::AddProp;
        edit.id          = 99;
        edit.config      = "prop_crate";
        edit.position[1] = 12.5f;
        edit.heading     = 1.25f;
        edit.scale       = 2.0f;
        edit.rotation[3] = 1.0f;
        const WorldEdit out = RoundTrip(edit);
        EQUALS(out.action, edit.action);
        EQUALS(out.id, edit.id);
        EQUALS(out.config, edit.config);
        EQUALS(out.position[1], 12.5f);
        EQUALS(out.heading, 1.25f);
        EQUALS(out.scale, 2.0f);
        EQUALS(out.rotation[3], 1.0f);
        edit.config.assign(WorldEdit::kMaxText + 1, 'p');
        CHECK(RoundTrip(edit).config.empty());
    });

    IT("round-trips SetLook and drops an item count past kMaxItems", {
        SetLook set;
        set.look.known     = 1;
        set.look.isMale    = 1;
        set.look.itemCount = 2;
        set.look.facial[17] = 0.5f;
        set.look.items[1][15] = 0xEE;
        const SetLook out = RoundTrip(set);
        CHECK(out.look == set.look);
        // A writer claiming 255 items: read as none, the items not read.
        MafiaNet::BitStream bs;
        uint8_t known = 1, male = 0, count = 255;
        bs.Serialize(true, known);
        bs.Serialize(true, male);
        bs.Serialize(true, count);
        for (int i = 0; i < 18; ++i) {
            float f = 0.0f;
            bs.Serialize(true, f);
        }
        bs.ResetReadPointer();
        SetLook bad;
        bad.Serialize(&bs, false);
        EQUALS(bad.look.itemCount, uint8_t(0));
    });

    IT("round-trips Damage and PlayerAction", {
        Damage damage;
        damage.targetId = 5;
        damage.sourceId = 6;
        damage.amount   = 12.5f;
        const Damage d = RoundTrip(damage);
        EQUALS(d.targetId, 5ull);
        EQUALS(d.sourceId, 6ull);
        EQUALS(d.amount, 12.5f);
        PlayerAction action;
        action.kind        = PlayerAction::Teleport;
        action.position[2] = -40.0f;
        action.heading     = 3.0f;
        const PlayerAction a = RoundTrip(action);
        EQUALS(a.kind, uint8_t(PlayerAction::Teleport));
        EQUALS(a.position[2], -40.0f);
        EQUALS(a.heading, 3.0f);
    });

    IT("gives every message its own identifier", {
        const uint64_t ids[] = {GameRules::kIdentifier.digest, ScriptCommand::kIdentifier.digest, AnimationState::kIdentifier.digest, Shots::kIdentifier.digest, Arrows::kIdentifier.digest,
            EntityStates::kIdentifier.digest, WorldEdit::kIdentifier.digest, SetLook::kIdentifier.digest, Damage::kIdentifier.digest, PlayerAction::kIdentifier.digest};
        for (size_t i = 0; i < std::size(ids); ++i) {
            for (size_t j = i + 1; j < std::size(ids); ++j) {
                NEQUALS(ids[i], ids[j]);
            }
        }
    });
})
