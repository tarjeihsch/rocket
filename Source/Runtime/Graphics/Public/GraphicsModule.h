#pragma once

#include <cstdint>

#include <Module.h>

#include "GraphicsMacros.h"
#include "GraphicsTypes.h"

class MeshBuilder;
class PrimitiveBuilder;

class GraphicsModule final : public IModule
{
public:
    using IModule::IModule;

    void Init() override;
    void Shutdown() override;
};

extern "C"
{
    GRAPHICS_API void Graphics_SetBackBufferExtent(uint32_t width, uint32_t height);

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
