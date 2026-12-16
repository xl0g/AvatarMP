#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include <fmt/format.h>

namespace AvatarMP::Shared::VersionPolicy {
    // What a peer says of its AvatarMP build: the wire protocol (shared/protocol_version.h) and the
    // release shown to the player (AvatarMP::Version::rel).
    struct PeerVersion {
        uint32_t protocol = 0;
        std::string release;
    };

    constexpr size_t kMaxReleaseLength = 32;
    // How long a joined client may take to tell its version; one that never does predates the check.
    constexpr double kHelloGraceSeconds = 15.0;

    // A client's release is remote text: printable ASCII only, bounded, "unknown" when nothing is left.
    inline std::string CleanRelease(std::string_view raw) {
        std::string out;
        for (const char c : raw) {
            if (out.size() >= kMaxReleaseLength) {
                break;
            }
            if (c >= 0x21 && c <= 0x7E) {
                out.push_back(c);
            }
        }
        return out.empty() ? std::string("unknown") : out;
    }

    inline std::string Describe(const PeerVersion &version) {
        return fmt::format("AvatarMP {} (protocol {})", CleanRelease(version.release), version.protocol);
    }

    // Why the server refuses this client, shown to the player as the disconnection reason; nullopt
    // when it may play. `client` is nullopt for a client that told no version (older than the check).
    inline std::optional<std::string> Refusal(const PeerVersion &server, const std::optional<PeerVersion> &client) {
        if (!client) {
            return fmt::format("This server runs {}; your version is older. Update with the launcher.", Describe(server));
        }
        if (client->protocol == server.protocol) {
            return std::nullopt;
        }
        if (client->protocol < server.protocol) {
            return fmt::format("This server runs {}; your version is {}. Update with the launcher.", Describe(server), Describe(*client));
        }
        return fmt::format("This server runs {}, older than your {}. The server needs an update.", Describe(server), Describe(*client));
    }
} // namespace AvatarMP::Shared::VersionPolicy
