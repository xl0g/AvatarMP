#pragma once

#include <cstdint>
#include <string>

// Every address of the game this client uses, in one table (sdk/addresses.inl), resolved and checked
// once per module load (the core and the game module each hold their own copy):
//   AVATARMP_CODE(Name, rva, "bytes at the address")   a function; the bytes ("?" any) must be there
//   AVATARMP_DATA(Name, rva)                            a global (inside the image)
//   AVATARMP_VTABLE(Name, rva)                          a vtable (its first slot in the code)
//   AVATARMP_PATTERN(Name, "pattern", rva)              found by its bytes in the code; with rva != 0
//                                                       it must be found there (checked in place first)
// An entry that fails is 0, and is reported at load (trace, the check `sdk.addresses`, an on-screen
// notice): a game update shows as a list of names, not as a crash later. Callers keep their own
// fallback for a 0 (feature off), as they did for a missing pattern.
// tools/re/port.py --registry ports the table to a new game build; tools/re/registry_signatures.py
// prints the bytes of each CODE entry from a dump.
namespace AvatarMP::SDK {
    struct Patterns {
#define AVATARMP_CODE(name, rva, signature) uintptr_t name = 0;
#define AVATARMP_DATA(name, rva) uintptr_t name = 0;
#define AVATARMP_VTABLE(name, rva) uintptr_t name = 0;
#define AVATARMP_PATTERN(name, pattern, rva) uintptr_t name = 0;
#include "addresses.inl"
#undef AVATARMP_CODE
#undef AVATARMP_DATA
#undef AVATARMP_VTABLE
#undef AVATARMP_PATTERN
    };

    // The table, resolved on first use (any thread; later calls are free).
    const Patterns &Addresses();

    // After Addresses(): how many entries failed, and one line per failure ("Name: why").
    int AddressFailureCount();
    std::string AddressReport();
    // Resolves the table and reports it: one trace line per failure, and the check `sdk.addresses`
    // (checks.log). `module` names the DLL ("core", "game module").
    void ReportAddresses(const char *module);
} // namespace AvatarMP::SDK
