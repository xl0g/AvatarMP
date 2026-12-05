#include <utils/safe_win32.h>

#include <unknwn.h>

#include "asset_override.h"

#include "patterns.h"

#include "core/crash.h"
#include "core/project_path.h"
#include "core/trace.h"

#include <MinHook.h>

#include <atomic>
#include <intrin.h>
#include <cerrno>
#include <cstdio>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace AvatarMP::Game {
    namespace {
        uintptr_t gBase = 0;

        constexpr uintptr_t kLoadFileRva = 0x32E7410;
        constexpr uintptr_t kStreamRva   = 0x027A800;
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
        std::unordered_map<std::string, std::string> gOverrides; // normalized game path -> our file
        std::atomic_bool gHasOverrides {false};
        std::atomic_bool gLogging {false};
        std::unordered_set<std::string> gLogged;
        FILE *gLog = nullptr;
        std::string gDumpMatch; // normalized substring: the next loads of such paths written out
        // Streams being dumped: everything the game reads from them (0x1432EF730) goes to their file.
        std::unordered_map<uintptr_t, FILE *> gDumping;
        std::atomic<int> gDumpingCount {0}; // the read hook's only cost otherwise
        constexpr uintptr_t kReadRva = 0x32EF730;
        // Read(request, path, offset, size, to, ..., flags): the texture loader's mip reads, by path (0x14307C640).
        constexpr uintptr_t kAsyncReadRva = 0x32E0BE0;
        using AsyncRead_t = void *(__fastcall *)(void *, const char *, uint32_t, uint32_t, void *, uint32_t, uint32_t);
        AsyncRead_t AsyncRead_original = nullptr;
        // Every read by path picks its reader in the IO manager (vf+0x20, 0x1432C44A0: archive unless flags bit 10), then
        // the reader opens the path (disk reader vf+0x18, 0x1432B5B50). The texture streamer's big mips come this way
        // (0x143063290, 0x14307BC6A...), past LoadFile: our paths get the disk reader, and it opens our file.
        constexpr uintptr_t kPickReaderRva = 0x32C44A0, kDiskOpenRva = 0x32B5B50;
        using PickReader_t = void *(__fastcall *)(void *, const char *, uint32_t);
        PickReader_t PickReader_original = nullptr;
        using DiskOpen_t = uint64_t(__fastcall *)(void *, const char *, uint32_t, uint32_t, void *, uint32_t, uint64_t, uint64_t);
        DiskOpen_t DiskOpen_original = nullptr;
        constexpr uintptr_t kStreamCtorRva = 0x32924F0, kStreamDtorRva = 0x32979E0;
        using Read_t = bool(__fastcall *)(uintptr_t, void *, uint32_t);
        Read_t Read_original = nullptr;

        // What LoadFile left in its stream (0x1432E7410, read from a file on disk): size +0x08, data +0x48.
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

        void *__fastcall PickReaderHook(void *manager, const char *path, uint32_t flags) {
            if (gHasOverrides && !(flags & kFromDisk) && !Lookup(path, nullptr).empty()) {
                flags |= kFromDisk;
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
        // Its anchor ("mov byte [flag], 1; cmp [..], sil") sits in a section our pattern scan does not cover in
        // this build: the byte's own address then, read off the dump (0x14B190518 -> 0x1496A5389).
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

    namespace {
        // A whole file of the game's, read as its texture loader does (0x14307C640): a stream made by its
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
