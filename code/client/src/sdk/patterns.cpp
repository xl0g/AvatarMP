#include <utils/safe_win32.h>

#include "patterns.h"
#include "types.h"

#include "core/checks.h"
#include "core/trace.h"
#include "game/patterns.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <mutex>
#include <string_view>
#include <vector>

namespace AvatarMP::SDK {
    namespace {
        enum class Kind : uint8_t { Code, Data, Vtable, Pattern };

        struct Entry {
            const char *name;
            Kind kind;
            uint32_t rva;
            const char *bytes; // CODE: the bytes at the address; PATTERN: the pattern
            uintptr_t Patterns::*slot;
        };

        const Entry kEntries[] = {
#define AVATARMP_CODE(name, rva, signature) {#name, Kind::Code, rva, signature, &Patterns::name},
#define AVATARMP_DATA(name, rva) {#name, Kind::Data, rva, nullptr, &Patterns::name},
#define AVATARMP_VTABLE(name, rva) {#name, Kind::Vtable, rva, nullptr, &Patterns::name},
#define AVATARMP_PATTERN(name, pattern, rva) {#name, Kind::Pattern, rva, pattern, &Patterns::name},
#include "addresses.inl"
#undef AVATARMP_CODE
#undef AVATARMP_DATA
#undef AVATARMP_VTABLE
#undef AVATARMP_PATTERN
        };

        Patterns gPatterns;
        std::string gReport;
        int gFailures = 0;
        std::once_flag gOnce;

        struct Image {
            uintptr_t base = 0;
            uint32_t size  = 0;
            const IMAGE_SECTION_HEADER *sections = nullptr;
            WORD sectionCount = 0;
        };

        Image ReadImage() {
            Image image;
            image.base              = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
            const auto *nt          = reinterpret_cast<const IMAGE_NT_HEADERS64 *>(image.base + reinterpret_cast<const IMAGE_DOS_HEADER *>(image.base)->e_lfanew);
            image.size              = nt->OptionalHeader.SizeOfImage;
            image.sections          = IMAGE_FIRST_SECTION(nt);
            image.sectionCount      = nt->FileHeader.NumberOfSections;
            return image;
        }

        bool Executable(const Image &image, uint32_t rva) {
            for (WORD i = 0; i < image.sectionCount; ++i) {
                const auto &s = image.sections[i];
                if (rva >= s.VirtualAddress && rva < s.VirtualAddress + s.Misc.VirtualSize) {
                    return (s.Characteristics & IMAGE_SCN_MEM_EXECUTE) != 0;
                }
            }
            return false;
        }

        // "48 8B ? 05" as bytes, -1 for any.
        std::vector<int> Parse(std::string_view text) {
            std::vector<int> bytes;
            for (size_t i = 0; i < text.size();) {
                if (text[i] == ' ') {
                    ++i;
                }
                else if (text[i] == '?') {
                    bytes.push_back(-1);
                    while (i < text.size() && text[i] == '?') {
                        ++i;
                    }
                }
                else {
                    const char hex[3] = {text[i], i + 1 < text.size() ? text[i + 1] : '0', 0};
                    bytes.push_back(static_cast<int>(std::strtoul(hex, nullptr, 16)));
                    i += 2;
                }
            }
            return bytes;
        }

        // The bytes at `address` match; a function we (or a call trace) hooked starts with a 5-byte
        // jump (MinHook): those five are not compared. Unreadable memory does not match.
        bool MatchAt(uintptr_t address, const int *bytes, size_t count) {
            __try {
                const auto *data   = reinterpret_cast<const uint8_t *>(address);
                const size_t first = (data[0] == 0xE9 && bytes[0] != 0xE9) ? 5 : 0;
                for (size_t k = first; k < count; ++k) {
                    if (bytes[k] >= 0 && data[k] != bytes[k]) {
                        return false;
                    }
                }
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        bool FirstSlotInCode(const Image &image, uintptr_t vtable) {
            __try {
                const uintptr_t first = *reinterpret_cast<const uintptr_t *>(vtable);
                return first > image.base && first - image.base < image.size && Executable(image, static_cast<uint32_t>(first - image.base));
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        void Fail(const Entry &entry, const char *why, uintptr_t found = 0) {
            char line[256];
            if (found) {
                std::snprintf(line, sizeof(line), "%s (0x%llx): %s at 0x%llx\n", entry.name, 0x140000000ull + entry.rva, why, static_cast<unsigned long long>(found));
            }
            else {
                std::snprintf(line, sizeof(line), "%s (0x%llx): %s\n", entry.name, 0x140000000ull + entry.rva, why);
            }
            gReport += line;
            ++gFailures;
        }

        void Resolve() {
            const Image image = ReadImage();
            for (const Entry &entry : kEntries) {
                uintptr_t address = 0;
                switch (entry.kind) {
                case Kind::Code: {
                    if (entry.rva >= image.size || !Executable(image, entry.rva)) {
                        Fail(entry, "not in the game's code");
                        break;
                    }
                    const std::vector<int> bytes = entry.bytes ? Parse(entry.bytes) : std::vector<int> {};
                    if (!bytes.empty() && !MatchAt(image.base + entry.rva, bytes.data(), bytes.size())) {
                        Fail(entry, "other bytes than expected (game build changed?)");
                        break;
                    }
                    address = image.base + entry.rva;
                    break;
                }
                case Kind::Data:
                    if (entry.rva >= image.size) {
                        Fail(entry, "outside the image");
                        break;
                    }
                    address = image.base + entry.rva;
                    break;
                case Kind::Vtable:
                    if (entry.rva >= image.size || !FirstSlotInCode(image, image.base + entry.rva)) {
                        Fail(entry, "not a vtable (its first slot is not code)");
                        break;
                    }
                    address = image.base + entry.rva;
                    break;
                case Kind::Pattern: {
                    const std::vector<int> bytes = Parse(entry.bytes);
                    if (entry.rva && entry.rva < image.size && MatchAt(image.base + entry.rva, bytes.data(), bytes.size())) {
                        address = image.base + entry.rva;
                        break;
                    }
                    const uintptr_t found = Game::FindPattern(entry.bytes);
                    if (!found) {
                        Fail(entry, "pattern not found");
                    }
                    else if (entry.rva && found != image.base + entry.rva) {
                        Fail(entry, "pattern found elsewhere", found);
                    }
                    else {
                        address = found;
                    }
                    break;
                }
                }
                gPatterns.*entry.slot = address;
            }
        }
    } // namespace

    uintptr_t GameBase() {
        static const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        return base;
    }

    const Patterns &Addresses() {
        std::call_once(gOnce, &Resolve);
        return gPatterns;
    }

    int AddressFailureCount() {
        Addresses();
        return gFailures;
    }

    std::string AddressReport() {
        Addresses();
        return gReport;
    }

    void ReportAddresses(const char *module) {
        Addresses();
        Core::Trace("sdk: %s: %zu game addresses, %d failed", module, std::size(kEntries), gFailures);
        size_t from = 0;
        while (from < gReport.size()) {
            const size_t end = gReport.find('\n', from);
            Core::Trace("sdk: %s: %s", module, gReport.substr(from, end - from).c_str());
            from = end == std::string::npos ? gReport.size() : end + 1;
        }
        Core::Checks::Record("sdk.addresses", gFailures == 0, static_cast<float>(gFailures), "%s: %d of %zu addresses failed (see trace.log)", module, gFailures, std::size(kEntries));
    }
} // namespace AvatarMP::SDK
