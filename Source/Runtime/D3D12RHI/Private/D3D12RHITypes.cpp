#include "D3D12RHITypes.h"

#include "D3D12RHIUtils.h"

#include <algorithm>
#include <bit>
#include <stdexcept>

namespace RHI
{
    D3D12_RESOURCE_DESC GetD3D12TextureDesc(const GPUTextureDesc& desc)
    {
        CheckArgument(desc.width && desc.height && desc.depth && desc.layer_count && desc.sample_count == 1,
            "Invalid texture dimensions or sample count");
        const uint32_t dimension = std::max({ desc.width, desc.height, desc.depth });
        CheckArgument(desc.mip_level_count && desc.mip_level_count <= std::bit_width(dimension), "Invalid texture mip count");
        CheckArgument(desc.layer_count <= D3D12_REQ_TEXTURE2D_ARRAY_AXIS_DIMENSION, "Too many texture layers");

        D3D12_RESOURCE_DESC native = {};
        switch (desc.dimension)
        {
            case GPUTextureDimension::Texture1D:
                CheckArgument(desc.height == 1 && desc.depth == 1, "Invalid 1D texture dimensions");
                native.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE1D;
                break;
            case GPUTextureDimension::Texture2D:
            case GPUTextureDimension::TextureCube:
                CheckArgument(desc.depth == 1, "A 2D texture has depth one");
                CheckArgument(desc.dimension != GPUTextureDimension::TextureCube ||
                    (desc.width == desc.height && desc.layer_count % 6 == 0), "Invalid cube texture");
                native.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
                break;
            case GPUTextureDimension::Texture3D:
                CheckArgument(desc.layer_count == 1 && dimension <= D3D12_REQ_TEXTURE3D_U_V_OR_W_DIMENSION, "Invalid 3D texture");
                native.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE3D;
                break;
            default: throw std::invalid_argument("Texture dimension is required");
        }
        CheckArgument(dimension <= D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION, "Texture dimensions exceed D3D12 limits");
        native.Width = desc.width;
        native.Height = desc.height;
        native.DepthOrArraySize = static_cast<UINT16>(desc.dimension == GPUTextureDimension::Texture3D ? desc.depth : desc.layer_count);
        native.MipLevels = static_cast<UINT16>(desc.mip_level_count);
        native.Format = desc.flags & GPUTextureFlag::SRGBView ? GetD3D12TypelessFormat(desc.format) : GetD3D12Format(desc.format);
        native.SampleDesc.Count = 1;
        if (desc.flags & GPUTextureFlag::UAV)
        {
            native.Flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        }
        return native;
    }

    D3D12_SHADER_RESOURCE_VIEW_DESC GetD3D12TextureSRV(const GPUTextureDesc& desc)
    {
        D3D12_SHADER_RESOURCE_VIEW_DESC view = {};
        view.Format = GetD3D12Format(desc.format);
        view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        switch (desc.dimension)
        {
            case GPUTextureDimension::Texture1D:
                if (desc.layer_count > 1)
                {
                    view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE1DARRAY;
                    view.Texture1DArray.MipLevels = desc.mip_level_count;
                    view.Texture1DArray.ArraySize = desc.layer_count;
                }
                else
                {
                    view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE1D;
                    view.Texture1D.MipLevels = desc.mip_level_count;
                }
                break;
            case GPUTextureDimension::Texture2D:
                if (desc.layer_count > 1)
                {
                    view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
                    view.Texture2DArray.MipLevels = desc.mip_level_count;
                    view.Texture2DArray.ArraySize = desc.layer_count;
                }
                else
                {
                    view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
                    view.Texture2D.MipLevels = desc.mip_level_count;
                }
                break;
            case GPUTextureDimension::Texture3D:
                view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
                view.Texture3D.MipLevels = desc.mip_level_count;
                break;
            case GPUTextureDimension::TextureCube:
                if (desc.layer_count > 6)
                {
                    view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURECUBEARRAY;
                    view.TextureCubeArray.MipLevels = desc.mip_level_count;
                    view.TextureCubeArray.NumCubes = desc.layer_count / 6;
                }
                else
                {
                    view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURECUBE;
                    view.TextureCube.MipLevels = desc.mip_level_count;
                }
                break;
            default: throw std::invalid_argument("Invalid texture view dimension");
        }
        return view;
    }

    D3D12_UNORDERED_ACCESS_VIEW_DESC GetD3D12TextureUAV(const GPUTextureDesc& desc, uint32_t mip)
    {
        D3D12_UNORDERED_ACCESS_VIEW_DESC view = {};
        view.Format = GetD3D12Format(desc.format);
        switch (desc.dimension)
        {
            case GPUTextureDimension::Texture1D:
                if (desc.layer_count > 1)
                {
                    view.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE1DARRAY;
                    view.Texture1DArray.MipSlice = mip;
                    view.Texture1DArray.ArraySize = desc.layer_count;
                }
                else
                {
                    view.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE1D;
                    view.Texture1D.MipSlice = mip;
                }
                break;
            case GPUTextureDimension::Texture2D:
            case GPUTextureDimension::TextureCube:
                if (desc.layer_count > 1)
                {
                    view.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2DARRAY;
                    view.Texture2DArray.MipSlice = mip;
                    view.Texture2DArray.ArraySize = desc.layer_count;
                }
                else
                {
                    view.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
                    view.Texture2D.MipSlice = mip;
                }
                break;
            case GPUTextureDimension::Texture3D:
                view.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE3D;
                view.Texture3D.MipSlice = mip;
                view.Texture3D.WSize = std::max(1u, desc.depth >> mip);
                break;
            default: throw std::invalid_argument("Invalid writable texture view dimension");
        }
        return view;
    }

    DXGI_FORMAT GetD3D12Format(GPUFormat format)
    {
        switch (format)
        {
            case GPUFormat::RGBA8_UNORM:     return DXGI_FORMAT_R8G8B8A8_UNORM;
            case GPUFormat::RGBA8_SRGB:      return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
            case GPUFormat::BGRA8_UNORM:     return DXGI_FORMAT_B8G8R8A8_UNORM;
            case GPUFormat::BGRA8_SRGB:      return DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
            case GPUFormat::R16_FLOAT:       return DXGI_FORMAT_R16_FLOAT;
            case GPUFormat::RG16_FLOAT:      return DXGI_FORMAT_R16G16_FLOAT;
            case GPUFormat::RGBA16_FLOAT:    return DXGI_FORMAT_R16G16B16A16_FLOAT;
            case GPUFormat::R11G11B10_FLOAT:  return DXGI_FORMAT_R11G11B10_FLOAT;
            case GPUFormat::R32_FLOAT:       return DXGI_FORMAT_R32_FLOAT;
            case GPUFormat::RG32_FLOAT:      return DXGI_FORMAT_R32G32_FLOAT;
            case GPUFormat::RGB32_FLOAT:     return DXGI_FORMAT_R32G32B32_FLOAT;
            case GPUFormat::RGBA32_FLOAT:    return DXGI_FORMAT_R32G32B32A32_FLOAT;
            case GPUFormat::RGBA32_UINT:     return DXGI_FORMAT_R32G32B32A32_UINT;
            case GPUFormat::RGBA32_SINT:     return DXGI_FORMAT_R32G32B32A32_SINT;
            case GPUFormat::RGB32_UINT:      return DXGI_FORMAT_R32G32B32_UINT;
            case GPUFormat::RGB32_SINT:      return DXGI_FORMAT_R32G32B32_SINT;
            case GPUFormat::R32_UINT:        return DXGI_FORMAT_R32_UINT;
            case GPUFormat::BC5_UNORM:       return DXGI_FORMAT_BC5_UNORM;
            case GPUFormat::BC7_UNORM:       return DXGI_FORMAT_BC7_UNORM;
            case GPUFormat::BC7_SRGB:        return DXGI_FORMAT_BC7_UNORM_SRGB;
            case GPUFormat::D16_UNORM:       return DXGI_FORMAT_D16_UNORM;
            case GPUFormat::D32_FLOAT:       return DXGI_FORMAT_D32_FLOAT;
            case GPUFormat::D24_UNORM_S8:    return DXGI_FORMAT_D24_UNORM_S8_UINT;
            case GPUFormat::D32_FLOAT_S8:    return DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
            default: throw std::invalid_argument("Unsupported D3D12 format");
        }
    }

    DXGI_FORMAT GetD3D12SRGBFormat(GPUFormat format)
    {
        switch (format)
        {
            case GPUFormat::RGBA8_UNORM: return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
            case GPUFormat::BGRA8_UNORM: return DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
            case GPUFormat::BC7_UNORM:   return DXGI_FORMAT_BC7_UNORM_SRGB;
            default: throw std::invalid_argument("Texture format has no additional sRGB view");
        }
    }

    DXGI_FORMAT GetD3D12TypelessFormat(GPUFormat format)
    {
        switch (format)
        {
            case GPUFormat::RGBA8_UNORM: return DXGI_FORMAT_R8G8B8A8_TYPELESS;
            case GPUFormat::BGRA8_UNORM: return DXGI_FORMAT_B8G8R8A8_TYPELESS;
            case GPUFormat::BC7_UNORM:   return DXGI_FORMAT_BC7_TYPELESS;
            default: throw std::invalid_argument("Texture format has no additional sRGB view");
        }
    }

    D3D12_COMMAND_LIST_TYPE GetD3D12QueueType(GPUQueueFlags queue)
    {
        switch (queue)
        {
            case GPUQueueFlag::Graphics: return D3D12_COMMAND_LIST_TYPE_DIRECT;
            case GPUQueueFlag::Compute:  return D3D12_COMMAND_LIST_TYPE_COMPUTE;
            case GPUQueueFlag::Transfer: return D3D12_COMMAND_LIST_TYPE_COPY;
            default: throw std::invalid_argument("A command list needs exactly one queue type");
        }
    }

    D3D12_RESOURCE_STATES GetD3D12BufferState(GPUAccessType access)
    {
        switch (access)
        {
            case GPUAccessType::Undefined:              return D3D12_RESOURCE_STATE_COMMON;
            case GPUAccessType::General:
            case GPUAccessType::VertexShaderRead:
            case GPUAccessType::ComputeShaderRead:
            case GPUAccessType::FragmentShaderRead:
            case GPUAccessType::ComputeShaderWrite:
            case GPUAccessType::ComputeShaderReadWrite: return D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
            case GPUAccessType::IndirectArgument:       return D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT;
            case GPUAccessType::IndexRead:              return D3D12_RESOURCE_STATE_INDEX_BUFFER;
            case GPUAccessType::TransferSrc:           return D3D12_RESOURCE_STATE_COPY_SOURCE;
            case GPUAccessType::TransferDst:            return D3D12_RESOURCE_STATE_COPY_DEST;
            default: throw std::invalid_argument("Unsupported D3D12 buffer access");
        }
    }

    D3D12_RESOURCE_STATES GetD3D12TextureState(GPUTextureLayout layout, GPUQueueFlags queue)
    {
        switch (layout)
        {
            case GPUTextureLayout::Undefined:       return D3D12_RESOURCE_STATE_COMMON;
            case GPUTextureLayout::General:         return D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
            case GPUTextureLayout::ShaderReadOnly:  return queue == GPUQueueFlag::Compute ?
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE :
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
            case GPUTextureLayout::TransferSrc:     return D3D12_RESOURCE_STATE_COPY_SOURCE;
            case GPUTextureLayout::TransferDst:     return D3D12_RESOURCE_STATE_COPY_DEST;
            default: throw std::invalid_argument("Unsupported D3D12 texture layout");
        }
    }
}
