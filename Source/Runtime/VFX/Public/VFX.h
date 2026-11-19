#ifndef VFX_H
#define VFX_H

#include "VFXTypes.h"

namespace VFX
{
    PARTICLES_API EffectHandle SpawnEffect3D(u32 effect_asset_id, const SpawnParams3D& params);
    PARTICLES_API void StopEffect(EffectHandle handle);
    PARTICLES_API void DestroyEffect(EffectHandle handle);
    PARTICLES_API void SetEffectTransform(EffectHandle handle, const Vector3& location, const Vector3& rotation);
}

extern "C"
{
};

#endif
