#include <utils/safe_win32.h>

#include "session_start.h"

#include "core/baseline_save.h"

#include "patterns.h"
#include "weapons.h"
#include "player_clone.h"

#include "core/profile.h"
#include "core/crash.h"
#include "core/trace.h"

#include <MinHook.h>

#include <algorithm>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <mutex>
#include <string>
#include <cstdint>

namespace AvatarMP::Game {
    namespace {
        using ModuleUpdate_t                 = void(__fastcall *)(uintptr_t);
        using SelectProfileByIndex_t         = uint8_t(__fastcall *)(uintptr_t, uint32_t, uintptr_t);
        using GetProfileEntry_t              = uintptr_t(__fastcall *)(uintptr_t, uint32_t);
        ModuleUpdate_t ModuleUpdate_original = nullptr;
        SelectProfileByIndex_t gSelectProfile = nullptr;
        GetProfileEntry_t gGetProfileEntry    = nullptr;
        uintptr_t gBase                       = 0;
        uintptr_t gClientModuleGlobal         = 0; // RClient_Module*

        // Build-specific (docs/re/session_start.md).
        constexpr uintptr_t kMainMenuStageRva = 0x64C9EE8;
        constexpr uintptr_t kLocalStageRva    = 0x64C9F18;
        constexpr uintptr_t kInGameStageRva   = 0x64C9DC8;

        std::atomic_bool gWanted {false};

        struct Frontend {
            uintptr_t game, fe, pm, flags, stageVtable;
            int localMode;
            uint8_t selected;
            uint32_t profiles;
        };

        bool ReadFrontend(Frontend *out) {
            __try {
                const uintptr_t module = *reinterpret_cast<const uintptr_t *>(gClientModuleGlobal);
                out->game              = module ? *reinterpret_cast<const uintptr_t *>(module + 0x128) : 0;
                if (!out->game) {
                    return false;
                }
                out->fe = *reinterpret_cast<const uintptr_t *>(out->game + 0xD0);
                const uintptr_t stages = *reinterpret_cast<const uintptr_t *>(out->game + 0xD8);
                const uintptr_t stage  = stages ? *reinterpret_cast<const uintptr_t *>(stages) : 0;
                out->stageVtable       = stage ? *reinterpret_cast<const uintptr_t *>(stage) : 0;
                if (!out->fe) {
                    return false;
                }
                out->pm        = out->fe + 0x330;
                out->flags     = *reinterpret_cast<const uintptr_t *>(out->fe + 0xC50);
                out->localMode = *reinterpret_cast<const int *>(out->fe + 0xDA0);
                out->selected  = *reinterpret_cast<const uint8_t *>(out->pm + 0x6C0);
                out->profiles  = *reinterpret_cast<const uint32_t *>(out->pm + 0x28);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        // The profiles from the most recently used ("Continue") down (last-used time at entry+0xE0).
        int ProfilesByUse(const Frontend &f, int *order, uint64_t *times, int max) {
            __try {
                int n = 0;
                for (uint32_t i = 0; i < f.profiles && i < 64 && n < max; ++i) {
                    const uintptr_t entry = gGetProfileEntry(f.pm, i);
                    if (!entry) {
                        continue;
                    }
                    const uint64_t time = *reinterpret_cast<const uint64_t *>(entry + 0xE0);
                    int at              = n++;
                    while (at > 0 && times[at - 1] < time) {
                        order[at] = order[at - 1];
                        times[at] = times[at - 1];
                        --at;
                    }
                    order[at] = static_cast<int>(i);
                    times[at] = time;
                }
                return n;
            }
            __except (AVATARMP_EXCEPT) {
                return 0;
            }
        }

        // What the SelectProfile node does: select, then the UI flags (loading screen).
        bool Select(const Frontend &f, int index) {
            __try {
                if (!gSelectProfile(f.pm, static_cast<uint32_t>(index), 0)) {
                    return false;
                }
                if (f.flags) {
                    auto *flags = reinterpret_cast<uint32_t *>(f.flags);
                    *flags      = (*flags & ~0x800u) | 0x200000u;
                }
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        // A boot that stops moving (docs/re/boot_flow.md): the same stage and job for 20 s, before the world
        // started, traced with what it may wait on, then every 30 s. The stage holds its jobs at +0x10
        // (count +0x18, current +0x20); the profile manager (fe+0x330) has two storages at +0x10 and +0x18,
        // their pending operations at +0xF8 (non-zero: busy, as AutoselectProfiles waits, 2026-12-08).
        struct BootPoint {
            uintptr_t stage = 0, job = 0;
            uint32_t index = 0, count = 0;
            int pending[2] {-1, -1};
            bool notice = false;
        };

        bool ReadBootPoint(const Frontend &f, BootPoint *out) {
            __try {
                const uintptr_t stages = *reinterpret_cast<const uintptr_t *>(f.game + 0xD8);
                const uintptr_t stage  = stages ? *reinterpret_cast<const uintptr_t *>(stages) : 0;
                if (!stage) {
                    return false;
                }
                out->stage = f.stageVtable;
                const uintptr_t jobs = *reinterpret_cast<const uintptr_t *>(stage + 0x10);
                out->count = *reinterpret_cast<const uint32_t *>(stage + 0x18);
                out->index = *reinterpret_cast<const uint32_t *>(stage + 0x20);
                if (jobs && out->index < out->count && out->count < 256) {
                    const uintptr_t job = *reinterpret_cast<const uintptr_t *>(jobs + out->index * 8ull);
                    out->job            = job ? *reinterpret_cast<const uintptr_t *>(job) : 0;
                }
                out->notice = f.flags && (*reinterpret_cast<const uint32_t *>(f.flags) & 0x1);
                for (int k = 0; k < 2; ++k) {
                    const uintptr_t storage = *reinterpret_cast<const uintptr_t *>(f.pm + 0x10 + k * 8);
                    out->pending[k]         = storage ? *reinterpret_cast<const int *>(storage + 0xF8) : -1;
                }
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        // What each boot job does, by vtable (docs/re/boot_flow.md section 1), for the loading screen.
        const char *JobName(uintptr_t rva) {
            switch (rva) {
                case 0x64C9440: return "checking the setup";
                case 0x64C98E0: case 0x64C9AA0: return "reading the cloud settings";
                case 0x64C93D0: return "waiting for Ubisoft Connect";
                case 0x64C9868: return "the notice screen";
                case 0x64C9890: return "the start screen";
                case 0x64C96B8: return "requesting friends";
                case 0x64C9BF0: return "signing in";
                case 0x64C94F0: return "checking content";
                case 0x64C9CA0: return "checking the save";
                case 0x64C9578: case 0x64C93F8: return "reading the profiles";
                case 0x64C97C0: return "first-launch setup";
                case 0x64C97E8: return "the logos";
                case 0x64C92E0: return "waiting for the profile manager";
                case 0x64C9308: return "choosing the profile";
                default: return "getting ready";
            }
        }

        std::mutex gStatusMutex;
        BootStatus gStatus;

        void SetStatus(std::string text, bool stuck) {
            std::lock_guard lock(gStatusMutex);
            gStatus.text  = std::move(text);
            gStatus.stuck = stuck;
        }

        void WatchBoot(const Frontend &f, bool worldStarted) {
            static BootPoint last;
            static ULONGLONG since = 0, reported = 0;
            static bool done = false;
            if (done) {
                return;
            }
            if (worldStarted) {
                done = true;
                SetStatus({}, false);
                if (reported) {
                    Core::Trace("boot watch: the world started after all");
                }
                return;
            }
            BootPoint now;
            if (!ReadBootPoint(f, &now)) {
                return;
            }
            const ULONGLONG tick = GetTickCount64();
            {
                const uintptr_t stage = now.stage ? now.stage - gBase : 0;
                const ULONGLONG still = since && now.stage == last.stage && now.index == last.index && now.job == last.job ? (tick - since) / 1000 : 0;
                char line[200];
                if (stage == kMainMenuStageRva) {
                    std::snprintf(line, sizeof(line), "Game start: main menu, opening the last character");
                }
                else if (stage == 0x64C9D08 && now.count) {
                    std::snprintf(line, sizeof(line), "Game start: %s (%u/%u)", JobName(now.job ? now.job - gBase : 0), now.index + 1, now.count);
                }
                else {
                    std::snprintf(line, sizeof(line), "Game start: getting ready");
                }
                std::string text = line;
                const bool stuck = still >= 20;
                if (stuck) {
                    // What it may wait on, most likely first.
                    const char *why = now.pending[0] > 0 || now.pending[1] > 0 ? "the save storage is busy (Ubisoft Connect)"
                                    : !Core::BaselineSaveSettled()            ? "Ubisoft Connect's cloud save sync"
                                    : !now.notice                             ? "the notice screen"
                                                                              : "the game";
                    std::snprintf(line, sizeof(line), "  \xC2\xB7  no progress for %llu s, waiting on %s", still, why);
                    text += line;
                }
                SetStatus(std::move(text), stuck);
            }
            if (now.stage != last.stage || now.index != last.index || now.job != last.job || !since) {
                if (reported) {
                    Core::Trace("boot watch: moving again (stage +0x%llX, job %u/%u)", static_cast<unsigned long long>(now.stage ? now.stage - gBase : 0), now.index, now.count);
                }
                last     = now;
                since    = tick;
                reported = 0;
                return;
            }
            if (tick - since < 20000 || (reported && tick - reported < 30000)) {
                return;
            }
            reported = tick;
            Core::Trace("boot watch: STUCK %llu s on stage +0x%llX, job %u/%u (vtable +0x%llX); profiles %u, selected %u, local mode %d; "
                        "profile storages pending %d / %d (non-zero: busy); save sync writes seen %d, sync settled %s; notice accepted %s",
                (tick - since) / 1000, static_cast<unsigned long long>(now.stage ? now.stage - gBase : 0), now.index, now.count,
                static_cast<unsigned long long>(now.job ? now.job - gBase : 0), f.profiles, f.selected, f.localMode, now.pending[0], now.pending[1],
                Core::BaselineSaveSyncs(), Core::BaselineSaveSettled() ? "yes" : "no", now.notice ? "yes" : "no");
        }

        std::atomic_bool gInGameStage {false};
        std::atomic_bool gWorldStarted {false};

        void Tick() {
            Frontend f {};
            if (!ReadFrontend(&f)) {
                return;
            }
            gInGameStage = f.stageVtable == gBase + kInGameStageRva;
            if (f.stageVtable == gBase + kLocalStageRva || f.stageVtable == gBase + kInGameStageRva) {
                gWorldStarted = true;
            }
            WatchBoot(f, gWorldStarted);
            static ULONGLONG lastTrace = 0;
            const ULONGLONG now        = GetTickCount64();
            if (now - lastTrace >= 1000) {
                lastTrace = now;
                Core::Trace("start: stage +0x%llX%s, local mode %d, %u profiles, selected %u, waiting to start: %s", static_cast<unsigned long long>(f.stageVtable ? f.stageVtable - gBase : 0),
                    f.stageVtable == gBase + kMainMenuStageRva ? " (main menu)" : (f.stageVtable == gBase + kLocalStageRva ? " (loading)" : (f.stageVtable == gBase + kInGameStageRva ? " (in game)" : "")), f.localMode, f.profiles, f.selected,
                    gWanted ? "yes" : "no");
            }
            if (f.stageVtable != gBase + kMainMenuStageRva) {
                if (f.stageVtable == gBase + kLocalStageRva || f.stageVtable == gBase + kInGameStageRva) {
                    gWanted = false; // started
                }
                return;
            }
            // Only from the plain main menu, where "Continue" starts the local game: the mode reads 2
            // there and becomes 1 once the profile is selected (seen in game). Any other mode could
            // be the online path, which must never be taken.
            if ((f.localMode != 1 && f.localMode != 2) || f.selected) {
                return;
            }
            int order[64];
            uint64_t times[64];
            const int count = ProfilesByUse(f, order, times, 64);
            if (!count) {
                return;
            }
            // The most recent profile first, as "Continue". Refused while the profile manager is busy,
            // so tried again for 3 s; a profile still refused then (one this game cannot load, such
            // as a save from an expansion not owned) gives way to the next one.
            static int candidate        = 0;
            static ULONGLONG candidateAt = 0;
            static uint32_t refusals     = 0;
            if (!candidateAt) {
                candidateAt = now;
                for (int i = 0; i < count; ++i) {
                    Core::Trace("start: profile %d, last used %llu%s", order[i], static_cast<unsigned long long>(times[i]), i == 0 ? " (Continue)" : "");
                }
            }
            // The baseline save checked, not written: the game has read its profiles by now, and a slot
            // replaced here made the load stop in persistence state 11 forever (21:55 and 22:14,
            // 2026-11-27). The save sync is undone earlier, while the client starts
            // (core/baseline_save.h).
            static bool baselineChecked = false;
            if (!baselineChecked) {
                baselineChecked = true;
                if (!Core::BaselineSaveInPlace()) {
                    Core::Trace("start: a save slot is not the baseline: the game plays it as it is");
                }
            }
            const int index = order[candidate % count];
            if (Select(f, index)) {
                Core::Trace("start: profile %d selected after %u refusals, the world starts", index, refusals);
                gWanted = false;
                return;
            }
            ++refusals;
            if (now - candidateAt >= 3000) {
                Core::Trace("start: profile %d refused for 3 s (%u times): trying profile %d", index, refusals, order[(candidate + 1) % count]);
                ++candidate;
                candidateAt = now;
                refusals    = 0;
            }
        }

        // The game's boot screens, skipped as FiveM goes straight in (docs/re/boot_flow.md): the
        // notice (photosensitivity warning) marked as accepted, flag 0x1 of *(fe+0xC50), as its
        // "continue" does; the logo sequence (intro object *(game+0xA8)+0x198, state +0x18) ended as
        // the hold-to-skip input does, or removed before it starts.
        using TimerStart_t           = void(__fastcall *)(uintptr_t);
        TimerStart_t gIntroTimerStart = nullptr;
        std::atomic_bool gBootSkipped {false};

        void SkipBoot() {
            __try {
                const uintptr_t module = *reinterpret_cast<const uintptr_t *>(gClientModuleGlobal);
                const uintptr_t game   = module ? *reinterpret_cast<const uintptr_t *>(module + 0x128) : 0;
                if (!game) {
                    return;
                }
                // The notice holds the boot until the save sync is over (core/baseline_save.h).
                const uintptr_t fe = Core::BaselineSaveSettled() ? *reinterpret_cast<const uintptr_t *>(game + 0xD0) : 0;
                if (fe) {
                    if (const auto flags = *reinterpret_cast<uint32_t *const *>(fe + 0xC50); flags && !(*flags & 0x1u)) {
                        *flags |= 0x1u;
                        Core::Trace("boot: notice screen marked as accepted");
                    }
                }
                const uintptr_t holder = *reinterpret_cast<const uintptr_t *>(game + 0xA8);
                const uintptr_t intro  = holder ? *reinterpret_cast<const uintptr_t *>(holder + 0x198) : 0;
                if (intro) {
                    int &state = *reinterpret_cast<int *>(intro + 0x18);
                    if (state == 0) {
                        state = 5; // deleted by its owner this frame, as with -nointro
                        Core::Trace("boot: logo sequence removed before it started");
                    }
                    else if (state == 1 && gIntroTimerStart) {
                        gIntroTimerStart(intro + 0x20);
                        state = 2;
                        Core::Trace("boot: logo sequence skipped");
                    }
                }
                // Done once the main menu or the world is reached.
                const uintptr_t stages = *reinterpret_cast<const uintptr_t *>(game + 0xD8);
                const uintptr_t stage  = stages ? *reinterpret_cast<const uintptr_t *>(stages) : 0;
                const uintptr_t vtable = stage ? *reinterpret_cast<const uintptr_t *>(stage) : 0;
                if (vtable == gBase + kMainMenuStageRva || vtable == gBase + kInGameStageRva || vtable == gBase + kLocalStageRva) {
                    gBootSkipped = true;
                    Core::StopBaselineWatch();
                    Core::Trace("boot: reached the menu, boot skipping done");
                }
            }
            __except (AVATARMP_EXCEPT) {
            }
        }

        void __fastcall ModuleUpdate(uintptr_t self) {
            if (!gBootSkipped) {
                SkipBoot();
            }
            ModuleUpdate_original(self);
            Core::ProfileScope scope(Core::ProfileSlot::ModuleTick);
            PlayArrows(); // other players' arrows, on the main thread
            if (gWanted.load(std::memory_order_relaxed)) {
                Tick();
            }
        }
    } // namespace

    bool InitSessionStart() {
        // Called as early as the client loads (main.cpp), so the boot screens are skipped, and again
        // from Application::PostInit.
        static int done = 0; // 0 not yet, 1 ok, 2 failed
        if (done) {
            return done == 1;
        }
        gBase = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        // The logo sequence's timer start (a protector stub: called, never hooked), from the call at
        // its update +0xF7.
        if (const auto introUpdate = FindPattern("40 53 48 83 EC 20 48 8B D9 8B 49 18 83"); introUpdate && *reinterpret_cast<const uint8_t *>(introUpdate + 0xF7) == 0xE8) {
            gIntroTimerStart = reinterpret_cast<TimerStart_t>(introUpdate + 0xFC + *reinterpret_cast<const int32_t *>(introUpdate + 0xF8));
        }
        Core::Trace("boot: logo sequence timer start %p", reinterpret_cast<void *>(gIntroTimerStart));
        // RClient_Module* global, from GetClientGame: mov rax, [rip+disp32].
        if (const auto getGame = FindPattern("48 8B 05 ? ? ? ? 48 85 C0 74 08 48 8B 80 28")) {
            gClientModuleGlobal = getGame + 7 + *reinterpret_cast<const int32_t *>(getGame + 3);
        }
        // SelectProfileByIndex: protector stub, so through the call in the SelectProfile node.
        if (const auto node = FindPattern("40 53 48 83 EC 20 48 8B CA BA 01 00 00 00 E8 ? ? ? ? 48 8B 1D ? ? ? ? 48 85 DB 74 47 48"); node && *reinterpret_cast<const uint8_t *>(node + 0x43) == 0xE8) {
            gSelectProfile = reinterpret_cast<SelectProfileByIndex_t>(node + 0x48 + *reinterpret_cast<const int32_t *>(node + 0x44));
        }
        gGetProfileEntry  = reinterpret_cast<GetProfileEntry_t>(FindPattern("39 51 28 76 0B 48 8B 41 20 8B D2 48"));
        const auto update = FindPattern("40 57 48 83 EC 40 80 3D ? ? ? ? 00 48 8B F9");
        Core::Trace("start: client module global %p (expected %p), SelectProfileByIndex %p (expected %p), GetProfileEntry %p, RClient_Module::Update %p", reinterpret_cast<void *>(gClientModuleGlobal),
            reinterpret_cast<void *>(gBase + 0x9ADB058), reinterpret_cast<void *>(gSelectProfile), reinterpret_cast<void *>(gBase + 0x3CD9DB0), reinterpret_cast<void *>(gGetProfileEntry), reinterpret_cast<void *>(update));
        if (gClientModuleGlobal != gBase + 0x9ADB058 || reinterpret_cast<uintptr_t>(gSelectProfile) != gBase + 0x3CD9DB0 || !gGetProfileEntry || update != gBase + 0x35FC1D0) {
            Core::Trace("start: not where expected, the world is not started from the mod");
            done = 2;
            return false;
        }
        const auto status = MH_CreateHook(reinterpret_cast<void *>(update), reinterpret_cast<LPVOID>(&ModuleUpdate), reinterpret_cast<void **>(&ModuleUpdate_original));
        if (status == MH_OK) {
            MH_EnableHook(reinterpret_cast<void *>(update));
        }
        done = status == MH_OK ? 1 : 2;
        return status == MH_OK;
    }

    void RequestSessionStart() {
        gWanted = true;
        Core::Trace("start: the world will be started from the main menu");
    }
    BootStatus GetBootStatus() {
        std::lock_guard lock(gStatusMutex);
        return gStatus;
    }

    namespace {
        bool ReadWorldLoad(uintptr_t global, int *phase, float *tracker, float *streaming, char *step, size_t max) {
            __try {
                const uintptr_t module = *reinterpret_cast<const uintptr_t *>(global);
                const uintptr_t game   = module ? *reinterpret_cast<const uintptr_t *>(module + 0x128) : 0;
                const uintptr_t fe     = game ? *reinterpret_cast<const uintptr_t *>(game + 0xD0) : 0;
                const uintptr_t t      = fe ? *reinterpret_cast<const uintptr_t *>(fe + 0xC40) : 0;
                if (!t) {
                    return false;
                }
                *phase              = *reinterpret_cast<const uint8_t *>(t);
                *tracker            = *reinterpret_cast<const float *>(t + 4);
                const uintptr_t w   = *reinterpret_cast<const uintptr_t *>(game + 0x240);
                *streaming          = w ? *reinterpret_cast<const float *>(w + 0x1B4C) : 0.0f;
                step[0]             = 0;
                if (w) {
                    // Engine string, 16 bytes: inline unless its last byte is set, then a pointer.
                    const uint8_t *s    = reinterpret_cast<const uint8_t *>(w + 0x1A50);
                    const uint8_t *text = s[0xF] ? *reinterpret_cast<const uint8_t *const *>(s) : s;
                    size_t n            = 0;
                    for (; text && n + 1 < max && text[n] >= 0x20 && text[n] < 0x7F; ++n) {
                        step[n] = static_cast<char>(text[n]);
                    }
                    step[n] = 0;
                }
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }
    } // namespace

    WorldLoad GetWorldLoad() {
        WorldLoad load;
        if (!gClientModuleGlobal) {
            return load;
        }
        int phase       = 0;
        float tracker   = 0.0f, streaming = 0.0f;
        char step[64]   = {};
        if (!ReadWorldLoad(gClientModuleGlobal, &phase, &tracker, &streaming, step, sizeof(step)) || phase <= 0 || phase > 14) {
            return load;
        }
        load.active   = true;
        load.phase    = phase;
        load.progress = std::clamp(tracker < 0.99f ? tracker : streaming, 0.0f, 1.0f); // as the game's own bar
        load.step     = step;
        static int lastPhase = -1;
        if (phase != lastPhase) {
            lastPhase = phase;
            Core::Trace("world load: phase %d, progress %.2f (tracker %.2f, streaming %.2f), step \"%s\"", phase, load.progress, tracker, streaming, step);
        }
        return load;
    }

    bool BootDone() {
        return gBootSkipped.load() || gWorldStarted.load();
    }

    bool WorldStarted() {
        return gWorldStarted.load();
    }

    bool IsInGameStage() {
        return gInGameStage.load();
    }
} // namespace AvatarMP::Game
