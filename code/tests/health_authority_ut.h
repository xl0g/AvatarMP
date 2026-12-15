#pragma once

#include "features/security/health_authority.h"

// docs/design/health.md: the server's health of a player against the reports of their game.
MODULE(health_authority, {
    using AvatarMP::Features::Security::HealthAuthority;
    using AvatarMP::Features::Security::HealthRules;
    const HealthRules rules {}; // regen 15/s, burst 50, cap 5000

    IT("starts unknown and takes the first report as is", {
        HealthAuthority h;
        CHECK_NOT(h.Known());
        h.Report(-1.0f, 100.0f, 1.0, rules); // loading: not known on their side
        CHECK_NOT(h.Known());
        h.Report(80.0f, 100.0f, 1.0, rules);
        CHECK(h.Known());
        EQUALS(h.Value(), 80.0f);
        EQUALS(h.Max(), 100.0f);
    });

    IT("ignores non-finite reports and caps the maximum", {
        HealthAuthority h;
        h.Report(100.0f, 1.0e9f, 1.0, rules);
        EQUALS(h.Max(), rules.maxCap);
        h.Report(NAN, NAN, 2.0, rules);
        EQUALS(h.Value(), 100.0f);
        EQUALS(h.Max(), rules.maxCap);
        h.Report(INFINITY, 100.0f, 3.0, rules);
        EQUALS(h.Value(), 100.0f);
    });

    IT("takes a drop at once and a death at zero", {
        HealthAuthority h;
        h.Report(100.0f, 100.0f, 1.0, rules);
        auto v = h.Report(40.0f, 100.0f, 1.1, rules);
        EQUALS(h.Value(), 40.0f);
        CHECK_NOT(v.died);
        v = h.Report(0.0f, 100.0f, 1.2, rules);
        CHECK(v.died);
        CHECK(h.Dead());
        CHECK(h.DeathReported());
    });

    IT("lets a rise through only up to the regen credit", {
        HealthAuthority h;
        h.Report(100.0f, 500.0f, 1.0, rules); // credit full: 50
        h.Report(50.0f, 500.0f, 1.0, rules);
        auto v = h.Report(200.0f, 500.0f, 1.0, rules); // +150 asked, 50 in credit
        EQUALS(h.Value(), 100.0f);
        EQUALS(v.refused, 100.0f);
        v = h.Report(200.0f, 500.0f, 3.0, rules); // 2 s at 15/s: 30 more
        NEAR(h.Value(), 130.0f, 1e-3);
        NEAR(v.refused, 70.0f, 1e-3);
        v = h.Report(500.0f, 500.0f, 100.0, rules); // credit never above the burst
        NEAR(h.Value(), 180.0f, 1e-3);
    });

    IT("applies server damage and reports what to tell the game", {
        HealthAuthority h;
        bool died = true;
        EQUALS(h.Damage(10.0f, 1.0, &died), 0.0f); // unknown: nothing
        CHECK_NOT(died);
        h.Report(100.0f, 100.0f, 1.0, rules);
        EQUALS(h.Damage(30.0f, 2.0, &died), 30.0f);
        EQUALS(h.Value(), 70.0f);
        EQUALS(h.Damage(-5.0f, 2.0), 0.0f);
        EQUALS(h.Damage(NAN, 2.0), 0.0f);
        EQUALS(h.Damage(70.0f, 2.1, &died), HealthAuthority::kKill);
        CHECK(died);
        CHECK(h.Dead());
        CHECK_NOT(h.DeathReported()); // the server killed them, their game has not said so yet
        EQUALS(h.Damage(10.0f, 2.2, &died), 0.0f); // already dead
    });

    IT("keeps a dead player dead until their game reports the death and kRespawnAfter passes", {
        HealthAuthority h;
        h.Report(100.0f, 100.0f, 1.0, rules);
        h.Damage(500.0f, 1.0);
        auto v = h.Report(100.0f, 100.0f, 1.5, rules); // their game still alive: refused
        EQUALS(v.refused, 100.0f);
        CHECK(h.Dead());
        h.Report(0.0f, 100.0f, 2.0, rules); // death seen
        v = h.Report(100.0f, 100.0f, 3.0, rules); // too soon
        CHECK_NOT(v.respawned);
        CHECK(h.Dead());
        v = h.Report(100.0f, 100.0f, 2.0 + HealthAuthority::kRespawnAfter, rules);
        CHECK(v.respawned);
        EQUALS(h.Value(), 100.0f);
    });

    IT("lets a server heal through, lower reports in the meantime being older ones", {
        HealthAuthority h;
        h.Report(30.0f, 100.0f, 1.0, rules);
        h.Set(100.0f, 2.0);
        EQUALS(h.Value(), 100.0f);
        h.Report(30.0f, 100.0f, 2.1, rules); // from before the heal
        EQUALS(h.Value(), 100.0f);
        h.Report(100.0f, 100.0f, 2.2, rules);
        EQUALS(h.Value(), 100.0f);
        h.Report(90.0f, 100.0f, 2.3, rules); // heal arrived: drops count again
        EQUALS(h.Value(), 90.0f);
    });

    IT("caps a server heal at the maximum and kills on a set to zero", {
        HealthAuthority h;
        h.Report(50.0f, 100.0f, 1.0, rules);
        h.Set(1000.0f, 2.0);
        EQUALS(h.Value(), 100.0f);
        h.Set(0.0f, 3.0);
        CHECK(h.Dead());
        h.Set(NAN, 4.0);
        CHECK(h.Dead());
    });

    IT("corrects a game above the server's value only after the grace", {
        HealthAuthority h;
        h.Report(100.0f, 100.0f, 1.0, rules);
        h.Damage(40.0f, 10.0); // the server has 60, the game still says 100
        EQUALS(h.Correction(10.5, 2.0f), 0.0f); // the damage may still be on its way
        EQUALS(h.Correction(10.0 + HealthAuthority::kGrace, 2.0f), 40.0f);
        EQUALS(h.Correction(10.0 + HealthAuthority::kGrace + 0.1, 2.0f), 0.0f); // just corrected
    });

    IT("tells a game alive while dead on the server to die", {
        HealthAuthority h;
        h.Report(100.0f, 100.0f, 1.0, rules);
        h.Damage(500.0f, 1.0);
        EQUALS(h.Correction(5.0, 2.0f), HealthAuthority::kKill);
    });

    IT("leaves a report within the tolerance alone", {
        HealthAuthority h;
        h.Report(100.0f, 100.0f, 1.0, rules);
        h.Damage(1.0f, 1.0);
        EQUALS(h.Correction(10.0, 2.0f), 0.0f);
    });
})
