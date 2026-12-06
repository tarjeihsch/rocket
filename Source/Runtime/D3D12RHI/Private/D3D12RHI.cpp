#include "D3D12RHI.h"
#include "D3D12RHIUtils.h"

#include <D3D12RHIModule.h>
#include <Log.h>
#include <dxgi1_6.h>
#include <d3d12sdklayers.h>

#include <algorithm>
#include <stdexcept>
#include <cstring>
#include <memory>
#include "D3D12RHITypes.h"

RHI::IRHI* CreateD3D12RHI()
{
    return new RHI::D3D12RHI();
}

namespace RHI
{
    // The resource heap holds the textures, then the writable textures, then the storage buffers.
    static constexpr uint32_t TEXTURE_BASE = 0;
    static constexpr uint32_t RW_TEXTURE_BASE = TEXTURE_BASE + TEXTURE_COUNT;
    static constexpr uint32_t BUFFER_BASE = RW_TEXTURE_BASE + RW_TEXTURE_COUNT;
    static constexpr uint32_t RESOURCE_DESCRIPTOR_COUNT = BUFFER_BASE + BUFFER_COUNT;

    static bool SupportsBindings(ID3D12Device* device)
    {
        D3D12_FEATURE_DATA_SHADER_MODEL shader_model = { D3D_SHADER_MODEL_6_6 };
        D3D12_FEATURE_DATA_D3D12_OPTIONS options = {};
        D3D12_FEATURE_DATA_ROOT_SIGNATURE root = { D3D_ROOT_SIGNATURE_VERSION_1_1 };
        return SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &shader_model, sizeof(shader_model))) &&
            shader_model.HighestShaderModel >= D3D_SHADER_MODEL_6_6 &&
            SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &options, sizeof(options))) &&
            options.ResourceBindingTier == D3D12_RESOURCE_BINDING_TIER_3 &&
            SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_ROOT_SIGNATURE, &root, sizeof(root))) &&
            root.HighestVersion >= D3D_ROOT_SIGNATURE_VERSION_1_1;
    }

    D3D12RHI::D3D12RHI()
    {
        InitializeDevice();
        InitializeQueues();
        InitializeDescriptors();
        InitializeRootSignature();
    }

    void D3D12RHI::InitializeDevice()
    {
        UINT factory_flags = 0;
#if D3D12_VALIDATION
        ComPtr<ID3D12Debug1> debug;
        CheckD3D12(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)), "Enable debug layer (install Windows Graphics Tools)");
        debug->EnableDebugLayer();
        debug->SetEnableGPUBasedValidation(TRUE);
        factory_flags = DXGI_CREATE_FACTORY_DEBUG;
#endif
        ComPtr<IDXGIFactory6> factory;
        CheckD3D12(CreateDXGIFactory2(factory_flags, IID_PPV_ARGS(&factory)), "CreateDXGIFactory2");
        for (UINT index = 0; ; ++index)
        {
            ComPtr<IDXGIAdapter1> candidate;
            const HRESULT result = factory->EnumAdapterByGpuPreference(index, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&candidate));
            if (result == DXGI_ERROR_NOT_FOUND)
            {
                break;
            }
            CheckD3D12(result, "EnumAdapterByGpuPreference");
            DXGI_ADAPTER_DESC1 desc = {};
            CheckD3D12(candidate->GetDesc1(&desc), "GetDesc1");
            if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)
            {
                continue;
            }
            ComPtr<ID3D12Device> candidate_device;
            if (FAILED(D3D12CreateDevice(candidate.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&candidate_device))) ||
                !SupportsBindings(candidate_device.Get()))
            {
                continue;
            }
            device = candidate_device;
            WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, adapter.device_name, sizeof(adapter.device_name), nullptr, nullptr);
            adapter.device_id = desc.DeviceId;
            adapter.vendor = static_cast<GPUAdapterVendor>(desc.VendorId);
            break;
        }
        if (!device)
        {
            throw std::runtime_error("No hardware D3D12 adapter supports SM6.6, binding tier 3 and root signature 1.1");
        }

        Log::Printf("[D3D12] Adapter: %s\n", adapter.device_name);
        adapter.max_texture_dimension_2d = D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION;
        adapter.max_texture_dimension_3d = D3D12_REQ_TEXTURE3D_U_V_OR_W_DIMENSION;
        adapter.max_texture_array_layers = D3D12_REQ_TEXTURE2D_ARRAY_AXIS_DIMENSION;
        adapter.max_push_constant_size = RHI::PUSH_CONSTANT_SIZE;
        adapter.max_compute_workgroup_size[0] = D3D12_CS_THREAD_GROUP_MAX_X;
        adapter.max_compute_workgroup_size[1] = D3D12_CS_THREAD_GROUP_MAX_Y;
        adapter.max_compute_workgroup_size[2] = D3D12_CS_THREAD_GROUP_MAX_Z;
        std::fill_n(adapter.max_compute_workgroup_count, 3, D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION);
        adapter.max_sampled_textures = RHI::TEXTURE_COUNT;
        adapter.max_storage_textures = RHI::RW_TEXTURE_COUNT;
        adapter.max_storage_buffers = RHI::BUFFER_COUNT;
        adapter.max_samplers = RHI::SAMPLER_COUNT;
        adapter.bindless_support = true;
        adapter.graphics_queue = true;
        adapter.compute_queue = true;
        adapter.transfer_queue = true;

    }

    void D3D12RHI::InitializeDescriptors()
    {
        resource_heap.Initialize(device.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, RESOURCE_DESCRIPTOR_COUNT, true);
        sampler_heap.Initialize(device.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, RHI::SAMPLER_COUNT, true);
        resource_views.Initialize(device.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, RESOURCE_DESCRIPTOR_COUNT * 2, false);
        sampler_views.Initialize(device.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, RHI::SAMPLER_COUNT * 2, false);
    }

    void D3D12RHI::CreateTextureViews(const GPUTextureDesc& desc, D3D12GPUTexture& texture)
    {
        texture.view_heap = &resource_views;
        if (desc.flags & GPUTextureFlag::SRV)
        {
            auto view = GetD3D12TextureSRV(desc);
            texture.srv = resource_views.Allocate();
            device->CreateShaderResourceView(texture.resource.Get(), &view, resource_views.GetCPUHandle(texture.srv));
            if (desc.flags & GPUTextureFlag::SRGBView)
            {
                view.Format = GetD3D12SRGBFormat(desc.format);
                texture.srgb_srv = resource_views.Allocate();
                device->CreateShaderResourceView(texture.resource.Get(), &view, resource_views.GetCPUHandle(texture.srgb_srv));
            }
        }
        if (desc.flags & GPUTextureFlag::UAV)
        {
            texture.uavs.reserve(desc.mip_level_count);
            for (uint32_t mip = 0; mip < desc.mip_level_count; ++mip)
            {
                const auto view = GetD3D12TextureUAV(desc, mip);
                const uint32_t index = resource_views.Allocate();
                texture.uavs.push_back(index);
                device->CreateUnorderedAccessView(texture.resource.Get(), nullptr, &view, resource_views.GetCPUHandle(index));
            }
        }
    }

    GPUTextureCopyFootprint D3D12RHI::GetTextureCopyFootprint(const GPUTextureDesc& desc, uint32_t mip, uint32_t layer) const
    {
        IRHI::GetTextureCopyFootprint(desc, mip, layer);
        return GetD3D12CopyFootprint(device.Get(), GetD3D12TextureDesc(desc), mip, layer);
    }

    void D3D12RHI::SetTexture(uint32_t index, const GPUTexture* texture)
    {
        CheckArgument(texture && index < RHI::TEXTURE_COUNT, "Invalid texture table index");
        const auto* native = static_cast<const D3D12GPUTexture*>(texture);
        CheckArgument(native->srv != UINT32_MAX, "Texture needs an SRV");
        const uint32_t first = TEXTURE_BASE + index - index % 2;
        const uint32_t srgb = native->srgb_srv != UINT32_MAX ? native->srgb_srv : native->srv;
        device->CopyDescriptorsSimple(1, resource_heap.GetCPUHandle(first),
            resource_views.GetCPUHandle(native->srv), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        device->CopyDescriptorsSimple(1, resource_heap.GetCPUHandle(first + 1),
            resource_views.GetCPUHandle(srgb), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    }

    void D3D12RHI::SetRWTexture(uint32_t index, const GPUTexture* texture, uint32_t mip)
    {
        CheckArgument(texture && index < RHI::RW_TEXTURE_COUNT, "Invalid writable texture table index");
        const auto* native = static_cast<const D3D12GPUTexture*>(texture);
        CheckArgument(mip < native->uavs.size(), "Texture needs a UAV for this mip");
        device->CopyDescriptorsSimple(1, resource_heap.GetCPUHandle(RW_TEXTURE_BASE + index),
            resource_views.GetCPUHandle(native->uavs[mip]), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    }

    void D3D12RHI::SetBuffer(uint32_t index, const GPUBuffer* buffer)
    {
        CheckArgument(buffer && index < RHI::BUFFER_COUNT, "Invalid storage buffer table index");
        const auto* native = static_cast<const D3D12GPUBuffer*>(buffer);
        CheckArgument(native->view != UINT32_MAX, "Bindless storage buffers require Default memory and the Storage flag");
        device->CopyDescriptorsSimple(1, resource_heap.GetCPUHandle(BUFFER_BASE + index),
            resource_views.GetCPUHandle(native->view), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    }

    void D3D12RHI::SetSampler(uint32_t index, const GPUSampler* sampler)
    {
        CheckArgument(sampler && index < RHI::SAMPLER_COUNT, "Invalid sampler table index");
        const auto* native = static_cast<const D3D12GPUSampler*>(sampler);
        device->CopyDescriptorsSimple(1, sampler_heap.GetCPUHandle(index),
            sampler_views.GetCPUHandle(native->view), D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
    }

    void D3D12RHI::InitializeRootSignature()
    {
        D3D12_ROOT_PARAMETER1 parameters[1] = {};
        parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        parameters[0].Constants.Num32BitValues = RHI::PUSH_CONSTANT_SIZE / 4;
        D3D12_VERSIONED_ROOT_SIGNATURE_DESC root = {};
        root.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
        root.Desc_1_1.NumParameters = 1;
        root.Desc_1_1.pParameters = parameters;
        root.Desc_1_1.Flags = D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED |
            D3D12_ROOT_SIGNATURE_FLAG_SAMPLER_HEAP_DIRECTLY_INDEXED;
        ComPtr<ID3DBlob> serialized;
        ComPtr<ID3DBlob> errors;
        const HRESULT result = D3D12SerializeVersionedRootSignature(&root, &serialized, &errors);
        if (errors)
        {
            Log::Printf("[D3D12] %s\n", static_cast<const char*>(errors->GetBufferPointer()));
        }
        CheckD3D12(result, "Serialize root signature");
        CheckD3D12(device->CreateRootSignature(0, serialized->GetBufferPointer(), serialized->GetBufferSize(), IID_PPV_ARGS(&root_signature)), "CreateRootSignature");
        CheckValidation();
    }

    GPUAdapter D3D12RHI::GetAdapater() const
    {
        return adapter;
    }

    void D3D12RHI::CheckValidation() const
    {
#if D3D12_VALIDATION
        ComPtr<ID3D12InfoQueue> info;
        CheckD3D12(device.As(&info), "Get validation messages");
        bool failed = false;
        const uint64_t count = info->GetNumStoredMessagesAllowedByRetrievalFilter();
        for (uint64_t index = 0; index < count; ++index)
        {
            SIZE_T size = 0;
            CheckD3D12(info->GetMessage(index, nullptr, &size), "Get validation message size");
            std::vector<uint8_t> storage(size);
            auto* message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
            CheckD3D12(info->GetMessage(index, message, &size), "Get validation message");
            if (message->Severity <= D3D12_MESSAGE_SEVERITY_WARNING)
            {
                Log::Printf("[D3D12 validation] %s\n", message->pDescription);
                failed = true;
            }
        }
        info->ClearStoredMessages();
        if (failed)
        {
            throw std::runtime_error("D3D12 validation reported errors or warnings");
        }
#endif
    }

    D3D12GPUBuffer::~D3D12GPUBuffer()
    {
        if (mapped)
        {
            resource->Unmap(0, nullptr);
        }
        if (view != UINT32_MAX)
        {
            view_heap->Free(view);
        }
    }

    D3D12GPUTexture::~D3D12GPUTexture()
    {
        if (srv != UINT32_MAX)
        {
            view_heap->Free(srv);
        }
        if (srgb_srv != UINT32_MAX)
        {
            view_heap->Free(srgb_srv);
        }
        for (uint32_t view : uavs)
        {
            view_heap->Free(view);
        }
    }

    D3D12GPUSampler::~D3D12GPUSampler()
    {
        if (view != UINT32_MAX)
        {
            view_heap->Free(view);
        }
    }

    void D3D12GPUBuffer::SetDebugName(const char* name)
    {
        SetDebugNameInternal(resource.Get(), name);
    }

    uint64_t D3D12GPUBuffer::GetVirtualAddress() const
    {
        return resource->GetGPUVirtualAddress();
    }

    void* D3D12GPUBuffer::Lock()
    {
        CheckArgument(mapped || GetD3D12HeapType(resource.Get()) == D3D12_HEAP_TYPE_READBACK, "Default buffers cannot be mapped");
        if (!mapped)
        {
            const D3D12_RANGE read_range = { 0, static_cast<SIZE_T>(resource->GetDesc().Width) };
            CheckD3D12(resource->Map(0, &read_range, &mapped), "Map readback buffer");
        }
        return mapped;
    }

    void D3D12GPUBuffer::Unlock()
    {
        if (mapped && GetD3D12HeapType(resource.Get()) == D3D12_HEAP_TYPE_READBACK)
        {
            const D3D12_RANGE no_writes = {};
            resource->Unmap(0, &no_writes);
            mapped = nullptr;
        }
    }

    void D3D12GPUTexture::SetDebugName(const char* name)
    {
        SetDebugNameInternal(resource.Get(), name);
    }

    void D3D12GPUSampler::SetDebugName(const char*)
    {
        // A D3D12 sampler is a descriptor, without a nameable native object.
    }

    void D3D12GPUComputePipeline::SetDebugName(const char* name)
    {
        SetDebugNameInternal(pipeline.Get(), name);
    }

    GPUBuffer* D3D12RHI::CreateBuffer(const GPUBufferDesc& desc)
    {
        CheckArgument(desc.size != 0, "Buffer size must be nonzero");
        if (desc.pool || (desc.flags & GPUBufferFlag::AccelerationStructure))
        {
            Unsupported("memory pools or acceleration structure buffers");
        }
        D3D12_HEAP_PROPERTIES heap = {};
        D3D12_RESOURCE_STATES state;
        switch (desc.heap_type)
        {
            case GPUHeapType::Default: heap.Type = D3D12_HEAP_TYPE_DEFAULT; state = D3D12_RESOURCE_STATE_COMMON; break;
            case GPUHeapType::Upload: heap.Type = D3D12_HEAP_TYPE_UPLOAD; state = D3D12_RESOURCE_STATE_GENERIC_READ; break;
            case GPUHeapType::Readback: heap.Type = D3D12_HEAP_TYPE_READBACK; state = D3D12_RESOURCE_STATE_COPY_DEST; break;
            default: throw std::invalid_argument("Buffer heap type is required");
        }
        heap.CreationNodeMask = 1;
        heap.VisibleNodeMask = 1;
        D3D12_RESOURCE_DESC native_desc = {};
        native_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        native_desc.Width = desc.size;
        native_desc.Height = 1;
        native_desc.DepthOrArraySize = 1;
        native_desc.MipLevels = 1;
        native_desc.SampleDesc.Count = 1;
        native_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        if (desc.heap_type == GPUHeapType::Default && (desc.flags & GPUBufferFlag::Storage))
        {
            native_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        }
        auto buffer = std::make_unique<D3D12GPUBuffer>();
        CheckD3D12(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &native_desc, state, nullptr, IID_PPV_ARGS(&buffer->resource)), "Create buffer");
        if (desc.heap_type == GPUHeapType::Upload)
        {
            const D3D12_RANGE no_reads = {};
            CheckD3D12(buffer->resource->Map(0, &no_reads, &buffer->mapped), "Map upload buffer");
        }
        if (native_desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS)
        {
            CheckArgument(desc.size % 4 == 0 && desc.size / 4 <= (1ull << D3D12_REQ_BUFFER_RESOURCE_TEXEL_COUNT_2_TO_EXP),
                "Storage buffers require a valid DWORD size");
            buffer->view_heap = &resource_views;
            buffer->view = resource_views.Allocate();
            D3D12_UNORDERED_ACCESS_VIEW_DESC view = {};
            view.Format = DXGI_FORMAT_R32_TYPELESS;
            view.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
            view.Buffer.NumElements = static_cast<UINT>(desc.size / 4);
            view.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
            device->CreateUnorderedAccessView(buffer->resource.Get(), nullptr, &view, resource_views.GetCPUHandle(buffer->view));
        }
        return buffer.release();
    }

    GPUTexture* D3D12RHI::CreateTexture(const GPUTextureDesc& desc)
    {
        if (desc.pool || (desc.flags & (GPUTextureFlag::RenderTarget | GPUTextureFlag::DepthTarget)))
        {
            Unsupported("texture memory pools or render targets");
        }
        CheckArgument(desc.width && desc.height && desc.depth && desc.layer_count && desc.mip_level_count &&
            desc.layer_count <= adapter.max_texture_array_layers && desc.mip_level_count <= 15 && desc.sample_count == 1,
            "Invalid texture dimensions or sample count");
        CheckArgument(desc.format != GPUFormat::D16_UNORM && desc.format != GPUFormat::D32_FLOAT &&
            desc.format != GPUFormat::D24_UNORM_S8 && desc.format != GPUFormat::D32_FLOAT_S8, "Depth textures are not implemented");

        D3D12_RESOURCE_DESC native_desc = GetD3D12TextureDesc(desc);
        if (desc.flags & GPUTextureFlag::UAV)
        {
            D3D12_FEATURE_DATA_FORMAT_SUPPORT support = { GetD3D12Format(desc.format) };
            CheckD3D12(device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof(support)), "Query UAV format");
            CheckArgument((support.Support1 & D3D12_FORMAT_SUPPORT1_TYPED_UNORDERED_ACCESS_VIEW) != 0,
                "Texture format does not support UAVs");
            native_desc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        }
        D3D12_HEAP_PROPERTIES heap = {};
        heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        heap.CreationNodeMask = 1;
        heap.VisibleNodeMask = 1;
        auto texture = std::make_unique<D3D12GPUTexture>();
        CheckD3D12(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &native_desc,
            D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&texture->resource)), "Create texture");
        CreateTextureViews(desc, *texture);
        return texture.release();
    }

    GPUSampler* D3D12RHI::CreateSampler(const GPUSamplerDesc& desc)
    {
        CheckArgument(desc.minLod <= desc.maxLod &&
            (!desc.anisotropyEnable || (desc.maxAnisotropy >= 1 && desc.maxAnisotropy <= 16)),
            "Invalid sampler LOD or anisotropy");
        CheckArgument(!desc.compareEnable || desc.reductionMode == GPUSamplerReductionMode::WeightedAverage,
            "A comparison sampler cannot use min/max reduction");
        auto sampler = std::make_unique<D3D12GPUSampler>();
        D3D12_SAMPLER_DESC native = {};
        D3D12_FILTER_REDUCTION_TYPE reduction = D3D12_FILTER_REDUCTION_TYPE_STANDARD;
        if (desc.compareEnable) reduction = D3D12_FILTER_REDUCTION_TYPE_COMPARISON;
        if (desc.reductionMode == GPUSamplerReductionMode::Min) reduction = D3D12_FILTER_REDUCTION_TYPE_MINIMUM;
        if (desc.reductionMode == GPUSamplerReductionMode::Max) reduction = D3D12_FILTER_REDUCTION_TYPE_MAXIMUM;
        native.Filter = desc.anisotropyEnable ? D3D12_ENCODE_ANISOTROPIC_FILTER(reduction) : D3D12_ENCODE_BASIC_FILTER(
            desc.minFilter == GPUFilter::Linear ? D3D12_FILTER_TYPE_LINEAR : D3D12_FILTER_TYPE_POINT,
            desc.magFilter == GPUFilter::Linear ? D3D12_FILTER_TYPE_LINEAR : D3D12_FILTER_TYPE_POINT,
            desc.mipFilter == GPUFilter::Linear ? D3D12_FILTER_TYPE_LINEAR : D3D12_FILTER_TYPE_POINT, reduction);
        auto address_mode = [](GPUSamplerAddressMode mode)
        {
            switch (mode)
            {
                case GPUSamplerAddressMode::Repeat: return D3D12_TEXTURE_ADDRESS_MODE_WRAP;
                case GPUSamplerAddressMode::MirroredRepeat: return D3D12_TEXTURE_ADDRESS_MODE_MIRROR;
                case GPUSamplerAddressMode::ClampToEdge: return D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
                case GPUSamplerAddressMode::ClampToBorder: return D3D12_TEXTURE_ADDRESS_MODE_BORDER;
                default: throw std::invalid_argument("Invalid sampler address mode");
            }
        };
        native.AddressU = address_mode(desc.addressU);
        native.AddressV = address_mode(desc.addressV);
        native.AddressW = address_mode(desc.addressW);
        native.MipLODBias = desc.mipLodBias;
        native.MinLOD = desc.minLod;
        native.MaxLOD = desc.maxLod;
        native.MaxAnisotropy = desc.anisotropyEnable ? static_cast<UINT>(desc.maxAnisotropy) : 1;
        native.ComparisonFunc = static_cast<D3D12_COMPARISON_FUNC>(static_cast<uint32_t>(desc.compareOp) + 1);
        std::fill_n(native.BorderColor, 3, desc.borderColor == GPUBorderColor::OpaqueWhite ? 1.0f : 0.0f);
        native.BorderColor[3] = desc.borderColor == GPUBorderColor::TransparentBlack ? 0.0f : 1.0f;
        sampler->view_heap = &sampler_views;
        sampler->view = sampler_views.Allocate();
        device->CreateSampler(&native, sampler_views.GetCPUHandle(sampler->view));
        return sampler.release();
    }

    GPUShader* D3D12RHI::CreateShader(const GPUShaderDesc& desc)
    {
        CheckArgument(desc.bytecode && desc.bytecode_size >= 4 && std::memcmp(desc.bytecode, "DXBC", 4) == 0,
            "D3D12 shaders require DXIL bytecode");
        CheckArgument(desc.stage_flag == GPUShaderStageFlag::Vertex || desc.stage_flag == GPUShaderStageFlag::Fragment ||
            desc.stage_flag == GPUShaderStageFlag::Compute, "A shader needs one stage");
        auto shader = std::make_unique<D3D12GPUShader>();
        shader->stage = desc.stage_flag;
        const auto* bytes = static_cast<const uint8_t*>(desc.bytecode);
        shader->bytecode.assign(bytes, bytes + desc.bytecode_size);
        return shader.release();
    }

    GPUComputePipeline* D3D12RHI::CreateComputePipeline(const GPUComputePipelineDesc& desc)
    {
        CheckArgument(desc.computeShader != nullptr, "Compute shader is required");
        const auto* shader = static_cast<const D3D12GPUShader*>(desc.computeShader);
        CheckArgument(shader->stage == GPUShaderStageFlag::Compute, "Pipeline shader must be compute");
        D3D12_COMPUTE_PIPELINE_STATE_DESC native = {};
        native.pRootSignature = root_signature.Get();
        native.CS = { shader->bytecode.data(), shader->bytecode.size() };
        auto pipeline = std::make_unique<D3D12GPUComputePipeline>();
        CheckD3D12(device->CreateComputePipelineState(&native, IID_PPV_ARGS(&pipeline->pipeline)), "Create compute pipeline");
        return pipeline.release();
    }

    void D3D12RHI::InitializeQueues()
    {
        const D3D12_COMMAND_LIST_TYPE types[] = { D3D12_COMMAND_LIST_TYPE_DIRECT, D3D12_COMMAND_LIST_TYPE_COMPUTE, D3D12_COMMAND_LIST_TYPE_COPY };
        for (uint32_t index = 0; index < 3; ++index)
        {
            D3D12_COMMAND_QUEUE_DESC desc = {};
            desc.Type = types[index];
            CheckD3D12(device->CreateCommandQueue(&desc, IID_PPV_ARGS(&queues[index].queue)), "CreateCommandQueue");
            CheckD3D12(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&queues[index].completion.fence)), "Create queue fence");
        }

    }

    D3D12GPUFence::D3D12GPUFence()
    {
        event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!event)
        {
            throw std::runtime_error("Could not create D3D12 fence event");
        }
    }

    D3D12GPUFence::~D3D12GPUFence()
    {
        CloseHandle(event);
    }

    void D3D12GPUFence::SetDebugName(const char* name)
    {
        SetDebugNameInternal(fence.Get(), name);
    }

    uint64_t D3D12GPUFence::GetCompletedValue() const
    {
        const uint64_t value = fence->GetCompletedValue();
        if (value == UINT64_MAX)
        {
            throw std::runtime_error("D3D12 device was removed while waiting for a fence");
        }
        return value;
    }

    void D3D12GPUFence::Wait(uint64_t value) const
    {
        if (GetCompletedValue() >= value)
        {
            return;
        }
        // An event may have one outstanding wait. Sharing a fence across CPU
        // threads remains safe without allocating an event for each wait.
        std::lock_guard lock(wait_mutex);
        CheckD3D12(fence->SetEventOnCompletion(value, event), "SetEventOnCompletion");
        if (WaitForSingleObject(event, INFINITE) != WAIT_OBJECT_0)
        {
            throw std::runtime_error("D3D12 fence wait failed");
        }
        GetCompletedValue();
    }

    D3D12GPUQueue& D3D12RHI::GetQueue(GPUQueueFlags flags)
    {
        switch (flags)
        {
            case GPUQueueFlag::Graphics: return queues[0];
            case GPUQueueFlag::Compute:  return queues[1];
            case GPUQueueFlag::Transfer: return queues[2];
            default: throw std::invalid_argument("Exactly one queue type is required");
        }
    }

    GPUCommandList* D3D12RHI::CreateCommandList(const GPUCommandListDesc& desc)
    {
        auto list = std::make_unique<D3D12GPUCommandList>();
        list->rhi = this;
        list->queue = &GetQueue(desc.queue_flags);
        list->queue_flags = desc.queue_flags;
        const auto type = GetD3D12QueueType(desc.queue_flags);
        for (uint32_t index = 0; index < CONCURRENT_FRAME_COUNT; ++index)
        {
            CheckD3D12(device->CreateCommandAllocator(type, IID_PPV_ARGS(&list->allocators[index])), "CreateCommandAllocator");
            CheckD3D12(device->CreateCommandList(0, type, list->allocators[index].Get(), nullptr, IID_PPV_ARGS(&list->commands[index])), "CreateCommandList");
            CheckD3D12(list->commands[index]->Close(), "Close initial command list");
        }
        return list.release();
    }

    GPUFence* D3D12RHI::CreateFence()
    {
        auto fence = std::make_unique<D3D12GPUFence>();
        CheckD3D12(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence->fence)), "CreateFence");
        return fence.release();
    }

    uint64_t D3D12RHI::SubmitCommands(D3D12GPUCommandList* list, D3D12GPUFence* fence, uint64_t value)
    {
        CheckArgument(list && list->rhi == this && list->closed && !list->recording, "Submit requires a closed command list");
        auto& queue = *list->queue;
        std::lock_guard lock(queue.mutex);
        for (const auto& wait : queue.waits)
        {
            CheckD3D12(queue.queue->Wait(wait.fence.Get(), wait.value), "Queue Wait");
        }
        queue.waits.clear();
        ID3D12CommandList* commands[] = { list->commands[list->slot].Get() };
        queue.queue->ExecuteCommandLists(1, commands);
        const uint64_t completion = ++queue.value;
        CheckD3D12(queue.queue->Signal(queue.completion.fence.Get(), completion), "Signal queue completion");
        list->retire_values[list->slot] = completion;
        list->closed = false;
        if (fence)
        {
            CheckD3D12(queue.queue->Signal(fence->fence.Get(), value), "Signal fence");
        }
        return completion;
    }

    void D3D12RHI::Submit(GPUCommandList* list, GPUFence* fence, uint64_t value)
    {
        CheckArgument(fence && value != UINT64_MAX, "A submission requires a fence and a valid value");
        SubmitCommands(static_cast<D3D12GPUCommandList*>(list), static_cast<D3D12GPUFence*>(fence), value);
    }

    void D3D12RHI::SubmitImmediate(GPUCommandList* list)
    {
        auto* native = static_cast<D3D12GPUCommandList*>(list);
        const uint64_t value = SubmitCommands(native, nullptr, 0);
        native->queue->completion.Wait(value);
        CheckValidation();
    }

    void D3D12RHI::Wait(GPUQueueFlags flags, GPUFence* fence, uint64_t value)
    {
        CheckArgument(fence && value != UINT64_MAX, "A queue wait requires a fence and a valid value");
        auto& queue = GetQueue(flags);
        std::lock_guard lock(queue.mutex);
        queue.waits.push_back({ static_cast<D3D12GPUFence*>(fence)->fence, value });
    }

    void D3D12RHI::WaitIdle()
    {
        for (auto& queue : queues)
        {
            uint64_t value;
            {
                std::lock_guard lock(queue.mutex);
                value = ++queue.value;
                CheckD3D12(queue.queue->Signal(queue.completion.fence.Get(), value), "Signal idle fence");
            }
            queue.completion.Wait(value);
        }
        CheckValidation();
    }

    ID3D12GraphicsCommandList* D3D12GPUCommandList::GetCommands() const
    {
        CheckArgument(recording, "Command list must be recording");
        return commands[slot].Get();
    }

    void D3D12GPUCommandList::RequireCompute() const
    {
        CheckArgument(recording && queue_flags != GPUQueueFlag::Transfer, "Command requires a recording direct or compute list");
    }

    void D3D12GPUCommandList::Begin()
    {
        CheckArgument(!recording, "Command list is already recording");
        slot = (slot + 1) % CONCURRENT_FRAME_COUNT;
        queue->completion.Wait(retire_values[slot]);
        CheckD3D12(allocators[slot]->Reset(), "Reset command allocator");
        CheckD3D12(commands[slot]->Reset(allocators[slot].Get(), nullptr), "Reset command list");
        recording = true;
        closed = false;
        compute_pipeline_set = false;
        if (queue_flags != GPUQueueFlag::Transfer)
        {
            ID3D12DescriptorHeap* heaps[] = { rhi->resource_heap.heap.Get(), rhi->sampler_heap.heap.Get() };
            commands[slot]->SetDescriptorHeaps(2, heaps);
            commands[slot]->SetComputeRootSignature(rhi->root_signature.Get());
        }
    }

    void D3D12GPUCommandList::End()
    {
        CheckD3D12(GetCommands()->Close(), "Close command list");
        recording = false;
        closed = true;
    }

    void D3D12GPUCommandList::SetComputePipeline(const GPUComputePipeline* pipeline)
    {
        RequireCompute();
        CheckArgument(pipeline != nullptr, "Compute pipeline is required");
        GetCommands()->SetPipelineState(static_cast<const D3D12GPUComputePipeline*>(pipeline)->pipeline.Get());
        compute_pipeline_set = true;
    }

    void D3D12GPUCommandList::SetPushConstants(const void* data, uint32_t size)
    {
        RequireCompute();
        CheckArgument(data && size != 0 && size % 4 == 0 && size <= RHI::PUSH_CONSTANT_SIZE, "Invalid push constant size");
        GetCommands()->SetComputeRoot32BitConstants(0, size / 4, data, 0);
    }

    void D3D12GPUCommandList::Dispatch(uint32_t x, uint32_t y, uint32_t z)
    {
        RequireCompute();
        CheckArgument(compute_pipeline_set && x <= D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION &&
            y <= D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION && z <= D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION,
            "Dispatch requires a pipeline and valid group counts");
        GetCommands()->Dispatch(x, y, z);
    }

    static void CheckBufferRange(const D3D12GPUBuffer* buffer, uint64_t offset, uint64_t size)
    {
        CheckArgument(buffer && size && offset <= buffer->resource->GetDesc().Width && size <= buffer->resource->GetDesc().Width - offset, "Buffer range is out of bounds");
    }

    void D3D12GPUCommandList::CopyBufferToBuffer(GPUBuffer* src, GPUBuffer* dst, uint64_t size, uint64_t src_offset, uint64_t dst_offset)
    {
        const auto* source = static_cast<const D3D12GPUBuffer*>(src);
        const auto* destination = static_cast<const D3D12GPUBuffer*>(dst);
        CheckBufferRange(source, src_offset, size);
        CheckBufferRange(destination, dst_offset, size);
        CheckArgument(source != destination && GetD3D12HeapType(source->resource.Get()) != D3D12_HEAP_TYPE_READBACK &&
            GetD3D12HeapType(destination->resource.Get()) != D3D12_HEAP_TYPE_UPLOAD, "Invalid buffer copy heap types or self-copy");
        GetCommands()->CopyBufferRegion(destination->resource.Get(), dst_offset, source->resource.Get(), src_offset, size);
    }

    void D3D12GPUCommandList::CopyBufferToTexture(GPUBuffer* src, uint64_t src_offset, GPUTexture* dst,
        uint32_t width, uint32_t height, uint32_t mip, uint32_t layer)
    {
        CheckArgument(dst != nullptr, "Texture copy needs a destination");
        const auto* source = static_cast<const D3D12GPUBuffer*>(src);
        const auto* destination = static_cast<const D3D12GPUTexture*>(dst);
        const auto desc = destination->resource->GetDesc();
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout = {};
        const auto footprint = GetD3D12CopyFootprint(rhi->device.Get(), desc, mip, layer, &layout);
        CheckBufferRange(source, src_offset, footprint.size);
        CheckArgument(src_offset % footprint.offset_alignment == 0 &&
            width == layout.Footprint.Width && height == layout.Footprint.Height,
            "Texture copy must use an aligned complete mip/layer footprint");
        D3D12_TEXTURE_COPY_LOCATION from = {};
        from.pResource = source->resource.Get();
        from.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        from.PlacedFootprint = layout;
        from.PlacedFootprint.Offset = src_offset;
        D3D12_TEXTURE_COPY_LOCATION to = {};
        to.pResource = destination->resource.Get();
        to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        to.SubresourceIndex = mip + layer * desc.MipLevels;
        GetCommands()->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
    }

    void D3D12GPUCommandList::CopyTextureToBuffer(GPUTexture* src, uint32_t width, uint32_t height,
        uint32_t mip, uint32_t layer, GPUBuffer* dst, uint64_t dst_offset)
    {
        CheckArgument(src != nullptr, "Texture copy needs a source");
        const auto* source = static_cast<const D3D12GPUTexture*>(src);
        const auto* destination = static_cast<const D3D12GPUBuffer*>(dst);
        const auto desc = source->resource->GetDesc();
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout = {};
        const auto footprint = GetD3D12CopyFootprint(rhi->device.Get(), desc, mip, layer, &layout);
        CheckBufferRange(destination, dst_offset, footprint.size);
        CheckArgument(GetD3D12HeapType(destination->resource.Get()) != D3D12_HEAP_TYPE_UPLOAD,
            "Upload buffers are read-only on the GPU");
        CheckArgument(dst_offset % footprint.offset_alignment == 0 &&
            width == layout.Footprint.Width && height == layout.Footprint.Height,
            "Texture copy must use an aligned complete mip/layer footprint");
        D3D12_TEXTURE_COPY_LOCATION from = {};
        from.pResource = source->resource.Get();
        from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        from.SubresourceIndex = mip + layer * desc.MipLevels;
        D3D12_TEXTURE_COPY_LOCATION to = {};
        to.pResource = destination->resource.Get();
        to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        to.PlacedFootprint = layout;
        to.PlacedFootprint.Offset = dst_offset;
        GetCommands()->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
    }

    void D3D12GPUCommandList::CopyTextureToTexture(GPUTexture* src, GPUTexture* dst, uint32_t width, uint32_t height)
    {
        CheckArgument(src && dst && src != dst, "Texture copy requires distinct textures");
        const auto* source = static_cast<const D3D12GPUTexture*>(src);
        const auto* destination = static_cast<const D3D12GPUTexture*>(dst);
        const auto source_desc = source->resource->GetDesc();
        const auto destination_desc = destination->resource->GetDesc();
        CheckArgument(source_desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D &&
            destination_desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D &&
            source_desc.Format == destination_desc.Format && width && height && width <= source_desc.Width &&
            height <= source_desc.Height && width <= destination_desc.Width && height <= destination_desc.Height,
            "Texture copy requires compatible 2D regions");
        D3D12_TEXTURE_COPY_LOCATION from = {};
        from.pResource = source->resource.Get();
        from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        D3D12_TEXTURE_COPY_LOCATION to = {};
        to.pResource = destination->resource.Get();
        to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        const D3D12_BOX box = { 0, 0, 0, width, height, 1 };
        GetCommands()->CopyTextureRegion(&to, 0, 0, 0, &from, &box);
    }

    static void GetQueueTransferStates(GPUQueueFlags queue, GPUQueueFlags src, GPUQueueFlags dst,
        D3D12_RESOURCE_STATES& before, D3D12_RESOURCE_STATES& after)
    {
        if (src == dst)
        {
            return;
        }
        GetD3D12QueueType(src);
        GetD3D12QueueType(dst);
        CheckArgument(queue == src || queue == dst, "Queue handover must be recorded on its source and destination");
        // A fence orders the halves. COMMON bridges the copy queue and the
        // direct/compute queues without Vulkan-style queue family ownership.
        if (queue == src) after = D3D12_RESOURCE_STATE_COMMON;
        else before = D3D12_RESOURCE_STATE_COMMON;
    }

    static void AddBarrier(std::vector<D3D12_RESOURCE_BARRIER>& barriers, ID3D12Resource* resource,
        D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after, GPUQueueFlags queue)
    {
        if (queue == GPUQueueFlag::Transfer)
        {
            constexpr uint32_t copy_states = D3D12_RESOURCE_STATE_COPY_SOURCE | D3D12_RESOURCE_STATE_COPY_DEST;
            CheckArgument(((before | after) & ~copy_states) == 0, "Copy queues only support copy states and COMMON");
            // Copy queues use COMMON for every copy access. Promotion/decay and
            // the queue fence provide ordering; COPY_* states belong to direct
            // and compute queues and must not impose a texture layout here.
            return;
        }
        else if (queue == GPUQueueFlag::Compute)
        {
            CheckArgument(((before | after) & D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE) == 0,
                "Compute queues cannot transition pixel shader states");
        }
        D3D12_RESOURCE_BARRIER barrier = {};
        if (before == after)
        {
            if (after != D3D12_RESOURCE_STATE_UNORDERED_ACCESS) return;
            barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
            barrier.UAV.pResource = resource;
        }
        else
        {
            barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            barrier.Transition.pResource = resource;
            barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            barrier.Transition.StateBefore = before;
            barrier.Transition.StateAfter = after;
        }
        barriers.push_back(barrier);
    }

    void D3D12GPUCommandList::Barrier(const GPUBufferBarrier* buffers, uint32_t buffer_count,
        const GPUTextureBarrier* textures, uint32_t texture_count)
    {
        GetCommands();
        CheckArgument((!buffer_count || buffers) && (!texture_count || textures), "Barrier arrays are required");
        std::vector<D3D12_RESOURCE_BARRIER> barriers;
        barriers.reserve(static_cast<size_t>(buffer_count) + texture_count);
        for (uint32_t index = 0; index < buffer_count; ++index)
        {
            const auto& barrier = buffers[index];
            CheckArgument(barrier.buffer != nullptr, "Buffer barrier needs a resource");
            const auto* buffer = static_cast<const D3D12GPUBuffer*>(barrier.buffer);
            auto before = GetD3D12BufferState(barrier.src_access);
            auto after = GetD3D12BufferState(barrier.dst_access);
            if (GetD3D12HeapType(buffer->resource.Get()) == D3D12_HEAP_TYPE_UPLOAD)
            {
                CheckArgument((after & ~D3D12_RESOURCE_STATE_GENERIC_READ) == 0, "Upload buffers are read-only on the GPU");
                continue;
            }
            if (GetD3D12HeapType(buffer->resource.Get()) == D3D12_HEAP_TYPE_READBACK)
            {
                CheckArgument(after == D3D12_RESOURCE_STATE_COPY_DEST, "Readback buffers are copy destinations");
                continue;
            }
            GetQueueTransferStates(queue_flags, barrier.src_queue, barrier.dst_queue, before, after);
            AddBarrier(barriers, buffer->resource.Get(), before, after, queue_flags);
        }
        for (uint32_t index = 0; index < texture_count; ++index)
        {
            const auto& barrier = textures[index];
            CheckArgument(barrier.texture != nullptr, "Texture barrier needs a resource");
            auto before = GetD3D12TextureState(barrier.old_layout,
                barrier.src_queue == GPUQueueFlag::None ? queue_flags : barrier.src_queue);
            auto after = GetD3D12TextureState(barrier.new_layout,
                barrier.dst_queue == GPUQueueFlag::None ? queue_flags : barrier.dst_queue);
            GetQueueTransferStates(queue_flags, barrier.src_queue, barrier.dst_queue, before, after);
            AddBarrier(barriers, static_cast<const D3D12GPUTexture*>(barrier.texture)->resource.Get(), before, after, queue_flags);
        }
        if (!barriers.empty())
        {
            GetCommands()->ResourceBarrier(static_cast<UINT>(barriers.size()), barriers.data());
        }
    }

    // These operations are outside the compute/resource milestone. Reporting an
    // error keeps callers from treating a successful no-op as supported work.
    GPUGraphicsPipeline* D3D12RHI::CreateGraphicsPipeline(const GPUGraphicsPipelineDesc&)
    {
        Unsupported("graphics pipelines");
    }

    GPUSwapchain* D3D12RHI::CreateSwapchain(const GPUSwapchainDesc&)
    {
        Unsupported("swapchains");
    }

    GPUMemoryPool* D3D12RHI::CreateMemoryPool(const GPUMemoryPoolDesc&)
    {
        Unsupported("memory pools");
    }

    uint64_t D3D12RHI::GetMemoryPoolUsage(const GPUMemoryPool*) const
    {
        Unsupported("memory pools");
    }

    GPUAccelerationStructureBuilder* D3D12RHI::CreateAccelerationStructureBuilder(GPUAccelerationStructureType)
    {
        Unsupported("acceleration structures");
    }

    GPUAccelerationStructure* D3D12RHI::CreateAccelerationStructure(GPUAccelerationStructureType, GPUBuffer*)
    {
        Unsupported("acceleration structures");
    }

    void D3D12RHI::WriteAccelerationStructureInstance(void*, const GPUAccelerationStructureInstance&)
    {
        Unsupported("acceleration structures");
    }

    void D3D12RHI::SetAccelerationStructure(uint32_t, const GPUAccelerationStructure*)
    {
        Unsupported("acceleration structures");
    }

    void D3D12RHI::Submit(GPUCommandList*, GPUSwapchain*)
    {
        Unsupported("swapchain submission");
    }

    GPUTimingQueryResult D3D12RHI::GetTimingQueryResult()
    {
        Unsupported("timing queries");
    }

    uint32_t D3D12RHI::GetTimestampResults(double*, uint32_t)
    {
        Unsupported("timestamp queries");
    }

    GPUPipelineQueryResult D3D12RHI::GetPipelineQueryResult()
    {
        Unsupported("pipeline queries");
    }

    void D3D12GPUCommandList::BeginRenderPass(GPURenderPass*)
    {
        Unsupported("render passes");
    }

    void D3D12GPUCommandList::EndRenderPass()
    {
        Unsupported("render passes");
    }

    void D3D12GPUCommandList::SetGraphicsPipeline(const GPUGraphicsPipeline*)
    {
        Unsupported("graphics pipelines");
    }

    void D3D12GPUCommandList::SetViewport(float, float, float, float, float, float)
    {
        Unsupported("viewports");
    }

    void D3D12GPUCommandList::SetScissor(int32_t, int32_t, uint32_t, uint32_t)
    {
        Unsupported("scissors");
    }

    void D3D12GPUCommandList::SetIndexBuffer(const GPUBuffer*, uint64_t)
    {
        Unsupported("index buffers");
    }

    void D3D12GPUCommandList::Draw(uint32_t, uint32_t, uint32_t, uint32_t)
    {
        Unsupported("draws");
    }

    void D3D12GPUCommandList::DrawIndexed(uint32_t, uint32_t, uint32_t, int32_t, uint32_t)
    {
        Unsupported("draws");
    }

    void D3D12GPUCommandList::DrawIndirect(const GPUBuffer*, uint64_t, uint32_t)
    {
        Unsupported("indirect draws");
    }

    void D3D12GPUCommandList::DrawIndexedIndirectCount(const GPUBuffer*, uint64_t, const GPUBuffer*, uint64_t, uint32_t)
    {
        Unsupported("indirect draws");
    }

    void D3D12GPUCommandList::FillBuffer(GPUBuffer*, uint64_t, uint64_t, uint32_t)
    {
        Unsupported("buffer fills");
    }

    void D3D12GPUCommandList::BuildAccelerationStructure(const GPUAccelerationStructureBuilder*, GPUAccelerationStructure*, GPUBuffer*)
    {
        Unsupported("acceleration structures");
    }

    uint32_t D3D12GPUCommandList::BeginTimelineQuery()
    {
        Unsupported("timestamp queries");
    }

    uint32_t D3D12GPUCommandList::EndTimelineQuery()
    {
        Unsupported("timestamp queries");
    }

    void D3D12GPUCommandList::BeginPipelineQuery()
    {
        Unsupported("pipeline queries");
    }

    void D3D12GPUCommandList::EndPipelineQuery()
    {
        Unsupported("pipeline queries");
    }

    void D3D12GPUCommandList::BeginLabel(const char*)
    {
        Unsupported("profiler labels");
    }

    void D3D12GPUCommandList::EndLabel()
    {
        Unsupported("profiler labels");
    }
}
