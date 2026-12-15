#pragma once

#include "shared/features/player/player_data.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <iterator>

// The pure rules of ServerPlayer: the speed caps of the movement check and the sanitizing of the
// replicated state other clients pass to their game. Tested in AvatarMPTests (code/tests/movement_ut.h).
namespace AvatarMP::Features::Security::Movement {
    // Metres a second, per movement kind: horizontal, up, down. Generous: a false positive
    // costs more than a miss (players dive off ikrans, fall off floating mountains). Measured
    // in the logs of 2026-11/12: on foot and riding stay under ~45 m/s over 5 s, ikrans ~90.
    struct Caps {
        float horizontal;
        float up;
        float down;
    };
    inline constexpr Caps kCaps[] = {
        {50.0f, 40.0f, 150.0f},   // on foot (falling included)
        {80.0f, 40.0f, 150.0f},   // riding a direhorse
        {200.0f, 200.0f, 250.0f}, // flying an ikran
    };
    // After a change of kind (dismounting mid-flight), the faster kind's caps hold this long.
    inline constexpr double kKindGrace = 5.0;
    // The window a speed is measured over, and its slack: half a second of the cap (a pose that
    // arrived late is the window's start) plus a fixed margin.
    inline constexpr double kWindow     = 1.0;
    inline constexpr float kSlackMetres = 20.0f;
    inline constexpr float kMaxVelocity = 400.0f;

    inline constexpr float kWorldHalfSize = 30000.0f; // |x|, |z| (metres)
    inline constexpr float kWorldMinY     = -2000.0f;
    inline constexpr float kWorldMaxY     = 10000.0f;

    enum Kind : int {
        OnFoot = 0,
        Riding = 1,
        Flying = 2
    };

    inline int KindOf(const Shared::Entities::PlayerMount &mount) {
        return mount.mounted ? (mount.type == 0 ? Flying : Riding) : OnFoot;
    }

    // The caps of `kind`; within kKindGrace of a change from `previous`, the larger of both.
    inline Caps CapsFor(int kind, int previous, double sinceChange) {
        Caps caps = kCaps[kind];
        if (sinceChange < kKindGrace) {
            const Caps &before = kCaps[previous];
            caps               = {std::max(caps.horizontal, before.horizontal), std::max(caps.up, before.up), std::max(caps.down, before.down)};
        }
        return caps;
    }

    // Metres allowed over `dt` seconds at `cap` metres a second.
    inline float Allowed(float cap, float dt) {
        return cap * (dt + 0.5f) + kSlackMetres;
    }

    // What a move `d` over `dt` seconds broke ("horizontal speed", "climb speed", "fall speed"), or nullptr.
    inline const char *SpeedViolation(const glm::vec3 &d, float dt, const Caps &caps) {
        const float across = std::sqrt(d.x * d.x + d.z * d.z);
        return across > Allowed(caps.horizontal, dt) ? "horizontal speed" : d.y > Allowed(caps.up, dt) ? "climb speed" : -d.y > Allowed(caps.down, dt) ? "fall speed" : nullptr;
    }

    inline glm::vec3 ClampToWorld(const glm::vec3 &position) {
        return {std::clamp(position.x, -kWorldHalfSize, kWorldHalfSize), std::clamp(position.y, kWorldMinY, kWorldMaxY), std::clamp(position.z, -kWorldHalfSize, kWorldHalfSize)};
    }

    inline bool Finite(const glm::vec3 &v) {
        return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
    }

    inline bool Finite(const glm::quat &q) {
        return std::isfinite(q.x) && std::isfinite(q.y) && std::isfinite(q.z) && std::isfinite(q.w);
    }

    template <size_t N>
    bool AllFinite(const float (&values)[N]) {
        return std::all_of(std::begin(values), std::end(values), [](float v) {
            return std::isfinite(v);
        });
    }

    // What other clients pass to their game as is (security audit C2, M5): any type with the
    // PlayerEntity's state fields (weapon, mount, crouched, charged, form, humanLook, maxHealth).
    template <typename T>
    void SanitizeState(T &player) {
        using namespace Shared::Entities;
        player.weapon.partCount = static_cast<uint8_t>(std::min<size_t>(player.weapon.partCount, PlayerWeapon::kMaxParts));
        player.weapon.present   = player.weapon.present ? 1 : 0;
        player.weapon.inHand    = player.weapon.inHand ? 1 : 0;
        auto &mount             = player.mount;
        mount.mounted           = mount.mounted ? 1 : 0;
        if (mount.type > 1) { // 0 ikran, 1 direhorse
            mount.type    = 0;
            mount.mounted = 0;
        }
        if (!AllFinite(mount.position) || !AllFinite(mount.euler)) {
            std::fill(std::begin(mount.position), std::end(mount.position), 0.0f);
            std::fill(std::begin(mount.euler), std::end(mount.euler), 0.0f);
            mount.mounted = 0;
        }
        if (!AllFinite(mount.riding) || std::any_of(std::begin(mount.riding), std::end(mount.riding), [](float v) { return std::abs(v) > 1.0e6f; })) {
            std::fill(std::begin(mount.riding), std::end(mount.riding), 0.0f);
            mount.ridingKnown = 0;
        }
        player.crouched                         = player.crouched ? 1 : 0;
        player.charged                          = player.charged ? 1 : 0;
        player.form.config[PlayerForm::kMaxConfig] = '\0';
        // Known kinds of gear names only, terminated, at most 8 (receivers check their catalog too).
        player.humanLook.Sanitize();
        if (!std::isfinite(player.maxHealth) || player.maxHealth < 0.0f) {
            player.maxHealth = 0.0f;
        }
        player.maxHealth = std::min(player.maxHealth, 1.0e6f);
    }
} // namespace AvatarMP::Features::Security::Movement
