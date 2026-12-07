#pragma once

#include <cstdint>
#include <span>

#include "GraphicsMacros.h"
#include "GraphicsTypes.h"

class MeshBuilder;
class PrimitiveBuilder;

namespace Graphics
{
    Vector2i GetBackBufferExtent();
    void SetBackBufferExtent(Vector2i extent);

    GraphicsPipelineHandle GetGraphicsPipeline(const GraphicsPipelineKey& key);
    ComputePipelineHandle GetComputePipeline(u64 compute_shader);

    Task<bool> CreateTexture(u64 key, Bitmap bitmap);
    void DestroyTexture(u64 key);
    const Texture2D* FindTexture(u64 key);

    Task<bool> CreateMesh(u64 key, Mesh mesh);
    void DestroyMesh(u64 key);
    const Mesh* FindMesh(u64 key);

#if RK_HWRT
    HWRTScene BuildHWRTScene(RenderGraph& graph, std::span<const HWRTInstance> instances);
#endif
}

extern "C"
{
    GRAPHICS_API void Graphics_SetBackBufferExtent(uint32_t width, uint32_t height);

    GRAPHICS_API void Graphics_RequestBackBufferReadback();
    GRAPHICS_API void Graphics_RequestReadback(const char* texture_name);
    GRAPHICS_API bool Graphics_GetLatestReadbackInfo(uint32_t* width, uint32_t* height, uint32_t* format, uint64_t* frame);
    GRAPHICS_API bool Graphics_CopyLatestReadback(void* destination, uint64_t stride, uint64_t size);

    GRAPHICS_API MeshBuilder* Graphics_CreateMeshBuilder();
    GRAPHICS_API void Graphics_DestroyMeshBuilder(MeshBuilder* builder);
    GRAPHICS_API void Graphics_MeshBuilderAddTriangle(MeshBuilder* builder, const Vertex* a, const Vertex* b, const Vertex* c);
    GRAPHICS_API void Graphics_MeshBuilderAddQuad(MeshBuilder* builder, const Vertex* a, const Vertex* b, const Vertex* c, const Vertex* d);
    GRAPHICS_API void Graphics_MeshBuilderClear(MeshBuilder* builder);
    GRAPHICS_API uint64_t Graphics_MeshBuilderBuild(const MeshBuilder* builder, const char* name);

    GRAPHICS_API PrimitiveBuilder* Graphics_CreatePrimitiveBuilder();
    GRAPHICS_API void Graphics_DestroyPrimitiveBuilder(PrimitiveBuilder* builder);
    GRAPHICS_API void Graphics_PrimitiveBuilderSetColor(PrimitiveBuilder* builder, uint8_t r, uint8_t g, uint8_t b, uint8_t a);
    GRAPHICS_API void Graphics_PrimitiveBuilderSetExtent(PrimitiveBuilder* builder, float x, float y, float z);
    GRAPHICS_API uint64_t Graphics_PrimitiveBuilderBuildTriangle(const PrimitiveBuilder* builder, const char* name);
    GRAPHICS_API uint64_t Graphics_PrimitiveBuilderBuildQuad(const PrimitiveBuilder* builder, const char* name);
    GRAPHICS_API uint64_t Graphics_PrimitiveBuilderBuildBox(const PrimitiveBuilder* builder, const char* name);
}
