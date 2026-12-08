#include <utils/safe_win32.h>

#include "warpaint.h"

#include "appearance.h"
#include "asset_override.h"
#include "texture_gpu.h"

#include <unknwn.h>
#include "customization.h"
#include "player_clone.h"

#include "core/crash.h"
#include "core/project_path.h"
#include "core/trace.h"

#include <algorithm>
#include <condition_variable>
#include <thread>
#include <cerrno>
#include <array>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>

namespace AvatarMP::Game {
    namespace {
        constexpr uintptr_t kTypeCustomization = 0x1A8;
        constexpr uintptr_t kTextureData       = 0x30; // myTextureData: 3 strings {char *, u32, u32}
        constexpr int kSide                    = 1024;
        constexpr int kMips                    = 11; // 1024 .. 1
        constexpr size_t kHeader               = 0x4C;
        constexpr size_t kTail                 = 19;
        constexpr uint32_t kFormatBC5          = 327;
        // Any of the game's own masks: its header (size, format, mip entries) and tail, our data between.
        constexpr const char *kTemplatePath = "blue/baked/characterart/Player/body/shared/paint/p_rnf_body_paint_01_m.dds";

        struct Changed {
            const char *original = nullptr;
            int generation       = 0;
            std::string file;
            std::string name; // the path on the item now
        };

        // Live writes off the game's thread: the latest canvas per texture encoded and written to the GPU by a
        // worker, which ends after half a second without work (so that a reload of this module finds none).
        struct LiveJob {
            std::vector<uint8_t> rg;
            int side = 0;
        };
        std::mutex gLiveMutex;
        std::condition_variable gLiveWake;
        std::map<ID3D12Resource *, LiveJob> gLiveJobs; // each holds a reference of ours on the resource
        bool gLiveRunning = false;
        std::vector<uint8_t> Encode(const std::vector<uint8_t> &rg, int side);
        void LiveWorker() {
            std::unique_lock lock(gLiveMutex);
            for (;;) {
                if (gLiveJobs.empty() && !gLiveWake.wait_for(lock, std::chrono::milliseconds(500), [] { return !gLiveJobs.empty(); })) {
                    gLiveRunning = false;
                    return;
                }
                auto job = gLiveJobs.begin();
                ID3D12Resource *resource = job->first;
                LiveJob work = std::move(job->second);
                gLiveJobs.erase(job);
                lock.unlock();
                std::string why;
                if (!UploadStf(resource, Encode(work.rg, work.side), &why)) {
                    Core::Trace("warpaint: live write failed (%s)", why.c_str());
                }
                reinterpret_cast<IUnknown *>(resource)->Release();
                lock.lock();
            }
        }
        void QueueLive(ID3D12Resource *resource, std::vector<uint8_t> rg, int side) {
            std::lock_guard lock(gLiveMutex);
            auto found = gLiveJobs.find(resource);
            if (found != gLiveJobs.end()) {
                reinterpret_cast<IUnknown *>(resource)->Release(); // the queued one holds a reference already
                found->second = {std::move(rg), side};
            }
            else {
                gLiveJobs[resource] = {std::move(rg), side};
            }
            if (!gLiveRunning) {
                gLiveRunning = true;
                std::thread(LiveWorker).detach();
            }
            gLiveWake.notify_one();
        }

        std::mutex gMutex;
        // Names never used twice in a load of this module (a part restored and painted again started its own count
        // over, and its first name was a file the game still held open: sharing violation).
        uint32_t gNameCount = 0;
        std::map<std::pair<std::string, uint32_t>, Changed> gChanged; // (guid bytes, part)
        std::vector<std::array<uint8_t, 16>> gReequip;
        std::vector<uint8_t> gHeader, gTail;

        size_t DataSize() {
            size_t total = 0;
            for (int w = kSide; w >= 1; w /= 2) {
                const int blocks = std::max(w / 4, 1);
                total += static_cast<size_t>(blocks) * blocks * 16;
            }
            return total;
        }

        bool LoadTemplate(std::string *error) {
            if (!gHeader.empty()) {
                return true;
            }
            const std::string file = Core::gProjectPath + "\\paint\\template.stf";
            size_t size            = 0;
            if (!SaveGameFile(kTemplatePath, file, &size)) {
                *error = "the game's mask not read";
                return false;
            }
            FILE *in = std::fopen(file.c_str(), "rb");
            if (!in) {
                *error = "template not opened";
                return false;
            }
            std::vector<uint8_t> t(size);
            const size_t got = std::fread(t.data(), 1, size, in);
            std::fclose(in);
            uint64_t bits = 0;
            if (got == size && size == kHeader + DataSize() + kTail && std::memcmp(t.data(), "STF", 3) == 0) {
                std::memcpy(&bits, t.data() + 4, 8);
            }
            if ((bits & 0x3FF) != kFormatBC5 || ((bits >> 10) & 0x7FFF) != kSide || ((bits >> 25) & 0x7FFF) != kSide) {
                *error = "the game's mask is not a 1024² BC5 one";
                return false;
            }
            gHeader.assign(t.begin(), t.begin() + kHeader);
            gTail.assign(t.end() - kTail, t.end());
            return true;
        }

        // One BC5 channel block (8 bytes) from 16 values.
        void EncodeChannel(const uint8_t v[16], uint8_t out[8]) {
            uint8_t lo = 255, hi = 0;
            for (int i = 0; i < 16; ++i) {
                lo = std::min(lo, v[i]);
                hi = std::max(hi, v[i]);
            }
            out[0]        = hi;
            out[1]        = lo;
            uint64_t bits = 0;
            if (hi > lo) {
                // 8-value mode: index 0 = hi, 1 = lo, 2..7 = hi + (lo - hi) * (1..6) / 7
                static constexpr uint8_t kIndex[8] = {0, 2, 3, 4, 5, 6, 7, 1};
                for (int i = 0; i < 16; ++i) {
                    const int step = ((hi - v[i]) * 7 + (hi - lo) / 2) / (hi - lo);
                    bits |= static_cast<uint64_t>(kIndex[step]) << (3 * i);
                }
            }
            for (int k = 0; k < 6; ++k) {
                out[2 + k] = static_cast<uint8_t>(bits >> (8 * k));
            }
        }

        // The canvas at 1024² (bilinear from a smaller one), two planes.
        void Upscale(const std::vector<uint8_t> &rg, int side, std::vector<uint8_t> &r, std::vector<uint8_t> &g) {
            r.resize(kSide * kSide);
            g.resize(kSide * kSide);
            const float scale = static_cast<float>(side) / kSide;
            for (int y = 0; y < kSide; ++y) {
                const float fy = std::clamp((y + 0.5f) * scale - 0.5f, 0.0f, side - 1.0f);
                const int y0 = static_cast<int>(fy), y1 = std::min(y0 + 1, side - 1);
                const float ty = fy - y0;
                for (int x = 0; x < kSide; ++x) {
                    const float fx = std::clamp((x + 0.5f) * scale - 0.5f, 0.0f, side - 1.0f);
                    const int x0 = static_cast<int>(fx), x1 = std::min(x0 + 1, side - 1);
                    const float tx = fx - x0;
                    for (int c = 0; c < 2; ++c) {
                        const float a = rg[(y0 * side + x0) * 2 + c] * (1 - tx) + rg[(y0 * side + x1) * 2 + c] * tx;
                        const float b = rg[(y1 * side + x0) * 2 + c] * (1 - tx) + rg[(y1 * side + x1) * 2 + c] * tx;
                        (c ? g : r)[y * kSide + x] = static_cast<uint8_t>(a * (1 - ty) + b * ty + 0.5f);
                    }
                }
            }
        }

        void EncodeMip(const std::vector<uint8_t> &r, const std::vector<uint8_t> &g, int w, std::vector<uint8_t> &out) {
            const int blocks = std::max(w / 4, 1);
            for (int by = 0; by < blocks; ++by) {
                for (int bx = 0; bx < blocks; ++bx) {
                    uint8_t vr[16], vg[16];
                    for (int i = 0; i < 16; ++i) {
                        const int x = std::min(bx * 4 + i % 4, w - 1), y = std::min(by * 4 + i / 4, w - 1);
                        vr[i] = r[y * w + x];
                        vg[i] = g[y * w + x];
                    }
                    uint8_t block[16];
                    EncodeChannel(vr, block);
                    EncodeChannel(vg, block + 8);
                    out.insert(out.end(), block, block + 16);
                }
            }
        }

        void Halve(std::vector<uint8_t> &plane, int w) {
            const int h = w / 2;
            std::vector<uint8_t> next(static_cast<size_t>(h) * h);
            for (int y = 0; y < h; ++y) {
                for (int x = 0; x < h; ++x) {
                    const int s = plane[(2 * y) * w + 2 * x] + plane[(2 * y) * w + 2 * x + 1] + plane[(2 * y + 1) * w + 2 * x] + plane[(2 * y + 1) * w + 2 * x + 1];
                    next[y * h + x] = static_cast<uint8_t>((s + 2) / 4);
                }
            }
            plane.swap(next);
        }

        // The STF file: header, mips from 1x1 up to 1024², tail.
        std::vector<uint8_t> Encode(const std::vector<uint8_t> &rg, int side) {
            std::vector<uint8_t> r, g;
            Upscale(rg, side, r, g);
            std::vector<std::vector<uint8_t>> mips;
            for (int w = kSide; w >= 1; w /= 2) {
                std::vector<uint8_t> mip;
                EncodeMip(r, g, w, mip);
                mips.push_back(std::move(mip));
                if (w > 1) {
                    Halve(r, w);
                    Halve(g, w);
                }
            }
            std::vector<uint8_t> file(gHeader);
            for (auto it = mips.rbegin(); it != mips.rend(); ++it) {
                file.insert(file.end(), it->begin(), it->end());
            }
            file.insert(file.end(), gTail.begin(), gTail.end());
            return file;
        }

        // The type's path string pointer of that part: nullptr when the item has no texture data.
        const char **PathSlot(uintptr_t type, PaintPart part) {
            __try {
                const uintptr_t data = type ? *reinterpret_cast<const uintptr_t *>(type + kTypeCustomization) : 0;
                const uintptr_t td   = data ? *reinterpret_cast<const uintptr_t *>(data + kTextureData) : 0;
                if (!td) {
                    return nullptr;
                }
                const char **slot = reinterpret_cast<const char **>(td + static_cast<uint32_t>(part) * 0x10);
                volatile const char *probe = *slot;
                (void)probe;
                return slot;
            }
            __except (AVATARMP_EXCEPT) {
                return nullptr;
            }
        }

        bool WritePath(const char **slot, const char *path) {
            __try {
                *slot = path;
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        std::string Hex(const uint8_t *guid, size_t n) {
            std::string s;
            char b[3];
            for (size_t i = 0; i < n; ++i) {
                std::snprintf(b, sizeof(b), "%02x", guid[i]);
                s += b;
            }
            return s;
        }

        // The game's own path of an item's texture, kept for the process (an environment variable holding the
        // game's string pointer): a reload of this module loses gChanged while the item may still hold a path
        // of ours, and that path, taken as the original, came back as a missing texture (2026-12-08).
        bool IsOurs(const char *path) {
            __try {
                return path && std::strncmp(path, "amp/", 4) == 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }
        const char *GameOriginal(const uint8_t *guid, PaintPart part, const char *now) {
            char name[64];
            std::snprintf(name, sizeof(name), "AVATARMP_PAINT_%s_%u", Hex(guid, 16).c_str(), static_cast<uint32_t>(part));
            char value[32] {};
            if (GetEnvironmentVariableA(name, value, sizeof(value))) {
                return reinterpret_cast<const char *>(std::strtoull(value, nullptr, 16));
            }
            if (!IsOurs(now)) {
                std::snprintf(value, sizeof(value), "%llx", static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(now)));
                SetEnvironmentVariableA(name, value);
                return now;
            }
            // Lost (changed by a module from before this record): no paint, the game's empty mask.
            static const char *none = [] {
                static const char kNone[] = "snowdrop/baked/sd_gn_default_black_d.dds";
                char *copy = static_cast<char *>(HeapAlloc(GetProcessHeap(), 0, sizeof(kNone)));
                if (copy) {
                    std::memcpy(copy, kNone, sizeof(kNone));
                }
                return copy;
            }();
            Core::Trace("warpaint: %s part %u: the game's path lost, no paint instead", Hex(guid, 16).c_str(), static_cast<uint32_t>(part));
            return none;
        }

    } // namespace

    bool SetItemPaint(const uint8_t *guid, PaintPart part, const std::vector<uint8_t> &rg, int side, std::string *error, bool live) {
        std::string ignored;
        error                 = error ? error : &ignored;
        const uintptr_t type  = FindClientItemType(guid);
        const char **slot     = PathSlot(type, part);
        if (!slot) {
            *error = "not a paint item (no texture data)";
            return false;
        }
        const auto key = std::make_pair(std::string(reinterpret_cast<const char *>(guid), 16), static_cast<uint32_t>(part));
        std::lock_guard lock(gMutex);
        auto found = gChanged.find(key);

        if (rg.empty()) {
            if (found == gChanged.end()) {
                // Ours from a module before this one: the game's back.
                if (!IsOurs(*slot)) {
                    return true;
                }
                WritePath(slot, GameOriginal(guid, part, *slot));
            }
            else {
                WritePath(slot, found->second.original);
                gChanged.erase(found);
            }
        }
        else {
            if (side < 4 || side > kSide || (side & (side - 1)) || rg.size() != static_cast<size_t>(side) * side * 2) {
                *error = "canvas: side² × 2 bytes, side a power of two 4..1024";
                return false;
            }
            CreateDirectoryA((Core::gProjectPath + "\\paint").c_str(), nullptr);
            if (!LoadTemplate(error)) {
                return false;
            }
            Changed &changed = gChanged[key];
            // Painting: the texture already on the item rewritten where the GPU holds it, encoded off this thread.
            if (live && !changed.name.empty()) {
                if (ID3D12Resource *resource = LoadedTextureResource(changed.name, kSide, 16)) {
                    QueueLive(resource, rg, side);
                    return true;
                }
                static uint32_t failed = 0;
                if (failed++ % 20 == 0) {
                    Core::Trace("warpaint: %s not loaded on the GPU, a new path instead", changed.name.c_str());
                }
            }
            const std::vector<uint8_t> stf = Encode(rg, side);
            if (!changed.original) {
                changed.original = GameOriginal(guid, part, *slot);
            }
            // A new name every time: the game keeps textures by path.
            // Names unique to this load of the module too (the game keeps the old ones cached and their files open).
            static const std::string run = [] {
                char text[16];
                std::snprintf(text, sizeof(text), "%08lx", static_cast<unsigned long>(GetTickCount()));
                WIN32_FIND_DATAA found;
                const std::string folder = Core::gProjectPath + "\\paint\\";
                HANDLE search = FindFirstFileA((folder + "*_*_*.stf").c_str(), &found);
                if (search != INVALID_HANDLE_VALUE) {
                    do {
                        DeleteFileA((folder + found.cFileName).c_str()); // the ones the game still holds stay
                    } while (FindNextFileA(search, &found));
                    FindClose(search);
                }
                return std::string(text);
            }();
            const std::string stem = Hex(guid, 16) + "_" + std::to_string(static_cast<uint32_t>(part)) + "_" + run + "_" + std::to_string(++gNameCount);
            const std::string name = "amp/paint/" + stem + ".dds";
            const std::string file = Core::gProjectPath + "\\paint\\" + stem + ".stf";
            FILE *out              = std::fopen(file.c_str(), "wb");
            if (!out || std::fwrite(stf.data(), 1, stf.size(), out) != stf.size()) {
                if (out) {
                    std::fclose(out);
                }
                *error = "mask not written (" + std::to_string(errno) + ", " + std::to_string(GetLastError()) + ")";
                return false;
            }
            std::fclose(out);
            // The game may hold the string: ours live for good (a few bytes per change), on the process heap so
            // that a reload of this module does not free them.
            char *path = static_cast<char *>(HeapAlloc(GetProcessHeap(), 0, name.size() + 1));
            if (!path) {
                *error = "out of memory";
                return false;
            }
            std::memcpy(path, name.c_str(), name.size() + 1);
            SetAssetOverride(name, file);
            if (!WritePath(slot, path)) {
                *error = "path not written";
                return false;
            }
            if (!changed.file.empty()) {
                std::remove(changed.file.c_str()); // fails while the game holds it open: the folder is emptied at start
            }
            changed.file = file;
            changed.name = name;
        }
        std::array<uint8_t, 16> g;
        std::memcpy(g.data(), guid, 16);
        gReequip.push_back(g);
        Core::Trace("warpaint: %s part %u %s", Hex(guid, 16).c_str(), static_cast<uint32_t>(part), rg.empty() ? "restored" : "set");
        return true;
    }

    void RestoreAllPaint() {
        std::lock_guard lock(gMutex);
        for (auto &[key, changed] : gChanged) {
            if (const char **slot = PathSlot(FindClientItemType(reinterpret_cast<const uint8_t *>(key.first.data())), static_cast<PaintPart>(key.second))) {
                WritePath(slot, changed.original);
            }
        }
        gChanged.clear();
    }

    void WarpaintServerTick(uintptr_t localAgent) {
        std::vector<std::array<uint8_t, 16>> guids;
        {
            std::lock_guard lock(gMutex);
            guids.swap(gReequip);
        }
        if (guids.empty()) {
            return;
        }
        std::vector<uintptr_t> agents {localAgent};
        for (const auto &character : LastNativeCharacters()) {
            agents.push_back(character.agent);
        }
        std::sort(guids.begin(), guids.end());
        guids.erase(std::unique(guids.begin(), guids.end()), guids.end());
        for (const auto &g : guids) {
            const int n = ReequipWearers(agents, g.data());
            Core::Trace("warpaint: %d wearer(s) of %s again", n, Hex(g.data(), 16).c_str());
        }
    }
} // namespace AvatarMP::Game
