#include <utils/safe_win32.h>

#include "asset_override.h"

#include "patterns.h"

#include "core/crash.h"
#include "core/project_path.h"
#include "core/trace.h"

#include <MinHook.h>

#include <atomic>
#include <cstdio>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>

namespace AvatarMP::Game {
    namespace {
        uintptr_t gBase = 0;

        constexpr uintptr_t kLoadFileRva = 0x32E7410;
        constexpr uintptr_t kStreamRva   = 0x027A800;
        constexpr unsigned kFromDisk     = 1u << 10;

        using LoadFile_t = bool(__fastcall *)(uintptr_t, const char *, unsigned);
        using Stream_t   = int64_t(__fastcall *)(uintptr_t, const char *, uint8_t);
        LoadFile_t LoadFile_original = nullptr;
        Stream_t Stream_original     = nullptr;
        volatile uint8_t *gNoMeshStreaming = nullptr;

        std::mutex gMutex;
        std::unordered_map<std::string, std::string> gOverrides; // normalized game path -> our file
        std::atomic_bool gHasOverrides {false};
        std::atomic_bool gLogging {false};
        std::unordered_set<std::string> gLogged;
        FILE *gLog = nullptr;

        std::string Normalize(const char *path) {
            std::string out;
            for (const char *c = path; c && *c; ++c) {
                const char ch = *c == '\\' ? '/' : *c;
                out.push_back(ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch - 'A' + 'a') : ch);
            }
            return out;
        }

        // Our file for that path, or empty. Logs the path when asked.
        std::string Lookup(const char *path, const char *kind) {
            if (!path || !*path || (!gHasOverrides.load(std::memory_order_relaxed) && !gLogging.load(std::memory_order_relaxed))) {
                return {};
            }
            const std::string key = Normalize(path);
            std::lock_guard lock(gMutex);
            if (gLogging.load() && gLogged.size() < 200000 && gLogged.insert(key).second) {
                if (!gLog) {
                    gLog = std::fopen((Core::gProjectPath + "\\asset_paths.log").c_str(), "a");
                }
                if (gLog) {
                    std::fprintf(gLog, "%s %s\n", kind, path);
                    std::fflush(gLog);
                }
            }
            const auto it = gOverrides.find(key);
            return it == gOverrides.end() ? std::string() : it->second;
        }

        bool __fastcall LoadFileHook(uintptr_t stream, const char *path, unsigned flags) {
            const std::string ours = Lookup(path, "file");
            if (!ours.empty()) {
                Core::Trace("assets: %s served from %s", path, ours.c_str());
                return LoadFile_original(stream, ours.c_str(), flags | kFromDisk);
            }
            return LoadFile_original(stream, path, flags);
        }

        int64_t __fastcall StreamHook(uintptr_t a1, const char *path, uint8_t flag) {
            const std::string ours = Lookup(path, "stream");
            if (!ours.empty() && gNoMeshStreaming) {
                Core::Trace("assets: %s streamed from %s", path, ours.c_str());
                *gNoMeshStreaming = 1;
                const int64_t result = Stream_original(a1, ours.c_str(), flag);
                *gNoMeshStreaming = 0;
                return result;
            }
            return Stream_original(a1, path, flag);
        }
    } // namespace

    bool InitAssetOverrides() {
        gBase                  = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        const uintptr_t load   = FindPattern("48 89 5C 24 ?? 55 56 57 41 54 41 55 41 56 41 57 48 81 EC ?? ?? ?? ?? 41 8B F8");
        const uintptr_t stream = FindPattern("44 88 44 24 18 48 89 54 24 10 48 89 4C 24 08 55 53 57");
        const uintptr_t flag   = FindPattern("C6 05 ?? ?? ?? ?? ?? 40 38 35");
        if (flag) {
            gNoMeshStreaming = reinterpret_cast<volatile uint8_t *>(flag + 7 + *reinterpret_cast<const int32_t *>(flag + 2));
        }
        const bool loadOk = load == gBase + kLoadFileRva
                            && MH_CreateHook(reinterpret_cast<void *>(load), reinterpret_cast<void *>(&LoadFileHook), reinterpret_cast<void **>(&LoadFile_original)) == MH_OK;
        const bool streamOk = stream == gBase + kStreamRva && gNoMeshStreaming
                              && MH_CreateHook(reinterpret_cast<void *>(stream), reinterpret_cast<void *>(&StreamHook), reinterpret_cast<void **>(&Stream_original)) == MH_OK;
        if (loadOk) {
            MH_EnableHook(reinterpret_cast<void *>(load));
        }
        if (streamOk) {
            MH_EnableHook(reinterpret_cast<void *>(stream));
        }
        Core::Trace("assets: LoadFile %p %s, Stream %p %s, no-mesh-streaming byte %p", reinterpret_cast<void *>(load), loadOk ? "hooked" : "NOT hooked", reinterpret_cast<void *>(stream),
            streamOk ? "hooked" : "NOT hooked", const_cast<const uint8_t *>(gNoMeshStreaming));
        return loadOk;
    }

    void SetAssetOverride(const std::string &gamePath, const std::string &file) {
        std::lock_guard lock(gMutex);
        if (file.empty()) {
            gOverrides.erase(Normalize(gamePath.c_str()));
        }
        else {
            gOverrides[Normalize(gamePath.c_str())] = file;
        }
        gHasOverrides = !gOverrides.empty();
    }

    std::vector<std::pair<std::string, std::string>> AssetOverrides() {
        std::lock_guard lock(gMutex);
        return {gOverrides.begin(), gOverrides.end()};
    }

    void SetAssetLogging(bool on) {
        gLogging = on;
        if (!on) {
            std::lock_guard lock(gMutex);
            if (gLog) {
                std::fclose(gLog);
                gLog = nullptr;
            }
        }
    }
} // namespace AvatarMP::Game
