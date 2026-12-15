#pragma once

#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>

// Calls into the game (CLAUDE.md "SDK" rule 2): the signature is spelled once, as a function type,
// never as a cast at the call site.
//   SDK::Call<void(uintptr_t, int)>(SDK::gPatterns.ReplicationLink_Mark, link, 1);
//   SDK::Call<bool(uintptr_t, const uint8_t *)>(SDK::VirtualAt(tp, 0x28), tp, request);
// A native returning more than a register takes the hidden result pointer as its second argument
// on a member (`this` stays in RCX): spell it in the signature, never return such a type by value.
namespace AvatarMP::SDK {
    namespace Detail {
        template <typename Signature>
        struct Invoker;
        template <typename R, typename... A>
        struct Invoker<R(A...)> {
            static R Invoke(uintptr_t address, A... args) {
                // An address the registry could not check is 0: the call does nothing and returns
                // zero, the feature's own fallback then sees a failure (never a jump to 0).
                if (!address) {
                    if constexpr (std::is_void_v<R>) {
                        return;
                    }
                    else {
                        return R {};
                    }
                }
                return reinterpret_cast<R(__fastcall *)(A...)>(address)(args...);
            }
        };
    } // namespace Detail

    template <typename Signature, typename... P>
    decltype(auto) Call(uintptr_t address, P &&...args) {
        return Detail::Invoker<Signature>::Invoke(address, std::forward<P>(args)...);
    }

    // The function in `object`'s vtable at `byteOffset` (as the disassembly writes it: vf+0x38).
    inline uintptr_t VirtualAt(uintptr_t object, size_t byteOffset) {
        return (*reinterpret_cast<const uintptr_t *const *>(object))[byteOffset / sizeof(void *)];
    }
    inline uintptr_t VirtualAt(const void *object, size_t byteOffset) {
        return VirtualAt(reinterpret_cast<uintptr_t>(object), byteOffset);
    }
    // The vtable pointer an object carries.
    inline uintptr_t VtableOf(uintptr_t object) {
        return *reinterpret_cast<const uintptr_t *>(object);
    }
} // namespace AvatarMP::SDK
