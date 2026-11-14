#include <utils/safe_win32.h>

#define DIRECTINPUT_VERSION 0x0800
#include <dinput.h>

#include <MinHook.h>
#include <utils/hooking/hook_function.h>

#include "core/application.h"
#include "core/trace.h"

#include <cstring>
#include <mutex>
#include <string>
#include <unordered_set>

// The game reads its keyboard and mouse through DirectInput. An exclusive keyboard takes the keys
// for itself under Wine, so the window and the key state see almost none: the keyboard is made
// non-exclusive. While the overlay has the input, the game's devices read as idle, so typing in the
// chat does not move the character. The hooks sit on the system DirectInput's methods, found
// through devices of its own (both character sets).
namespace {
    using CreateDevice_t        = HRESULT(STDMETHODCALLTYPE *)(void *, REFGUID, void **, IUnknown *);
    using GetDeviceState_t      = HRESULT(STDMETHODCALLTYPE *)(void *, DWORD, void *);
    using GetDeviceData_t       = HRESULT(STDMETHODCALLTYPE *)(void *, DWORD, void *, DWORD *, DWORD);
    using SetCooperativeLevel_t = HRESULT(STDMETHODCALLTYPE *)(void *, HWND, DWORD);

    // Index 0: the ANSI interfaces, 1: the wide ones.
    CreateDevice_t gCreateDevice[2] {};
    GetDeviceState_t gGetDeviceState[2] {};
    GetDeviceData_t gGetDeviceData[2] {};
    SetCooperativeLevel_t gSetCooperativeLevel[2] {};

    std::mutex gDevicesMutex;
    std::unordered_set<void *> gKeyboards;
    std::unordered_set<void *> gMice;

    bool IsKeyboard(void *device) {
        std::lock_guard lock(gDevicesMutex);
        return gKeyboards.count(device) != 0;
    }

    bool IsGameDevice(void *device) {
        std::lock_guard lock(gDevicesMutex);
        return gKeyboards.count(device) != 0 || gMice.count(device) != 0;
    }

    bool OverlayWantsInput() {
        auto *app = AvatarMP::Core::gApplication.get();
        return app && app->IsInitialized() && app->OverlayWantsInput();
    }

    template <int V>
    HRESULT STDMETHODCALLTYPE CreateDevice(void *self, REFGUID guid, void **device, IUnknown *outer) {
        const HRESULT result = gCreateDevice[V](self, guid, device, outer);
        if (SUCCEEDED(result) && device && *device) {
            std::lock_guard lock(gDevicesMutex);
            if (IsEqualGUID(guid, GUID_SysKeyboard)) {
                gKeyboards.insert(*device);
                AvatarMP::Core::Trace("dinput: game keyboard %p (%s)", *device, V ? "wide" : "ansi");
            }
            else if (IsEqualGUID(guid, GUID_SysMouse)) {
                gMice.insert(*device);
                AvatarMP::Core::Trace("dinput: game mouse %p (%s)", *device, V ? "wide" : "ansi");
            }
        }
        return result;
    }

    template <int V>
    HRESULT STDMETHODCALLTYPE SetCooperativeLevel(void *device, HWND window, DWORD flags) {
        if (IsKeyboard(device)) {
            const DWORD shared = (flags & ~(DISCL_EXCLUSIVE | DISCL_NOWINKEY)) | DISCL_NONEXCLUSIVE;
            AvatarMP::Core::Trace("dinput: keyboard cooperative level %08lx made %08lx", flags, shared);
            flags = shared;
        }
        return gSetCooperativeLevel[V](device, window, flags);
    }

    template <int V>
    HRESULT STDMETHODCALLTYPE GetDeviceState(void *device, DWORD size, void *data) {
        const HRESULT result = gGetDeviceState[V](device, size, data);
        if (SUCCEEDED(result) && data && OverlayWantsInput() && IsGameDevice(device)) {
            std::memset(data, 0, size);
        }
        return result;
    }

    template <int V>
    HRESULT STDMETHODCALLTYPE GetDeviceData(void *device, DWORD size, void *data, DWORD *count, DWORD flags) {
        const HRESULT result = gGetDeviceData[V](device, size, data, count, flags);
        if (SUCCEEDED(result) && count && OverlayWantsInput() && IsGameDevice(device)) {
            *count = 0;
        }
        return result;
    }

    template <typename T>
    void Hook(void *target, T detour, T &original, const char *name) {
        const auto status = MH_CreateHook(target, reinterpret_cast<LPVOID>(detour), reinterpret_cast<void **>(&original));
        if (status != MH_OK && status != MH_ERROR_ALREADY_CREATED) {
            AvatarMP::Core::Trace("dinput: hook on %s failed (%d)", name, static_cast<int>(status));
        }
    }

    // Hooks one character set's methods, from an interface and a keyboard of its own.
    template <int V>
    void HookCharacterSet(decltype(&DirectInput8Create) create, REFIID interfaceId) {
        void *input = nullptr;
        if (FAILED(create(GetModuleHandleW(nullptr), DIRECTINPUT_VERSION, interfaceId, &input, nullptr)) || !input) {
            AvatarMP::Core::Trace("dinput: no %s interface", V ? "wide" : "ansi");
            return;
        }
        auto **inputTable = *reinterpret_cast<void ***>(input);
        void *keyboard    = nullptr;
        reinterpret_cast<CreateDevice_t>(inputTable[3])(input, GUID_SysKeyboard, &keyboard, nullptr);
        if (keyboard) {
            auto **deviceTable = *reinterpret_cast<void ***>(keyboard);
            // A method both character sets share is hooked once, by the first (the second
            // MH_CreateHook on it fails, harmlessly).
            Hook(deviceTable[9], &GetDeviceState<V>, gGetDeviceState[V], "GetDeviceState");
            Hook(deviceTable[10], &GetDeviceData<V>, gGetDeviceData[V], "GetDeviceData");
            Hook(deviceTable[13], &SetCooperativeLevel<V>, gSetCooperativeLevel[V], "SetCooperativeLevel");
            reinterpret_cast<IUnknown *>(keyboard)->Release();
        }
        Hook(inputTable[3], &CreateDevice<V>, gCreateDevice[V], "CreateDevice");
        reinterpret_cast<IUnknown *>(input)->Release();
    }
} // namespace

static InitFunction init(
    []() {
        // The system DirectInput, not the proxy that stands in for it in the game folder.
        wchar_t system[MAX_PATH] {};
        GetSystemDirectoryW(system, MAX_PATH);
        const HMODULE dinput = LoadLibraryW((std::wstring(system) + L"\\dinput8.dll").c_str());
        const auto create    = dinput ? reinterpret_cast<decltype(&DirectInput8Create)>(GetProcAddress(dinput, "DirectInput8Create")) : nullptr;
        if (!create) {
            AvatarMP::Core::Trace("dinput: system DirectInput not found");
            return;
        }
        HookCharacterSet<0>(create, IID_IDirectInput8A);
        HookCharacterSet<1>(create, IID_IDirectInput8W);
    },
    "DirectInput");
