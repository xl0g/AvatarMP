#include <Windows.h>
#include <Unknwn.h>

#include <string>

// Stands in for the system dinput8.dll in the game folder. The game's own DirectInput8Create calls
// go to the real one; on load, the AvatarMP client is loaded from the folder named by
// avatarmp_path.txt beside this DLL (default: the AvatarMP folder beside it).
namespace {
    using DirectInput8Create_t = HRESULT(WINAPI *)(HINSTANCE, DWORD, REFIID, LPVOID *, IUnknown *);
    DirectInput8Create_t gRealCreate = nullptr;
    HMODULE gSelf                    = nullptr;

    std::wstring ModuleFolder(HMODULE module) {
        wchar_t path[MAX_PATH] {};
        GetModuleFileNameW(module, path, MAX_PATH);
        std::wstring folder = path;
        return folder.substr(0, folder.find_last_of(L"\\/"));
    }

    std::wstring ClientFolder() {
        const auto here = ModuleFolder(gSelf);
        std::wstring folder = here + L"\\AvatarMP";
        const HANDLE file = CreateFileW((here + L"\\avatarmp_path.txt").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        if (file != INVALID_HANDLE_VALUE) {
            char buffer[MAX_PATH] {};
            DWORD read = 0;
            if (ReadFile(file, buffer, sizeof(buffer) - 1, &read, nullptr) && read > 0) {
                std::string text(buffer, read);
                text.erase(text.find_last_not_of(" \r\n\t") + 1);
                if (!text.empty()) {
                    const int length = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, nullptr, 0);
                    folder.resize(length - 1);
                    MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, folder.data(), length);
                }
            }
            CloseHandle(file);
        }
        return folder;
    }

    DWORD WINAPI LoadClient(LPVOID) {
        const auto folder = ClientFolder();
        SetDllDirectoryW(folder.c_str());
        const HMODULE client = LoadLibraryExW((folder + L"\\AvatarMPClient.dll").c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (!client) {
            MessageBoxW(nullptr, (L"Could not load AvatarMPClient.dll from\n" + folder).c_str(), L"AvatarMP", MB_ICONERROR);
            return 1;
        }
        using InitClient_t = void (*)(const wchar_t *);
        if (const auto init = reinterpret_cast<InitClient_t>(GetProcAddress(client, "InitClient"))) {
            init(folder.c_str());
        }
        return 0;
    }
} // namespace

extern "C" HRESULT WINAPI ProxyDirectInput8Create(HINSTANCE instance, DWORD version, REFIID riid, LPVOID *out, IUnknown *outer) {
    if (!gRealCreate) {
        wchar_t system[MAX_PATH] {};
        GetSystemDirectoryW(system, MAX_PATH);
        if (const HMODULE real = LoadLibraryW((std::wstring(system) + L"\\dinput8.dll").c_str())) {
            gRealCreate = reinterpret_cast<DirectInput8Create_t>(GetProcAddress(real, "DirectInput8Create"));
        }
    }
    return gRealCreate ? gRealCreate(instance, version, riid, out, outer) : E_FAIL;
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        gSelf = instance;
        DisableThreadLibraryCalls(instance);
        // Not from DllMain itself: loading the client takes the loader lock.
        if (const HANDLE thread = CreateThread(nullptr, 0, LoadClient, nullptr, 0, nullptr)) {
            CloseHandle(thread);
        }
    }
    return TRUE;
}
