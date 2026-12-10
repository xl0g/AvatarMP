#include <utils/safe_win32.h>

#include "streamed_assets.h"

#include "core/application.h"
#include "core/project_path.h"
#include "core/trace.h"
#include "game/asset_override.h"
#include "game/server_world.h"
#include "shared/streamed_assets_policy.h"

#include <utils/streamed_assets/pak_archive.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <set>
#include <sstream>
#include <unordered_map>
#include <algorithm>
#include <vector>

// A server's paks are remote data (docs/design/security_audit_2026-12-10.md C1, M1): read with every
// offset checked, written only where the policy and the Framework's own check of the pak agree, and a
// prop.txt is parsed as data, never run as console lines. It may hold only the two line shapes
// tools/mmb/custom_prop.py writes:
//   assets map <served name> {dir}\<file>         <file> an entry of the same folder of the same pak
//   s propnew AMP_<ID> <template prop> blue/graph objects/prop/AMP_<ID>.mgraphobject
// Anything else and the whole prop.txt is refused (traced).
namespace AvatarMP::Features::Assets {
    namespace {
        struct Mapping {
            std::string gamePath; // the game's file name, served in any folder
            std::string file;     // ours, relative to the game folder
        };
        struct Prop {
            std::string name, templateName, graphObject;
        };

        std::mutex gMutex;
        std::vector<Mapping> gMappings; // under gMutex
        std::vector<Prop> gProps;       // under gMutex: registered on the game's server, once it ticks
        std::atomic_bool gServerPending {false};
        std::string gSummary;

        struct Entry {
            std::string path;
            uint64_t offset = 0; // of the data
            uint64_t size   = 0;
        };

        bool U32(const std::vector<uint8_t> &d, uint64_t o, uint32_t *v) {
            if (o > d.size() || d.size() - o < 4) {
                return false;
            }
            std::memcpy(v, &d[o], 4);
            return true;
        }
        bool U16(const std::vector<uint8_t> &d, uint64_t o, uint16_t *v) {
            if (o > d.size() || d.size() - o < 2) {
                return false;
            }
            std::memcpy(v, &d[o], 2);
            return true;
        }

        // A pak's stored entries (the Framework writes classic ZIP: central directory, local headers with
        // the real sizes; the policy stores every entry). Every read is bounds-checked in 64 bits.
        bool ReadEntries(const std::vector<uint8_t> &d, std::vector<Entry> &out, std::string &error) {
            if (d.size() < 22) {
                error = "too small";
                return false;
            }
            uint64_t eocd  = d.size() - 22;
            uint32_t magic = 0;
            while (eocd > 0 && !(U32(d, eocd, &magic) && magic == 0x06054B50)) {
                --eocd;
            }
            if (!U32(d, eocd, &magic) || magic != 0x06054B50) {
                error = "no end of central directory";
                return false;
            }
            uint16_t count     = 0;
            uint32_t directory = 0;
            if (!U16(d, eocd + 10, &count) || !U32(d, eocd + 16, &directory)) {
                error = "bad end of central directory";
                return false;
            }
            uint64_t at = directory;
            for (uint16_t i = 0; i < count; ++i) {
                uint32_t signature = 0, size = 0, compressed = 0, local = 0, localSignature = 0;
                uint16_t method = 0, nameLength = 0, extraLength = 0, commentLength = 0, localName = 0, localExtra = 0;
                if (!U32(d, at, &signature) || signature != 0x02014B50 || !U16(d, at + 10, &method) || !U32(d, at + 20, &compressed) || !U32(d, at + 24, &size) || !U16(d, at + 28, &nameLength)
                    || !U16(d, at + 30, &extraLength) || !U16(d, at + 32, &commentLength) || !U32(d, at + 42, &local) || at + 46 + nameLength > d.size()) {
                    error = "bad central directory";
                    return false;
                }
                std::string name(reinterpret_cast<const char *>(&d[at + 46]), nameLength);
                at += 46ull + nameLength + extraLength + commentLength;
                if (method != 0 || compressed != size) {
                    error = name + " is compressed";
                    return false;
                }
                if (!U32(d, local, &localSignature) || localSignature != 0x04034B50 || !U16(d, local + 26ull, &localName) || !U16(d, local + 28ull, &localExtra)) {
                    error = "bad local header for " + name;
                    return false;
                }
                const uint64_t data = static_cast<uint64_t>(local) + 30ull + localName + localExtra;
                if (data > d.size() || d.size() - data < size) {
                    error = name + " past the end";
                    return false;
                }
                out.push_back({name, data, size});
            }
            return true;
        }

        // The policy's charset (shared/streamed_assets_policy.h) for one path component; upper case too
        // for a resource name.
        bool PolicyName(const std::string &name, bool upper = false) {
            if (name.empty() || name.size() > 128 || name.find("..") != std::string::npos) {
                return false;
            }
            for (const char c : name) {
                if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.' || (upper && c >= 'A' && c <= 'Z'))) {
                    return false;
                }
            }
            return true;
        }

        // An identifier: letters, digits and '_'.
        bool Identifier(const std::string &name, size_t max) {
            if (name.empty() || name.size() > max) {
                return false;
            }
            for (const char c : name) {
                if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_')) {
                    return false;
                }
            }
            return true;
        }

        // A path relative to the game folder (the overrides' files are opened from there), with '\'.
        std::string GameRelative(const std::string &resource, const std::string &lane, const std::string &path) {
            std::string out = "AvatarMP\\streamed\\" + resource + "\\" + lane + "\\" + path;
            for (char &c : out) {
                c = c == '/' ? '\\' : c;
            }
            return out;
        }

        std::vector<std::string> Words(const std::string &line) {
            std::vector<std::string> words;
            std::istringstream in(line);
            for (std::string word; in >> word;) {
                words.push_back(word);
            }
            return words;
        }

        // A prop.txt as data (see the top of this file). `folder` is its folder in the pak, `entries` the
        // pak's entry paths. False (with the reason) when any line is not one of the two shapes.
        bool ParseProp(const std::string &text, const std::string &resource, const std::string &lane, const std::string &folder, const std::set<std::string> &entries,
            std::vector<Mapping> &mappings, std::vector<Prop> &props, std::string &reason) {
            const Shared::StreamedAssetPolicy policy;
            std::istringstream lines(text);
            int number = 0;
            for (std::string line; std::getline(lines, line);) {
                ++number;
                while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) {
                    line.pop_back();
                }
                const auto words = Words(line);
                if (words.empty()) {
                    continue;
                }
                reason = "line " + std::to_string(number) + ": ";
                if (words[0] == "assets" && words.size() == 4 && words[1] == "map") {
                    const std::string &served = words[2];
                    std::string normalized, why;
                    if (!PolicyName(served) || !policy.NormalizeEntry("mods", resource, served, normalized, why) || normalized != served) {
                        reason += "the served name '" + served.substr(0, 80) + "' is not a file name the policy allows";
                        return false;
                    }
                    static const std::string kDir = "{dir}\\";
                    const std::string &target = words[3];
                    const std::string file    = target.rfind(kDir, 0) == 0 ? target.substr(kDir.size()) : std::string();
                    if (!PolicyName(file) || !entries.count(folder + "/" + file)) {
                        reason += "'" + target.substr(0, 80) + "' is not {dir}\\<a file of this prop in the same pak>";
                        return false;
                    }
                    mappings.push_back({served, GameRelative(resource, lane, folder + "/" + file)});
                }
                else if (words[0] == "s" && words.size() >= 5 && words[1] == "propnew") {
                    const std::string &name = words[2], &templateName = words[3];
                    std::string graphObject = words[4];
                    for (size_t i = 5; i < words.size(); ++i) {
                        graphObject += " " + words[i];
                    }
                    const bool ourName = name.size() >= 5 && name.size() <= 11 && name.rfind("AMP_", 0) == 0 && Identifier(name, 11);
                    if (!ourName || !Identifier(templateName, 64) || graphObject != "blue/graph objects/prop/" + name + ".mgraphobject") {
                        reason += "not 'propnew AMP_<ID> <template prop> blue/graph objects/prop/AMP_<ID>.mgraphobject'";
                        return false;
                    }
                    props.push_back({name, templateName, graphObject});
                }
                else {
                    reason += "'" + line.substr(0, 80) + "' is not an asset mapping or a prop registration";
                    return false;
                }
            }
            return true;
        }
    } // namespace

    void Install() {
        auto *app = Core::gApplication.get();
        if (!app) {
            return;
        }
        std::vector<Mapping> mappings;
        std::vector<Prop> props;
        int files = 0, mods = 0, propFiles = 0;
        const Shared::StreamedAssetPolicy policy;
        std::error_code ec;
        const std::filesystem::path root = std::filesystem::weakly_canonical(std::filesystem::path(Core::gProjectPath) / "streamed", ec);
        for (const auto &pak : app->GetResourceAssetPaks()) {
            const std::string lane = pak.info.lane;
            if (!PolicyName(pak.resource, true) || (lane != "props" && lane != "mods")) {
                Core::Trace("streamed assets: %s not used: resource or lane name refused", pak.path.c_str());
                continue;
            }
            // The Framework's own check of the pak against the same policy: only the entries it lists
            // (same path, same size) are written.
            std::vector<Framework::Utils::StreamedAssets::PakEntry> validated;
            std::string error;
            if (!Framework::Utils::StreamedAssets::PakArchive::Validate(pak.path, policy, lane, pak.resource, validated, error)) {
                Core::Trace("streamed assets: %s refused: %s", pak.path.c_str(), error.c_str());
                continue;
            }
            std::unordered_map<std::string, uint64_t> validatedSizes;
            for (const auto &v : validated) {
                validatedSizes[v.path] = v.size;
            }
            std::ifstream in(pak.path, std::ios::binary);
            std::vector<uint8_t> data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            std::vector<Entry> entries;
            if (!ReadEntries(data, entries, error)) {
                Core::Trace("streamed assets: %s not read: %s", pak.path.c_str(), error.c_str());
                continue;
            }
            std::set<std::string> paths;
            for (const auto &e : entries) {
                paths.insert(e.path);
            }
            for (const auto &e : entries) {
                std::string normalized, reason;
                const auto known = validatedSizes.find(e.path);
                if (known == validatedSizes.end() || known->second != e.size || !policy.NormalizeEntry(lane, pak.resource, e.path, normalized, reason) || normalized != e.path) {
                    Core::Trace("streamed assets: %s: entry '%s' refused (not the validated entry, or not in normal form)", pak.path.c_str(), e.path.substr(0, 200).c_str());
                    continue;
                }
                // Its canonical place under the streamed folder, or nothing written.
                const std::filesystem::path file = std::filesystem::weakly_canonical(root / pak.resource / lane / e.path, ec);
                const std::filesystem::path relative = ec ? std::filesystem::path() : file.lexically_relative(root);
                if (root.empty() || relative.empty() || relative.is_absolute() || *relative.begin() == "..") {
                    Core::Trace("streamed assets: %s: entry '%s' would be written outside the streamed folder: refused", pak.path.c_str(), e.path.c_str());
                    continue;
                }
                std::filesystem::create_directories(file.parent_path(), ec);
                if (!std::filesystem::exists(file, ec) || std::filesystem::file_size(file, ec) != e.size) {
                    std::ofstream out(file, std::ios::binary | std::ios::trunc);
                    out.write(reinterpret_cast<const char *>(data.data() + e.offset), static_cast<std::streamsize>(e.size));
                }
                ++files;
                const std::string name = e.path.substr(e.path.rfind('/') + 1);
                if (lane == "mods") {
                    // Served for the game's file of that name, in any folder.
                    mappings.push_back({name, GameRelative(pak.resource, lane, e.path)});
                    ++mods;
                }
                else if (name == "prop.txt") {
                    const size_t slash       = e.path.rfind('/');
                    const std::string folder = slash == std::string::npos ? std::string() : e.path.substr(0, slash);
                    const std::string text(reinterpret_cast<const char *>(data.data() + e.offset), static_cast<size_t>(e.size));
                    std::vector<Mapping> propMappings;
                    std::vector<Prop> propRegistrations;
                    if (folder.empty() || !ParseProp(text, pak.resource, lane, folder, paths, propMappings, propRegistrations, reason)) {
                        Core::Trace("streamed assets: %s: %s refused: %s", pak.path.c_str(), e.path.c_str(), folder.empty() ? "not in a prop's folder" : reason.c_str());
                        continue;
                    }
                    mappings.insert(mappings.end(), propMappings.begin(), propMappings.end());
                    props.insert(props.end(), propRegistrations.begin(), propRegistrations.end());
                    ++propFiles;
                }
            }
        }
        {
            std::lock_guard lock(gMutex);
            gMappings = std::move(mappings);
            gProps    = std::move(props);
        }
        gSummary = std::to_string(files) + " files, " + std::to_string(mods) + " mod files, " + std::to_string(propFiles) + " props";
        Core::Trace("streamed assets: %s", gSummary.c_str());
        Reapply();
    }

    void Reapply() {
        std::lock_guard lock(gMutex);
        for (const auto &mapping : gMappings) {
            Game::SetAssetOverride(mapping.gamePath, mapping.file);
        }
        // The registrations wait for the game's server to tick (at download time it is still loading).
        gServerPending = !gProps.empty();
    }

    void OnServerTick() {
        // The templates' prop database fills while the world loads: a prop whose template is not
        // there yet is tried again every ~2 s (server ticks), for up to 3 minutes.
        static int wait = 0, tries = 0;
        static std::vector<std::string> done;
        if (gServerPending.exchange(false)) {
            wait  = 0;
            tries = 0;
            done.clear();
        }
        else if (tries == 0 || tries >= 90 || ++wait < 60) {
            return;
        }
        wait = 0;
        ++tries;
        std::vector<Prop> props;
        {
            std::lock_guard lock(gMutex);
            props = gProps;
        }
        bool missing = false;
        for (const auto &prop : props) {
            if (std::find(done.begin(), done.end(), prop.name) != done.end()) {
                continue;
            }
            const std::string result = Game::RegisterCustomProp(prop.name, prop.graphObject, prop.templateName);
            if (result.rfind("no prop named", 0) == 0) {
                missing = true;
                if (tries == 1 || tries == 90) {
                    Core::Trace("streamed assets: prop %s (from %s): %s%s", prop.name.c_str(), prop.templateName.c_str(), result.c_str(), tries == 1 ? " yet, tried again" : ", given up");
                }
                continue;
            }
            done.push_back(prop.name);
            Core::Trace("streamed assets: prop %s (from %s): %s", prop.name.c_str(), prop.templateName.c_str(), result.c_str());
        }
        if (!missing) {
            tries = 0;
        }
    }

    const std::string &Summary() {
        return gSummary;
    }
} // namespace AvatarMP::Features::Assets
