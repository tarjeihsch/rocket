#include "GraphicsModule.h"

#include <Asset.h>
#include <Hash.h>
#include <TickScheduler.h>

#include "Graphics.h"
#include "GraphicsUtils.h"

namespace Graphics
{
    void InitializeGraphics();
    void ShutdownGraphics();
    void RequestBackbufferExtent(u32 width, u32 height);
}

namespace
{
    void TickGraphics(float)
    {
        Graphics::Device device;
        device.Present();
        device.GarbageCollect();
    }

    uint64_t HashBuiltMesh(const Mesh& mesh, const char* name)
    {
        if (name == nullptr || mesh.vertices.empty() || mesh.faces.empty())
        {
            return 0;
        }
        return HashName(name);
    }
}

void GraphicsModule::Init()
{
    Graphics::InitializeGraphics();

    AssetManager& assets = AssetManager::Get();
    assets.RegisterAsset<Mesh>();
    assets.RegisterAsset<Bitmap>();
    assets.RegisterAsset<Shader>();

    TickScheduler::Register(TickScheduler::Stage::Render, 0, "TickGraphics", TickGraphics);
}

void GraphicsModule::Shutdown()
{
    TickScheduler::Unregister("TickGraphics");
    Graphics::ShutdownGraphics();
}

DECLARE_MODULE(GraphicsModule);

extern "C"
{
GRAPHICS_API void Graphics_SetBackBufferExtent(uint32_t width, uint32_t height)
{
    Graphics::RequestBackbufferExtent(width, height);
}

GRAPHICS_API MeshBuilder* Graphics_CreateMeshBuilder()
{
    return new MeshBuilder();
}

GRAPHICS_API void Graphics_DestroyMeshBuilder(MeshBuilder* builder)
{
    delete builder;
}

GRAPHICS_API void Graphics_MeshBuilderAddTriangle(MeshBuilder* builder, const Vertex* a, const Vertex* b, const Vertex* c)
{
    builder->AddTriangle(*a, *b, *c);
}

GRAPHICS_API void Graphics_MeshBuilderAddQuad(MeshBuilder* builder, const Vertex* a, const Vertex* b, const Vertex* c, const Vertex* d)
{
    builder->AddQuad(*a, *b, *c, *d);
}

GRAPHICS_API void Graphics_MeshBuilderClear(MeshBuilder* builder)
{
    builder->Clear();
}

GRAPHICS_API uint64_t Graphics_MeshBuilderBuild(const MeshBuilder* builder, const char* name)
{
    return HashBuiltMesh(builder->Build(), name);
}

GRAPHICS_API PrimitiveBuilder* Graphics_CreatePrimitiveBuilder()
{
    return new PrimitiveBuilder();
}

GRAPHICS_API void Graphics_DestroyPrimitiveBuilder(PrimitiveBuilder* builder)
{
    delete builder;
}

GRAPHICS_API void Graphics_PrimitiveBuilderSetColor(PrimitiveBuilder* builder, uint8_t r, uint8_t g, uint8_t b, uint8_t a)
{
    builder->SetColor(Color32(r, g, b, a));
}

GRAPHICS_API void Graphics_PrimitiveBuilderSetExtent(PrimitiveBuilder* builder, float x, float y, float z)
{
    builder->SetExtent(Vector3(x, y, z));
}

GRAPHICS_API uint64_t Graphics_PrimitiveBuilderBuildTriangle(const PrimitiveBuilder* builder, const char* name)
{
    return HashBuiltMesh(builder->BuildTriangle(), name);
}

GRAPHICS_API uint64_t Graphics_PrimitiveBuilderBuildQuad(const PrimitiveBuilder* builder, const char* name)
{
    return HashBuiltMesh(builder->BuildQuad(), name);
}

GRAPHICS_API uint64_t Graphics_PrimitiveBuilderBuildBox(const PrimitiveBuilder* builder, const char* name)
{
    return HashBuiltMesh(builder->BuildBox(), name);
}
}
