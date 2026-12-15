#pragma once

#include "shared/streamed_assets_policy.h"

// What a resource's asset paks may carry (docs/design/streamed_assets.md).
MODULE(streamed_assets_policy, {
    const AvatarMP::Shared::StreamedAssetPolicy policy;
    const auto normalize = [&](const char *lane, const char *raw, std::string &out) {
        std::string reason;
        return policy.NormalizeEntry(lane, "res", raw, out, reason);
    };

    IT("has the props and mods lanes, stored", {
        CHECK(policy.GetLanes() == (std::vector<std::string> {"props", "mods"}));
        CHECK(policy.PrefersStore("props/a/x.dds"));
    });

    IT("normalizes slashes, letter case and leading slashes", {
        std::string out;
        CHECK(normalize("props", "\\Crate01\\Mesh.MMB", out));
        EQUALS(out, std::string("crate01/mesh.mmb"));
        CHECK(normalize("mods", "/textures/a-b_c.dds", out));
        EQUALS(out, std::string("textures/a-b_c.dds"));
    });

    IT("refuses paths that leave the lane or are not plain", {
        std::string out = "unchanged";
        CHECK_NOT(normalize("props", "../server.json.txt", out));
        CHECK_NOT(normalize("props", "a/..x/b.txt", out));
        CHECK_NOT(normalize("props", "C:/x.dds", out));
        CHECK_NOT(normalize("props", "a b.dds", out));
        CHECK_NOT(normalize("props", "a/b$.dds", out));
        CHECK_NOT(normalize("props", "", out));
        CHECK_NOT(normalize("props", "///", out));
        CHECK_NOT(normalize("props", (std::string(200, 'a') + ".dds").c_str(), out));
        EQUALS(out, std::string("unchanged"));
    });

    IT("lets each lane carry only its file kinds", {
        std::string out;
        CHECK(normalize("props", "p/prop.txt", out));
        CHECK_NOT(normalize("mods", "p/prop.txt", out)); // prop.txt only with props
        CHECK(normalize("mods", "a.mgraphobject", out));
        CHECK_NOT(normalize("props", "a.exe", out));
        CHECK_NOT(normalize("props", ".dds", out)); // an extension alone
        CHECK_NOT(normalize("props", "a.dds.lua", out));
    });
})
