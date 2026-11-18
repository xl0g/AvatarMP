#include <Windows.h>
#include <Unknwn.h>
#include <psapi.h>

#include <atomic>
#include <cstdio>
#include <string>

// Stands in for the system dinput8.dll in the game folder; the game's DirectInput8Create calls go
// to the real one. The AvatarMP client is loaded on the game's first such call, once the game is
// set up, from the folder named by avatarmp_path.txt beside this DLL (default: the AvatarMP folder
// beside it). With noclient.flag in that folder the client is not loaded. Every step is logged to
// avatarmp_proxy.log beside this DLL, along with the first exceptions once the client loads;
// noinit.flag loads the client without starting it.
namespace {
    using DirectInput8Create_t = HRESULT(WINAPI *)(HINSTANCE, DWORD, REFIID, LPVOID *, IUnknown *);
    DirectInput8Create_t gRealCreate = nullptr;
    HMODULE gSelf                    = nullptr;
    std::atomic_bool gClientRequested {false};

    std::wstring ModuleFolder(HMODULE module) {
        wchar_t path[MAX_PATH] {};
        GetModuleFileNameW(module, path, MAX_PATH);
        std::wstring folder = path;
        return folder.substr(0, folder.find_last_of(L"\\/"));
    }

    // Beside this DLL, else (a game folder Windows keeps read-only) in %TEMP%.
    std::wstring LogPath() {
        const std::wstring beside = ModuleFolder(gSelf) + L"\\avatarmp_proxy.log";
        FILE *probe               = nullptr;
        if (_wfopen_s(&probe, beside.c_str(), L"a") == 0 && probe) {
            fclose(probe);
            return beside;
        }
        wchar_t temp[MAX_PATH] {};
        GetTempPathW(MAX_PATH, temp);
        return std::wstring(temp) + L"avatarmp_proxy.log";
    }

    void Log(const char *format, ...) {
        static const std::wstring path = LogPath();
        FILE *file                     = nullptr;
        if (_wfopen_s(&file, path.c_str(), L"a") != 0 || !file) {
            return;
        }
        SYSTEMTIME now;
        GetLocalTime(&now);
        fprintf(file, "[%02d:%02d:%02d.%03d] [pid %lu tid %lu] ", now.wHour, now.wMinute, now.wSecond, now.wMilliseconds, GetCurrentProcessId(), GetCurrentThreadId());
        va_list args;
        va_start(args, format);
        vfprintf(file, format, args);
        va_end(args);
        fputc('\n', file);
        fclose(file);
    }

    std::string Narrow(const std::wstring &text) {
        const int length = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, nullptr, 0, nullptr, nullptr);
        std::string out(length > 0 ? length - 1 : 0, '\0');
        WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, out.data(), length, nullptr, nullptr);
        return out;
    }

    std::wstring ClientFolder() {
        const auto here     = ModuleFolder(gSelf);
        std::wstring folder = here + L"\\AvatarMP";
        const HANDLE file   = CreateFileW((here + L"\\avatarmp_path.txt").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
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

    std::atomic_int gExceptionsLogged {0};

    // The first exceptions raised in the process once the client starts loading, with their module.
    LONG CALLBACK LogException(EXCEPTION_POINTERS *info) {
        const auto code = info->ExceptionRecord->ExceptionCode;
        if (code == 0x406D1388 || code == DBG_PRINTEXCEPTION_C || code == 0x4001000A || gExceptionsLogged.fetch_add(1) >= 64) {
            return EXCEPTION_CONTINUE_SEARCH;
        }
        auto *address  = info->ExceptionRecord->ExceptionAddress;
        HMODULE module = nullptr;
        char name[MAX_PATH] {"?"};
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, static_cast<LPCSTR>(address), &module)) {
            GetModuleBaseNameA(GetCurrentProcess(), module, name, sizeof(name));
        }
        const auto &record = *info->ExceptionRecord;
        Log("exception %08lx at %p (%s+%llx) info %llx %llx", code, address, name, static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(address) - reinterpret_cast<uintptr_t>(module)),
            record.NumberParameters > 0 ? static_cast<unsigned long long>(record.ExceptionInformation[0]) : 0ull, record.NumberParameters > 1 ? static_cast<unsigned long long>(record.ExceptionInformation[1]) : 0ull);
        return EXCEPTION_CONTINUE_SEARCH;
    }

    using InitClient_t = void (*)(const wchar_t *);

    // No C++ objects here: __try cannot unwind them.
    DWORD CallInitClient(InitClient_t init, const wchar_t *folder) {
        __try {
            init(folder);
            return 0;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {
            return GetExceptionCode();
        }
    }

    void LoadClient() {
        const auto folder = ClientFolder();
        if (GetFileAttributesW((folder + L"\\noclient.flag").c_str()) != INVALID_FILE_ATTRIBUTES) {
            Log("noclient.flag found in %s: the client is not loaded", Narrow(folder).c_str());
            return;
        }
        AddVectoredExceptionHandler(1, LogException);
        Log("loading %s\\AvatarMPClient.dll", Narrow(folder).c_str());
        SetDllDirectoryW(folder.c_str());
        const HMODULE client = LoadLibraryExW((folder + L"\\AvatarMPClient.dll").c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (!client) {
            Log("LoadLibrary failed: error %lu", GetLastError());
            return;
        }
        const auto init = reinterpret_cast<InitClient_t>(GetProcAddress(client, "InitClient"));
        if (!init) {
            Log("InitClient not exported");
            return;
        }
        if (GetFileAttributesW((folder + L"\\noinit.flag").c_str()) != INVALID_FILE_ATTRIBUTES) {
            Log("noinit.flag found: InitClient is not called");
            return;
        }
        Log("calling InitClient");
        if (const DWORD failure = CallInitClient(init, folder.c_str())) {
            Log("InitClient raised exception %08lx", failure);
            return;
        }
        Log("InitClient returned");
    }
} // namespace

extern "C" HRESULT WINAPI ProxyDirectInput8Create(HINSTANCE instance, DWORD version, REFIID riid, LPVOID *out, IUnknown *outer) {
    if (!gRealCreate) {
        wchar_t system[MAX_PATH] {};
        GetSystemDirectoryW(system, MAX_PATH);
        if (const HMODULE real = LoadLibraryW((std::wstring(system) + L"\\dinput8.dll").c_str())) {
            gRealCreate = reinterpret_cast<DirectInput8Create_t>(GetProcAddress(real, "DirectInput8Create"));
        }
        Log("DirectInput8Create: real dinput8 %s", gRealCreate ? "found" : "NOT found");
    }
    if (!gClientRequested.exchange(true)) {
        LoadClient();
    }
    return gRealCreate ? gRealCreate(instance, version, riid, out, outer) : E_FAIL;
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        gSelf = instance;
        DisableThreadLibraryCalls(instance);
        wchar_t exe[MAX_PATH] {};
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        Log("attached to %s", Narrow(exe).c_str());
    }
    return TRUE;
}
