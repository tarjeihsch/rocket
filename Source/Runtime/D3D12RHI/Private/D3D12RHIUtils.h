#pragma once

#include <Common/RHITypes.h>
#include <d3d12.h>
#include <wrl/client.h>

#include <cstdint>
#include <mutex>
#include <vector>

namespace RHI
{
    class D3D12DescriptorHeap
    {
    public:
        void Initialize(ID3D12Device* device, D3D12_DESCRIPTOR_HEAP_TYPE type, uint32_t capacity, bool shader_visible);
        uint32_t Allocate();
        void Free(uint32_t index);
        D3D12_CPU_DESCRIPTOR_HANDLE GetCPUHandle(uint32_t index) const;

        Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> heap;

    private:
        uint32_t increment = 0;
        uint32_t capacity = 0;
        std::vector<uint32_t> free_indices;
        std::mutex mutex;
    };

    void CheckD3D12(HRESULT result, const char* operation);
    void CheckArgument(bool valid, const char* message);
    void SetDebugNameInternal(ID3D12Object* object, const char* name);
    D3D12_HEAP_TYPE GetD3D12HeapType(ID3D12Resource* resource);
    GPUTextureCopyFootprint GetD3D12CopyFootprint(ID3D12Device* device, const D3D12_RESOURCE_DESC& desc,
        uint32_t mip, uint32_t layer, D3D12_PLACED_SUBRESOURCE_FOOTPRINT* layout = nullptr);
    [[noreturn]] void Unsupported(const char* operation);
}
