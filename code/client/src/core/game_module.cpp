#include <utils/safe_win32.h>

#include "game_module.h"

#include "application.h"
#include "call_trace.h"
#include "checks.h"
#include "crash.h"
#include "profile.h"
#include "trace.h"

#include "features/player/player_hooks.h"
#include "game/bridge/core_services.h"
#include "game/camera.h"
#include "game/human_camera.h"
#include "game/hud.h"
#include "game/local_player.h"
#include "game/mounts.h"
#include "game/native_mount.h"
#include "game/player_clone.h"
#include "game/puppet_animation.h"
#include "game/pvp.h"
#include "game/server_world.h"
#include "game/session_guard.h"
#include "game/weapons.h"
#include "features/script_ui/script_ui.h"
#include "sdk/patterns.h"

#include <nlohmann/json.hpp>

#include <MinHook.h>
#include <delayimp.h>

#include <algorithm>
#include <cstdio>
#include <atomic>
#include <mutex>
#include <string>
#include <vector>

namespace AvatarMP::Core::GameModule {
    namespace {
        void (*gReloadedListener)() = nullptr;

        // The game addresses that failed their check at load (sdk/patterns.h), core and game module:
        // said on screen once the player is in the world (the loading screen covers toasts).
        std::string gAddressNotice;
        bool gAddressNoticeShown = false;

        void CheckAddresses() {
            SDK::ReportAddresses("core");
            char moduleReport[2048] {};
            const int moduleFailures = Game::AddressFailures(moduleReport, sizeof(moduleReport));
            const int coreFailures   = SDK::AddressFailureCount();
            gAddressNotice.clear();
            gAddressNoticeShown = false;
            if (coreFailures + moduleFailures == 0) {
                return;
            }
            std::string names;
            for (const std::string &report : {SDK::AddressReport(), std::string(moduleReport)}) {
                for (size_t from = 0; from < report.size();) {
                    const size_t end = report.find('\n', from);
                    names += (names.empty() ? "" : ", ") + report.substr(from, report.find(' ', from) - from);
                    from = end == std::string::npos ? report.size() : end + 1;
                }
            }
            gAddressNotice = "AvatarMP: " + std::to_string(coreFailures + moduleFailures) + " game functions not found (game update?), their features are off: " + names;
            Trace("%s", gAddressNotice.c_str());
        }

        void ShowAddressNotice() {
            if (gAddressNotice.empty() || gAddressNoticeShown) {
                return;
            }
            Game::LocalPlayerState state {};
            if (!Game::ReadLocalPlayer(state)) {
                return;
            }
            gAddressNoticeShown = true;
            Features::ScriptUi::Apply("ui.notify", nlohmann::json::array({gAddressNotice, {{"duration", 30}, {"color", "#ff6e64"}}}).dump());
        }
    } // namespace

    namespace {
        constexpr const char *kModuleName       = "AvatarMPGame.dll";
        constexpr ULONGLONG kTickWaitMs         = 5000; // the server tick leaving the module
        constexpr DWORD kQuietMs                = 150;  // other hooked threads leaving it
        constexpr ULONGLONG kFlagPollMs         = 250;

        // The game module's hooks (made through the services), taken out before it unloads.
        std::mutex gHooksMutex;
        std::vector<void *> gHooks;
        std::atomic<int> gTicksInModule {0};
        ULONGLONG gFlagPolledAt = 0;

        void TraceText(const char *text) {
            Trace("%s", text);
        }
        void CheckRecord(const char *name, bool pass, float badness, const char *detail) {
            Checks::Record(name, pass, badness, "%s", detail);
        }
        void ProfileAddSlot(int slot, int64_t ticks) {
            ProfileAdd(static_cast<ProfileSlot>(slot), ticks);
        }
        int CreateHook(void *target, void *detour, void **original) {
            MH_STATUS status = MH_CreateHook(target, detour, original);
            // Hooked by a call trace earlier in the session: the trace gives it up.
            if (status == MH_ERROR_ALREADY_CREATED && CallTrace::Release(reinterpret_cast<uintptr_t>(target))) {
                status = MH_CreateHook(target, detour, original);
            }
            if (status == MH_OK) {
                std::lock_guard lock(gHooksMutex);
                gHooks.push_back(target);
            }
            return status;
        }
        int EnableHook(void *target) {
            if (target) {
                return MH_EnableHook(target);
            }
            std::lock_guard lock(gHooksMutex);
            for (void *hook : gHooks) {
                MH_EnableHook(hook);
            }
            return MH_OK;
        }
        int DisableHook(void *target) {
            return target ? MH_DisableHook(target) : MH_ERROR_NOT_CREATED;
        }
        int RemoveHook(void *target) {
            const MH_STATUS status = MH_RemoveHook(target);
            std::lock_guard lock(gHooksMutex);
            gHooks.erase(std::remove(gHooks.begin(), gHooks.end(), target), gHooks.end());
            return status;
        }

        std::string gPath; // the services keep a pointer to its text
        Game::CoreServices gServices {};

        const Game::CoreServices *Services() {
            gPath                          = gProjectPath;
            gServices.version              = Game::kCoreServicesVersion;
            gServices.projectPath          = gPath.c_str();
            gServices.trace                = &TraceText;
            gServices.checkRecord          = &CheckRecord;
            gServices.profileAdd           = &ProfileAddSlot;
            gServices.describeAddress      = &DescribeAddress;
            gServices.silencePersistence   = &Game::SilencePersistence;
            gServices.unsilencePersistence = &Game::UnsilencePersistence;
            gServices.createHook           = &CreateHook;
            gServices.enableHook           = &EnableHook;
            gServices.disableHook          = &DisableHook;
            gServices.removeHook           = &RemoveHook;
            gServices.crumb                = &Crumb;
            gServices.exceptFilter         = &ExceptFilter;
            gServices.setStrictMode        = &SetStrictMode;
            gServices.webUi                = [](int mode) {
                if (auto *app = gApplication.get()) {
                    app->SetWebUi(mode);
                }
            };
            gServices.syncStats = [](int seconds, char *out, size_t size) {
                const std::string text = gApplication ? gApplication->GetSyncProbe().Report(seconds) : std::string("no application");
                std::snprintf(out, size, "%s", text.c_str());
            };
            return &gServices;
        }

        // Every hook of the module out, once no thread runs in it: disabled (new calls go to the
        // game's own code), the server tick waited for (it may spend 100+ ms spawning a character),
        // a moment for the other hooked threads (per-agent animation updates: microseconds), removed.
        bool TakeHooksOut() {
            std::vector<void *> hooks;
            {
                std::lock_guard lock(gHooksMutex);
                hooks = gHooks;
            }
            for (void *hook : hooks) {
                MH_DisableHook(hook);
            }
            const ULONGLONG from = GetTickCount64();
            while (gTicksInModule.load() > 0) {
                if (GetTickCount64() - from > kTickWaitMs) {
                    Trace("game module: the server tick is still in it after %llu ms: not unloaded", kTickWaitMs);
                    for (void *hook : hooks) {
                        MH_EnableHook(hook);
                    }
                    return false;
                }
                Sleep(5);
            }
            Sleep(kQuietMs);
            for (void *hook : hooks) {
                MH_RemoveHook(hook);
            }
            std::lock_guard lock(gHooksMutex);
            gHooks.clear();
            return true;
        }

        void Reload() {
            const ULONGLONG from = GetTickCount64();
            size_t hookCount     = 0;
            {
                std::lock_guard lock(gHooksMutex);
                hookCount = gHooks.size();
            }
            Trace("game module: reloading (%zu hooks)", hookCount);
            if (!TakeHooksOut()) {
                return;
            }
            const BOOL unloaded = __FUnloadDelayLoadedDLL2(kModuleName);
            const bool gone     = GetModuleHandleA(kModuleName) == nullptr;
            Trace("game module: unloaded %s, %s", unloaded ? "yes" : "NO", gone ? "out of the process" : "STILL LOADED");
            Load();
            Init();
            Trace("game module: reloaded in %llu ms", GetTickCount64() - from);
            if (gReloadedListener) {
                gReloadedListener();
            }
        }
        // The module by its full path (AvatarMP/, beside this DLL), whatever the DLL search path is
        // by then (the proxy sets it, the Framework's helpers may change it).
        FARPROC WINAPI DelayLoadHook(unsigned notify, PDelayLoadInfo info) {
            if (notify == dliNotePreLoadLibrary && info && _stricmp(info->szDll, kModuleName) == 0 && !gProjectPath.empty()) {
                const std::string path = gProjectPath + "\\" + kModuleName;
                return reinterpret_cast<FARPROC>(LoadLibraryExA(path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH));
            }
            return nullptr;
        }
    } // namespace

    TickScope::TickScope() {
        gTicksInModule.fetch_add(1);
    }
    TickScope::~TickScope() {
        gTicksInModule.fetch_sub(1);
    }

    void Load() {
        Game::Attach(Services()); // the first call loads it
        HMODULE module = GetModuleHandleA(kModuleName);
        char path[MAX_PATH] {};
        if (module) {
            GetModuleFileNameA(module, path, sizeof(path));
        }
        Trace("game module: %s at %p", module ? path : "NOT LOADED", reinterpret_cast<void *>(module));
    }

    void SetReloadedListener(void (*listener)()) {
        gReloadedListener = listener;
    }

    void Init() {
        CheckAddresses();
        Game::InitLocalPlayer();
        Game::InitServerWorld();
        Game::InitCamera();
        Game::InitPortraitCamera();
        Game::InitPuppetAnimation();
        Game::InitNativePlayers();
        // The native mount steps check their functions' first bytes once, now: later, a call trace
        // (core/call_trace.h) hooking the same functions made them look foreign (2026-11-21).
        Game::NativeMount::Resolve();
        Game::InitShots(0);
        Game::InitMounts();
        Game::InitPvp();
        Game::InitHumanCamera();
        Features::Player::RegisterHooks();
        EnableHook(nullptr);
    }

    void Poll() {
        Game::PollFrame();
        ShowAddressNotice();
        const ULONGLONG now = GetTickCount64();
        if (now - gFlagPolledAt < kFlagPollMs) {
            return;
        }
        gFlagPolledAt = now;
#if AVATARMP_DEV
        const std::string flag = gProjectPath + "\\reload.flag";
        if (GetFileAttributesA(flag.c_str()) == INVALID_FILE_ATTRIBUTES) {
            return;
        }
        DeleteFileA(flag.c_str());
        Reload();
#endif
    }
} // namespace AvatarMP::Core::GameModule

extern "C" const PfnDliHook __pfnDliNotifyHook2 = AvatarMP::Core::GameModule::DelayLoadHook;
