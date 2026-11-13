#include <utils/safe_win32.h>

#include "core/application.h"

#include <MinHook.h>
#include <logging/logger.h>
#include <utils/hooking/hook_function.h>
#include <utils/hooking/hooking.h>
#include <utils/string_utils.h>

// Called by the loader (code/proxy) once the client DLL is in the game process.
extern "C" void __declspec(dllexport) InitClient(const wchar_t *projectPath) {
    AvatarMP::Core::gProjectPath = Framework::Utils::StringUtils::WideToNormal(projectPath);
    Framework::Logging::GetInstance()->SetLogName("AvatarMP");
    Framework::Logging::GetInstance()->SetLogFolder(fmt::format("{}\\logs", AvatarMP::Core::gProjectPath));
    Framework::Logging::GetLogger("AvatarMP")->info("Client loaded from {}", AvatarMP::Core::gProjectPath);

    MH_Initialize();
    hook::set_base();

    InitFunction::RunAll();
    MH_EnableHook(MH_ALL_HOOKS);
}
