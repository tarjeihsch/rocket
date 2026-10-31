#include "D3D12RHIUtils.h"

#include <cstdio>
#include <stdexcept>
#include <string>
#include <algorithm>

namespace RHI
{
    GPUTextureCopyFootprint GetD3D12CopyFootprint(ID3D12Device* device, const D3D12_RESOURCE_DESC& desc,
        uint32_t mip, uint32_t layer, D3D12_PLACED_SUBRESOURCE_FOOTPRINT* output)
    {
        const uint32_t layers = desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D ? 1 : desc.DepthOrArraySize;
        CheckArgument(mip < desc.MipLevels && layer < layers, "Texture subresource is out of range");
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout = {};
        GPUTextureCopyFootprint footprint;
        device->GetCopyableFootprints(&desc, mip + layer * desc.MipLevels, 1, 0,
            &layout, &footprint.row_count, &footprint.row_size, &footprint.size);
        CheckArgument(footprint.size != UINT64_MAX, "Invalid texture copy footprint");
        footprint.row_pitch = layout.Footprint.RowPitch;
        footprint.slice_pitch = footprint.row_pitch * footprint.row_count;
        footprint.size = std::max(footprint.size, footprint.slice_pitch * layout.Footprint.Depth);
        footprint.offset_alignment = D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT;
        if (output)
        {
            *output = layout;
        }
        return footprint;
    }

    D3D12_HEAP_TYPE GetD3D12HeapType(ID3D12Resource* resource)
    {
        D3D12_HEAP_PROPERTIES heap = {};
        CheckD3D12(resource->GetHeapProperties(&heap, nullptr), "GetHeapProperties");
        return heap.Type;
    }

    void CheckD3D12(HRESULT result, const char* operation)
    {
        if (FAILED(result))
        {
            char message[256];
            std::snprintf(message, sizeof(message), "[D3D12] %s failed: 0x%08lx", operation, static_cast<unsigned long>(result));
            throw std::runtime_error(message);
        }
    }

    void CheckArgument(bool valid, const char* message)
    {
        if (!valid)
        {
            throw std::invalid_argument(message);
        }
    }

    [[noreturn]] void Unsupported(const char* operation)
    {
        throw std::runtime_error(std::string("D3D12 milestone does not implement ") + operation);
    }

    void SetDebugNameInternal(ID3D12Object* object, const char* name)
    {
        CheckArgument(name != nullptr, "Debug name is required");
        const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name, -1, nullptr, 0);
        CheckArgument(count > 0, "Debug name must be valid UTF-8");
        std::wstring wide_name(count, L'\0');
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name, -1, wide_name.data(), count);
        CheckD3D12(object->SetName(wide_name.c_str()), "SetName");
    }

        void D3D12DescriptorHeap::Initialize(ID3D12Device* device, D3D12_DESCRIPTOR_HEAP_TYPE type, uint32_t count, bool shader_visible)
    {
        D3D12_DESCRIPTOR_HEAP_DESC desc = {};
        desc.Type = type;
        desc.NumDescriptors = count;
        desc.Flags = shader_visible ? D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE : D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
        CheckD3D12(device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&heap)), "CreateDescriptorHeap");
        increment = device->GetDescriptorHandleIncrementSize(type);
        capacity = count;

        if (!shader_visible)
        {
            free_indices.reserve(count);
            for (uint32_t index = count; index > 0; --index)
            {
                free_indices.push_back(index - 1);
            }
        }
    }

    uint32_t D3D12DescriptorHeap::Allocate()
    {
        std::lock_guard lock(mutex);
        if (free_indices.empty())
        {
            throw std::runtime_error("D3D12 resource descriptors exhausted");
        }
        const uint32_t index = free_indices.back();
        free_indices.pop_back();
        return index;
    }

    void D3D12DescriptorHeap::Free(uint32_t index)
    {
        std::lock_guard lock(mutex);
        free_indices.push_back(index);
    }

    D3D12_CPU_DESCRIPTOR_HANDLE D3D12DescriptorHeap::GetCPUHandle(uint32_t index) const
    {
        CheckArgument(index < capacity, "D3D12 descriptor index is out of range");
        auto handle = heap->GetCPUDescriptorHandleForHeapStart();
        handle.ptr += static_cast<SIZE_T>(index) * increment;
        return handle;
    }
}
