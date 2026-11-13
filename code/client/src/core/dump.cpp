#include <utils/safe_win32.h>

#include "dump.h"

#include <logging/logger.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <vector>

namespace AvatarMP::Core {
    bool DumpGameImage(const std::string &path) {
        auto *base = reinterpret_cast<uint8_t *>(GetModuleHandleW(nullptr));
        auto *dos  = reinterpret_cast<IMAGE_DOS_HEADER *>(base);
        auto *nt   = reinterpret_cast<IMAGE_NT_HEADERS64 *>(base + dos->e_lfanew);
        const size_t size = nt->OptionalHeader.SizeOfImage;

        // Copy the image as mapped, page range by page range: protected pages and holes read as zero.
        std::vector<uint8_t> image(size, 0);
        for (size_t offset = 0; offset < size;) {
            MEMORY_BASIC_INFORMATION info {};
            if (!VirtualQuery(base + offset, &info, sizeof(info))) {
                break;
            }
            const size_t regionEnd = std::min(size, static_cast<size_t>(reinterpret_cast<uint8_t *>(info.BaseAddress) + info.RegionSize - base));
            const DWORD readable   = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
            if (info.State == MEM_COMMIT && (info.Protect & readable) && !(info.Protect & PAGE_GUARD)) {
                std::memcpy(image.data() + offset, base + offset, regionEnd - offset);
            }
            offset = regionEnd;
        }

        // A file laid out like memory: every section's raw data at its virtual address, and the image
        // based where it was loaded, so absolute pointers in the data read right.
        auto *outNt                     = reinterpret_cast<IMAGE_NT_HEADERS64 *>(image.data() + dos->e_lfanew);
        outNt->OptionalHeader.ImageBase = reinterpret_cast<uint64_t>(base);
        auto *section                   = IMAGE_FIRST_SECTION(outNt);
        for (WORD i = 0; i < outNt->FileHeader.NumberOfSections; ++i, ++section) {
            section->PointerToRawData = section->VirtualAddress;
            section->SizeOfRawData    = section->Misc.VirtualSize;
        }

        std::ofstream file(path, std::ios::binary);
        file.write(reinterpret_cast<const char *>(image.data()), static_cast<std::streamsize>(image.size()));
        const bool ok = file.good();
        Framework::Logging::GetLogger("AvatarMP")->info("Game image dump ({} MB, base {:x}) to {}: {}", size >> 20, reinterpret_cast<uint64_t>(base), path, ok ? "done" : "failed");
        return ok;
    }
} // namespace AvatarMP::Core
