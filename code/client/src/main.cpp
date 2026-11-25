#include <utils/safe_win32.h>

#include "core/application.h"
#include "core/baseline_save.h"
#include "core/crash.h"
#include "core/game_module.h"
#include "core/trace.h"
#include "game/session_start.h"

#include <MinHook.h>
#include <logging/logger.h>
#include <utils/hooking/hook_function.h>
#include <utils/hooking/hooking.h>
#include <utils/string_utils.h>

// Called by the loader (code/proxy) once the client DLL is in the game process.
extern "C" void __declspec(dllexport) InitClient(const wchar_t *projectPath) {
    using AvatarMP::Core::Trace;
    AvatarMP::Core::gProjectPath = Framework::Utils::StringUtils::WideToNormal(projectPath);
    AvatarMP::Core::InstallExceptionTrace();
    Trace("InitClient: %s", AvatarMP::Core::gProjectPath.c_str());
    // Minidumps and breadcrumbs (docs/design/crash_diagnostics.md).
    AvatarMP::Core::Crash::Install();
    // Before the game reads its save, however it was started (core/baseline_save.h).
    AvatarMP::Core::InstallBaselineSave();

    Framework::Logging::GetInstance()->SetLogName("AvatarMP");
    Framework::Logging::GetInstance()->SetLogFolder(fmt::format("{}\\logs", AvatarMP::Core::gProjectPath));
    Framework::Logging::GetLogger("AvatarMP")->info("Client loaded from {}", AvatarMP::Core::gProjectPath);
    Trace("logger ready");

    MH_Initialize();
    hook::set_base();
    Trace("MinHook ready");
    // The game module (AvatarMPGame.dll) before anything calls it: the session start below does.
    AvatarMP::Core::GameModule::Load();
    // At once, before the game shows its boot screens: they are skipped from its frame update.
    AvatarMP::Game::InitSessionStart();

    InitFunction::RunAll();
    Trace("init functions done");
    MH_EnableHook(MH_ALL_HOOKS);
    Trace("hooks enabled");
}
