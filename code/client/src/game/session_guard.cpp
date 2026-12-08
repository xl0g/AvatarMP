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

namespace AvatarMP::Game {
    namespace {
        // PersistenceTick(pc): *pc is its state; 4 is running (stores), 0xC idle; the byte at
        // pc+0x10 asks for the final store on quit.
        using PersistenceTick_t                    = uintptr_t(__fastcall *)(uintptr_t);
        PersistenceTick_t PersistenceTick_original = nullptr;
        std::atomic_bool gBlocking {false};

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

        uintptr_t *__fastcall Enqueue(uintptr_t storage, uintptr_t *result, uintptr_t *request) {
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
            const uintptr_t result = PersistenceTick_original(pc);
            const int after        = ReadState(pc);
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
        return status == MH_OK && queued == MH_OK;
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
