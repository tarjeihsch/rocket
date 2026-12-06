#include "RenderingTypes.h"

const Material DefaultMaterial =
{
    { Vector4(1.0f, 1.0f, 1.0f, 1.0f), Vector3(0.0f, 0.0f, 0.0f), 0.0f, 0.5f, 1.0f, 1.0f, 0 },
    { 0, 1.0f, 0, ColorSpace::SRGB },
    { 0, 1.0f, 0, ColorSpace::Linear },
    { 0, 1.0f, 0, ColorSpace::Linear },
    { 0, 1.0f, 0, ColorSpace::Linear },
    { 0, 1.0f, 0, ColorSpace::SRGB }
};
