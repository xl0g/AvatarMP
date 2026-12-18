#include <utils/safe_win32.h>

#include "core_services.h"
#include "../asset_override.h"
#include "../customization.h"
#include "../map_teleport.h"

#include "core/checks.h"
#include "core/crash.h"
#include "core/live_console.h"
#include "core/profile.h"
#include "core/project_path.h"
#include "core/test_switches.h"
#include "core/trace.h"
#include "game/clothes_catalog.h"
#include "game/human_look.h"
#include "game/map_blips.h"
#include "game/notifications.h"
#include "game/session_guard.h"
#include "game/toggles.h"
#include "game/server_world.h"
#include "game/forms.h"
#include "sdk/patterns.h"

#include <MinHook.h>

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <string>

// The game module's side of core_services.h: the core functions the game code calls (Core::Trace,
// Checks::Record, ProfileAdd, ...) and MinHook's, each forwarded to the core. Before Attach (or if
// a call comes from another thread while the module is reloaded), they do nothing.
namespace {
    std::atomic<const AvatarMP::Game::CoreServices *> gServices {nullptr};

    const AvatarMP::Game::CoreServices *Services() {
        return gServices.load(std::memory_order_acquire);
    }
} // namespace

namespace AvatarMP::Core {
    std::string gProjectPath;

    bool SyncStatsText(int seconds, char *out, size_t size) {
        const auto *s = Services();
        if (!s || s->version < 4 || !s->syncStats || !size) {
            return false;
        }
        s->syncStats(seconds, out, size);
        return true;
    }

    void WebUi(int mode) {
        if (const auto *s = Services(); s && s->webUi) {
            s->webUi(mode);
        }
    }

    void Trace(const char *format, ...) {
        const auto *s = Services();
        if (!s) {
            return;
        }
        char text[4096];
        va_list args;
        va_start(args, format);
        std::vsnprintf(text, sizeof(text), format, args);
        va_end(args);
        s->trace(text);
    }

    void DescribeAddress(const void *address, char *out, size_t size) {
        if (const auto *s = Services()) {
            s->describeAddress(address, out, size);
            return;
        }
        std::snprintf(out, size, "%p", address);
    }

    void Crumb(const char *tag, uintptr_t a, uintptr_t b) {
        if (const auto *s = Services()) {
            s->crumb(tag, a, b);
        }
    }

    // Before Attach: handled, as every guarded call was before strict mode.
    int ExceptFilter(void *exceptionPointers, const char *file, int line) {
        const auto *s = Services();
        return s ? s->exceptFilter(exceptionPointers, file, line) : EXCEPTION_EXECUTE_HANDLER;
    }

    void SetStrictMode(bool on) {
        if (const auto *s = Services()) {
            s->setStrictMode(on);
        }
    }

    void ProfileAdd(ProfileSlot slot, int64_t ticks) {
        if (const auto *s = Services()) {
            s->profileAdd(static_cast<int>(slot), ticks);
        }
    }

    namespace Checks {
        void Record(const char *name, bool pass, float badness, const char *detailFormat, ...) {
            const auto *s = Services();
            if (!s) {
                return;
            }
            char detail[1024];
            va_list args;
            va_start(args, detailFormat);
            std::vsnprintf(detail, sizeof(detail), detailFormat, args);
            va_end(args);
            s->checkRecord(name, pass, badness, detail);
        }
    } // namespace Checks
} // namespace AvatarMP::Core

namespace AvatarMP::Game {
    // The save guard stays in the core (never unloaded): these reach it.
    void SilencePersistence(uintptr_t pc) {
        if (const auto *s = Services()) {
            s->silencePersistence(pc);
        }
    }
    void UnsilencePersistence(uintptr_t pc) {
        if (const auto *s = Services()) {
            s->unsilencePersistence(pc);
        }
    }

    void Attach(const CoreServices *services) {
        if (!services || services->version < kCoreServicesMinVersion) {
            return;
        }
        Core::gProjectPath = services->projectPath;
        gServices.store(services, std::memory_order_release);
        // The module's own link time (its PE header), to tell builds apart in the trace.
        HMODULE self = nullptr;
        GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCSTR>(&Attach), &self);
        const auto *dos = reinterpret_cast<const IMAGE_DOS_HEADER *>(self);
        const auto *nt  = reinterpret_cast<const IMAGE_NT_HEADERS64 *>(reinterpret_cast<const uint8_t *>(self) + dos->e_lfanew);
        Core::Trace("game module attached (linked at %08lx)", static_cast<unsigned long>(nt->FileHeader.TimeDateStamp));
        // Every game address it uses, checked once per load: a game update is a list of names here.
        SDK::ReportAddresses("game module");
    }

    int AddressFailures(char *out, size_t size) {
        const std::string report = SDK::AddressReport();
        if (out && size) {
            std::snprintf(out, size, "%s", report.c_str());
        }
        return SDK::AddressFailureCount();
    }

    std::atomic_bool &Toggle(ToggleId id) {
        return ToggleOf(id);
    }

    // Hooks the module sets up itself, on its first frame after each load: unlike the core's Init list
        // they need no core rebuild (no game restart). Each enables its own hooks.
    void ModuleInits() {
        static bool done = false;
        if (done) {
            return;
        }
        done = true;
        InitAssetOverrides();
    }

    void PollFrame() {
        ModuleInits();
        Core::TestSwitches::Poll();
        Core::LiveConsole::Poll();
        HumanPlayerFrame();
        FormsFrame();
        CustomizationFrame();
        MapTeleportFrame();
        ClothesCatalogFrame();
        RestoreHumanAfterReload();
        NotificationsFrame();
        MapBlipsFrame();
    }
} // namespace AvatarMP::Game

extern "C" {
MH_STATUS WINAPI MH_CreateHook(LPVOID target, LPVOID detour, LPVOID *original) {
    const auto *s = Services();
    return s ? static_cast<MH_STATUS>(s->createHook(target, detour, original)) : MH_ERROR_NOT_INITIALIZED;
}
MH_STATUS WINAPI MH_EnableHook(LPVOID target) {
    const auto *s = Services();
    return s ? static_cast<MH_STATUS>(s->enableHook(target)) : MH_ERROR_NOT_INITIALIZED;
}
MH_STATUS WINAPI MH_DisableHook(LPVOID target) {
    const auto *s = Services();
    return s ? static_cast<MH_STATUS>(s->disableHook(target)) : MH_ERROR_NOT_INITIALIZED;
}
MH_STATUS WINAPI MH_RemoveHook(LPVOID target) {
    const auto *s = Services();
    return s ? static_cast<MH_STATUS>(s->removeHook(target)) : MH_ERROR_NOT_INITIALIZED;
}
}
