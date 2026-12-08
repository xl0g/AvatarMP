#include <utils/safe_win32.h>

#include "patterns.h"

#include <cstring>
#include <string>
#include <vector>

namespace AvatarMP::Game {
    namespace {
        struct Range {
            uintptr_t begin = 0;
            uintptr_t end   = 0;
        };

        // The game's code: the protection renames its sections on every build (.xpdata, then .rdata), so
        // the executable section the image's code starts in (RVA 0x1000), else the largest executable one.
        Range CodeSection() {
            const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
            const auto *nt  = reinterpret_cast<const IMAGE_NT_HEADERS64 *>(base + reinterpret_cast<const IMAGE_DOS_HEADER *>(base)->e_lfanew);
            const auto *section = IMAGE_FIRST_SECTION(nt);
            Range largest;
            for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++section) {
                if (!(section->Characteristics & IMAGE_SCN_MEM_EXECUTE)) {
                    continue;
                }
                const Range range {base + section->VirtualAddress, base + section->VirtualAddress + section->Misc.VirtualSize};
                if (section->VirtualAddress == 0x1000) {
                    return range;
                }
                if (range.end - range.begin > largest.end - largest.begin) {
                    largest = range;
                }
            }
            return largest;
        }
    } // namespace

    uintptr_t FindPattern(std::string_view pattern) {
        std::vector<int> bytes; // -1 matches anything
        for (size_t i = 0; i < pattern.size();) {
            if (pattern[i] == ' ') {
                ++i;
            }
            else if (pattern[i] == '?') {
                bytes.push_back(-1);
                while (i < pattern.size() && pattern[i] == '?') {
                    ++i;
                }
            }
            else {
                bytes.push_back(std::stoi(std::string(pattern.substr(i, 2)), nullptr, 16));
                i += 2;
            }
        }
        const Range code = CodeSection();
        if (bytes.empty() || code.end - code.begin < bytes.size()) {
            return 0;
        }
        const auto *data = reinterpret_cast<const uint8_t *>(code.begin);
        const size_t last = code.end - code.begin - bytes.size();
        for (size_t at = 0; at <= last; ++at) {
            if (data[at] != bytes[0]) {
                continue;
            }
            size_t k = 1;
            while (k < bytes.size() && (bytes[k] < 0 || data[at + k] == bytes[k])) {
                ++k;
            }
            if (k == bytes.size()) {
                return code.begin + at;
            }
        }
        return 0;
    }

    uintptr_t ResolveRelative(uintptr_t operand, int instructionEnd) {
        return operand + instructionEnd + *reinterpret_cast<const int32_t *>(operand);
    }
} // namespace AvatarMP::Game
