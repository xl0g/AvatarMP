#include <utils/safe_win32.h>

#include <d3d12.h>

#include "texture_gpu.h"

#include "core/trace.h"

#include <cstring>
#include <vector>

namespace AvatarMP::Game {
    namespace {
        bool InD3d12Module(uintptr_t address) {
            HMODULE module = nullptr;
            if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(address), &module)) {
                return false;
            }
            wchar_t name[MAX_PATH] {};
            GetModuleFileNameW(module, name, MAX_PATH);
            for (wchar_t *c = name; *c; ++c) {
                *c = static_cast<wchar_t>(towlower(*c));
            }
            return wcsstr(name, L"d3d12") != nullptr;
        }

        // Checked with VirtualQuery, not SEH: our crash handler would log every probe.
        bool ReadPointer(uintptr_t at, uintptr_t &out) {
            MEMORY_BASIC_INFORMATION info {};
            if (at < 0x10000 || !VirtualQuery(reinterpret_cast<const void *>(at), &info, sizeof(info)) || info.State != MEM_COMMIT
                || (info.Protect & (PAGE_GUARD | PAGE_NOACCESS)) || !(info.Protect & (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE))
                || at + sizeof(uintptr_t) > reinterpret_cast<uintptr_t>(info.BaseAddress) + info.RegionSize) {
                return false;
            }
            out = *reinterpret_cast<const uintptr_t *>(at);
            return true;
        }

        // A COM object of the d3d12 runtime: its vtable and first entry in a d3d12 module.
        bool LooksLikeD3d12Object(uintptr_t p) {
            uintptr_t vtable = 0, first = 0;
            return p > 0x10000 && (p & 7) == 0 && ReadPointer(p, vtable) && vtable > 0x10000 && ReadPointer(vtable, first) && InD3d12Module(first);
        }

        ID3D12Resource *AsTexture(uintptr_t p, D3D12_RESOURCE_DESC &desc) {
            if (!LooksLikeD3d12Object(p)) {
                return nullptr;
            }
            ID3D12Resource *resource = nullptr;
            if (FAILED(reinterpret_cast<IUnknown *>(p)->QueryInterface(__uuidof(ID3D12Resource), reinterpret_cast<void **>(&resource))) || !resource) {
                return nullptr;
            }
            desc = resource->GetDesc();
            if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D) {
                resource->Release();
                return nullptr;
            }
            return resource;
        }

        // Mip m's data in an STF file of one 2D BC1 texture (docs/re/asset_streaming.md 2b): the first entry holds the
        // mips up to 64² smallest first, then one entry per bigger mip, smallest first.
        struct StfMip {
            size_t offset = 0, size = 0;
            uint32_t width = 0, height = 0;
        };

        bool StfMips(const std::vector<uint8_t> &data, std::vector<StfMip> &mips, size_t blockBytes) {
            if (data.size() < 0x4C || std::memcmp(data.data(), "STF", 3) != 0) {
                return false;
            }
            uint64_t bits = 0;
            std::memcpy(&bits, &data[4], 8);
            const uint32_t width = static_cast<uint32_t>((bits >> 10) & 0x7FFF), height = static_cast<uint32_t>((bits >> 25) & 0x7FFF);
            const unsigned entries = static_cast<unsigned>(((bits >> 56) & 0xF) + ((bits >> 60) & 0x3));
            uint32_t count = 1;
            while ((width >> count) || (height >> count)) {
                ++count;
            }
            mips.assign(count, {});
            for (uint32_t m = 0; m < count; ++m) {
                mips[m].width  = width >> m ? width >> m : 1;
                mips[m].height = height >> m ? height >> m : 1;
                mips[m].size   = static_cast<size_t>((mips[m].width + 3) / 4) * ((mips[m].height + 3) / 4) * blockBytes;
            }
            size_t at  = 0x4C;
            int32_t m  = static_cast<int32_t>(count) - 1;
            for (unsigned e = 0; e < entries && e < 16; ++e) {
                uint32_t x = 0;
                std::memcpy(&x, &data[0x0C + 4 * e], 4);
                const size_t size   = static_cast<size_t>(x & 0x7FFFFF) << (x >> 27);
                const unsigned inIt = (x >> 23) & 0xF;
                size_t inside       = at;
                for (unsigned k = 0; k < (inIt ? inIt : 1) && m >= 0; ++k, --m) {
                    mips[m].offset = inside;
                    inside += mips[m].size;
                }
                at += size;
            }
            return m < 0 && at <= data.size();
        }
    } // namespace

    namespace {
        // Bytes per 4x4 block: BC1 and BC4 8, BC2, BC3, BC5, BC6H and BC7 16.
        uint32_t BlockBytes(DXGI_FORMAT format) {
            return (format >= DXGI_FORMAT_BC1_TYPELESS && format <= DXGI_FORMAT_BC1_UNORM_SRGB) || (format >= DXGI_FORMAT_BC4_TYPELESS && format <= DXGI_FORMAT_BC4_SNORM) ? 8 : 16;
        }
    } // namespace

    ID3D12Resource *FindTextureResource(uintptr_t object, uint32_t width, uint32_t blockBytes) {
        // The engine's texture object holds the resource directly or one level down; a material's object reaches
        // its other textures too (a mask found the normal map, same size): the block size tells them apart.
        // First where every texture so far had it, [object+0x50]+0x18, at its full size or with only its smaller
        // mips resident (streamed: UploadStf writes those).
        {
            uintptr_t p = 0, q = 0;
            D3D12_RESOURCE_DESC desc {};
            if (ReadPointer(object + 0x50, p) && p > 0x10000 && ReadPointer(p + 0x18, q)) {
                if (ID3D12Resource *r = AsTexture(q, desc)) {
                    bool sized = false;
                    for (uint32_t w = width; w >= 4 && !sized; w >>= 1) {
                        sized = desc.Width == w;
                    }
                    if (sized && (!blockBytes || BlockBytes(desc.Format) == blockBytes)) {
                        Core::Trace("texture gpu: resource %p at [object+0x50]+0x18, %llux%u, %u mips, format %u", r, desc.Width, desc.Height, desc.MipLevels, desc.Format);
                        return r;
                    }
                    Core::Trace("texture gpu: [object+0x50]+0x18 is %llux%u format %u, not %u wide with %u-byte blocks", desc.Width, desc.Height, desc.Format, width, blockBytes);
                    r->Release();
                }
            }
        }
        for (uintptr_t o = 0; o < 0x400; o += 8) {
            uintptr_t p = 0;
            if (!ReadPointer(object + o, p)) {
                break;
            }
            D3D12_RESOURCE_DESC desc {};
            if (ID3D12Resource *r = AsTexture(p, desc)) {
                if (desc.Width == width && (!blockBytes || BlockBytes(desc.Format) == blockBytes)) {
                    Core::Trace("texture gpu: resource %p at object+0x%llx, %llux%u, %u mips, format %u", r, static_cast<unsigned long long>(o), desc.Width, desc.Height, desc.MipLevels, desc.Format);
                    return r;
                }
                r->Release();
            }
            for (uintptr_t o2 = 0; p > 0x10000 && o2 < 0x200; o2 += 8) {
                uintptr_t q = 0;
                if (!ReadPointer(p + o2, q)) {
                    break;
                }
                if (ID3D12Resource *r = AsTexture(q, desc)) {
                    if (desc.Width == width && (!blockBytes || BlockBytes(desc.Format) == blockBytes)) {
                        Core::Trace("texture gpu: resource %p at [object+0x%llx]+0x%llx, %llux%u, %u mips, format %u", r, static_cast<unsigned long long>(o), static_cast<unsigned long long>(o2), desc.Width, desc.Height,
                            desc.MipLevels, desc.Format);
                        return r;
                    }
                    r->Release();
                }
            }
        }
        return nullptr;
    }

    bool UploadStf(ID3D12Resource *texture, const std::vector<uint8_t> &data, std::string *error) {
        auto fail = [&](const char *why) {
            if (error) {
                *error = why;
            }
            return false;
        };
        const D3D12_RESOURCE_DESC desc = texture->GetDesc();
        const bool eightBytes = BlockBytes(desc.Format) == 8;
        std::vector<StfMip> mips;
        if (!StfMips(data, mips, eightBytes ? 8 : 16)) {
            return fail("STF layout not understood");
        }
        // A streamed texture's resource may hold only its smallest mips: they match the file's from its end.
        const uint32_t resident = desc.MipLevels;
        const uint32_t skip     = static_cast<uint32_t>(mips.size()) > resident ? static_cast<uint32_t>(mips.size()) - resident : 0;
        if (mips[skip].width != desc.Width || mips[skip].height != desc.Height) {
            return fail("the resource's size is not the file's");
        }
        ID3D12Device *device = nullptr;
        if (FAILED(texture->GetDevice(__uuidof(ID3D12Device), reinterpret_cast<void **>(&device)))) {
            return fail("no device");
        }
        std::vector<D3D12_PLACED_SUBRESOURCE_FOOTPRINT> layouts(resident);
        std::vector<UINT> rows(resident);
        std::vector<UINT64> rowSizes(resident);
        UINT64 total = 0;
        device->GetCopyableFootprints(&desc, 0, resident, 0, layouts.data(), rows.data(), rowSizes.data(), &total);

        D3D12_HEAP_PROPERTIES heap {D3D12_HEAP_TYPE_UPLOAD};
        D3D12_RESOURCE_DESC buffer {};
        buffer.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
        buffer.Width            = total;
        buffer.Height           = 1;
        buffer.DepthOrArraySize = 1;
        buffer.MipLevels        = 1;
        buffer.SampleDesc.Count = 1;
        buffer.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        ID3D12Resource *upload  = nullptr;
        ID3D12CommandQueue *queue = nullptr;
        ID3D12CommandAllocator *allocator = nullptr;
        ID3D12GraphicsCommandList *list   = nullptr;
        ID3D12Fence *fence = nullptr;
        bool ok = false;
        do {
            if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, __uuidof(ID3D12Resource), reinterpret_cast<void **>(&upload)))) {
                fail("upload buffer not made");
                break;
            }
            uint8_t *mapped = nullptr;
            if (FAILED(upload->Map(0, nullptr, reinterpret_cast<void **>(&mapped)))) {
                fail("upload buffer not mapped");
                break;
            }
            for (uint32_t s = 0; s < resident; ++s) {
                const StfMip &mip = mips[skip + s];
                const size_t rowBytes = static_cast<size_t>((mip.width + 3) / 4) * (eightBytes ? 8 : 16);
                const size_t rowCount = (mip.height + 3) / 4;
                for (size_t r = 0; r < rowCount && r < rows[s]; ++r) {
                    std::memcpy(mapped + layouts[s].Offset + r * layouts[s].Footprint.RowPitch, data.data() + mip.offset + r * rowBytes, rowBytes);
                }
            }
            upload->Unmap(0, nullptr);

            D3D12_COMMAND_QUEUE_DESC queueDesc {D3D12_COMMAND_LIST_TYPE_DIRECT};
            if (FAILED(device->CreateCommandQueue(&queueDesc, __uuidof(ID3D12CommandQueue), reinterpret_cast<void **>(&queue)))
                || FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, __uuidof(ID3D12CommandAllocator), reinterpret_cast<void **>(&allocator)))
                || FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, nullptr, __uuidof(ID3D12GraphicsCommandList), reinterpret_cast<void **>(&list)))
                || FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, __uuidof(ID3D12Fence), reinterpret_cast<void **>(&fence)))) {
                fail("command objects not made");
                break;
            }
            const D3D12_RESOURCE_STATES shading = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
            D3D12_RESOURCE_BARRIER barrier {};
            barrier.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            barrier.Transition.pResource   = texture;
            barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            barrier.Transition.StateBefore = shading;
            barrier.Transition.StateAfter  = D3D12_RESOURCE_STATE_COPY_DEST;
            list->ResourceBarrier(1, &barrier);
            for (uint32_t s = 0; s < resident; ++s) {
                D3D12_TEXTURE_COPY_LOCATION to {texture, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
                to.SubresourceIndex = s;
                D3D12_TEXTURE_COPY_LOCATION from {upload, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
                from.PlacedFootprint = layouts[s];
                list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
            }
            std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
            list->ResourceBarrier(1, &barrier);
            list->Close();
            ID3D12CommandList *lists[] {list};
            queue->ExecuteCommandLists(1, lists);
            queue->Signal(fence, 1);
            HANDLE done = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            fence->SetEventOnCompletion(1, done);
            ok = WaitForSingleObject(done, 2000) == WAIT_OBJECT_0;
            CloseHandle(done);
            if (!ok) {
                fail("the copy did not finish");
            }
        } while (false);
        if (fence) fence->Release();
        if (list) list->Release();
        if (allocator) allocator->Release();
        if (queue) queue->Release();
        if (upload) upload->Release();
        device->Release();
        if (ok) {
            Core::Trace("texture gpu: %u mips written to %p (%llu bytes)", resident, texture, static_cast<unsigned long long>(total));
        }
        return ok;
    }
} // namespace AvatarMP::Game
