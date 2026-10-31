# Native buffer pointer feasibility

This standalone milestone checks native pointer behavior before changing RHI or
implementing D3D12RHI. It does not constitute a D3D12 backend implementation.

Current result: real 64-bit GPU addresses passed through root constants support
shader-side pointer chasing on D3D12 when the shader translates each address into
a registered resource and byte offset. The multi-resource test covers reads,
writes, atomics and GPU-generated pointers. Direct arbitrary-address loads remain
unavailable in the tested DXIL path.

Build and run from the repository root with CMake, DXC on PATH, and a Windows SDK:

```powershell
cmake -S Source/Tests/RHI -B build/rhi-native-pointers
cmake --build build/rhi-native-pointers --config Debug
ctest --test-dir build/rhi-native-pointers -C Debug --output-on-failure
```

`D3D12NativeBufferPointers` selects a hardware adapter, binds the actual virtual
addresses of an upload buffer and a writable default buffer as root SRV/UAV
descriptors, dispatches a shader, copies the result to readback memory, and checks
it after fence completion. The input address points four bytes into the resource;
the shader reads another four bytes beyond that address. No descriptor index is
encoded in either address. The debug layer is enabled when installed. This
prototype uses Shader Model 6.6; it does not set the final backend's minimum.

`VulkanShaderBufferPointers` compiles shader-side pointer chasing to SPIR-V for
Vulkan 1.3. It checks compilation only, not Vulkan execution. The shader reads a
native address from GPU memory and dereferences that second address.

To investigate the same shader on DXIL:

```powershell
dxc -T cs_6_6 -E main -Fo build/ShaderBufferPointers.dxil Source/Tests/RHI/ShaderBufferPointers.hlsl
dxc -T cs_6_9 -E main -Fo build/ShaderBufferPointers69.dxil Source/Tests/RHI/ShaderBufferPointers.hlsl
```

Observed with DXC 1.9.0.5512 on the development machine:

- Both CTest cases pass. D3D12 executes on AMD Radeon 780M Graphics.
- Both DXIL compilation commands reject `vk::RawBufferLoad` because `vk` is
  unavailable on the DXIL target. The Vulkan push-constant attribute is ignored.

This demonstrates the existing Vulkan shader intrinsic is not portable. It does
not prove every possible D3D12 implementation of shader pointers is impossible.
D3D12's native root descriptors are a demonstrated path for CPU-supplied buffer
addresses, but do not by themselves implement arbitrary shader-side pointer
chasing or the renderer's address-in-push-constants ABI. That distinction must be
resolved before claiming contract parity. No packed descriptor/offset replacement
has been introduced.

References:

- [D3D12 root descriptors](https://learn.microsoft.com/en-us/windows/win32/direct3d12/using-descriptors-directly-in-the-root-signature)
- [DXC Vulkan address intrinsics](https://github.com/microsoft/DirectXShaderCompiler/blob/main/docs/SPIR-V.rst)

After the pointer contract is resolved, the implementation sequence remains RHI
restructuring, VulkanRHI migration, D3D12RHI implementation, and shared conformance
validation. Keep those three modules, preserve native buffer addresses, and use
the existing Public/Private structure with D3D12RHI, D3D12RHITypes, and D3D12RHIUtils
header/source pairs.

## Slang investigation

The required contract includes shader-side pointer chasing, not just addresses
bound by the CPU. `ShaderBufferPointers.slang` tests that directly: a constant
buffer contains a native `Node*`; the node in GPU memory contains a native
`uint*`; the shader follows both pointers and loads the final value. These are
actual pointer types, with no descriptor-index encoding.

With Slang `2026.17-25-gc7954ebd1` installed in the Vulkan SDK:

```powershell
slangc Source/Tests/RHI/ShaderBufferPointers.slang -entry main -stage compute -target spirv -profile spirv_1_6 -o build/rhi-native-pointers/SlangShaderBufferPointers.spv
slangc Source/Tests/RHI/ShaderBufferPointers.slang -entry main -stage compute -target dxil -profile sm_6_6 -o build/rhi-native-pointers/SlangShaderBufferPointers.dxil
slangc Source/Tests/RHI/ShaderBufferPointers.slang -entry main -stage compute -target dxil -profile sm_6_9 -o build/rhi-native-pointers/SlangShaderBufferPointers69.dxil
```

SPIR-V compilation succeeds. Both DXIL compilations fail in downstream DXC with
`unknown type name 'Ptr'` in generated HLSL. A recursive `Node* next` variant
also compiles to SPIR-V but produces a Slang internal circularity error on DXIL;
the committed nonrecursive example avoids obscuring the underlying pointer
support problem with that compiler bug.

CTest includes `SlangVulkanShaderBufferPointers` when `slangc` is available. DXIL
rejection remains a manual diagnostic, not an expected-failure conformance test.
The SPIR-V test validates compilation, not GPU execution.

Slang's [pointer documentation](https://github.com/shader-slang/slang/blob/master/docs/user-guide/03-convenience-features.md#pointers-limited)
lists native pointer support for SPIR-V, C++, and CUDA. Its
[descriptor handles](https://github.com/shader-slang/slang/blob/master/docs/user-guide/03-convenience-features.md#descriptorhandle-for-bindless-descriptor-access)
are a different representation and do not fulfill the required native-address
contract.

Migrating to Slang therefore does not currently establish direct arbitrary-address
loads on D3D12. No compiler migration has been made.

## D3D12 arena address translation

`D3D12ArenaBufferPointers` runs `ArenaBufferPointers.hlsl` on the hardware adapter.
The CPU stores an actual GPU virtual address at byte 16 of the input arena and a
payload at byte 48. It passes the actual root address (base + 16) and arena base
through four DWORDs of root constants. The shader subtracts the arena base to
load the second address from GPU memory, translates that second address, and
loads the payload. The CPU verifies the result after dispatch and fence completion.
This test passes on the Radeon 780M; all four CTest cases pass.

Neither address is a packed handle or descriptor index. The subtraction is shader
address translation, not direct DXIL arbitrary-address dereferencing. The existing
native root SRV/UAV test is retained independently.

This prototype covers a single arena of 256 bytes and offsets representable by
`uint`. It does not cover multiple arenas, GPU-generated pointers, writes through
translated pointers, or general allocation/lifetime management. The full backend
needs address-range lookup across arenas, bounds/alignment rules, read/write view
selection and synchronization, and completion-based retirement of address mappings.
All pointer targets must remain in registered live resources. Native pointer values
and the renderer's u64 push-constant representation can be preserved throughout.

## Shared helpers and module integration

`RHI/Public/Shaders/BufferAddress.hlsl` now provides shared typed loads, stores, and
uint atomic adds. Vulkan uses direct address instructions. D3D12 resolves real
addresses with binary search over a sorted table of registered native ranges and
uses bindless raw SRV/UAV descriptors. The table and descriptors must remain live
and immutable while submitted work references them. Address ranges are at most
UINT32_MAX bytes, nonoverlapping, and accesses must be four-byte aligned.

The multi-arena hardware test now exercises this shared helper, including atomic
updates, GPU-generated pointers, readonly write protection, and invalid, misaligned,
straddling, and one-past-end access rejection. `VulkanBufferAddressHelpers` compiles
the same interface to SPIR-V and the output passes Vulkan 1.3 validation.

VulkanRHI is now a separate library under `Source/Runtime/VulkanRHI`, selected by
the RHI facade. Its immediate submission path respects the list's queue and pending
waits, and its compute queue is retrieved with fallback to graphics. The
`RHIBackend` hardware test verifies upload/readback on the transfer queue, timeline
completion, immediate submission with a fence wait, unsupported driver rejection,
and repeated shutdown. All seven RHI tests pass in Debug and Release. The Debug
build requires execution outside the sandbox for MSVC's program database service.

Enable integration tests in the Rocket build with `-DROCKET_BUILD_RHI_TESTS=ON`.
The standalone test build omits `RHIBackend`, since that test links the real RHI.

The renderer shader sources are in the companion `game-starter-template` project.
The applied migration preserves u64 push layouts, replaces typed `.Get()` accesses
with the shared load/store/atomic helpers, and compiles all 25 shaders for both
Vulkan 1.3 SPIR-V and SM6.6 DXIL. Those 50 successful compilations establish shader
compilation compatibility, not full rendering parity. All 25 Vulkan outputs pass
SPIR-V validation. The companion game's Main target builds using the installed
Rocket package and its actual dual-backend shader CMake pipeline. All 19 Rocket
Release tests pass. D3D12 device, resource,
descriptor snapshot and submission integration remains to be implemented.
