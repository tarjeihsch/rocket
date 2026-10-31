#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <cstdio>
#include <algorithm>
#include <cstring>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <vector>

using Microsoft::WRL::ComPtr;

static void Check(HRESULT result)
{
    if (FAILED(result))
    {
        char message[64];
        std::snprintf(message, sizeof(message), "D3D12 failed: 0x%08lx", static_cast<unsigned long>(result));
        throw std::runtime_error(message);
    }
}

struct Event
{
    Event() : handle(CreateEvent(nullptr, FALSE, FALSE, nullptr))
    {
        if (!handle)
        {
            throw std::runtime_error("Could not create completion event");
        }
    }

    ~Event() { CloseHandle(handle); }

    HANDLE handle;
};

static ComPtr<ID3D12Resource> CreateBuffer(ID3D12Device* device, D3D12_HEAP_TYPE heap_type,
    D3D12_RESOURCE_STATES state, D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE)
{
    D3D12_HEAP_PROPERTIES heap = {};
    heap.Type = heap_type;
    heap.CreationNodeMask = 1;
    heap.VisibleNodeMask = 1;

    D3D12_RESOURCE_DESC desc = {};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = 256;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    desc.Flags = flags;

    ComPtr<ID3D12Resource> buffer;
    Check(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
        state, nullptr, IID_PPV_ARGS(&buffer)));
    return buffer;
}

int main(int argc, char** argv)
{
    try
    {
        if (argc != 2 && (argc != 3 || (std::strcmp(argv[2], "--pointer-chasing") != 0 &&
            std::strcmp(argv[2], "--multi-arena") != 0)))
        {
            throw std::runtime_error("Expected shader bytecode path");
        }
        const bool pointer_chasing = argc == 3;
        const bool multi_arena = argc == 3 && std::strcmp(argv[2], "--multi-arena") == 0;

        ComPtr<ID3D12Debug> debug;
        if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug))))
        {
            debug->EnableDebugLayer();
        }

        ComPtr<IDXGIFactory4> factory;
        Check(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)));
        ComPtr<ID3D12Device> device;
        for (UINT index = 0; ; ++index)
        {
            ComPtr<IDXGIAdapter1> adapter;
            HRESULT result = factory->EnumAdapters1(index, &adapter);
            if (result == DXGI_ERROR_NOT_FOUND)
            {
                break;
            }
            Check(result);
            DXGI_ADAPTER_DESC1 desc = {};
            Check(adapter->GetDesc1(&desc));
            if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)
            {
                continue;
            }
            if (SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device))))
            {
                std::printf("Adapter: %ls\n", desc.Description);
                break;
            }
        }
        if (!device)
        {
            throw std::runtime_error("No hardware D3D12 device available");
        }

        D3D12_FEATURE_DATA_SHADER_MODEL shader_model = { D3D_SHADER_MODEL_6_6 };
        Check(device->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &shader_model, sizeof(shader_model)));
        if (shader_model.HighestShaderModel < D3D_SHADER_MODEL_6_6)
        {
            throw std::runtime_error("Shader Model 6.6 required by the prototype");
        }

        D3D12_COMMAND_QUEUE_DESC queue_desc = {};
        queue_desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        ComPtr<ID3D12CommandQueue> queue;
        Check(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)));

        D3D12_ROOT_PARAMETER parameters[4] = {};
        parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
        parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
        parameters[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        parameters[2].Constants.Num32BitValues = 4;
        parameters[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        parameters[3].Constants.RegisterSpace = 31;
        parameters[3].Constants.Num32BitValues = 1;
        if (multi_arena)
        {
            parameters[0].Descriptor.RegisterSpace = 31;
        }
        D3D12_ROOT_SIGNATURE_DESC root_desc = {};
        root_desc.NumParameters = 4;
        root_desc.pParameters = parameters;
        if (multi_arena)
        {
            root_desc.Flags = D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED;
        }
        ComPtr<ID3DBlob> root_data;
        ComPtr<ID3DBlob> errors;
        Check(D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1,
            &root_data, &errors));
        ComPtr<ID3D12RootSignature> root;
        Check(device->CreateRootSignature(0, root_data->GetBufferPointer(),
            root_data->GetBufferSize(), IID_PPV_ARGS(&root)));

        std::ifstream file(argv[1], std::ios::binary);
        if (!file)
        {
            throw std::runtime_error("Could not open shader");
        }
        std::vector<char> bytecode((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline_desc = {};
        pipeline_desc.pRootSignature = root.Get();
        pipeline_desc.CS = { bytecode.data(), bytecode.size() };
        ComPtr<ID3D12PipelineState> pipeline;
        Check(device->CreateComputePipelineState(&pipeline_desc, IID_PPV_ARGS(&pipeline)));

        auto input = CreateBuffer(device.Get(), D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
        auto output = CreateBuffer(device.Get(), D3D12_HEAP_TYPE_DEFAULT,
            D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        auto readback = CreateBuffer(device.Get(), D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
        auto address_table = CreateBuffer(device.Get(), D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
        const UINT values[] = { 41, 100, 200, 300 };
        void* mapped = nullptr;
        D3D12_RANGE no_read = {};
        Check(input->Map(0, &no_read, &mapped));
        std::memcpy(mapped, values, sizeof(values));
        const UINT64 base_address = input->GetGPUVirtualAddress();
        const UINT64 root_address = base_address + 16;
        const UINT64 next_address = (multi_arena ? output->GetGPUVirtualAddress() : base_address) + 48;
        const UINT64 source_address = base_address + 48;
        const UINT payload = 200;
        std::memcpy(static_cast<char*>(mapped) + 16, &next_address, sizeof(next_address));
        std::memcpy(static_cast<char*>(mapped) + 24, &source_address, sizeof(source_address));
        std::memcpy(static_cast<char*>(mapped) + 48, &payload, sizeof(payload));
        D3D12_RANGE written = { 0, 48 + sizeof(payload) };
        input->Unmap(0, &written);

        struct AddressRange
        {
            UINT64 base;
            UINT size;
            UINT descriptor;
        };
        static_assert(sizeof(AddressRange) == 16);
        AddressRange ranges[] = {
            { base_address, 256, 0 },
            { output->GetGPUVirtualAddress(), 256, 0x80000001 }
        };
        std::sort(std::begin(ranges), std::end(ranges), [](const AddressRange& a, const AddressRange& b)
        {
            return a.base < b.base;
        });
        Check(address_table->Map(0, &no_read, &mapped));
        std::memcpy(mapped, ranges, sizeof(ranges));
        D3D12_RANGE table_written = { 0, sizeof(ranges) };
        address_table->Unmap(0, &table_written);

        ComPtr<ID3D12DescriptorHeap> descriptors;
        if (multi_arena)
        {
            D3D12_DESCRIPTOR_HEAP_DESC desc = {};
            desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
            desc.NumDescriptors = 2;
            desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
            Check(device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&descriptors)));
            D3D12_CPU_DESCRIPTOR_HANDLE handle = descriptors->GetCPUDescriptorHandleForHeapStart();
            D3D12_SHADER_RESOURCE_VIEW_DESC srv = {};
            srv.Format = DXGI_FORMAT_R32_TYPELESS;
            srv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
            srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            srv.Buffer.NumElements = 64;
            srv.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
            device->CreateShaderResourceView(input.Get(), &srv, handle);
            handle.ptr += device->GetDescriptorHandleIncrementSize(desc.Type);
            D3D12_UNORDERED_ACCESS_VIEW_DESC uav = {};
            uav.Format = DXGI_FORMAT_R32_TYPELESS;
            uav.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
            uav.Buffer.NumElements = 64;
            uav.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
            device->CreateUnorderedAccessView(output.Get(), nullptr, &uav, handle);
        }

        ComPtr<ID3D12CommandAllocator> allocator;
        Check(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)));
        ComPtr<ID3D12GraphicsCommandList> commands;
        Check(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT,
            allocator.Get(), pipeline.Get(), IID_PPV_ARGS(&commands)));
        if (multi_arena)
        {
            ID3D12DescriptorHeap* heaps[] = { descriptors.Get() };
            commands->SetDescriptorHeaps(1, heaps);
        }
        commands->SetComputeRootSignature(root.Get());
        commands->SetComputeRootShaderResourceView(0, multi_arena ? address_table->GetGPUVirtualAddress()
            : base_address + (pointer_chasing ? 0 : sizeof(UINT)));
        commands->SetComputeRootUnorderedAccessView(1, output->GetGPUVirtualAddress());
        const UINT64 pointers[] = { root_address, base_address };
        commands->SetComputeRoot32BitConstants(2, 4, pointers, 0);
        commands->SetComputeRoot32BitConstant(3, 2, 0);
        commands->Dispatch(1, 1, 1);

        D3D12_RESOURCE_BARRIER barrier = {};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition.pResource = output.Get();
        barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
        commands->ResourceBarrier(1, &barrier);
        commands->CopyBufferRegion(readback.Get(), 0, output.Get(), 0, 256);
        Check(commands->Close());
        ID3D12CommandList* lists[] = { commands.Get() };
        queue->ExecuteCommandLists(1, lists);

        ComPtr<ID3D12Fence> fence;
        Check(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
        Event completed;
        Check(queue->Signal(fence.Get(), 1));
        Check(fence->SetEventOnCompletion(1, completed.handle));
        if (WaitForSingleObject(completed.handle, 30000) != WAIT_OBJECT_0)
        {
            throw std::runtime_error("GPU completion wait failed or timed out");
        }
        Check(device->GetDeviceRemovedReason());

        D3D12_RANGE read = { 0, 256 };
        Check(readback->Map(0, &read, &mapped));
        const UINT* results = static_cast<const UINT*>(mapped);
        bool valid = multi_arena ? results[0] == 0 && results[2] == 201 &&
            results[12] == 202 && results[13] == 203 : results[0] == 201;
        readback->Unmap(0, &no_read);
        if (!valid)
        {
            throw std::runtime_error("Native address dispatch returned incorrect data");
        }
        std::printf("%s: passed\n", pointer_chasing
            ? "Native addresses in root constants, GPU-loaded pointer and arena translation"
            : "Native root SRV/UAV addresses, interior pointer and shader offset");
        return 0;
    }
    catch (const std::exception& error)
    {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
