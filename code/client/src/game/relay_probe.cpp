#include <utils/safe_win32.h>

#include "relay_probe.h"

#include "core/trace.h"

#include <MinHook.h>

#include <cstdint>
#include <cstring>
#include <cstdio>

namespace AvatarMP::Game {
    namespace {
        // Server receive of one peer payload (BShared_ReplicationNetworkProcessor.cpp):
        // (processor, payload, ?, ?, ?). Payload: +0x00 entries (0x50 bytes each), +0x08 count,
        // +0x30/+0x38 container GUID, +0x58 "the local container" flag.
        constexpr uintptr_t kReceiveRva   = 0x2A74850;
        constexpr uintptr_t kFindRecordRva = 0x2A6EA40; // (registry = processor+0x58, &guid, 0)
        constexpr uint8_t kReceiveStart[] = {0x48, 0x89, 0x5C, 0x24, 0x18, 0x55, 0x56, 0x57, 0x41, 0x56, 0x41, 0x57};
        constexpr size_t kEntrySize       = 0x50;
        constexpr int kMaxPayloads        = 12;  // logged whole, any block
        constexpr int kMaxOnFoot          = 40;  // block 9 entries logged

        using Receive_t    = void(__fastcall *)(uintptr_t, uintptr_t, uintptr_t, uint32_t, uintptr_t);
        using FindRecord_t = uintptr_t(__fastcall *)(uintptr_t, const uint64_t *, uint32_t);
        Receive_t Receive_original = nullptr;
        FindRecord_t gFindRecord   = nullptr;
        int gPayloads              = 0;
        int gOnFoot                = 0;

        // Into a buffer of 3 * size + 1 chars (no unwinding inside the __try blocks below).
        const char *Hex(char *out, uintptr_t address, size_t size) {
            for (size_t i = 0; i < size; ++i) {
                std::snprintf(out + i * 3, 4, i % 8 == 7 ? "%02x|" : "%02x ", reinterpret_cast<const uint8_t *>(address)[i]);
            }
            out[size * 3] = 0;
            return out;
        }
        char gHex[0x68 * 3 + 1];

        struct Shape {
            uint64_t guid[2] = {};
            uint8_t local    = 0;
            uint32_t count   = 0;
        };

        // Before the original, which empties the payload's lists.
        void LogPayload(uintptr_t processor, uintptr_t payload, Shape *shape) {
            __try {
                shape->guid[0] = *reinterpret_cast<const uint64_t *>(payload + 0x30);
                shape->guid[1] = *reinterpret_cast<const uint64_t *>(payload + 0x38);
                shape->local   = *reinterpret_cast<const uint8_t *>(payload + 0x58);
                shape->count   = *reinterpret_cast<const uint32_t *>(payload + 0x08);
                const uintptr_t entries = *reinterpret_cast<const uintptr_t *>(payload);
                const bool whole        = gPayloads < kMaxPayloads;
                if (whole) {
                    ++gPayloads;
                    Core::Trace("relay probe: payload %p proc %p guid %016llx:%016llx local %u entries %u lists2 %u lists4 %u t %lld/%lld", reinterpret_cast<void *>(payload),
                        reinterpret_cast<void *>(processor), shape->guid[0], shape->guid[1], shape->local, shape->count, *reinterpret_cast<const uint32_t *>(payload + 0x18),
                        *reinterpret_cast<const uint32_t *>(payload + 0x28), *reinterpret_cast<const int64_t *>(payload + 0x40), *reinterpret_cast<const int64_t *>(payload + 0x48));
                    Core::Trace("relay probe:   head %s", Hex(gHex, payload, 0x68));
                }
                for (uint32_t i = 0; i < shape->count && i < 64; ++i) {
                    const uintptr_t entry = entries + i * kEntrySize;
                    const uintptr_t data  = *reinterpret_cast<const uintptr_t *>(entry + 0x40);
                    const uintptr_t desc  = data ? *reinterpret_cast<const uintptr_t *>(data + 0x18) : 0;
                    const uint16_t id     = desc ? *reinterpret_cast<const uint16_t *>(desc + 0xD4) : 0xFFFF;
                    const bool onFoot     = id == 9 && gOnFoot < kMaxOnFoot;
                    if (!whole && !onFoot) {
                        continue;
                    }
                    gOnFoot += id == 9 ? 1 : 0;
                    Core::Trace("relay probe:   entry %u block %u desc %p B8 %u BC %#x C0 %lld C8 %u CC %u D8 %u data %p vt %p", i, id, reinterpret_cast<void *>(desc),
                        desc ? *reinterpret_cast<const uint32_t *>(desc + 0xB8) : 0, desc ? *reinterpret_cast<const uint32_t *>(desc + 0xBC) : 0,
                        desc ? *reinterpret_cast<const int64_t *>(desc + 0xC0) : 0, desc ? *reinterpret_cast<const uint32_t *>(desc + 0xC8) : 0,
                        desc ? *reinterpret_cast<const uint32_t *>(desc + 0xCC) : 0, desc ? *reinterpret_cast<const uint32_t *>(desc + 0xD8) : 0, reinterpret_cast<void *>(data),
                        data ? *reinterpret_cast<void *const *>(data) : nullptr);
                    Core::Trace("relay probe:     entry %s", Hex(gHex, entry, kEntrySize));
                    if (data) {
                        Core::Trace("relay probe:     data  %s", Hex(gHex, data, 0x60));
                    }
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                Core::Trace("relay probe: payload %p FAULTED while logged", reinterpret_cast<void *>(payload));
            }
        }

        // After the original: the record's forward list (+0x150/+0x158) and its "to send" mark.
        void LogRecord(uintptr_t processor, const Shape &shape) {
            static int logged = 0;
            if (logged >= kMaxPayloads + kMaxOnFoot) {
                return;
            }
            __try {
                const uintptr_t registry = *reinterpret_cast<const uintptr_t *>(processor + 0x58);
                const uintptr_t record   = shape.local ? *reinterpret_cast<const uintptr_t *>(registry + 0x90) : gFindRecord(registry, shape.guid, 0);
                if (record) {
                    ++logged;
                    Core::Trace("relay probe:   record %p forward %u (+0x2C9 %u) dirty-list %u", reinterpret_cast<void *>(record), *reinterpret_cast<const uint32_t *>(record + 0x158),
                        *reinterpret_cast<const uint8_t *>(record + 0x2C9), *reinterpret_cast<const uint32_t *>(record + 0x98));
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                Core::Trace("relay probe: record lookup FAULTED");
            }
        }

        void __fastcall ReceiveHook(uintptr_t processor, uintptr_t payload, uintptr_t a3, uint32_t a4, uintptr_t a5) {
            Shape shape;
            const bool probe = gPayloads < kMaxPayloads || gOnFoot < kMaxOnFoot;
            if (probe) {
                LogPayload(processor, payload, &shape);
            }
            Receive_original(processor, payload, a3, a4, a5);
            if (probe) {
                LogRecord(processor, shape);
            }
        }
    } // namespace

    bool InitRelayProbe() {
        const auto base   = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        const auto target = base + kReceiveRva;
        if (std::memcmp(reinterpret_cast<const void *>(target), kReceiveStart, sizeof(kReceiveStart)) != 0) {
            Core::Trace("relay probe: receive 0x%llx does not start as expected: not hooked", static_cast<unsigned long long>(0x140000000 + kReceiveRva));
            return false;
        }
        gFindRecord             = reinterpret_cast<FindRecord_t>(base + kFindRecordRva);
        const MH_STATUS status = MH_CreateHook(reinterpret_cast<void *>(target), reinterpret_cast<void *>(&ReceiveHook), reinterpret_cast<void **>(&Receive_original));
        if (status == MH_OK) {
            MH_EnableHook(reinterpret_cast<void *>(target));
        }
        Core::Trace("relay probe: receive at %p, hook %s", reinterpret_cast<void *>(target), status == MH_OK ? "made" : "FAILED");
        return status == MH_OK;
    }
} // namespace AvatarMP::Game
