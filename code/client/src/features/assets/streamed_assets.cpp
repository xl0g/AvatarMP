#include <utils/safe_win32.h>

#include "streamed_assets.h"

#include "core/application.h"
#include "core/live_console.h"
#include "core/project_path.h"
#include "core/trace.h"

#include <atomic>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <vector>

namespace AvatarMP::Features::Assets {
    namespace {
        std::string gScript;       // client lines: file mappings
        std::string gServerScript; // "s " lines: registrations on the game's server, once it ticks
        std::atomic_bool gServerPending {false};
        std::string gSummary;

        struct Entry {
            std::string path;
            uint64_t offset = 0; // of the data
            uint32_t size   = 0;
        };

        uint32_t U32(const std::vector<uint8_t> &d, size_t o) {
            uint32_t v = 0;
            std::memcpy(&v, &d[o], 4);
            return v;
        }
        uint16_t U16(const std::vector<uint8_t> &d, size_t o) {
            uint16_t v = 0;
            std::memcpy(&v, &d[o], 2);
            return v;
        }

        // A pak's stored entries (the Framework writes classic ZIP: central directory, local headers with
        // the real sizes; the policy stores every entry).
        bool ReadEntries(const std::vector<uint8_t> &d, std::vector<Entry> &out, std::string &error) {
            if (d.size() < 22) {
                error = "too small";
                return false;
            }
            size_t eocd = d.size() - 22;
            while (eocd > 0 && U32(d, eocd) != 0x06054B50) {
                --eocd;
            }
            if (U32(d, eocd) != 0x06054B50) {
                error = "no end of central directory";
                return false;
            }
            const uint16_t count = U16(d, eocd + 10);
            size_t at            = U32(d, eocd + 16);
            for (uint16_t i = 0; i < count; ++i) {
                if (at + 46 > d.size() || U32(d, at) != 0x02014B50) {
                    error = "bad central directory";
                    return false;
                }
                const uint16_t method = U16(d, at + 10);
                const uint32_t size   = U32(d, at + 20);
                const uint16_t nameLength = U16(d, at + 28), extraLength = U16(d, at + 30), commentLength = U16(d, at + 32);
                const uint32_t local  = U32(d, at + 42);
                std::string name(reinterpret_cast<const char *>(&d[at + 46]), nameLength);
                at += 46 + nameLength + extraLength + commentLength;
                if (method != 0) {
                    error = name + " is compressed";
                    return false;
                }
                if (local + 30 > d.size() || U32(d, local) != 0x04034B50) {
                    error = "bad local header for " + name;
                    return false;
                }
                const uint64_t data = local + 30ull + U16(d, local + 26) + U16(d, local + 28);
                if (data + size > d.size()) {
                    error = name + " past the end";
                    return false;
                }
                out.push_back({name, data, size});
            }
            return true;
        }

        // A path relative to the game folder (assets map's files are opened from there), with '\'.
        std::string GameRelative(const std::string &resource, const std::string &lane, const std::string &path) {
            std::string out = "AvatarMP\\streamed\\" + resource + "\\" + lane + "\\" + path;
            for (char &c : out) {
                c = c == '/' ? '\\' : c;
            }
            return out;
        }
    } // namespace

    void Install() {
        auto *app = Core::gApplication.get();
        if (!app) {
            return;
        }
        std::ostringstream script, serverScript;
        int files = 0, mods = 0, props = 0;
        const std::filesystem::path root = std::filesystem::path(Core::gProjectPath) / "streamed";
        for (const auto &pak : app->GetResourceAssetPaks()) {
            const std::string lane = pak.info.lane;
            std::ifstream in(pak.path, std::ios::binary);
            std::vector<uint8_t> data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            std::vector<Entry> entries;
            std::string error;
            if (!ReadEntries(data, entries, error)) {
                Core::Trace("streamed assets: %s not read: %s", pak.path.c_str(), error.c_str());
                continue;
            }
            for (const auto &e : entries) {
                const std::filesystem::path file = root / pak.resource / lane / e.path;
                std::error_code ec;
                std::filesystem::create_directories(file.parent_path(), ec);
                if (!std::filesystem::exists(file, ec) || std::filesystem::file_size(file, ec) != e.size) {
                    std::ofstream out(file, std::ios::binary | std::ios::trunc);
                    out.write(reinterpret_cast<const char *>(&data[e.offset]), e.size);
                }
                ++files;
                const std::string name = e.path.substr(e.path.rfind('/') + 1);
                if (lane == "mods") {
                    // Served for the game's file of that name, in any folder.
                    script << "assets map " << name << " " << GameRelative(pak.resource, lane, e.path) << "\n";
                    ++mods;
                }
                else if (lane == "props" && name == "prop.txt") {
                    const std::string folder = GameRelative(pak.resource, lane, e.path.substr(0, e.path.rfind('/')));
                    std::string text(reinterpret_cast<const char *>(&data[e.offset]), e.size);
                    for (size_t at; (at = text.find("{dir}")) != std::string::npos;) {
                        text.replace(at, 5, folder);
                    }
                    std::istringstream lines(text);
                    for (std::string line; std::getline(lines, line);) {
                        (line.rfind("s ", 0) == 0 ? serverScript : script) << line << "\n";
                    }
                    ++props;
                }
            }
        }
        gScript       = script.str();
        gServerScript = serverScript.str();
        gSummary = std::to_string(files) + " files, " + std::to_string(mods) + " mod files, " + std::to_string(props) + " props";
        Core::Trace("streamed assets: %s", gSummary.c_str());
        Reapply();
    }

    void Reapply() {
        if (!gScript.empty()) {
            Core::LiveConsole::Submit(gScript);
        }
        // The registrations wait for the game's server to tick (at download time it is still loading: the
        // console drops server lines after 10 s without a tick).
        gServerPending = !gServerScript.empty();
    }

    void OnServerTick() {
        if (gServerPending.exchange(false)) {
            Core::LiveConsole::Submit(gServerScript);
        }
    }

    const std::string &Summary() {
        return gSummary;
    }
} // namespace AvatarMP::Features::Assets
