#pragma once

#include "features/security/movement_policy.h"

#include "client/src/game/remote_checks.h"
#include "shared/features/player/player_data.h"

#include <cstring>
#include <limits>

namespace MovementTests {
    // The state fields of a PlayerEntity, without the Framework entity around them.
    struct State {
        AvatarMP::Shared::Entities::PlayerWeapon weapon;
        AvatarMP::Shared::Entities::PlayerMount mount;
        uint8_t crouched = 0;
        uint8_t charged  = 0;
        AvatarMP::Shared::Entities::PlayerForm form;
        AvatarMP::Shared::Entities::PlayerHumanLook humanLook;
        float maxHealth = 0.0f;
    };

    inline void Name(AvatarMP::Shared::Entities::PlayerHumanLook &look, size_t slot, const char *name) {
        std::memset(look.parts[slot], 0, sizeof(look.parts[slot]));
        std::memcpy(look.parts[slot], name, std::strlen(name));
    }
} // namespace MovementTests

// ServerPlayer's movement check: speed caps per kind, the grace after a change, world bounds.
MODULE(movement_check, {
    using namespace AvatarMP::Features::Security::Movement;
    using AvatarMP::Shared::Entities::PlayerMount;

    IT("tells the movement kind from the mount", {
        PlayerMount mount;
        EQUALS(KindOf(mount), int(OnFoot));
        mount.mounted = 1;
        mount.type    = 0;
        EQUALS(KindOf(mount), int(Flying));
        mount.type = 1;
        EQUALS(KindOf(mount), int(Riding));
    });

    IT("keeps the faster kind's caps for kKindGrace after a change", {
        const Caps landed = CapsFor(OnFoot, Flying, 1.0);
        EQUALS(landed.horizontal, kCaps[Flying].horizontal);
        EQUALS(landed.down, kCaps[Flying].down);
        const Caps later = CapsFor(OnFoot, Flying, kKindGrace);
        EQUALS(later.horizontal, kCaps[OnFoot].horizontal);
    });

    IT("lets a walk and a run through", {
        const Caps caps = CapsFor(OnFoot, OnFoot, 100.0);
        CHECK(SpeedViolation({5.0f, 0.0f, 0.0f}, 1.0f, caps) == nullptr);
        CHECK(SpeedViolation({0.0f, 0.0f, 45.0f}, 1.0f, caps) == nullptr);
        // The slack: 20 m and half a second of the cap even over no time.
        CHECK(SpeedViolation({40.0f, 0.0f, 0.0f}, 0.0f, caps) == nullptr);
    });

    IT("names what a teleport broke", {
        const Caps caps = CapsFor(OnFoot, OnFoot, 100.0);
        CHECK(std::strcmp(SpeedViolation({500.0f, 0.0f, 0.0f}, 1.0f, caps), "horizontal speed") == 0);
        CHECK(std::strcmp(SpeedViolation({0.0f, 200.0f, 0.0f}, 1.0f, caps), "climb speed") == 0);
        CHECK(std::strcmp(SpeedViolation({0.0f, -400.0f, 0.0f}, 1.0f, caps), "fall speed") == 0);
    });

    IT("measures the horizontal speed on the ground plane only", {
        const Caps caps = CapsFor(OnFoot, OnFoot, 100.0);
        // 3-4-5: 50 m across is allowed 50 * 1.5 + 20 = 95 m over 1 s.
        CHECK(SpeedViolation({60.0f, 0.0f, 80.0f}, 1.0f, caps) != nullptr); // 100 m
        CHECK(SpeedViolation({54.0f, 0.0f, 72.0f}, 1.0f, caps) == nullptr); // 90 m
    });

    IT("lets an ikran fly faster than a walker", {
        const glm::vec3 d {250.0f, 0.0f, 0.0f};
        CHECK(SpeedViolation(d, 1.0f, CapsFor(OnFoot, OnFoot, 100.0)) != nullptr);
        CHECK(SpeedViolation(d, 1.0f, CapsFor(Flying, Flying, 100.0)) == nullptr);
    });

    IT("clamps positions to the world bounds", {
        const glm::vec3 inside {100.0f, 50.0f, -100.0f};
        CHECK(ClampToWorld(inside) == inside);
        const glm::vec3 out = ClampToWorld({1.0e9f, -1.0e9f, -1.0e9f});
        EQUALS(out.x, kWorldHalfSize);
        EQUALS(out.y, kWorldMinY);
        EQUALS(out.z, -kWorldHalfSize);
    });

    IT("spots non-finite poses", {
        CHECK(Finite(glm::vec3(1.0f, 2.0f, 3.0f)));
        CHECK_NOT(Finite(glm::vec3(1.0f, NAN, 3.0f)));
        CHECK_NOT(Finite(glm::quat(INFINITY, 0.0f, 0.0f, 0.0f)));
    });
})

// The replicated state the server relays (ServerPlayer::SanitizeState) and what every receiver
// checks again (client game/remote_checks.h).
MODULE(state_sanitize, {
    using namespace AvatarMP::Features::Security;
    using namespace AvatarMP::Shared::Entities;
    using MovementTests::Name;
    using MovementTests::State;

    IT("leaves a clean state as it is", {
        State state;
        state.weapon.present   = 1;
        state.weapon.partCount = 3;
        state.mount.mounted    = 1;
        state.mount.type       = 1;
        state.mount.position[0] = 10.0f;
        state.maxHealth        = 300.0f;
        Name(state.humanLook, 0, "g_rst_upperbody_shirt01");
        state.humanLook.count = 1;
        const State before    = state;
        Movement::SanitizeState(state);
        CHECK(state.weapon == before.weapon);
        CHECK(state.mount == before.mount);
        CHECK(state.humanLook == before.humanLook);
        EQUALS(state.maxHealth, 300.0f);
    });

    IT("bounds the weapon's parts and flags", {
        State state;
        state.weapon.partCount = 200;
        state.weapon.present   = 7;
        state.weapon.inHand    = 9;
        Movement::SanitizeState(state);
        EQUALS(state.weapon.partCount, uint8_t(PlayerWeapon::kMaxParts));
        EQUALS(state.weapon.present, uint8_t(1));
        EQUALS(state.weapon.inHand, uint8_t(1));
    });

    IT("drops an unknown or non-finite mount", {
        State state;
        state.mount.mounted = 1;
        state.mount.type    = 5;
        Movement::SanitizeState(state);
        EQUALS(state.mount.type, uint8_t(0));
        EQUALS(state.mount.mounted, uint8_t(0));
        state.mount.mounted     = 1;
        state.mount.position[1] = NAN;
        Movement::SanitizeState(state);
        EQUALS(state.mount.mounted, uint8_t(0));
        EQUALS(state.mount.position[1], 0.0f);
        state.mount.riding[3]   = 1.0e7f;
        state.mount.ridingKnown = 1;
        Movement::SanitizeState(state);
        EQUALS(state.mount.ridingKnown, uint8_t(0));
        EQUALS(state.mount.riding[3], 0.0f);
    });

    IT("terminates the form's name and bounds the maximum health", {
        State state;
        std::memset(state.form.config, 'a', sizeof(state.form.config));
        state.crouched  = 4;
        state.maxHealth = NAN;
        Movement::SanitizeState(state);
        EQUALS(state.form.config[PlayerForm::kMaxConfig], '\0');
        EQUALS(state.crouched, uint8_t(1));
        EQUALS(state.maxHealth, 0.0f);
        state.maxHealth = -5.0f;
        Movement::SanitizeState(state);
        EQUALS(state.maxHealth, 0.0f);
        state.maxHealth = 1.0e9f;
        Movement::SanitizeState(state);
        EQUALS(state.maxHealth, 1.0e6f);
    });

    IT("keeps only the human look's valid gear names, in order", {
        PlayerHumanLook look;
        Name(look, 0, "g_rst_upperbody_a");
        Name(look, 1, "../../evil");
        Name(look, 2, "hmn_hair_b");
        Name(look, 3, "g_rst_upperbody_"); // the kind alone: no part
        Name(look, 4, "G_RST_LOWERBODY_C");
        Name(look, 5, "g_hmn_mask_d");
        look.count = 6;
        CHECK_NOT(look.Sanitize());
        EQUALS(look.count, uint8_t(3));
        const auto parts = look.Parts();
        CHECK(parts == (std::vector<std::string> {"g_rst_upperbody_a", "hmn_hair_b", "g_hmn_mask_d"}));
        EQUALS(look.parts[3][0], '\0');
    });

    IT("terminates unterminated human look names and refuses a count past kMaxParts", {
        PlayerHumanLook look;
        std::memset(look.parts[0], 'a', sizeof(look.parts[0])); // no terminator, no known kind
        look.count = 200;
        CHECK_NOT(look.Sanitize());
        EQUALS(look.count, uint8_t(0));
        PlayerHumanLook full;
        std::memcpy(full.parts[0], "hmn_hair_", 9);
        std::memset(full.parts[0] + 9, 'x', PlayerHumanLook::kMaxName - 9); // 47 characters exactly
        full.count = 1;
        CHECK(full.Sanitize());
        EQUALS(full.Parts()[0].size(), PlayerHumanLook::kMaxName);
    });

    IT("builds a human look from names, the valid ones up to kMaxParts", {
        std::vector<std::string> names {"hmn_hair_a", "bad name", std::string(60, 'a')};
        for (int i = 0; i < 10; ++i) {
            names.push_back("g_hmn_mask_" + std::to_string(i));
        }
        const PlayerHumanLook look = PlayerHumanLook::FromParts(names);
        EQUALS(look.count, uint8_t(PlayerHumanLook::kMaxParts));
        EQUALS(look.Parts()[0], std::string("hmn_hair_a"));
        EQUALS(look.Parts()[1], std::string("g_hmn_mask_0"));
    });

    IT("checks other players' values on the receiver too (RemoteChecks)", {
        namespace RC = AvatarMP::Game::RemoteChecks;
        PlayerLook look;
        look.facial[0] = 3.0f;
        look.facial[1] = NAN;
        look.itemCount = 99;
        RC::SanitizeLook(look);
        EQUALS(look.facial[0], 1.0f);
        EQUALS(look.facial[1], 0.5f);
        EQUALS(look.itemCount, uint8_t(0));

        PlayerMount mount;
        mount.mounted     = 1;
        mount.position[0] = 1.0e38f;
        RC::SanitizeMount(mount);
        EQUALS(mount.mounted, uint8_t(0));
        mount.mounted  = 1;
        mount.euler[0] = 5000.0f;
        RC::SanitizeMount(mount);
        EQUALS(mount.mounted, uint8_t(0));

        PlayerWeapon weapon;
        weapon.partCount = 9;
        RC::SanitizeWeapon(weapon);
        EQUALS(weapon.partCount, uint8_t(8));

        CHECK(RC::PlainDword(0xFFFFFFFFu));  // -1
        CHECK(RC::PlainDword(0x3F800000u));  // 1.0f
        CHECK_NOT(RC::PlainDword(0x7FC00001u)); // a NaN that is no small integer
    });
})
