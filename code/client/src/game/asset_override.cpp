#include <utils/safe_win32.h>

#include <unknwn.h>

#include "asset_override.h"

#include "patterns.h"
#include "texture_gpu.h"

#include "core/crash.h"
#include "core/project_path.h"
#include "core/trace.h"

#include <MinHook.h>

#include <atomic>
#include <intrin.h>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace AvatarMP::Game {
    namespace {
        uintptr_t gBase = 0;

        constexpr uintptr_t kLoadFileRva = 0x32E7430;
        constexpr uintptr_t kStreamRva   = 0x027A820;
        constexpr unsigned kFromDisk     = 1u << 10;
        constexpr uintptr_t kNoMeshStreamingRva = 0x96A5389;

        using LoadFile_t = bool(__fastcall *)(uintptr_t, const char *, unsigned);
        using Stream_t   = int64_t(__fastcall *)(uintptr_t, const char *, uint8_t);
        LoadFile_t LoadFile_original = nullptr;
        Stream_t Stream_original     = nullptr;
        volatile uint8_t *gNoMeshStreaming = nullptr;

        // DirectStorage (the game's dstorage.dll): the texture streamer's big mips come from the archives through
        // IDStorageQueue::EnqueueRequest (vtable 3), by file and offset.
        struct DsRequest {
            uint64_t options;      // 0x00 CompressionFormat:8, then (+0x08) SourceType:1, DestinationType:7
            uint64_t options2;     // 0x08
            void *file;            // 0x10 IDStorageFile* (source FILE)
            uint64_t offset;       // 0x18
            uint32_t size;         // 0x20
            uint32_t _pad0;        // 0x24
            uint8_t destination[0x28]; // 0x28 - 0x50 (memory: buffer, size)
            uint32_t uncompressed; // 0x50
            uint32_t _pad1;        // 0x54
            uint64_t tag;          // 0x58
            const char *name;      // 0x60
        };
        using Enqueue_t = void(__stdcall *)(void *, const DsRequest *);
        Enqueue_t Enqueue_original = nullptr;
        std::atomic<int> gDsLog {0};

        void __stdcall EnqueueHook(void *queue, const DsRequest *request) {
            if (gDsLog.load(std::memory_order_relaxed) > 0 && gDsLog.fetch_sub(1) > 0) {
                char where[96] {};
                Core::DescribeAddress(_ReturnAddress(), where, sizeof(where));
                const uint64_t o = request->options2;
                Core::Trace("assets: ds request from %s: file %p +%llu, %u bytes (%u), compression %u, source %u, destination %u, to %p, tag %llx",
                    where, request->file, static_cast<unsigned long long>(request->offset), request->size, request->uncompressed, static_cast<unsigned>(request->options & 0xFF),
                    static_cast<unsigned>(o & 1), static_cast<unsigned>((o >> 1) & 0x7F), *reinterpret_cast<void *const *>(request->destination), static_cast<unsigned long long>(request->tag));
            }
            Enqueue_original(queue, request);
        }

        // DStorageQueue's vtable in the game's dstoragecore.dll, read off its RTTI (.?AVDStorageQueue@DirectStorage@@,
        // object offset 0): EnqueueRequest is entry 3. Creating a queue of our own to read it crashes (no device).
        constexpr uintptr_t kDsQueueVtableRva = 0x62D38, kDsEnqueueRva = 0x3D460;

        bool HookDirectStorage() {
            const auto core = reinterpret_cast<uintptr_t>(GetModuleHandleW(L"dstoragecore.dll"));
            if (!core) {
                Core::Trace("assets: no dstoragecore.dll");
                return false;
            }
            void *enqueue = reinterpret_cast<void **>(core + kDsQueueVtableRva)[3];
            if (reinterpret_cast<uintptr_t>(enqueue) != core + kDsEnqueueRva) {
                Core::Trace("assets: DirectStorage queue vtable not as expected (%p), not hooked", enqueue);
                return false;
            }
            const bool ok = MH_CreateHook(enqueue, reinterpret_cast<void *>(&EnqueueHook), reinterpret_cast<void **>(&Enqueue_original)) == MH_OK && MH_EnableHook(enqueue) == MH_OK;
            Core::Trace("assets: IDStorageQueue::EnqueueRequest %p %s", enqueue, ok ? "hooked" : "NOT hooked");
            return ok;
        }

        std::mutex gMutex;
        // The texture cache (0x143076EA0(out, path, flags, b), map 0x148E0CA38): flags bit 3 skips it and loads anew.
        // A served texture marked here is loaded anew on its next request (assets tint / reload).
        constexpr uintptr_t kTextureGetRva = 0x3076EA0;
        constexpr unsigned kNoCache = 1u << 3;
        using TextureGet_t = int64_t *(__fastcall *)(int64_t *, const char *, uint64_t, uint8_t);
        TextureGet_t TextureGet_original = nullptr;
        std::unordered_set<std::string> gReload; // override keys
        std::unordered_set<std::string> gServed; // our files (normalized): read from disk however they are asked for
        std::unordered_map<std::string, std::string> gOverrides; // normalized game path -> our file
        std::atomic_bool gHasOverrides {false};
        std::atomic_bool gLogging {false};
        std::unordered_set<std::string> gLogged;
        FILE *gLog = nullptr;
        std::string gDumpMatch; // normalized substring: the next loads of such paths written out
        // Streams being dumped: everything the game reads from them (0x1432EF750) goes to their file.
        std::unordered_map<uintptr_t, FILE *> gDumping;
        std::atomic<int> gDumpingCount {0}; // the read hook's only cost otherwise
        constexpr uintptr_t kReadRva = 0x32EF750;
        // Read(request, path, offset, size, to, ..., flags): the texture loader's mip reads, by path (0x14307C660).
        constexpr uintptr_t kAsyncReadRva = 0x32E0C00;
        using AsyncRead_t = void *(__fastcall *)(void *, const char *, uint32_t, uint32_t, void *, uint32_t, uint32_t);
        AsyncRead_t AsyncRead_original = nullptr;
        // Every read by path picks its reader in the IO manager (vf+0x20, 0x1432C44C0: archive unless flags bit 10), then
        // the reader opens the path (disk reader vf+0x18, 0x1432B5B70). The texture streamer's big mips come this way
        // (0x1430632b0, 0x14307BC8A...), past LoadFile: our paths get the disk reader, and it opens our file.
        constexpr uintptr_t kPickReaderRva = 0x32C44C0, kDiskOpenRva = 0x32B5B70;
        using PickReader_t = void *(__fastcall *)(void *, const char *, uint32_t);
        PickReader_t PickReader_original = nullptr;
        using DiskOpen_t = uint64_t(__fastcall *)(void *, const char *, uint32_t, uint32_t, void *, uint32_t, uint64_t, uint64_t);
        DiskOpen_t DiskOpen_original = nullptr;
        constexpr uintptr_t kStreamCtorRva = 0x3292510, kStreamDtorRva = 0x3297A00;
        using Read_t = bool(__fastcall *)(uintptr_t, void *, uint32_t);
        Read_t Read_original = nullptr;

        // What LoadFile left in its stream (0x1432E7430, read from a file on disk): size +0x08, data +0x48.
        struct Loaded {
            uint32_t flags = 0;
            uint64_t size  = 0;
            uintptr_t data = 0;
            uint64_t first = 0;
        };
        bool ReadStream(uintptr_t stream, Loaded &out) {
            __try {
                out.flags = *reinterpret_cast<const uint32_t *>(stream);
                out.size  = *reinterpret_cast<const uint64_t *>(stream + 0x08);
                out.data  = *reinterpret_cast<const uintptr_t *>(stream + 0x48);
                out.first = out.data ? *reinterpret_cast<const uint64_t *>(out.data) : 0;
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }
        bool CopyOut(const void *data, size_t size, FILE *out) {
            __try {
                return std::fwrite(data, 1, size, out) == size;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        void DumpLoaded(uintptr_t stream, const char *path) {
            Loaded loaded;
            if (!ReadStream(stream, loaded)) {
                Core::Trace("assets: dump %s: unreadable stream", path);
                return;
            }
            Core::Trace("assets: dump %s: flags %08x, size %llu, data %p, first %016llx", path, loaded.flags, static_cast<unsigned long long>(loaded.size), reinterpret_cast<void *>(loaded.data),
                static_cast<unsigned long long>(loaded.first));
            if (!loaded.data || !loaded.size || loaded.size > (256ull << 20)) {
                return;
            }
            std::string name = path;
            for (char &c : name) {
                if (c == '/' || c == '\\' || c == ':') {
                    c = '_';
                }
            }
            CreateDirectoryA((Core::gProjectPath + "\\asset_dump").c_str(), nullptr);
            if (FILE *out = std::fopen((Core::gProjectPath + "\\asset_dump\\" + name).c_str(), "wb")) {
                CopyOut(reinterpret_cast<const void *>(loaded.data), static_cast<size_t>(loaded.size), out);
                std::fclose(out);
            }
        }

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
            if (kind && gLogging.load() && gLogged.size() < 200000 && gLogged.insert(key).second) {
                if (!gLog) {
                    gLog = std::fopen((Core::gProjectPath + "\\asset_paths.log").c_str(), "a");
                }
                if (gLog) {
                    std::fprintf(gLog, "%s %s\n", kind, path);
                    std::fflush(gLog);
                }
            }
            auto it = gOverrides.find(key);
            if (it == gOverrides.end()) {
                // A file name alone (no '/') matches it in any folder: textures sit in folders one cannot
                // guess (g_rst_upperbody_04c's under g_rst_upperbody_04a/).
                const size_t slash = key.rfind('/');
                it = gOverrides.find(slash == std::string::npos ? key : key.substr(slash + 1));
            }
            return it == gOverrides.end() ? std::string() : it->second;
        }

        bool WantsDump(const char *path) {
            std::lock_guard lock(gMutex);
            return !gDumpMatch.empty() && path && Normalize(path).find(gDumpMatch) != std::string::npos;
        }

        bool __fastcall LoadFileHook(uintptr_t stream, const char *path, unsigned flags) {
            const std::string ours = Lookup(path, "file");
            if (!ours.empty()) {
                Core::Trace("assets: %s served from %s", path, ours.c_str());
                return LoadFile_original(stream, ours.c_str(), flags | kFromDisk);
            }
            if (path && !(flags & kFromDisk) && gHasOverrides.load(std::memory_order_relaxed)) {
                // Our own file opened again by its path (a mesh's streamed LODs: flags 0x801): from disk too.
                const std::string key = Normalize(path);
                std::unique_lock lock(gMutex);
                if (gServed.count(key)) {
                    lock.unlock();
                    return LoadFile_original(stream, path, flags | kFromDisk);
                }
            }
            const bool loaded = LoadFile_original(stream, path, flags);
            if (loaded && WantsDump(path)) {
                DumpLoaded(stream, path);
                // What the game reads from it next is the file as it sees it.
                std::string name = path;
                for (char &c : name) {
                    if (c == '/' || c == '\\' || c == ':') {
                        c = '_';
                    }
                }
                CreateDirectoryA((Core::gProjectPath + "\\asset_dump").c_str(), nullptr);
                if (FILE *out = std::fopen((Core::gProjectPath + "\\asset_dump\\" + name + ".read").c_str(), "wb")) {
                    std::lock_guard lock(gMutex);
                    gDumping[stream] = out;
                    gDumpingCount = static_cast<int>(gDumping.size());
                }
            }
            return loaded;
        }

        void *__fastcall AsyncReadHook(void *request, const char *path, uint32_t offset, uint32_t size, void *to, uint32_t a6, uint32_t a7) {
            const std::string ours = Lookup(path, "read");
            if (!ours.empty()) {
                Core::Trace("assets: %s read (+%u, %u bytes) from %s", path, offset, size, ours.c_str());
                return AsyncRead_original(request, ours.c_str(), offset, size, to, a6, a7 | kFromDisk);
            }
            return AsyncRead_original(request, path, offset, size, to, a6, a7);
        }

        int64_t *__fastcall TextureGetHook(int64_t *out, const char *path, uint64_t flags, uint8_t b) {
            if (gHasOverrides.load(std::memory_order_relaxed) && path) {
                std::string key = Normalize(path);
                std::unique_lock lock(gMutex);
                if (!gReload.empty()) {
                    auto it = gReload.find(key);
                    if (it == gReload.end()) {
                        const size_t slash = key.rfind('/');
                        it = gReload.find(slash == std::string::npos ? key : key.substr(slash + 1));
                    }
                    if (it != gReload.end()) {
                        gReload.erase(it);
                        lock.unlock();
                        Core::Trace("assets: %s loaded anew (not from the texture cache)", path);
                        return TextureGet_original(out, path, flags | kNoCache, b);
                    }
                }
            }
            return TextureGet_original(out, path, flags, b);
        }

        void *__fastcall PickReaderHook(void *manager, const char *path, uint32_t flags) {
            if (gHasOverrides && !(flags & kFromDisk) && path) {
                bool ours = !Lookup(path, nullptr).empty();
                if (!ours) {
                    const std::string key = Normalize(path);
                    std::lock_guard lock(gMutex);
                    ours = gServed.count(key) != 0;
                }
                if (ours) {
                    flags |= kFromDisk;
                }
            }
            return PickReader_original(manager, path, flags);
        }

        uint64_t __fastcall DiskOpenHook(void *reader, const char *path, uint32_t offset, uint32_t size, void *to, uint32_t a6, uint64_t a7, uint64_t a8) {
            const std::string ours = Lookup(path, "big");
            if (!ours.empty()) {
                Core::Trace("assets: %s opened (+%u, %u bytes) from %s", path, offset, size, ours.c_str());
                return DiskOpen_original(reader, ours.c_str(), offset, size, to, a6, a7, a8);
            }
            return DiskOpen_original(reader, path, offset, size, to, a6, a7, a8);
        }

        bool __fastcall ReadHook(uintptr_t stream, void *to, uint32_t size) {
            const bool ok = Read_original(stream, to, size);
            if (ok && size && gDumpingCount.load(std::memory_order_relaxed) > 0) {
                std::lock_guard lock(gMutex);
                if (const auto it = gDumping.find(stream); it != gDumping.end()) {
                    CopyOut(to, size, it->second);
                    std::fflush(it->second);
                    char where[96] {};
                    Core::DescribeAddress(_ReturnAddress(), where, sizeof(where));
                    Core::Trace("assets: read %u bytes of a dumped stream %p, from %s", size, reinterpret_cast<void *>(stream), where);
                }
            }
            return ok;
        }

        int64_t __fastcall StreamHook(uintptr_t a1, const char *path, uint8_t flag) {
            if (gLogging.load()) {
                // Who asks for which mesh (custom props: docs/re/custom_props.md).
                char where[96] {};
                Core::DescribeAddress(_ReturnAddress(), where, sizeof(where));
                Core::Trace("assets: stream %s (flag %u) from %s", path ? path : "(null)", flag, where);
            }
            const std::string ours = Lookup(path, "stream");
            if (!ours.empty() && gNoMeshStreaming) {
                // The game's path kept: the reads it makes (LoadFile, the IO manager's readers) are served by the hooks
                // below; our path itself went to the archives and failed.
                Core::Trace("assets: %s streamed (from %s)", path, ours.c_str());
                *gNoMeshStreaming = 1;
                const int64_t result = Stream_original(a1, path, flag);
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
        // Its anchor ("mov byte [flag], 1; cmp [..], sil") sits in a section our pattern scan does not cover in
        // this build: the byte's own address then, read off the dump (0x14B11064E -> 0x1496A5389).
        gNoMeshStreaming = flag ? reinterpret_cast<volatile uint8_t *>(flag + 7 + *reinterpret_cast<const int32_t *>(flag + 2))
                                : reinterpret_cast<volatile uint8_t *>(gBase + kNoMeshStreamingRva);
        const bool loadOk = load == gBase + kLoadFileRva
                            && MH_CreateHook(reinterpret_cast<void *>(load), reinterpret_cast<void *>(&LoadFileHook), reinterpret_cast<void **>(&LoadFile_original)) == MH_OK;
        const uintptr_t read = FindPattern("48 89 5C 24 18 55 57 41 57 48 83 EC 20 48 8B D9 45 8B F8 8B 09 48 8B EA 85 C9");
        if (read == gBase + kReadRva && MH_CreateHook(reinterpret_cast<void *>(read), reinterpret_cast<void *>(&ReadHook), reinterpret_cast<void **>(&Read_original)) == MH_OK) {
            MH_EnableHook(reinterpret_cast<void *>(read));
        }
        else {
            Core::Trace("assets: stream read %p NOT hooked (no dumps of what is read)", reinterpret_cast<void *>(read));
        }
        const uintptr_t async = FindPattern("48 89 5C 24 08 48 89 74 24 10 48 89 7C 24 18 4C 89 74 24 20 41 57 48 83 EC 30 4C 8B F9 41 8B F8");
        if (async == gBase + kAsyncReadRva && MH_CreateHook(reinterpret_cast<void *>(async), reinterpret_cast<void *>(&AsyncReadHook), reinterpret_cast<void **>(&AsyncRead_original)) == MH_OK) {
            MH_EnableHook(reinterpret_cast<void *>(async));
        }
        else {
            Core::Trace("assets: path read %p NOT hooked (textures' mips stay the game's)", reinterpret_cast<void *>(async));
        }
        const uintptr_t pick = FindPattern("48 83 EC 28 41 0F BA E0 0A 72 5D E8 ?? ?? ?? ?? 84 C0 74 54");
        const uintptr_t open = FindPattern("40 55 56 57 41 54 41 56 48 83 EC 40 45 8B F0 48 8B F1 48 8B 0D ?? ?? ?? ?? 4C 8D 44 24 38");
        if (pick == gBase + kPickReaderRva && open == gBase + kDiskOpenRva
            && MH_CreateHook(reinterpret_cast<void *>(pick), reinterpret_cast<void *>(&PickReaderHook), reinterpret_cast<void **>(&PickReader_original)) == MH_OK
            && MH_CreateHook(reinterpret_cast<void *>(open), reinterpret_cast<void *>(&DiskOpenHook), reinterpret_cast<void **>(&DiskOpen_original)) == MH_OK) {
            MH_EnableHook(reinterpret_cast<void *>(pick));
            MH_EnableHook(reinterpret_cast<void *>(open));
        }
        else {
            Core::Trace("assets: reader pick %p / disk open %p NOT hooked (textures' big mips stay the game's)", reinterpret_cast<void *>(pick), reinterpret_cast<void *>(open));
        }
        HookDirectStorage();
        const uintptr_t texture = FindPattern("44 88 4C 24 20 55 56 41 54 41 55 41 56 48 8D 6C 24 80 48 81 EC 80 01 00 00");
        if (texture == gBase + kTextureGetRva
            && MH_CreateHook(reinterpret_cast<void *>(texture), reinterpret_cast<void *>(&TextureGetHook), reinterpret_cast<void **>(&TextureGet_original)) == MH_OK) {
            MH_EnableHook(reinterpret_cast<void *>(texture));
        }
        else {
            Core::Trace("assets: texture cache get %p NOT hooked (served textures not reloaded)", reinterpret_cast<void *>(texture));
        }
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
            gServed.insert(Normalize(file.c_str()));
        }
        gHasOverrides = !gOverrides.empty();
    }

    std::vector<std::pair<std::string, std::string>> AssetOverrides() {
        std::lock_guard lock(gMutex);
        return {gOverrides.begin(), gOverrides.end()};
    }

    namespace {
        // A whole file of the game's, read as its texture loader does (0x14307C660): a stream made by its
        // constructor, LoadFile, its size (+0x08), Read of all of it, its destructor.
        bool ReadWhole(const char *path, std::vector<uint8_t> &out) {
            alignas(16) uint8_t stream[0x100] {};
            __try {
                reinterpret_cast<void(__fastcall *)(void *)>(gBase + kStreamCtorRva)(stream);
                bool ok = LoadFile_original(reinterpret_cast<uintptr_t>(stream), path, 0x11);
                const uint64_t size = ok ? *reinterpret_cast<const uint64_t *>(stream + 0x08) : 0;
                bool read = false;
                if (ok && size && size < (256ull << 20)) {
                    out.resize(static_cast<size_t>(size));
                    read = Read_original(reinterpret_cast<uintptr_t>(stream), out.data(), static_cast<uint32_t>(size));
                }
                Core::Trace("assets: save %s: opened %d, size %llu, read %d", path, ok, static_cast<unsigned long long>(size), read);
                ok = ok && read;
                reinterpret_cast<void(__fastcall *)(void *)>(gBase + kStreamDtorRva)(stream);
                return ok;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }
    } // namespace

    bool SaveGameFile(const std::string &gamePath, const std::string &file, size_t *size) {
        if (!LoadFile_original || !Read_original) {
            return false;
        }
        std::vector<uint8_t> data;
        if (!ReadWhole(gamePath.c_str(), data)) {
            return false;
        }
        // A bare name goes to AvatarMP/asset_dump.
        const std::string where = file.find_first_of("/\\:") == std::string::npos ? Core::gProjectPath + "\\asset_dump\\" + file : file;
        CreateDirectoryA((Core::gProjectPath + "\\asset_dump").c_str(), nullptr);
        FILE *out = std::fopen(where.c_str(), "wb");
        if (!out) {
            Core::Trace("assets: save: %s not written (errno %d, last error %lu)", where.c_str(), errno, GetLastError());
            return false;
        }
        std::fwrite(data.data(), 1, data.size(), out);
        std::fclose(out);
        if (size) {
            *size = data.size();
        }
        return true;
    }

    void SetAssetDump(const std::string &match) {
        std::lock_guard lock(gMutex);
        gDumpMatch = Normalize(match.c_str());
    }

    void ReloadAssetOverride(const std::string &gamePath) {
        std::lock_guard lock(gMutex);
        gReload.insert(Normalize(gamePath.c_str()));
    }

    namespace {
        uint16_t TintColor(uint16_t c, const float rgb[3]) {
            const float r = ((c >> 11) & 31) / 31.0f, g = ((c >> 5) & 63) / 63.0f, b = (c & 31) / 31.0f;
            const float lum = 0.299f * r + 0.587f * g + 0.114f * b;
            auto ch = [&](float k, int max) {
                const float v = lum * k * 2.2f;
                return static_cast<uint16_t>(std::lround((v > 1.0f ? 1.0f : v) * max));
            };
            return static_cast<uint16_t>((ch(rgb[0], 31) << 11) | (ch(rgb[1], 63) << 5) | ch(rgb[2], 31));
        }

        // BC1 blocks (8 bytes: two RGB565 ends, 2-bit indices) between the 0x4C header and the 19-byte tail; the
        // marker after the small mips (0x4C + 2744) kept; each block keeps its mode (4 colours when c0 > c1).
        void TintStf(std::vector<uint8_t> &data, const float rgb[3]) {
            const size_t end = data.size() - 19;
            for (size_t o = 0x4C; o + 8 <= end; o += 8) {
                if (o == 0x4C + 2744) {
                    continue;
                }
                uint16_t c0, c1;
                uint32_t idx;
                std::memcpy(&c0, &data[o], 2);
                std::memcpy(&c1, &data[o + 2], 2);
                std::memcpy(&idx, &data[o + 4], 4);
                const bool four = c0 > c1;
                uint16_t t0 = TintColor(c0, rgb), t1 = TintColor(c1, rgb);
                if ((four && t0 < t1) || (!four && t0 > t1)) {
                    std::swap(t0, t1);
                    if (four) {
                        idx ^= 0x55555555u;
                    }
                    else {
                        uint32_t out = 0;
                        for (int i = 0; i < 16; ++i) {
                            uint32_t v = (idx >> (2 * i)) & 3;
                            out |= (v < 2 ? v ^ 1 : v) << (2 * i);
                        }
                        idx = out;
                    }
                }
                std::memcpy(&data[o], &t0, 2);
                std::memcpy(&data[o + 2], &t1, 2);
                std::memcpy(&data[o + 4], &idx, 4);
            }
        }

        bool ReadWhole(const std::string &file, std::vector<uint8_t> &out) {
            FILE *in = std::fopen(file.c_str(), "rb");
            if (!in) {
                return false;
            }
            std::fseek(in, 0, SEEK_END);
            out.resize(static_cast<size_t>(std::ftell(in)));
            std::fseek(in, 0, SEEK_SET);
            const bool ok = std::fread(out.data(), 1, out.size(), in) == out.size();
            std::fclose(in);
            return ok;
        }
    } // namespace

    namespace {
        // Formats (the STF header's low 10 bits, docs/re/asset_streaming.md 2b): BC1 (colour, masks), BC7 (normals).
        constexpr uint32_t kStfBc1 = 284, kStfBc1Mask = 285, kStfBc5 = 327, kStfBc7 = 331;

        // A half float of a value in 0..1 (0 and normal numbers only).
        uint16_t FloatToHalf(float v) {
            if (v <= 0.0f) {
                return 0;
            }
            uint32_t f = 0;
            std::memcpy(&f, &v, 4);
            const int exponent = static_cast<int>((f >> 23) & 0xFF) - 127 + 15;
            if (exponent <= 0) {
                return 0;
            }
            return static_cast<uint16_t>(exponent << 10 | ((f >> 13) & 0x3FF));
        }

        uint32_t StfFormat(const std::vector<uint8_t> &data) {
            uint64_t bits = 0;
            std::memcpy(&bits, &data[4], 8);
            return static_cast<uint32_t>(bits & 0x3FF);
        }

        // Every block one colour. BC1: both ends the colour (3-colour mode, index 0 = the first end), the marker
        // after the small mips kept, the tail's mean colour set. BC7: mode 6, 7-bit ends and a p-bit of 1 each
        // (so odd 8-bit values), indices 0.
        bool FillStf(std::vector<uint8_t> &data, const uint8_t rgba[4]) {
            const size_t end = data.size() - 19;
            const uint32_t format = StfFormat(data);
            if (format == kStfBc1 || format == kStfBc1Mask) {
                const uint16_t c = static_cast<uint16_t>(((rgba[0] * 31 + 127) / 255) << 11 | ((rgba[1] * 63 + 127) / 255) << 5 | ((rgba[2] * 31 + 127) / 255));
                for (size_t o = 0x4C; o + 8 <= end; o += 8) {
                    if (o == 0x4C + 2744) {
                        continue;
                    }
                    std::memcpy(&data[o], &c, 2);
                    std::memcpy(&data[o + 2], &c, 2);
                    std::memset(&data[o + 4], 0, 4);
                }
                // The 19-byte tail holds the mean colour (3 halves at +11).
                for (int k = 0; k < 3; ++k) {
                    const uint16_t half = FloatToHalf(rgba[k] / 255.0f);
                    std::memcpy(&data[end + 11 + 2 * k], &half, 2);
                }
                return true;
            }
            if (format == kStfBc7) {
                uint8_t block[16] {};
                auto put = [&](int pos, uint32_t value, int count) {
                    for (int i = 0; i < count; ++i, ++pos) {
                        if (value >> i & 1) {
                            block[pos / 8] |= static_cast<uint8_t>(1u << (pos % 8));
                        }
                    }
                };
                // A normal map's x is read from alpha, y from green (docs/re/asset_streaming.md 2b): the colour's red
                // (x) goes to alpha too, so "128 128 255" is flat.
                const uint8_t channels[4] {rgba[0], rgba[1], rgba[2], rgba[0]};
                put(6, 1, 1); // mode 6
                int pos = 7;
                for (int c = 0; c < 4; ++c) {
                    for (int e = 0; e < 2; ++e, pos += 7) {
                        put(pos, channels[c] >> 1, 7);
                    }
                }
                put(pos, 1, 1);
                put(pos + 1, 1, 1);
                for (size_t o = 0x4C; o + 16 <= end; o += 16) {
                    std::memcpy(&data[o], block, 16);
                }
                return true;
            }
            return false;
        }

        // The game's own file of a texture, kept as asset_dump/orig_<name> from its first full path.
        bool LoadOriginal(const std::string &gamePath, std::string &name, std::vector<uint8_t> &data, std::string *error) {
            const std::string key = Normalize(gamePath.c_str());
            const size_t slash = key.rfind('/');
            name = slash == std::string::npos ? key : key.substr(slash + 1);
            const std::string original = Core::gProjectPath + "\\asset_dump\\orig_" + name;
            if (!ReadWhole(original, data)) {
                if (slash == std::string::npos) {
                    if (error) *error = "no original yet: give the full game path once";
                    return false;
                }
                SetAssetOverride(name, {}); // the game's own file, not ours
                SetAssetOverride(key, {});
                if (!SaveGameFile(gamePath, original, nullptr) || !ReadWhole(original, data)) {
                    if (error) *error = "the game's file not read (path?)";
                    return false;
                }
            }
            if (data.size() < 0x4C + 2752 + 19 || std::memcmp(data.data(), "STF", 3) != 0) {
                if (error) *error = "not an STF texture";
                return false;
            }
            return true;
        }

        // Our version of a texture: written to a file and served from its next load (serve), and written into the
        // loaded one now, found by the full path seen for this name.
        bool Present(const std::string &gamePath, const std::string &name, const std::vector<uint8_t> &data, bool serve, std::string *error) {
            static std::unordered_map<std::string, std::string> fullPaths;
            if (Normalize(gamePath.c_str()).find('/') != std::string::npos) {
                fullPaths[name] = gamePath;
            }
            if (serve) {
                static unsigned generation = 0;
                const std::string file = Core::gProjectPath + "\\asset_dump\\edit" + std::to_string(++generation % 8) + "_" + name;
                FILE *out = std::fopen(file.c_str(), "wb");
                if (!out) {
                    if (error) *error = "cannot write " + file;
                    return false;
                }
                std::fwrite(data.data(), 1, data.size(), out);
                std::fclose(out);
                SetAssetOverride(name, file);
            }
            else {
                SetAssetOverride(name, {});
            }
            const auto full = fullPaths.find(name);
            if (full == fullPaths.end() || !TextureGet_original) {
                ReloadAssetOverride(name);
                return true;
            }
            int64_t object = 0;
            TextureGet_original(&object, full->second.c_str(), 0, 0);
            if (!object) {
                return true; // served on its next load
            }
            uint64_t bits = 0;
            std::memcpy(&bits, &data[4], 8);
            ID3D12Resource *resource = FindTextureResource(static_cast<uintptr_t>(object), static_cast<uint32_t>((bits >> 10) & 0x7FFF), ((bits & 0x3FF) == kStfBc7 || (bits & 0x3FF) == kStfBc5) ? 16u : 8u);
            _InterlockedDecrement(reinterpret_cast<volatile long *>(object + 8)); // our reference from the cache
            if (!resource) {
                if (error) *error = "the texture's GPU resource not found";
                return false;
            }
            const bool uploaded = UploadStf(resource, data, error);
            reinterpret_cast<IUnknown *>(resource)->Release();
            return uploaded;
        }
    } // namespace

    bool TintTexture(const std::string &gamePath, float r, float g, float b, std::string *error) {
        std::string name;
        std::vector<uint8_t> data;
        if (!LoadOriginal(gamePath, name, data, error)) {
            return false;
        }
        if (StfFormat(data) != kStfBc1 && StfFormat(data) != kStfBc1Mask) {
            if (error) *error = "tint: BC1 textures only";
            return false;
        }
        const float rgb[3] {r, g, b};
        TintStf(data, rgb);
        Core::Trace("assets: %s tinted %.2f %.2f %.2f", name.c_str(), r, g, b);
        return Present(gamePath, name, data, true, error);
    }

    bool FillTexture(const std::string &gamePath, const uint8_t rgba[4], std::string *error) {
        std::string name;
        std::vector<uint8_t> data;
        if (!LoadOriginal(gamePath, name, data, error)) {
            return false;
        }
        if (!FillStf(data, rgba)) {
            if (error) *error = "fill: BC1 or BC7 textures only";
            return false;
        }
        return Present(gamePath, name, data, true, error);
    }

    bool RestoreTexture(const std::string &gamePath, std::string *error) {
        std::string name;
        std::vector<uint8_t> data;
        return LoadOriginal(gamePath, name, data, error) && Present(gamePath, name, data, false, error);
    }

    bool ShowTexture(const std::string &gamePath, const std::string &file, std::string *error) {
        std::vector<uint8_t> data;
        if (!ReadWhole(file, data) || data.size() < 0x4C + 19 || std::memcmp(data.data(), "STF", 3) != 0) {
            if (error) *error = "not an STF texture: " + file;
            return false;
        }
        const std::string key = Normalize(gamePath.c_str());
        const size_t slash = key.rfind('/');
        SetAssetOverride(slash == std::string::npos ? key : key.substr(slash + 1), file);
        if (!TextureGet_original || slash == std::string::npos) {
            return true; // served from its next load
        }
        int64_t object = 0;
        TextureGet_original(&object, gamePath.c_str(), 0, 0);
        if (!object) {
            return true;
        }
        uint64_t bits = 0;
        std::memcpy(&bits, &data[4], 8);
        ID3D12Resource *resource = FindTextureResource(static_cast<uintptr_t>(object), static_cast<uint32_t>((bits >> 10) & 0x7FFF), ((bits & 0x3FF) == kStfBc7 || (bits & 0x3FF) == kStfBc5) ? 16u : 8u);
        _InterlockedDecrement(reinterpret_cast<volatile long *>(object + 8));
        if (!resource) {
            if (error) *error = "served; the loaded texture's GPU resource not found";
            return false;
        }
        const bool uploaded = UploadStf(resource, data, error);
        reinterpret_cast<IUnknown *>(resource)->Release();
        return uploaded;
    }

    bool UploadLoadedTexture(const std::string &gamePath, const std::vector<uint8_t> &data, std::string *error) {
        if (data.size() < 0x4C + 19 || std::memcmp(data.data(), "STF", 3) != 0) {
            if (error) *error = "not an STF texture";
            return false;
        }
        if (!TextureGet_original) {
            if (error) *error = "no texture loader";
            return false;
        }
        int64_t object = 0;
        TextureGet_original(&object, gamePath.c_str(), 0, 0);
        if (!object) {
            if (error) *error = "not loaded";
            return false;
        }
        uint64_t bits = 0;
        std::memcpy(&bits, &data[4], 8);
        ID3D12Resource *resource = FindTextureResource(static_cast<uintptr_t>(object), static_cast<uint32_t>((bits >> 10) & 0x7FFF), ((bits & 0x3FF) == kStfBc7 || (bits & 0x3FF) == kStfBc5) ? 16u : 8u);
        _InterlockedDecrement(reinterpret_cast<volatile long *>(object + 8));
        if (!resource) {
            if (error) *error = "the loaded texture's GPU resource not found";
            return false;
        }
        const bool uploaded = UploadStf(resource, data, error);
        reinterpret_cast<IUnknown *>(resource)->Release();
        return uploaded;
    }

    ID3D12Resource *LoadedTextureResource(const std::string &gamePath, uint32_t width, uint32_t blockBytes) {
        if (!TextureGet_original) {
            return nullptr;
        }
        int64_t object = 0;
        TextureGet_original(&object, gamePath.c_str(), 0, 0);
        if (!object) {
            return nullptr;
        }
        ID3D12Resource *resource = FindTextureResource(static_cast<uintptr_t>(object), width, blockBytes);
        _InterlockedDecrement(reinterpret_cast<volatile long *>(object + 8));
        return resource;
    }

    void SetDirectStorageLog(int requests) {
        gDsLog = requests;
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
