#pragma once

// Shared by C++ and HLSL. Indices passed to SetTexture, SetRWTexture, SetBuffer
// and SetSampler are relative to their own table.
#define RHI_TEXTURE_COUNT 2048
#define RHI_RW_TEXTURE_COUNT 64
#define RHI_BUFFER_COUNT 32
#define RHI_SAMPLER_COUNT 1024
#define RHI_PUSH_CONSTANT_SIZE 128

#define RHI_TEXTURE_BASE 0
#define RHI_RW_TEXTURE_BASE (RHI_TEXTURE_BASE + RHI_TEXTURE_COUNT)
#define RHI_BUFFER_BASE (RHI_RW_TEXTURE_BASE + RHI_RW_TEXTURE_COUNT)
#define RHI_RESOURCE_DESCRIPTOR_COUNT (RHI_BUFFER_BASE + RHI_BUFFER_COUNT)

// The existing Vulkan binding layout.
#define RHI_TEXTURE_BINDING 0
#define RHI_RW_TEXTURE_BINDING 1
#define RHI_BUFFER_BINDING 2
#define RHI_SAMPLER_BINDING 3
