#include "GraphicsModule.h"

#include <Asset.h>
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
}

void GraphicsModule::Init()
{
    Graphics::InitializeGraphics();

    AssetManager& assets = AssetManager::Get();
    assets.RegisterAsset<Bitmap>();
    assets.RegisterAsset<Shader>();
    assets.RegisterAsset<SpriteSheet>();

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
}
