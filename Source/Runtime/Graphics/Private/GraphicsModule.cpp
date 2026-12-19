#include "GraphicsModule.h"

#include <Asset.h>
#include <Jobs/JobSystem.h>
#include <TickScheduler.h>

#include "Graphics.h"
#include "GraphicsUtils.h"

namespace Graphics
{
    void InitializeGraphics();
    void ShutdownGraphics();
    void FlushUploads();
    void RequestBackbufferExtent(u32 width, u32 height);
}

namespace
{
    DelegateHandle g_wait_handle;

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

    g_wait_handle = JobSystem::Get().OnWait().Add(&Graphics::FlushUploads);
    TickScheduler::Register(TickScheduler::Stage::Render, 0, "TickGraphics", TickGraphics);
}

void GraphicsModule::Shutdown()
{
    TickScheduler::Unregister("TickGraphics");
    JobSystem::Get().OnWait().Remove(g_wait_handle);
    g_wait_handle = {};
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
