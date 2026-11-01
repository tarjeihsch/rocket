#ifndef GRAPHICS_TEXTURE_REFERENCE_HLSL
#define GRAPHICS_TEXTURE_REFERENCE_HLSL

// Matches ShaderTextureReference in GraphicsTypes.h.
struct ShaderTextureReference
{
    uint texture_index;
    uint sampler_index;
};

#endif
