#ifndef VFXTYPES_H
#define VFXTYPES_H

namespace VFX
{
    struct Handle
    {
        u32 index = 0;
        u32 generation = 0;

        inline bool IsValid() const
        {
            return generation != 0;
        }
    };

    struct SpawnParams3D
    {
        Vector3 location = Vector3::Zero;
        Vector3 rotation = Vector3::Zero;
        Vector3 scale = Vector3::Zero;
        float duration = -1.0f;
        bool auto_destroy = true;
    };
}

#endif
