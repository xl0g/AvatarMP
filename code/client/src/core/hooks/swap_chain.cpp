#include <utils/safe_win32.h>

#include <d3d12.h>
#include <dxgi1_4.h>

#include <MinHook.h>
#include <graphics/backend/d3d12.h>
#include <graphics/renderer.h>
#include <logging/logger.h>
#include <utils/hooking/hook_function.h>

#include "core/application.h"
#include "core/dump.h"
#include "core/trace.h"

#include "shared/constants.h"
#include "shared/version.h"

#include <atomic>

// Snowdrop renders with D3D12 only. The client starts the Framework on the game's own device, swap
// chain and the direct queue that swap chain presents on, a few frames in (past the first,
// short-lived swap chains). The queue is the one the game created the swap chain with when the
// client saw it happen, else the last direct queue the presenting thread submitted to. All the
// methods are found through the vtables of a throwaway factory, device and swap chain.
namespace {
    using Present_t                = HRESULT(STDMETHODCALLTYPE *)(IDXGISwapChain3 *, UINT, UINT);
    using ExecuteCommandLists_t    = void(STDMETHODCALLTYPE *)(ID3D12CommandQueue *, UINT, ID3D12CommandList *const *);
    using CreateSwapChain_t        = HRESULT(STDMETHODCALLTYPE *)(IDXGIFactory *, IUnknown *, DXGI_SWAP_CHAIN_DESC *, IDXGISwapChain **);
    using CreateSwapChainForHwnd_t = HRESULT(STDMETHODCALLTYPE *)(IDXGIFactory2 *, IUnknown *, HWND, const DXGI_SWAP_CHAIN_DESC1 *, const DXGI_SWAP_CHAIN_FULLSCREEN_DESC *, IDXGIOutput *, IDXGISwapChain1 **);
    Present_t Present_original                               = nullptr;
    ExecuteCommandLists_t ExecuteCommandLists_original       = nullptr;
    CreateSwapChain_t CreateSwapChain_original               = nullptr;
    CreateSwapChainForHwnd_t CreateSwapChainForHwnd_original = nullptr;

    constexpr int kStartFrame = 120;

    thread_local ID3D12CommandQueue *tLastDirectQueue = nullptr;
    std::atomic<IUnknown *> gCreatedSwapChain {nullptr};
    std::atomic<ID3D12CommandQueue *> gCreatedSwapChainQueue {nullptr};
    bool gStartFailed = false;
    int gFrames       = 0;

    void STDMETHODCALLTYPE ExecuteCommandLists(ID3D12CommandQueue *queue, UINT count, ID3D12CommandList *const *lists) {
        if (queue->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_DIRECT) {
            tLastDirectQueue = queue;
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
        return tLastDirectQueue;
    }

    void StartApplication(IDXGISwapChain3 *swapChain) {
        const char *source = nullptr;
        auto *queue        = PresentQueue(swapChain, source);
        if (!queue) {
            return;
        }
        ID3D12Device *device = nullptr;
        if (FAILED(swapChain->GetDevice(IID_PPV_ARGS(&device)))) {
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

        AvatarMP::Core::Trace("starting the Framework client: swap chain %p (%u buffers, %ux%u), window %p, queue %p from %s", swapChain, desc.BufferCount, desc.BufferDesc.Width, desc.BufferDesc.Height, desc.OutputWindow, queue, source);
        AvatarMP::Core::gApplication = std::make_unique<AvatarMP::Core::Application>();
        if (const auto result = AvatarMP::Core::gApplication->Init(opts); !result) {
            Framework::Logging::GetLogger("AvatarMP")->error("Failed to initialize the client: {}", result.GetError().message);
            AvatarMP::Core::gApplication.reset();
            gStartFailed = true;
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
            AvatarMP::Core::Trace("frame %d: swap chain %p, presenting queue %p (%s), overlay queue %p%s", gFrames, swapChain, queue, source, backend->GetCommandQueue(),
                queue && queue != backend->GetCommandQueue() ? " - MISMATCH" : "");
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

    HRESULT STDMETHODCALLTYPE Present(IDXGISwapChain3 *swapChain, UINT syncInterval, UINT flags) {
        DumpIfAsked();
        if (!AvatarMP::Core::gApplication && !gStartFailed && ++gFrames >= kStartFrame) {
            StartApplication(swapChain);
        }
        if (auto *app = AvatarMP::Core::gApplication.get(); app && app->IsInitialized()) {
            ++gFrames;
            FollowSwapChain(app, swapChain);
            app->Update();
            app->Render();
        }
        return Present_original(swapChain, syncInterval, flags);
    }

    // Reads the vtables of a device, queue and swap chain made on a hidden window.
    bool FindTargets(void *&present, void *&executeCommandLists, void *&createSwapChain, void *&createSwapChainForHwnd) {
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
        Trace("probe: %s, Present %p, ExecuteCommandLists %p", found ? "done" : "FAILED", present, executeCommandLists);
        return found;
    }
} // namespace

static InitFunction init(
    []() {
        void *present = nullptr, *executeCommandLists = nullptr, *createSwapChain = nullptr, *createSwapChainForHwnd = nullptr;
        if (!FindTargets(present, executeCommandLists, createSwapChain, createSwapChainForHwnd)) {
            Framework::Logging::GetLogger("AvatarMP")->error("D3D12 probe failed: the client will not start");
            return;
        }
        MH_CreateHook(present, reinterpret_cast<LPVOID>(Present), reinterpret_cast<void **>(&Present_original));
        MH_CreateHook(executeCommandLists, reinterpret_cast<LPVOID>(ExecuteCommandLists), reinterpret_cast<void **>(&ExecuteCommandLists_original));
        MH_CreateHook(createSwapChain, reinterpret_cast<LPVOID>(CreateSwapChain), reinterpret_cast<void **>(&CreateSwapChain_original));
        MH_CreateHook(createSwapChainForHwnd, reinterpret_cast<LPVOID>(CreateSwapChainForHwnd), reinterpret_cast<void **>(&CreateSwapChainForHwnd_original));
    },
    "SwapChain");
