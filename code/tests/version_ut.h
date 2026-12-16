#pragma once

#include "shared/protocol_version.h"
#include "shared/version_policy.h"

// The server's version gate (shared/version_policy.h): which client builds may play, and what the
// refused player reads.
MODULE(version_gate, {
    using AvatarMP::Shared::VersionPolicy::CleanRelease;
    using AvatarMP::Shared::VersionPolicy::PeerVersion;
    using AvatarMP::Shared::VersionPolicy::Refusal;
    const PeerVersion server {AvatarMP::Shared::kProtocolVersion, "0.2.0"};

    IT("lets a client of the same protocol in, whatever its release", {
        CHECK_NOT(Refusal(server, PeerVersion {server.protocol, "0.2.0"}).has_value());
        CHECK_NOT(Refusal(server, PeerVersion {server.protocol, "0.2.7-dirty"}).has_value());
    });

    IT("refuses an older protocol and tells the player to update", {
        const auto refusal = Refusal(server, PeerVersion {server.protocol - 1, "0.1.0"});
        CHECK(refusal.has_value());
        EQUALS(*refusal, fmt::format("This server runs AvatarMP 0.2.0 (protocol {}); your version is AvatarMP 0.1.0 (protocol {}). Update with the launcher.", server.protocol, server.protocol - 1));
    });

    IT("refuses a client that told no version (older than the check)", {
        const auto refusal = Refusal(server, std::nullopt);
        CHECK(refusal.has_value());
        CHECK(refusal->find("your version is older") != std::string::npos);
        CHECK(refusal->find("Update with the launcher") != std::string::npos);
    });

    IT("refuses a newer protocol and says the server is behind", {
        const auto refusal = Refusal(server, PeerVersion {server.protocol + 1, "0.3.0"});
        CHECK(refusal.has_value());
        CHECK(refusal->find("older than your AvatarMP 0.3.0") != std::string::npos);
    });

    IT("cleans the client's release before showing it", {
        EQUALS(CleanRelease("0.1.0"), std::string("0.1.0"));
        EQUALS(CleanRelease(""), std::string("unknown"));
        EQUALS(CleanRelease("a b\n\x01" "c"), std::string("abc"));
        EQUALS(CleanRelease(std::string(200, 'x')).size(), AvatarMP::Shared::VersionPolicy::kMaxReleaseLength);
    });
})
