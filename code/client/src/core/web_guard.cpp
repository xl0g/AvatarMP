#include <utils/safe_win32.h>

#include "web_guard.h"

#include "trace.h"

#include <gui/manager.h>

#include <atomic>
#include <cstdint>

namespace AvatarMP::Core::WebGuard {
    namespace {
        // A pointer to Manager::_cefPumpFailed (private): the explicit instantiation of a template may
        // name a private member, and the friend it defines hands the pointer out.
        struct PumpFailedTag {
            using type = std::atomic<bool> Framework::GUI::Manager::*;
            friend type Get(PumpFailedTag);
        };
        template <typename Tag, typename Tag::type Member>
        struct Expose {
            friend typename Tag::type Get(Tag) {
                return Member;
            }
        };
        template struct Expose<PumpFailedTag, &Framework::GUI::Manager::_cefPumpFailed>;

        constexpr int kMaxRearms       = 8;
        constexpr ULONGLONG kWindowMs  = 60'000;
        constexpr int kMaxTracedPerMin = 30;

        uintptr_t gCefBegin = 0, gCefEnd = 0;
        // The last fault's address, and how many pumps in a row faulted there.
        std::atomic<uintptr_t> gLastFault {0};
        uintptr_t gRepeatAt  = 0;
        int gRepeats         = 0;
        thread_local bool tInPump = false;
        std::atomic<ULONGLONG> gTraceWindow {0};
        std::atomic<int> gTraced {0};
        ULONGLONG gRearmWindow = 0;
        int gRearms            = 0;
        bool gGaveUp           = false;

        void FindCef() {
            if (gCefBegin) {
                return;
            }
            if (HMODULE cef = GetModuleHandleW(L"libcef.dll")) {
                const auto *dos = reinterpret_cast<const IMAGE_DOS_HEADER *>(cef);
                const auto *nt  = reinterpret_cast<const IMAGE_NT_HEADERS *>(reinterpret_cast<const uint8_t *>(cef) + dos->e_lfanew);
                gCefBegin       = reinterpret_cast<uintptr_t>(cef);
                gCefEnd         = gCefBegin + nt->OptionalHeader.SizeOfImage;
            }
        }

        bool Noise(DWORD code) {
            switch (code) {
            case 0xE06D7363: // C++ throw, caught where it is meant to be
            case 0x406D1388: // thread naming
            case 0x40010006: // OutputDebugString
            case 0x4001000A:
            case 0x80000003: // breakpoint (CEF's own debug checks under Wine)
                return true;
            default: return false;
            }
        }

        LONG CALLBACK Watch(EXCEPTION_POINTERS *info) {
            if (!info || !info->ExceptionRecord || Noise(info->ExceptionRecord->ExceptionCode)) {
                return EXCEPTION_CONTINUE_SEARCH;
            }
            const auto address = reinterpret_cast<uintptr_t>(info->ExceptionRecord->ExceptionAddress);
            FindCef();
            const bool inCef = gCefBegin && address >= gCefBegin && address < gCefEnd;
            if (!inCef && !tInPump) {
                return EXCEPTION_CONTINUE_SEARCH;
            }
            const ULONGLONG now = GetTickCount64();
            if (now - gTraceWindow.load() > kWindowMs) {
                gTraceWindow = now;
                gTraced      = 0;
            }
            gLastFault = address;
            if (gTraced.fetch_add(1) < kMaxTracedPerMin) {
                char where[160] {};
                DescribeAddress(info->ExceptionRecord->ExceptionAddress, where, sizeof(where));
                const auto &r = *info->ExceptionRecord;
                Trace("web guard: exception %08lx at %p (%s)%s, info %llx %llx", r.ExceptionCode, r.ExceptionAddress, where, inCef ? " in libcef" : " during the client update",
                    r.NumberParameters > 0 ? static_cast<unsigned long long>(r.ExceptionInformation[0]) : 0ull, r.NumberParameters > 1 ? static_cast<unsigned long long>(r.ExceptionInformation[1]) : 0ull);
            }
            return EXCEPTION_CONTINUE_SEARCH;
        }
    } // namespace

    void Install() {
        static bool installed = false;
        if (!installed) {
            installed = AddVectoredExceptionHandler(1, &Watch) != nullptr;
            Trace("web guard: exception watch %s", installed ? "on" : "NOT on");
        }
    }

    void EnterPump() {
        tInPump = true;
    }

    void LeavePump() {
        tInPump = false;
    }

    bool Rearm(Framework::GUI::Manager *manager) {
        if (!manager || gGaveUp) {
            return false;
        }
        std::atomic<bool> &failed = manager->*Get(PumpFailedTag {});
        if (!failed.load()) {
            return false;
        }
        const ULONGLONG now = GetTickCount64();
        if (now - gRearmWindow > kWindowMs) {
            gRearmWindow = now;
            gRearms      = 0;
        }
        if (++gRearms > kMaxRearms) {
            gGaveUp = true;
            Trace("web guard: CEF faulted %d times in a minute: left off for this session", kMaxRearms);
            return false;
        }
        // The same fault again: a page drives CEF into it on every pump. The newest view goes (its
        // resource is told by the reserved browser events), so the others keep working.
        const uintptr_t at = gLastFault.exchange(0);
        gRepeats           = at && at == gRepeatAt ? gRepeats + 1 : 1;
        gRepeatAt          = at;
        if (gRepeats >= 2) {
            Framework::GUI::View *newest = nullptr;
            for (auto *view : manager->GetAllViews()) {
                if (view && (!newest || view->GetId() > newest->GetId())) {
                    newest = view;
                }
            }
            if (newest) {
                const int id = newest->GetId();
                manager->DestroyView(id);
                Trace("web guard: CEF faults at the same place on every pump: view %d closed", id);
                gRepeats = 0;
            }
        }
        failed = false;
        Trace("web guard: CEF pump faulted (see the exceptions above): pumping again (%d this minute)", gRearms);
        return true;
    }
} // namespace AvatarMP::Core::WebGuard
