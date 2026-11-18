# RHI hardware and shader tests

The first D3D12 milestone implements initialization, committed resources, global
bindless descriptor tables, compute pipelines, copies, barriers, queues and fences.
VulkanRHI remains the reference backend and its implementation is unchanged.
The next increment implements Graphics' upload allocator and explicit shader
buffer references, verified through a headless compute test. Full Graphics and
companion renderer shaders remain a separate milestone.

## Build and run

Use the top-level Rocket build with CMake and a Windows SDK. The shaders are compiled
with the Slang that Rocket ships in `Binaries/ThirdParty`, which makes DXIL through the
`dxcompiler.dll` beside it:

```powershell
cmake -S . -B build -DROCKET_BUILD_RHI_TESTS=ON -DROCKET_ENABLE_D3D12=ON -DROCKET_D3D12_VALIDATION=ON
cmake --build build --config Tests --target RHIBackendTest RHIComputeTest RHIUserBufferTest --parallel 1
ctest --test-dir build -C Tests -R "RHIBackend|Compute|UserBuffer" --output-on-failure
```

Only the Tests configuration builds these targets. `ROCKET_ENABLE_D3D12` defaults on for
Windows; disable it for a Vulkan-only build. D3D12 requires hardware supporting
Shader Model 6.6, Resource Binding Tier 3 and root signature 1.1. Validation is
optional; enabling it requires Windows Graphics Tools and enables both the debug
layer and GPU validation. Validation warnings and errors fail the hardware tests.

The RHI facade selects D3D12 through `RHI::Initialize(GPUDriver::Direct3D12)`.
The normal Graphics module continues to use Vulkan.

## Binding contract

Use the existing global `SetTexture`, `SetRWTexture`, `SetBuffer` and `SetSampler`
methods. There is one storage-buffer table, supporting reads and writes.
`RHI/Public/Shaders/Bindings.h` defines the capacities, D3D12 heap ranges and the
existing Vulkan binding numbers for shader authors. Pass indices and byte offsets
through `SetPushConstants`; the D3D12 root signature contains only push constants.
Shaders access the native `ResourceDescriptorHeap` and `SamplerDescriptorHeap`.
There is no shader address translation, lookup table or uniform-buffer lane.

GPU objects contain native resources and views, without cached creation descs.
CPU view descriptors are created with the resource; global Set calls copy them into
persistent shader-visible heaps. Slots and resources must remain live until all
recorded/submitted GPU accesses have finished. The caller synchronizes slot reuse;
Set calls do not wait or maintain resource lifetime tracking.

D3D12 storage buffers use raw UAVs in Default memory. Create them with
`GPUBufferDesc::DefaultBuffer(size, GPUBufferFlag::Storage)`, then copy data from an
Upload buffer. Upload and Readback memory cannot provide D3D12 writable buffer
views. `GPUBuffer::GetVirtualAddress()` returns the actual native address and does
not imply arbitrary shader-side pointer dereferencing on D3D12.

`GetTextureCopyFootprint(desc, mip, layer)` describes upload row sizes, pitches,
slice pitches, allocation sizes and source offset alignment. Query it before
packing upload data. The default RHI implementation preserves Vulkan's tightly
packed layout. D3D12 uses `GetCopyableFootprints` and copies complete mip/layer
subresources. Resource objects do not retain the desc used for the query.

## User buffers and frame uploads

`UploadBuffer` and `UserBufferBuilder` live in the existing GraphicsUtils files.
An upload buffer registers one global storage-buffer slot at initialization and
divides its capacity into three frame slices. Vulkan writes mapped storage memory
directly. D3D12 writes Upload staging memory and batches a copy of the used range
into a Default storage buffer. The global descriptor remains stable across frames.

The caller retires every consumer of a frame slice before `BeginFrame(slot)`.
`Flush(command_list)` records the D3D12 copy and barriers on the consuming queue,
outside render passes. Submit those copies before the consuming command lists;
recording consumers before the flush is supported. Retire slices against the
consumers' completion, rather than the copy fence alone. Vulkan uses `Flush()`
without a copy command list. `Reset()` and destruction also require retired GPU
users; the caller owns the registered slot and its lifetime.

Graphics begins the slice after swapchain acquisition and flushes it after graph
callbacks finish recording. D3D12 copies are submitted ahead of the main graphics
command list on the same queue. The swapchain's frame retirement protects reuse.
The headless test uses explicit per-slot consumer fences instead.

Migrate `builder.Build()` to `builder.Build(upload_buffer)`. Inside a normal
Graphics frame, use `builder.Build(GetFrameUploadBuffer())`. Replace
`AddAddress(address)` with `AddBuffer({buffer, global_buffer_index, byte_offset})`.
The external buffer must be registered through `SetBuffer` and remain live with
its slot through GPU completion. `Add<T>` and array packing retain at least 16-byte
alignment, preserve larger type alignments, and copy trivially copyable data.
Capacity and entry-count violations throw before overwriting storage.

`UserBuffer::GetReferences()` returns eight-byte `ShaderBufferReference` payloads
for push constants. Vulkan keeps the native-address payload. D3D12 encodes the
global storage-buffer index and byte offset on the CPU. For nested references,
explicitly call `MakeBufferReference(slice)` before adding the containing struct;
the builder does not scan data or convert native addresses inside copied structs.

Shaders include `Graphics/Public/Shaders/BufferReference.hlsl` and use
`LoadBuffer<T>(reference, byte_offset)` / `StoreBuffer<T>(reference, byte_offset, value)`.
For Vulkan loads/stores containing 64-bit members, specify the required alignment,
for example `LoadBuffer<Parameters, 8>(reference)`. CPU and shader field offsets and
array strides must match. References are a `uint2` on both backends, allowing two
references per 16-byte push-constant register on D3D12; avoid cbuffer arrays, whose
elements have 16-byte strides. On Vulkan the `uint2` holds the native address.

Descriptor indices must be uniform within each wave, including nested references;
byte offsets may vary per lane. The helpers use direct heap indexing and typed raw
loads/stores without lookup loops, branching or nonuniform-index fallbacks. This
constraint follows the native [SM6.6 heap-indexing contract](https://microsoft.github.io/DirectX-Specs/d3d/HLSL_SM_6_6_DynamicResources.html).
The test checks DXIL control flow and uniform-index flags; final instruction
selection remains the driver's responsibility.

## Coverage

- `RHIBackend` runs upload/readback, fences, immediate submission, queue waits,
  backend selection and repeated shutdown on each compiled backend.
- `D3D12Compute` and `VulkanCompute` run the same bindless workload. They verify
  parameters loaded from a storage buffer, interior byte offsets, linear/sRGB mip
  sampling, sampler indices, storage-buffer writes and atomics, texture UAV writes,
  subsequent texture reads and exact readback values. Each phase submits eight
  recordings; slots are replaced only after completion. D3D12 exercises allocator
  reuse with multiple submissions in flight and nonuniform storage-buffer indexing.
- The Vulkan test uses its existing `CSMain` entry point and currently enabled
  descriptor-indexing features, without adding backend feature requests. Its
  caller retires the current frame slot before recording again.
- `VulkanShaderBufferPointers` retains the independent SPIR-V native-address
  compiler probe. It is a compilation test, not a hardware pointer test or D3D12
  pointer emulation.
- `VulkanUserBuffer` and `D3D12UserBuffer` run the actual Graphics allocator and
  builder through compute and exact readback across eleven frames. They cover
  mixed struct/array data, interior external slices, explicitly encoded nested
  references, alignment, overflow rejection, late copy submission and reuse
  against consumer fences with multiple frames in flight.
- `D3D12UserBufferShader` rejects branches, loops and nonuniform heap accesses in
  the compiled integration kernel.

D3D12 graphics pipelines/presentation, memory-pool suballocation, acceleration
structures and profiling queries are deferred. Calls to deferred operations fail
explicitly. No full renderer compatibility is claimed by this milestone.
