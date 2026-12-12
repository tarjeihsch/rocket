#pragma once

#include <cstdint>

#include <Module.h>

#include "GraphicsMacros.h"
#include "GraphicsTypes.h"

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
}
