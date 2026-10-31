# RHI hardware and shader tests

The first D3D12 milestone implements initialization, committed resources, global
bindless descriptor tables, compute pipelines, copies, barriers, queues and fences.
VulkanRHI remains the reference backend and its implementation is unchanged.
Graphics and companion renderer shaders are a separate milestone.

## Build and run

Use the top-level Rocket build with CMake, a Windows SDK and DXC on PATH:

```powershell
cmake -S . -B build -DROCKET_BUILD_RHI_TESTS=ON -DROCKET_ENABLE_D3D12=ON -DROCKET_D3D12_VALIDATION=ON
cmake --build build --config Debug --target RHIBackendTest RHIComputeTest --parallel 1
ctest --test-dir build -C Debug -R "RHIBackend|D3D12Compute|VulkanCompute" --output-on-failure
```

The same targets and tests support Release. `ROCKET_ENABLE_D3D12` defaults on for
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
- `VulkanShaderBufferPointers` and optional `SlangVulkanShaderBufferPointers` retain
  the independent SPIR-V native-address compiler probes. These are compilation
  tests, not hardware pointer tests or D3D12 pointer emulation.

D3D12 graphics pipelines/presentation, memory-pool suballocation, acceleration
structures and profiling queries are deferred. Calls to deferred operations fail
explicitly. No full renderer compatibility is claimed by this milestone.
