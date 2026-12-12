#include <utils/safe_win32.h>

#include "session_guard.h"

#include "patterns.h"
#include "session_start.h"

#include "core/crash.h"
#include "core/trace.h"

#include <MinHook.h>

#include <algorithm>
#include <atomic>
#include <mutex>
#include <vector>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

namespace AvatarMP::Game {
    namespace {
        // PersistenceTick(pc): *pc is its state; 4 is running (stores), 0xC idle; the byte at
        // pc+0x10 asks for the final store on quit.
        // The session's save read, substituted with the baseline (docs/re/save_load_deterministic.md section 6):
        // armed by the real persistence component in state 0, done once, its stores blocked from then on.
        std::atomic<uintptr_t> gSessionPc {0}, gSessionBlob {0};
        std::atomic_bool gSubstituted {false};
        std::mutex gSessionKeyMutex;
        std::string gSessionKey; // <key>; its stores go to <key> and <key>_temp
        std::vector<uint8_t> gBaselinePayload; // baseline.save past its 0x28-byte storage header

        uintptr_t ReadPointer(uintptr_t at) {
            __try {
                return *reinterpret_cast<const uintptr_t *>(at);
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return 0;
            }
        }

        bool ReadKey(uintptr_t blob, char *out, size_t max) {
            __try {
                const char *key = *reinterpret_cast<const char *const *>(blob + 0x100);
                if (!key) {
                    return false;
                }
                size_t n = 0;
                for (; n + 1 < max && key[n]; ++n) {
                    out[n] = key[n];
                }
                out[n] = 0;
                return n > 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        bool IsSessionStore(uintptr_t *request) {
            if (!gSubstituted.load(std::memory_order_relaxed)) {
                return false;
            }
            const uintptr_t blob = request ? ReadPointer(reinterpret_cast<uintptr_t>(request)) : 0;
            if (!blob) {
                return false;
            }
            if (blob == gSessionBlob.load()) {
                return true;
            }
            char key[128];
            if (!ReadKey(blob, key, sizeof(key))) {
                return false;
            }
            std::lock_guard lock(gSessionKeyMutex);
            return !gSessionKey.empty() && (gSessionKey == key || gSessionKey + "_temp" == key);
        }

        using PersistenceTick_t                    = uintptr_t(__fastcall *)(uintptr_t);
        PersistenceTick_t PersistenceTick_original = nullptr;
        std::atomic_bool gBlocking {false};
        std::atomic_int gLocalState {-1};

        int ReadState(uintptr_t pc) {
            __try {
                return *reinterpret_cast<const int *>(pc);
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return -1;
            }
        }

        // Every store goes through StorageQueue::Enqueue(storage, &result, &request), which hands
        // the request to the storage worker (UPC_StorageFileWrite) and returns a result object the
        // caller waits on: +0x08 done (non-zero), +0x1C status (1 succeeded). While blocking, no
        // request is queued and the result is done and successful at once, so nothing waits.
        // Not before the world starts: when Ubisoft Connect's save sync does not come, the boot writes
        // its profiles (about 50 stores), and with those skipped one storage kept an operation pending
        // forever, the boot stuck in AutoselectProfiles (18:16, 18:28 and 19:06, 2026-12-08). What the
        // boot writes is undone at the next start (core/baseline_save).
        using Enqueue_t              = uintptr_t *(__fastcall *)(uintptr_t, uintptr_t *, uintptr_t *);
        using MakeResult_t           = uintptr_t *(__fastcall *)(uintptr_t *);
        Enqueue_t Enqueue_original   = nullptr;
        MakeResult_t gMakeResult     = nullptr;

        bool Complete(uintptr_t *result) {
            __try {
                gMakeResult(result);
                const uintptr_t object = *result;
                if (!object) {
                    return false;
                }
                *reinterpret_cast<volatile int *>(object + 0x1C) = 1;
                *reinterpret_cast<volatile int *>(object + 0x08) = 1;
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        void DescribeStore(uintptr_t *request);
        uintptr_t *__fastcall Enqueue(uintptr_t storage, uintptr_t *result, uintptr_t *request) {
            DescribeStore(request);
            if (IsSessionStore(request) && gMakeResult) {
                // The session's save holds the baseline from the substitution on: never written anywhere.
                if (Complete(result)) {
                    static std::atomic<int> traces {0};
                    if (traces.fetch_add(1) < 50) {
                        Core::Trace("save: a store of the session's save was skipped (it holds the baseline)");
                    }
                    return result;
                }
                Core::Trace("save: skipping a session store FAILED: it goes through");
            }
            if (gBlocking.load(std::memory_order_relaxed) && gMakeResult && !WorldStarted()) {
                static std::atomic<int> early {0};
                if (early.fetch_add(1) < 5) {
                    Core::Trace("session: a store before the world started goes through");
                }
            }
            else if (gBlocking.load(std::memory_order_relaxed) && gMakeResult) {
                if (Complete(result)) {
                    static std::atomic<int> traces {0};
                    if (traces.fetch_add(1) < 50) {
                        Core::Trace("session: a store was skipped and reported done");
                    }
                    return result;
                }
                Core::Trace("session: skipping a store FAILED, it goes through");
            }
            return Enqueue_original(storage, result, request);
        }

        // Persistence components of our remote characters: never run (they would load and store the
        // save), shown as loaded (state 4) for whatever waits on every client.
        std::mutex gSilencedMutex;
        std::vector<uintptr_t> gSilenced;

        void ShowLoaded(uintptr_t pc) {
            __try {
                *reinterpret_cast<int *>(pc) = 4;
            }
            __except (AVATARMP_EXCEPT) {
            }
        }

        bool IsSilenced(uintptr_t pc) {
            std::lock_guard lock(gSilencedMutex);
            return std::find(gSilenced.begin(), gSilenced.end(), pc) != gSilenced.end();
        }

        // The persistence states (logged), and none for our characters.
        uintptr_t __fastcall PersistenceTick(uintptr_t pc) {
            if (IsSilenced(pc)) {
                return 0;
            }
            const int before       = ReadState(pc);
            if (before == 0 && !gSubstituted.load() && !gBaselinePayload.empty() && gSessionPc.load() != pc) {
                gSessionPc   = pc;
                gSessionBlob = ReadPointer(pc + 0x78);
                Core::Trace("save: session read armed (persistence %p, blob %p)", reinterpret_cast<void *>(pc), reinterpret_cast<void *>(gSessionBlob.load()));
            }
            const uintptr_t result = PersistenceTick_original(pc);
            const int after        = ReadState(pc);
            gLocalState.store(after, std::memory_order_relaxed);
            if (after != before) {
                static std::atomic<int> traces {0};
                if (traces.fetch_add(1) < 200) {
                    Core::Trace("session: persistence %p state %d -> %d%s", reinterpret_cast<void *>(pc), before, after, gBlocking ? " (stores skipped)" : "");
                }
            }
            return result;
        }
    } // namespace

    namespace {
        // "Is a save in progress" (0x1416B5670, the UI's save indicator; docs/re/boot_flow.md):
        // never while a session blocks saving, so no autosave notice for stores that never happen.
        using SaveInProgress_t                 = bool(__fastcall *)(uintptr_t);
        SaveInProgress_t SaveInProgress_original = nullptr;

        bool __fastcall SaveInProgress(uintptr_t storage) {
            if (gBlocking.load(std::memory_order_relaxed) && WorldStarted()) {
                return false;
            }
            return SaveInProgress_original(storage);
        }
    } // namespace

    namespace {
        // Save read/write probe (docs/re/save_load_deterministic.md, step 1: log only, nothing changed). Every
        // storage read ends in StoredBlob::FromBuffer(blob, stream) 0x1418D7B40: stream {u8* data, u32 size,
        // u32 capacity, _, u32 cursor}, its read request 0x68 before it (name at the request's start). Each read
        // and each store is traced with its name, size and a hash; the baseline's hash (baseline.save past its
        // 0x28-byte prefix) is traced once to compare.
        using FromBuffer_t             = uint8_t(__fastcall *)(uintptr_t, uintptr_t);
        FromBuffer_t FromBuffer_original = nullptr;
        uint64_t gBaselineHash         = 0;
        uint32_t gBaselineSize         = 0;

        uint64_t Fnv(const uint8_t *data, size_t size) {
            uint64_t h = 1469598103934665603ull;
            for (size_t i = 0; i < size; ++i) {
                h = (h ^ data[i]) * 1099511628211ull;
            }
            return h;
        }

        void PrintableName(const uint8_t *raw, char *out, size_t max) {
            size_t n = 0;
            for (; n + 1 < max && raw[n] >= 0x20 && raw[n] < 0x7F; ++n) {
                out[n] = static_cast<char>(raw[n]);
            }
            out[n] = 0;
        }

        bool DescribeRead(uintptr_t stream, char *name, size_t nameMax, uint32_t *size, uint64_t *hash, uint32_t *magic) {
            __try {
                const uint8_t *data = *reinterpret_cast<const uint8_t *const *>(stream);
                *size               = *reinterpret_cast<const uint32_t *>(stream + 8);
                const uint8_t *text = *reinterpret_cast<const uint8_t *const *>(stream - 0x68); // the request's name
                if (text) {
                    PrintableName(text, name, nameMax);
                }
                *hash  = data && *size && *size < (64u << 20) ? Fnv(data, *size) : 0;
                *magic = data && *size >= 8 ? *reinterpret_cast<const uint32_t *>(data + 4) : 0;
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        // The checks of section 6.4: the armed blob, its request, its key (not _temp), a zstd save, room for it.
        bool ReplaceStream(uintptr_t blob, uintptr_t stream, const char *key) {
            __try {
                const uintptr_t request = stream - 0x68;
                if (*reinterpret_cast<const uintptr_t *>(request + 0x50) != blob) {
                    return false;
                }
                const char *name = *reinterpret_cast<const char *const *>(request);
                if (!name || std::strcmp(name, key) != 0) {
                    return false;
                }
                uint8_t *data           = *reinterpret_cast<uint8_t *const *>(stream);
                const uint32_t size     = *reinterpret_cast<const uint32_t *>(stream + 8);
                const uint32_t capacity = *reinterpret_cast<const uint32_t *>(stream + 0xC);
                if (!data || size < 8 || *reinterpret_cast<const uint32_t *>(data + 4) != 0xFD2FB528 || gBaselinePayload.size() > capacity) {
                    return false;
                }
                std::memcpy(data, gBaselinePayload.data(), gBaselinePayload.size());
                *reinterpret_cast<uint32_t *>(stream + 8)    = static_cast<uint32_t>(gBaselinePayload.size());
                *reinterpret_cast<uint32_t *>(stream + 0x14) = 0;
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }
        bool SubstituteSessionRead(uintptr_t blob, uintptr_t stream) {
            if (!blob || blob != gSessionBlob.load() || gSubstituted.load() || gBaselinePayload.empty()) {
                return false;
            }
            char key[128];
            if (!ReadKey(blob, key, sizeof(key))) {
                return false;
            }
            const size_t n = std::strlen(key);
            if (n >= 5 && std::strcmp(key + n - 5, "_temp") == 0) {
                return false;
            }
            {
                // Its stores are blocked from before the bytes change.
                std::lock_guard lock(gSessionKeyMutex);
                gSessionKey = key;
            }
            gSubstituted = true;
            if (!ReplaceStream(blob, stream, key)) {
                gSubstituted = false;
                Core::Trace("save: the session read did not pass the checks: the player's own save is played");
                return false;
            }
            return true;
        }

        uint8_t __fastcall FromBuffer(uintptr_t blob, uintptr_t stream) {
            char name[64] {};
            uint32_t size = 0, magic = 0;
            uint64_t hash = 0;
            static std::atomic<int> traces {0};
            if (traces.load() < 200 && DescribeRead(stream, name, sizeof(name), &size, &hash, &magic)) {
                if (traces.fetch_add(1) < 200) {
                    Core::Trace("save probe: read \"%s\" blob %p, %u bytes, zstd %s, hash %016llx%s", name, reinterpret_cast<void *>(blob), size, magic == 0xFD2FB528 ? "yes" : "no",
                        static_cast<unsigned long long>(hash), gBaselineHash && hash == gBaselineHash ? " (= baseline)" : "");
                }
            }
            const bool substituted = SubstituteSessionRead(blob, stream);
            const uint8_t ok       = FromBuffer_original(blob, stream);
            if (substituted) {
                Core::Trace("save: the session read now holds the baseline (%zu bytes), parsed: %d", gBaselinePayload.size(), ok);
            }
            static std::atomic<int> results {0};
            if (results.fetch_add(1) < 200) {
                Core::Trace("save probe: read \"%s\" parsed: %d", name, ok);
            }
            return ok;
        }

        // After the session save is deserialized (task body 0x140999040(pc, &result), result+0x0C = ok): the
        // baseline's single character takes the player's own gpid (pc+0x14, from their profile entry) and loses
        // any delete time, so state 3 selects it for every account (section 6.2). In memory only.
        using Deserialize_t              = uintptr_t(__fastcall *)(uintptr_t, uintptr_t);
        Deserialize_t Deserialize_original = nullptr;
        constexpr uintptr_t kFieldRva    = 0x1075CE0;
        int gAdoptedIndex = -1, gAdoptedCount = 0;

        uintptr_t Field(uintptr_t handle) {
            const auto field = reinterpret_cast<uintptr_t(__fastcall *)(uintptr_t, uint16_t)>(reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)) + kFieldRva);
            return field(handle - *reinterpret_cast<const uint16_t *>(handle), *reinterpret_cast<const uint16_t *>(handle + 2));
        }

        int AdoptCharacter(uintptr_t pc, uintptr_t resultSlot) {
            __try {
                // The task body's second argument is the slot it stores its result object in (it
                // allocates the object and writes the pointer there): the ok byte is at object+0x0C.
                // Reading slot+0x0C read stale stack: the save "could not be read" at random (12-12).
                const uintptr_t result = resultSlot ? *reinterpret_cast<const uintptr_t *>(resultSlot) : 0;
                if (!result || *reinterpret_cast<const uint8_t *>(result + 0x0C) != 1) {
                    return -1;
                }
                const uint8_t *gpid = reinterpret_cast<const uint8_t *>(pc + 0x14);
                bool zero           = true;
                for (int i = 0; i < 16; ++i) {
                    zero = zero && gpid[i] == 0;
                }
                if (zero) {
                    return -2;
                }
                const uintptr_t loaded = *reinterpret_cast<const uintptr_t *>(pc + 0x210);
                const uintptr_t chars  = Field(loaded + 0x3D8);
                const uintptr_t list   = *reinterpret_cast<const uintptr_t *>(chars);
                const int count        = *reinterpret_cast<const int *>(chars + 8);
                if (count < 1 || count > 64 || !list) {
                    return 100 + count;
                }
                // Entries of 0x438 bytes, each character's handle at +0x430 (FindByGpid 0x141060430). The
                // baseline holds several characters (3 on 2026-12-10): one that already has the player's gpid
                // is played as it is; otherwise the last played one (its time at +0xA8, written when it is
                // selected, 0x1411473C0) among those not marked for deletion takes the player's gpid.
                int chosen          = -1;
                uint64_t chosenTime = 0;
                for (int i = 0; i < count; ++i) {
                    const uintptr_t character = Field(list + static_cast<uintptr_t>(i) * 0x438 + 0x430);
                    if (std::memcmp(reinterpret_cast<const void *>(Field(character + 0x38)), gpid, 16) == 0) {
                        return 2;
                    }
                    const uint64_t deleted = *reinterpret_cast<const uint64_t *>(Field(character + 0x44));
                    const uint64_t played  = *reinterpret_cast<const uint64_t *>(Field(character + 0xA8));
                    if (!deleted && (chosen < 0 || played > chosenTime)) {
                        chosen     = i;
                        chosenTime = played;
                    }
                }
                if (chosen < 0) {
                    return -3;
                }
                const uintptr_t character = Field(list + static_cast<uintptr_t>(chosen) * 0x438 + 0x430);
                std::memcpy(reinterpret_cast<void *>(Field(character + 0x38)), gpid, 16);
                gAdoptedIndex = chosen;
                gAdoptedCount = count;
                return 1;
            }
            __except (AVATARMP_EXCEPT) {
                return -4;
            }
        }

        uintptr_t __fastcall Deserialize(uintptr_t pc, uintptr_t result) {
            const uintptr_t r = Deserialize_original(pc, result);
            if (pc && pc == gSessionPc.load() && gSubstituted.load()) {
                const int adopted = AdoptCharacter(pc, result);
                Core::Trace("save: baseline character %s (%d; character %d of %d)", adopted == 1 ? "given the player's gpid" : adopted == 2 ? "already the player's" : "NOT adopted: the load will likely fail",
                    adopted, gAdoptedIndex, gAdoptedCount);
            }
            return r;
        }

        void HashBaseline() {
            wchar_t path[MAX_PATH] {};
            HMODULE self = nullptr;
            GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(&HashBaseline), &self);
            GetModuleFileNameW(self, path, MAX_PATH);
            std::wstring file(path);
            file = file.substr(0, file.find_last_of(L"\\/") + 1) + L"baseline.save";
            FILE *f = _wfopen(file.c_str(), L"rb");
            if (!f) {
                Core::Trace("save probe: no baseline.save beside the module");
                return;
            }
            std::vector<uint8_t> bytes;
            uint8_t chunk[65536];
            for (size_t n; (n = fread(chunk, 1, sizeof(chunk), f)) > 0;) {
                bytes.insert(bytes.end(), chunk, chunk + n);
            }
            fclose(f);
            if (bytes.size() > 0x30 && *reinterpret_cast<const uint32_t *>(bytes.data() + 0x28) + 0x2Cull + 20 == bytes.size()) {
                gBaselinePayload.assign(bytes.begin() + 0x28, bytes.end());
            }
            else {
                Core::Trace("save: baseline.save does not have the expected layout: not used");
            }
            if (bytes.size() > 0x28) {
                gBaselineSize = static_cast<uint32_t>(bytes.size() - 0x28);
                gBaselineHash = Fnv(bytes.data() + 0x28, bytes.size() - 0x28);
                Core::Trace("save probe: baseline.save %zu bytes, past 0x28: %u bytes hash %016llx (zstd at +0x2C: %s)", bytes.size(), gBaselineSize, static_cast<unsigned long long>(gBaselineHash),
                    bytes.size() > 0x30 && *reinterpret_cast<const uint32_t *>(bytes.data() + 0x2C) == 0xFD2FB528 ? "yes" : "no");
            }
        }

        // The stores (writes) going to the storage worker, described the same way: the request's first bytes
        // key: *(char**)(blob+0x100), the blob first in the request (docs/re/save_load_deterministic.md section 6). Log only.
        void DescribeStore(uintptr_t *request) {
            char name[64] {};
            __try {
                const uintptr_t r = request ? *request : 0;
                const uintptr_t blob = r ? *reinterpret_cast<const uintptr_t *>(r) : 0; // the request's blob
                const uint8_t *key   = blob ? *reinterpret_cast<const uint8_t *const *>(blob + 0x100) : nullptr;
                if (key) {
                    PrintableName(key, name, sizeof(name));
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
            }
            static std::atomic<int> traces {0};
            if (traces.fetch_add(1) < 200) {
                Core::Trace("save probe: store \"%s\" (request %p)", name, request ? reinterpret_cast<void *>(*request) : nullptr);
            }
        }
    } // namespace

    bool InitSessionGuard() {
        const auto base   = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        {
            const auto busy = FindPattern("48 83 EC 28 83 B9 9C 00 00 00");
            const bool ok   = busy == base + 0x16B5670 && MH_CreateHook(reinterpret_cast<void *>(busy), reinterpret_cast<LPVOID>(&SaveInProgress), reinterpret_cast<void **>(&SaveInProgress_original)) == MH_OK
                            && MH_EnableHook(reinterpret_cast<void *>(busy)) == MH_OK;
            Core::Trace("session: save indicator %p %s", reinterpret_cast<void *>(busy), ok ? "hooked" : "NOT hooked");
        }
        const auto target = FindPattern("40 56 48 83 EC 30 48 63 01 48 8B F1");
        if (target != base + 0x9E7A70) {
            Core::Trace("session: PersistenceTick found at %p, expected %p: saving NOT guarded", reinterpret_cast<void *>(target), reinterpret_cast<void *>(base + 0x9E7A70));
            return false;
        }
        const auto status = MH_CreateHook(reinterpret_cast<void *>(target), reinterpret_cast<LPVOID>(&PersistenceTick), reinterpret_cast<void **>(&PersistenceTick_original));
        if (status == MH_OK) {
            MH_EnableHook(reinterpret_cast<void *>(target));
        }
        Core::Trace("session: PersistenceTick at %p hooked: %s", reinterpret_cast<void *>(target), status == MH_OK ? "yes" : "no");

        const auto enqueue = FindPattern("48 89 5C 24 10 48 89 74 24 18 57 48 83 EC 40 48 8B FA 48 8B D9 48 8B D1 49 8B F0 48 8D 4C 24 50 E8 ? ? ? ? 48 8B CF E8 ? ? ? ? 48 8B 07 0F 57 C0 C6 44 24 38 00 C7 44 24 20 01 00 00 00");
        const auto make    = FindPattern("48 89 5C 24 08 57 48 83 EC 20 33 FF 48 8B D9 48 89 39 8D 4F 20 E8");
        if (enqueue != base + 0x16B5BF0 || make != base + 0x16B58A0) {
            Core::Trace("session: store queue at %p / %p, expected %p / %p: saving NOT guarded", reinterpret_cast<void *>(enqueue), reinterpret_cast<void *>(make), reinterpret_cast<void *>(base + 0x16B5BF0),
                reinterpret_cast<void *>(base + 0x16B58A0));
            return false;
        }
        gMakeResult         = reinterpret_cast<MakeResult_t>(make);
        const auto queued   = MH_CreateHook(reinterpret_cast<void *>(enqueue), reinterpret_cast<LPVOID>(&Enqueue), reinterpret_cast<void **>(&Enqueue_original));
        if (queued == MH_OK) {
            MH_EnableHook(reinterpret_cast<void *>(enqueue));
        }
        Core::Trace("session: store queue at %p hooked: %s", reinterpret_cast<void *>(enqueue), queued == MH_OK ? "yes" : "no");
        {
            HashBaseline();
            const auto read = FindPattern("48 89 5C 24 10 57 48 83 EC 20 48 8B FA 48 8B D9 48 8D 91 50 01 00 00 41 B8 FF FF FF FF 48 8B CF E8");
            const bool ok   = read == base + 0x18D7B40 && MH_CreateHook(reinterpret_cast<void *>(read), reinterpret_cast<LPVOID>(&FromBuffer), reinterpret_cast<void **>(&FromBuffer_original)) == MH_OK
                            && MH_EnableHook(reinterpret_cast<void *>(read)) == MH_OK;
            Core::Trace("save probe: FromBuffer at %p (expected %p) %s", reinterpret_cast<void *>(read), reinterpret_cast<void *>(base + 0x18D7B40), ok ? "hooked" : "NOT hooked");
            // Deserialize task body 0x140999040: mov [rsp+8],rbx; mov [rsp+10h],rsi; push rdi; sub rsp,20h; mov rsi,rcx; mov rbx,rdx
            static constexpr uint8_t kDeserializeStart[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xF1, 0x48, 0x8B, 0xDA};
            static constexpr uint8_t kFieldStart[]       = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0x41, 0x08, 0x48, 0x8B, 0xD9, 0x0F, 0xB7, 0xFA};
            const auto task   = base + 0x999040;
            const bool shapes = std::memcmp(reinterpret_cast<const void *>(task), kDeserializeStart, sizeof(kDeserializeStart)) == 0
                             && std::memcmp(reinterpret_cast<const void *>(base + kFieldRva), kFieldStart, sizeof(kFieldStart)) == 0;
            const bool hooked = ok && shapes && MH_CreateHook(reinterpret_cast<void *>(task), reinterpret_cast<LPVOID>(&Deserialize), reinterpret_cast<void **>(&Deserialize_original)) == MH_OK
                             && MH_EnableHook(reinterpret_cast<void *>(task)) == MH_OK;
            if (!hooked) {
                // Without the gpid adoption another account's load would stop in state 0xB: no substitution at all.
                gBaselinePayload.clear();
                Core::Trace("save: deserialize/field not as expected: the baseline is NOT used (players' own saves are played)");
            }
            else {
                Core::Trace("save: the session read will get the baseline (%zu bytes), its stores blocked", gBaselinePayload.size());
            }
        }
        return status == MH_OK && queued == MH_OK;
    }

    int LocalPersistenceState() {
        return gLocalState.load(std::memory_order_relaxed);
    }

    bool SessionSaveIsBaseline() {
        return gSubstituted.load(std::memory_order_relaxed);
    }

    void SilencePersistence(uintptr_t pc) {
        {
            std::lock_guard lock(gSilencedMutex);
            gSilenced.push_back(pc);
        }
        ShowLoaded(pc);
        Core::Trace("session: persistence %p silenced", reinterpret_cast<void *>(pc));
    }

    void UnsilencePersistence(uintptr_t pc) {
        std::lock_guard lock(gSilencedMutex);
        gSilenced.erase(std::remove(gSilenced.begin(), gSilenced.end(), pc), gSilenced.end());
    }

    void BlockSaving() {
        if (!gBlocking.exchange(true)) {
            Core::Trace("session: saving blocked for the whole run (the baseline save is never written)");
        }
    }
} // namespace AvatarMP::Game
