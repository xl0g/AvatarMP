#pragma once

#include <utils/streamed_assets/policy.h>

#include <string>
#include <string_view>
#include <vector>

namespace AvatarMP::Shared {
    // What a resource's asset paks may carry (docs/design/streamed_assets.md), the same on the server that
    // builds them and the client that unpacks them:
    //   props/<id>/...  props of our own (tools/mmb/custom_prop.py --resource): their graph object, extra
    //                   data, mesh, collision, textures and prop.txt, the live console lines that register them;
    //   mods/...        files served in the place of the game's of the same name (textures, meshes...): a
    //                   mod installed by the server, for every player.
    // Entries are stored, not deflated: the client copies them out as they are.
    class StreamedAssetPolicy final : public Framework::Utils::StreamedAssets::Policy {
      public:
        const std::vector<std::string> &GetLanes() const override {
            static const std::vector<std::string> lanes {"props", "mods"};
            return lanes;
        }

        bool NormalizeEntry(std::string_view lane, std::string_view /*resource*/, std::string_view raw, std::string &out, std::string &reason) const override {
            std::string path;
            for (char c : raw) {
                c = c == '\\' ? '/' : c;
                path.push_back(c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c);
            }
            while (!path.empty() && path.front() == '/') {
                path.erase(0, 1);
            }
            if (path.empty() || path.size() > 200 || path.find("..") != std::string::npos || path.find(':') != std::string::npos || path.find(' ') != std::string::npos) {
                reason = "a relative path without '..', ':' or spaces, under 200 characters";
                return false;
            }
            for (const char c : path) {
                if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '/' || c == '_' || c == '-' || c == '.')) {
                    reason = "letters, digits, '/', '_', '-' and '.' only";
                    return false;
                }
            }
            static const char *kProps[] {".mmb", ".mphys", ".mgraphobject", ".juice", ".dds", ".txt"};
            static const char *kMods[] {".mmb", ".mphys", ".mgraphobject", ".juice", ".dds"};
            bool known = false;
            for (const char *ext : lane == "props" ? std::vector<const char *>(std::begin(kProps), std::end(kProps)) : std::vector<const char *>(std::begin(kMods), std::end(kMods))) {
                const std::string_view e(ext);
                known |= path.size() > e.size() && path.compare(path.size() - e.size(), e.size(), e) == 0;
            }
            if (!known) {
                reason = "not a file kind this lane carries";
                return false;
            }
            out = path;
            return true;
        }

        bool PrefersStore(std::string_view /*normalized*/) const override {
            return true;
        }
    };
} // namespace AvatarMP::Shared
