#pragma once

#include <Common/RHITypes.h>
#include <d3d12.h>

namespace RHI
{
    DXGI_FORMAT GetD3D12Format(GPUFormat format);
    DXGI_FORMAT GetD3D12SRGBFormat(GPUFormat format);
    DXGI_FORMAT GetD3D12TypelessFormat(GPUFormat format);
    D3D12_RESOURCE_DESC GetD3D12TextureDesc(const GPUTextureDesc& desc);
    D3D12_SHADER_RESOURCE_VIEW_DESC GetD3D12TextureSRV(const GPUTextureDesc& desc);
    D3D12_UNORDERED_ACCESS_VIEW_DESC GetD3D12TextureUAV(const GPUTextureDesc& desc, uint32_t mip);
    D3D12_COMMAND_LIST_TYPE GetD3D12QueueType(GPUQueueFlags queue);
    D3D12_RESOURCE_STATES GetD3D12BufferState(GPUAccessType access);
    D3D12_RESOURCE_STATES GetD3D12TextureState(GPUTextureLayout layout, GPUQueueFlags queue);
}
