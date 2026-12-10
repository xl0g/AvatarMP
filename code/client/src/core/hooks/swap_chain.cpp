#include "core/profile.h"
#include <utils/safe_win32.h>

#include <d3d12.h>
#include <dxgi1_4.h>

#include <MinHook.h>
#include <graphics/backend/d3d12.h>
#include <graphics/renderer.h>
#include <external/imgui/wrapper.h>
#include <logging/logger.h>

#include "shared/streamed_assets_policy.h"
#include <utils/hooking/hook_function.h>

#include "core/application.h"
#include "core/dump.h"
#include "core/trace.h"
#include "core/web_guard.h"

#include "shared/constants.h"
#include "shared/version.h"

#include <atomic>
#include <cstdio>
#include <cstdint>
#include <intrin.h>

// Snowdrop renders with D3D12 only. The client starts the Framework on the game's own device, swap
// chain and the direct queue that swap chain presents on, a few frames in (past the first,
// short-lived swap chains). The queue is the one the game created the swap chain with when the
// client saw it happen, else the last direct queue the presenting thread submitted to. All the
// methods are found through the vtables of a throwaway factory, device and swap chain.
namespace {
    using Present_t                = HRESULT(STDMETHODCALLTYPE *)(IDXGISwapChain3 *, UINT, UINT);
    using Present1_t               = HRESULT(STDMETHODCALLTYPE *)(IDXGISwapChain3 *, UINT, UINT, const DXGI_PRESENT_PARAMETERS *);
    using GetCurrentBackBufferIndex_t = UINT(STDMETHODCALLTYPE *)(IDXGISwapChain3 *);
    using ExecuteCommandLists_t    = void(STDMETHODCALLTYPE *)(ID3D12CommandQueue *, UINT, ID3D12CommandList *const *);
    using CreateSwapChain_t        = HRESULT(STDMETHODCALLTYPE *)(IDXGIFactory *, IUnknown *, DXGI_SWAP_CHAIN_DESC *, IDXGISwapChain **);
    using CreateSwapChainForHwnd_t = HRESULT(STDMETHODCALLTYPE *)(IDXGIFactory2 *, IUnknown *, HWND, const DXGI_SWAP_CHAIN_DESC1 *, const DXGI_SWAP_CHAIN_FULLSCREEN_DESC *, IDXGIOutput *, IDXGISwapChain1 **);
    Present_t Present_original                               = nullptr;
    Present1_t Present1_original                             = nullptr;
    GetCurrentBackBufferIndex_t GetCurrentBackBufferIndex_original = nullptr;
    ExecuteCommandLists_t ExecuteCommandLists_original       = nullptr;
    CreateSwapChain_t CreateSwapChain_original               = nullptr;
    CreateSwapChainForHwnd_t CreateSwapChainForHwnd_original = nullptr;

    // The loading screen covers the game from this frame on: 120 frames (5 s) showed the game's own boot
    // screens first (2026-12-09). The game keeps the one swap chain it presents with from its first frame,
    // and a later one is followed (FollowSwapChain).
    constexpr int kStartFrame = 3;

    // The web views drawn under a guard: a fault there (the F6 panel crashed the game under Proton)
    // turns the panel off for the session instead of ending the game.
    DWORD gWebFault = 0;
    void *gWebFaultAt = nullptr;
    int RecordWebFault(EXCEPTION_POINTERS *e) {
        gWebFault   = e->ExceptionRecord->ExceptionCode;
        gWebFaultAt = e->ExceptionRecord->ExceptionAddress;
        return EXCEPTION_EXECUTE_HANDLER;
    }
    bool RenderWebGuarded(Framework::GUI::Manager *web) {
        __try {
            web->Render();
            return true;
        }
        __except (RecordWebFault(GetExceptionInformation())) {
            return false;
        }
    }
    bool RenderImGui(AvatarMP::Core::Application *app) {
        const auto result = app->GetImGUI()->Render();
        if (!result) {
            static bool reported = false;
            if (!reported) {
                AvatarMP::Core::Trace("ImGui render failed: %s", result.GetError().message.c_str());
                reported = true;
            }
        }
        return true;
    }
    bool RenderImGuiGuarded(AvatarMP::Core::Application *app) {
        __try {
            return RenderImGui(app);
        }
        __except (RecordWebFault(GetExceptionInformation())) {
            return false;
        }
    }

    // The last direct queue anything was submitted to. The game presents from another thread (through
    // Streamline) than the one submitting its frames.
    std::atomic<ID3D12CommandQueue *> gLastDirectQueue {nullptr};
    std::atomic<IUnknown *> gCreatedSwapChain {nullptr};
    std::atomic<ID3D12CommandQueue *> gCreatedSwapChainQueue {nullptr};
    bool gStartFailed = false;
    int gFrames       = 0;

    // The hooked functions, to check that their hooks stay in place.
    struct HookedTarget {
        const char *name;
        void *address;
    };
    HookedTarget gTargets[8];
    int gTargetCount = 0;

    // A protection or overlay that writes the original bytes back removes a hook without a word:
    // put it back, and say so.
    void CheckHooks() {
        for (int i = 0; i < gTargetCount; ++i) {
            const auto *code = static_cast<const uint8_t *>(gTargets[i].address);
            if (code[0] != 0xE9) {
                AvatarMP::Core::Trace("hook on %s was removed (first byte %02x): putting it back", gTargets[i].name, code[0]);
                MH_DisableHook(gTargets[i].address);
                const auto status = MH_EnableHook(gTargets[i].address);
                AvatarMP::Core::Trace("hook on %s %s (first byte now %02x)", gTargets[i].name, status == MH_OK ? "restored" : "NOT restored", code[0]);
            }
        }
    }

    // Submissions per direct queue, traced every few seconds: whether the game still renders, and where.
    void CountSubmission(ID3D12CommandQueue *queue) {
        struct Count {
            ID3D12CommandQueue *queue;
            int submissions;
        };
        static Count counts[8];
        static int queues            = 0;
        static ULONGLONG lastReport  = 0;
        static SRWLOCK lock          = SRWLOCK_INIT;
        AcquireSRWLockExclusive(&lock);
        int i = 0;
        while (i < queues && counts[i].queue != queue) {
            ++i;
        }
        if (i == queues && queues < 8) {
            counts[queues++] = {queue, 0};
        }
        if (i < queues) {
            ++counts[i].submissions;
        }
        if (const ULONGLONG now = GetTickCount64(); now - lastReport >= 5000) {
            lastReport = now;
            CheckHooks();
            for (int j = 0; j < queues; ++j) {
                AvatarMP::Core::Trace("queue %p: %d submissions in 5 s", counts[j].queue, counts[j].submissions);
                counts[j].submissions = 0;
            }
        }
        ReleaseSRWLockExclusive(&lock);
    }

    void STDMETHODCALLTYPE ExecuteCommandLists(ID3D12CommandQueue *queue, UINT count, ID3D12CommandList *const *lists) {
        if (queue->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_DIRECT) {
            gLastDirectQueue = queue;
            CountSubmission(queue);
        }
        ExecuteCommandLists_original(queue, count, lists);
    }

    void RememberSwapChain(IUnknown *device, IUnknown *swapChain) {
        ID3D12CommandQueue *queue = nullptr;
        if (swapChain && device && SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&queue)))) {
            gCreatedSwapChainQueue = queue;
            gCreatedSwapChain      = swapChain;
            queue->Release();
            AvatarMP::Core::Trace("game swap chain %p created on queue %p", swapChain, queue);
        }
    }

    HRESULT STDMETHODCALLTYPE CreateSwapChain(IDXGIFactory *factory, IUnknown *device, DXGI_SWAP_CHAIN_DESC *desc, IDXGISwapChain **swapChain) {
        const HRESULT result = CreateSwapChain_original(factory, device, desc, swapChain);
        if (SUCCEEDED(result) && swapChain) {
            RememberSwapChain(device, *swapChain);
        }
        return result;
    }

    HRESULT STDMETHODCALLTYPE CreateSwapChainForHwnd(IDXGIFactory2 *factory, IUnknown *device, HWND window, const DXGI_SWAP_CHAIN_DESC1 *desc, const DXGI_SWAP_CHAIN_FULLSCREEN_DESC *fullscreen, IDXGIOutput *output, IDXGISwapChain1 **swapChain) {
        const HRESULT result = CreateSwapChainForHwnd_original(factory, device, window, desc, fullscreen, output, swapChain);
        if (SUCCEEDED(result) && swapChain) {
            RememberSwapChain(device, *swapChain);
        }
        return result;
    }

    // The queue a swap chain presents on, as well as the client can tell.
    ID3D12CommandQueue *PresentQueue(IDXGISwapChain3 *swapChain, const char *&source) {
        IUnknown *identity = nullptr;
        swapChain->QueryInterface(IID_PPV_ARGS(&identity));
        if (identity) {
            identity->Release();
        }
        if (auto *created = gCreatedSwapChain.load(); created && (created == swapChain || created == identity)) {
            source = "creation";
            return gCreatedSwapChainQueue.load();
        }
        source = "last submission";
        return gLastDirectQueue.load();
    }

    void StartApplication(IDXGISwapChain3 *swapChain) {
        AvatarMP::Core::WebGuard::Install();
        const char *source = nullptr;
        auto *queue        = PresentQueue(swapChain, source);
        static bool reported = false;
        if (!queue) {
            if (!reported) {
                AvatarMP::Core::Trace("cannot start yet: no direct queue seen");
                reported = true;
            }
            return;
        }
        ID3D12Device *device = nullptr;
        if (FAILED(swapChain->GetDevice(IID_PPV_ARGS(&device)))) {
            if (!reported) {
                AvatarMP::Core::Trace("cannot start: the swap chain gives no D3D12 device");
                reported = true;
            }
            return;
        }
        DXGI_SWAP_CHAIN_DESC desc {};
        swapChain->GetDesc(&desc);

        Framework::Graphics::RendererConfiguration renderer {};
        renderer.backend            = Framework::Graphics::RendererBackend::BACKEND_D3D_12;
        renderer.platform           = Framework::Graphics::PlatformBackend::PLATFORM_WIN32;
        renderer.windowHandle       = desc.OutputWindow;
        renderer.d3d12.device       = device;
        renderer.d3d12.swapchain    = swapChain;
        renderer.d3d12.commandQueue = queue;

        Framework::Integrations::Client::InstanceOptions opts;
        opts.useRenderer     = true;
        opts.useImGUI        = true;
        opts.usePresence     = false;
        opts.rendererOptions = renderer;
        opts.gameName        = AvatarMP::Shared::kGameName;
        opts.gameVersion     = AvatarMP::Shared::kGameVersion;
        opts.modSlug         = AvatarMP::Shared::kModSlug;
        opts.modVersion      = AvatarMP::Version::rel;
#ifdef AVATARMP_RPC_IDENTIFIER_SALT
        opts.rpcIdentifierSalt = AVATARMP_RPC_IDENTIFIER_SALT;
#endif
        // The server's props/ and mods/ asset paks, checked as the server built them (docs/design/streamed_assets.md):
        // in every build (it sat under the salt's #ifdef: without a salt, paks were announced unchecked).
        opts.assetPakPolicy = std::make_shared<AvatarMP::Shared::StreamedAssetPolicy>();
        // A first download over 500 MB waits for the player's OK (the Server tab of the menu, F8; L5).
        opts.assetConsentThreshold = 500ull * 1024 * 1024;

        AvatarMP::Core::Trace("starting the Framework client: swap chain %p (%u buffers, %ux%u), window %p, queue %p from %s", swapChain, desc.BufferCount, desc.BufferDesc.Width, desc.BufferDesc.Height, desc.OutputWindow, queue, source);
        AvatarMP::Core::gApplication = std::make_unique<AvatarMP::Core::Application>();
        if (const auto result = AvatarMP::Core::gApplication->Init(opts); !result) {
            Framework::Logging::GetLogger("AvatarMP")->error("Failed to initialize the client: {}", result.GetError().message);
            AvatarMP::Core::gApplication.reset();
            gStartFailed = true;
        }
        else {
            AvatarMP::Core::gApplication->AttachWindow(desc.OutputWindow);
        }
        device->Release();
        AvatarMP::Core::Trace("Framework client %s", gStartFailed ? "FAILED" : "started");
    }

    // Follows a swap chain the game recreated, and says every few seconds what the client draws on.
    void FollowSwapChain(AvatarMP::Core::Application *app, IDXGISwapChain3 *swapChain) {
        auto *backend = app->GetRenderer() ? app->GetRenderer()->GetD3D12Backend() : nullptr;
        if (!backend) {
            return;
        }
        if (backend->GetSwapChain() != swapChain) {
            AvatarMP::Core::Trace("swap chain changed: %p -> %p", backend->GetSwapChain(), swapChain);
            backend->SetSwapChain(swapChain);
        }
        static ULONGLONG lastReport = 0;
        if (const ULONGLONG now = GetTickCount64(); now - lastReport >= 5000) {
            lastReport         = now;
            const char *source = nullptr;
            auto *queue        = PresentQueue(swapChain, source);
            static uint64_t lastExceptions = 0;
            const uint64_t exceptions      = AvatarMP::Core::ExceptionsRaised();
            AvatarMP::Core::Trace("frame %d: swap chain %p, presenting queue %p (%s), overlay queue %p%s, %llu exceptions in 5 s", gFrames, swapChain, queue, source, backend->GetCommandQueue(),
                queue && queue != backend->GetCommandQueue() ? " - MISMATCH" : "", static_cast<unsigned long long>(exceptions - lastExceptions));
            lastExceptions = exceptions;
            AvatarMP::Core::Trace("time in 5 s: %s", AvatarMP::Core::ProfileReport().c_str());
        }
    }

    // With dump.flag in the client folder, the game image is dumped once its code is unpacked: by
    // the time it presents frames.
    void DumpIfAsked() {
        static bool checked = false;
        if (checked) {
            return;
        }
        checked         = true;
        const auto flag = AvatarMP::Core::gProjectPath + "\\dump.flag";
        if (GetFileAttributesA(flag.c_str()) != INVALID_FILE_ATTRIBUTES) {
            AvatarMP::Core::DumpGameImage(AvatarMP::Core::gProjectPath + "\\afop_dump.exe");
            DeleteFileA(flag.c_str());
        }
    }

    // Each way the game presents, the first time it is seen: the swap chain, the method and the caller.
    void TracePresentPath(IDXGISwapChain3 *swapChain, const char *method, void *caller) {
        struct Path {
            void *swapChain;
            const char *method;
            void *caller;
        };
        static Path seen[16];
        static int count = 0;
        for (int i = 0; i < count; ++i) {
            if (seen[i].swapChain == swapChain && seen[i].method == method && seen[i].caller == caller) {
                return;
            }
        }
        if (count == 16) {
            return;
        }
        seen[count++] = {swapChain, method, caller};
        char from[128], vtable[128];
        AvatarMP::Core::DescribeAddress(caller, from, sizeof(from));
        AvatarMP::Core::DescribeAddress(*reinterpret_cast<void **>(swapChain), vtable, sizeof(vtable));
        AvatarMP::Core::Trace("%s on swap chain %p (vtable %s) from %s, frame %d", method, swapChain, vtable, from, gFrames);
    }

    void OnPresent(IDXGISwapChain3 *swapChain) {
        {
            static LARGE_INTEGER last {};
            LARGE_INTEGER now;
            QueryPerformanceCounter(&now);
            if (last.QuadPart) {
                AvatarMP::Core::ProfileAdd(AvatarMP::Core::ProfileSlot::Frame, now.QuadPart - last.QuadPart);
            }
            last = now;
        }
        DumpIfAsked();
        if (!AvatarMP::Core::gApplication && !gStartFailed && ++gFrames >= kStartFrame) {
            StartApplication(swapChain);
        }
        if (auto *app = AvatarMP::Core::gApplication.get(); app && app->IsInitialized()) {
            ++gFrames;
            FollowSwapChain(app, swapChain);
            app->FlushInput();
            {
                AvatarMP::Core::ProfileScope scope(AvatarMP::Core::ProfileSlot::Update);
                AvatarMP::Core::WebGuard::EnterPump();
                app->Update();
                AvatarMP::Core::WebGuard::LeavePump();
                AvatarMP::Core::WebGuard::Rearm(app->GetWebManager());
            }
            {
                AvatarMP::Core::ProfileScope scope(AvatarMP::Core::ProfileSlot::Render);
                app->Render();
            }
            // The overlay goes on the back buffer about to be presented, recorded and submitted on
            // the game's queue after its frame.
            if (auto *backend = app->GetRenderer()->GetD3D12Backend()) {
                AvatarMP::Core::ProfileScope scope(AvatarMP::Core::ProfileSlot::Overlay);
                backend->Begin();
                // The web views' textures (CEF's paints uploaded) into the overlay's command list, which
                // only records between Begin and End: uploaded before Begin, the copy went into a closed
                // list, the page never showed and the GPU froze the game (2026-11-29).
                if (auto *web = app->GetWebManager(); web && !RenderWebGuarded(web)) {
                    char why[128];
                    std::snprintf(why, sizeof(why), "exception %08lx at %p while uploading its page", gWebFault, gWebFaultAt);
                    app->DisableWebUi(why);
                }
                if (!RenderImGuiGuarded(app)) {
                    char why[128];
                    std::snprintf(why, sizeof(why), "exception %08lx at %p while drawing the overlay", gWebFault, gWebFaultAt);
                    app->DisableWebUi(why);
                }
                backend->End();
            }
        }
    }

    HRESULT STDMETHODCALLTYPE Present(IDXGISwapChain3 *swapChain, UINT syncInterval, UINT flags) {
        TracePresentPath(swapChain, "Present", _ReturnAddress());
        OnPresent(swapChain);
        return Present_original(swapChain, syncInterval, flags);
    }

    UINT STDMETHODCALLTYPE GetCurrentBackBufferIndex(IDXGISwapChain3 *swapChain) {
        TracePresentPath(swapChain, "GetCurrentBackBufferIndex", _ReturnAddress());
        return GetCurrentBackBufferIndex_original(swapChain);
    }

    HRESULT STDMETHODCALLTYPE Present1(IDXGISwapChain3 *swapChain, UINT syncInterval, UINT flags, const DXGI_PRESENT_PARAMETERS *parameters) {
        TracePresentPath(swapChain, "Present1", _ReturnAddress());
        OnPresent(swapChain);
        return Present1_original(swapChain, syncInterval, flags, parameters);
    }

    // Reads the vtables of a device, queue and swap chain made on a hidden window.
    bool FindTargets(void *&present, void *&present1, void *&getCurrentBackBufferIndex, void *&executeCommandLists, void *&createSwapChain, void *&createSwapChainForHwnd) {
        using AvatarMP::Core::Trace;
        Trace("probe: window");
        WNDCLASSEXW wc {sizeof(wc)};
        wc.lpfnWndProc   = DefWindowProcW;
        wc.hInstance     = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"AvatarMPProbe";
        RegisterClassExW(&wc);
        HWND window = CreateWindowExW(0, wc.lpszClassName, L"", WS_OVERLAPPEDWINDOW, 0, 0, 64, 64, nullptr, nullptr, wc.hInstance, nullptr);

        bool found                = false;
        IDXGIFactory4 *factory    = nullptr;
        ID3D12Device *device      = nullptr;
        ID3D12CommandQueue *queue = nullptr;
        IDXGISwapChain1 *swap     = nullptr;
        Trace("probe: factory and device");
        if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) && SUCCEEDED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)))) {
            Trace("probe: queue");
            D3D12_COMMAND_QUEUE_DESC queueDesc {};
            queueDesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
            if (SUCCEEDED(device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&queue)))) {
                DXGI_SWAP_CHAIN_DESC1 swapDesc {};
                swapDesc.BufferCount      = 2;
                swapDesc.Format           = DXGI_FORMAT_R8G8B8A8_UNORM;
                swapDesc.BufferUsage      = DXGI_USAGE_RENDER_TARGET_OUTPUT;
                swapDesc.SwapEffect       = DXGI_SWAP_EFFECT_FLIP_DISCARD;
                swapDesc.SampleDesc.Count = 1;
                Trace("probe: swap chain");
                if (SUCCEEDED(factory->CreateSwapChainForHwnd(queue, window, &swapDesc, nullptr, nullptr, &swap))) {
                    present                = (*reinterpret_cast<void ***>(swap))[8];
                    present1               = (*reinterpret_cast<void ***>(swap))[22];
                    IDXGISwapChain3 *swap3 = nullptr;
                    if (SUCCEEDED(swap->QueryInterface(IID_PPV_ARGS(&swap3)))) {
                        getCurrentBackBufferIndex = (*reinterpret_cast<void ***>(swap3))[36];
                        swap3->Release();
                    }
                    executeCommandLists    = (*reinterpret_cast<void ***>(queue))[10];
                    createSwapChain        = (*reinterpret_cast<void ***>(factory))[10];
                    createSwapChainForHwnd = (*reinterpret_cast<void ***>(factory))[15];
                    found               = true;
                }
            }
        }
        if (swap) swap->Release();
        if (queue) queue->Release();
        if (device) device->Release();
        if (factory) factory->Release();
        DestroyWindow(window);
        UnregisterClassW(wc.lpszClassName, wc.hInstance);
        char presentAt[128], vtableAt[128];
        AvatarMP::Core::DescribeAddress(present, presentAt, sizeof(presentAt));
        AvatarMP::Core::DescribeAddress(present1, vtableAt, sizeof(vtableAt));
        Trace("probe: %s, Present at %s, Present1 at %s", found ? "done" : "FAILED", presentAt, vtableAt);
        return found;
    }
} // namespace

static InitFunction init(
    []() {
        void *present = nullptr, *present1 = nullptr, *getCurrentBackBufferIndex = nullptr, *executeCommandLists = nullptr, *createSwapChain = nullptr, *createSwapChainForHwnd = nullptr;
        if (!FindTargets(present, present1, getCurrentBackBufferIndex, executeCommandLists, createSwapChain, createSwapChainForHwnd)) {
            Framework::Logging::GetLogger("AvatarMP")->error("D3D12 probe failed: the client will not start");
            return;
        }
        gTargets[gTargetCount++] = {"Present", present};
        gTargets[gTargetCount++] = {"Present1", present1};
        if (getCurrentBackBufferIndex) {
            gTargets[gTargetCount++] = {"GetCurrentBackBufferIndex", getCurrentBackBufferIndex};
        }
        gTargets[gTargetCount++] = {"ExecuteCommandLists", executeCommandLists};
        MH_CreateHook(present, reinterpret_cast<LPVOID>(Present), reinterpret_cast<void **>(&Present_original));
        MH_CreateHook(present1, reinterpret_cast<LPVOID>(Present1), reinterpret_cast<void **>(&Present1_original));
        if (getCurrentBackBufferIndex) {
            MH_CreateHook(getCurrentBackBufferIndex, reinterpret_cast<LPVOID>(GetCurrentBackBufferIndex), reinterpret_cast<void **>(&GetCurrentBackBufferIndex_original));
        }
        MH_CreateHook(executeCommandLists, reinterpret_cast<LPVOID>(ExecuteCommandLists), reinterpret_cast<void **>(&ExecuteCommandLists_original));
        MH_CreateHook(createSwapChain, reinterpret_cast<LPVOID>(CreateSwapChain), reinterpret_cast<void **>(&CreateSwapChain_original));
        MH_CreateHook(createSwapChainForHwnd, reinterpret_cast<LPVOID>(CreateSwapChainForHwnd), reinterpret_cast<void **>(&CreateSwapChainForHwnd_original));
    },
    "SwapChain");
