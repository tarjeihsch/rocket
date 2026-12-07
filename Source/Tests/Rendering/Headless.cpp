#undef NDEBUG

#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

#include <Asset.h>
#include <Graphics.h>
#include <GraphicsUtils.h>
#include <Hash.h>
#include <Jobs/Task.h>
#include <Math/MathUtils.h>
#include <Module.h>
#include <Rendering.h>
#include <TickScheduler.h>

#include <RenderingUtils.h>

using namespace Rendering;

namespace
{
    constexpr u32 Width = 64;
    constexpr u32 Height = 64;

    // Room for the shaders to load and a read-back to come back.
    constexpr u32 MaxFrames = 600;

    constexpr float Pi = 3.14159265f;

    constexpr u64 QuadKey = HashName("RenderingHeadlessQuad");

    struct Image
    {
        u32 width = 0;
        u32 height = 0;
        RHI::GPUFormat format = RHI::GPUFormat::Unknown;
        std::vector<u8> pixels;
    };

    float HalfToFloat(u16 half)
    {
        const u32 sign = (half >> 15) & 1;
        const u32 exponent = (half >> 10) & 0x1F;
        const u32 mantissa = half & 0x3FF;

        float value;

        if (exponent == 0)
        {
            value = std::ldexp(static_cast<float>(mantissa), -24);
        }
        else if (exponent == 31)
        {
            value = mantissa == 0 ? INFINITY : NAN;
        }
        else
        {
            value = std::ldexp(static_cast<float>(mantissa | 0x400), static_cast<int>(exponent) - 25);
        }

        return sign != 0 ? -value : value;
    }

    // A pixel of an RGBA16 or RG16 float image.
    Vector4f ReadHalf(const Image& image, u32 x, u32 y)
    {
        const u32 channels = image.format == RHI::GPUFormat::RGBA16_FLOAT ? 4 : 2;
        const u8* pixel = image.pixels.data() + (static_cast<size_t>(y) * image.width + x) * channels * 2;

        float values[4] = {};

        for (u32 channel = 0; channel < channels; ++channel)
        {
            u16 half;
            std::memcpy(&half, pixel + channel * 2, 2);
            values[channel] = HalfToFloat(half);
        }

        return Vector4f(values[0], values[1], values[2], values[3]);
    }

    // Runs frames until a read-back of the texture, or of the back buffer without one, requested
    // from now on arrives. The renderer records nothing until its shaders load, so the texture
    // shows up some frames in.
    Image ReadBack(const char* texture)
    {
        const u64 first_frame = RHI::GetFrameCounter();

        for (u32 index = 0; index < MaxFrames; ++index)
        {
            if (texture != nullptr)
            {
                Graphics_RequestReadback(texture);
            }
            else
            {
                Graphics_RequestBackBufferReadback();
            }

            TickScheduler::Run(0.0f);

            Image image;
            u32 format = 0;
            u64 frame = 0;

            if (Graphics_GetLatestReadbackInfo(&image.width, &image.height, &format, &frame) && frame >= first_frame)
            {
                image.format = static_cast<RHI::GPUFormat>(format);

                const u64 row_size = static_cast<u64>(image.width) * RHI::GetFormatBytesPerPixel(image.format);
                image.pixels.resize(row_size * image.height);
                assert(Graphics_CopyLatestReadback(image.pixels.data(), row_size, image.pixels.size()));

                return image;
            }
        }

        assert(false && "The read-back never arrived");
        return {};
    }

    Vector4f ReadPixel(const char* texture, u32 x, u32 y)
    {
        const Image image = ReadBack(texture);
        assert(image.width == Width && image.height == Height);
        return ReadHalf(image, x, y);
    }

    Vector4f ReadCenter(const char* texture)
    {
        return ReadPixel(texture, Width / 2, Height / 2);
    }

    bool Near(float value, float expected, float relative = 0.01f)
    {
        return std::abs(value - expected) <= (std::max)(std::abs(expected) * relative, 1e-3f);
    }

    // A camera at z = 2 looking back along -z at the origin, where the quad faces it.
    ViewParams MakeViewParams()
    {
        ViewParams params;
        params.camera = Math::TRS(Vector3(0.0f, 0.0f, 2.0f), Quaternion::FromAxisAngle(Vector3(0.0f, 1.0f, 0.0f), Pi), Vector3(1.0f, 1.0f, 1.0f));
        params.vertical_fov = 1.0f;
        params.exposure = 0.0f;
        return params;
    }

    EnvironmentParams MakeDarkEnvironment()
    {
        EnvironmentParams environment;
        environment.intensity = 0.0f;
        return environment;
    }

    // An empty scene is all sky. With one color above the horizon, the upper half is that color.
    void CheckSky(ViewHandle view)
    {
        EnvironmentParams environment;
        environment.sky_zenith = environment.sky_horizon;
        environment.intensity = 2.0f;
        SetEnvironment(environment);

        ViewParams params = MakeViewParams();
        params.camera = Matrix4x4::Identity();
        SetView(view, params);

        const Vector4f color = ReadPixel("SceneColor", Width / 2, Height / 4);
        assert(Near(color.x, environment.sky_horizon.x * 2.0f));
        assert(Near(color.y, environment.sky_horizon.y * 2.0f));
        assert(Near(color.z, environment.sky_horizon.z * 2.0f));

        // Tonemapped into the back buffer, which is BGRA.
        const Image back_buffer = ReadBack(nullptr);
        const u8* pixel = back_buffer.pixels.data() + (static_cast<size_t>(Height / 4) * Width + Width / 2) * 4;
        assert(back_buffer.format == BackBufferFormat);
        assert(pixel[0] > pixel[2] && pixel[2] > 0 && pixel[3] == 255);
    }

    void CheckLitQuad(ViewHandle view)
    {
        SetEnvironment(MakeDarkEnvironment());
        SetView(view, MakeViewParams());

        const InstanceHandle quad = CreateInstance(QuadKey, Matrix4x4::Identity());
        assert(IsValid(quad));

        LightParams sun;
        sun.type = LightType::Directional;
        sun.direction = Vector3(0.0f, 0.0f, -1.0f);
        sun.intensity = 10.0f;
        const LightHandle light = CreateLight(sun);

        // The white dielectric of DefaultMaterial, lit head on: Lambert plus GGX at roughness 0.5,
        // where D = 1 / (pi alpha^2), V = 1/4 and F = 0.04.
        const float alpha = 0.25f;
        const float expected = sun.intensity * (1.0f / Pi + 0.04f * 0.25f / (Pi * alpha * alpha));

        const Vector4f color = ReadCenter("SceneColor");
        assert(Near(color.x, expected) && Near(color.y, expected) && Near(color.z, expected));

        const Vector4f normal = ReadCenter("GBufferB");
        const Vector3f decoded = DecodeOctahedral(Vector2f(normal.x, normal.y));
        // The flat default normal of 128 in 8 bits is off by 1/255.
        assert(std::abs(decoded.x) < 0.005f && std::abs(decoded.y) < 0.005f && Near(decoded.z, 1.0f));

        // Behind the camera, it is culled, and the sky is black.
        SetTransform(quad, Matrix4x4::Translate(Vector3(0.0f, 0.0f, 4.0f)));
        const Vector4f culled = ReadCenter("SceneColor");
        assert(culled.x == 0.0f && culled.y == 0.0f && culled.z == 0.0f);

        DestroyLight(light);
        DestroyInstance(quad);
    }

    void CheckPointLights(ViewHandle view)
    {
        SetEnvironment(MakeDarkEnvironment());
        SetView(view, MakeViewParams());

        const InstanceHandle quad = CreateInstance(QuadKey, Matrix4x4::Identity());

        LightParams point;
        point.type = LightType::Point;
        point.position = Vector3(0.0f, 0.0f, 1.0f);
        point.intensity = 4.0f;
        point.range = 0.5f;
        const LightHandle light = CreateLight(point);

        const Vector4f out_of_range = ReadCenter("SceneColor");
        assert(out_of_range.x == 0.0f);

        point.range = 100.0f;
        SetLight(light, point);

        const Vector4f in_range = ReadCenter("SceneColor");
        assert(in_range.x > 0.0f);

        DestroyLight(light);
        DestroyInstance(quad);
    }

    void CheckEmissive(ViewHandle view)
    {
        SetEnvironment(MakeDarkEnvironment());
        SetView(view, MakeViewParams());

        const u64 material = AssetManager::Get().FindId("RenderingTests/Emissive.material");
        assert(material != 0);

        const InstanceHandle quad = CreateInstance(QuadKey, Matrix4x4::Identity());
        SetMaterial(quad, 0, material);

        // Display-referred: emissive over the exposure of EV 0, which is 1 / 1.2.
        Vector4f color;

        for (u32 attempt = 0; attempt < MaxFrames && color.x == 0.0f; ++attempt)
        {
            color = ReadCenter("SceneColor");
        }

        assert(Near(color.x, 0.5f * 1.2f) && Near(color.y, 0.25f * 1.2f) && Near(color.z, 0.125f * 1.2f));

        DestroyInstance(quad);
    }
}

// Starts the modules a game starts, without a window, cooks nothing itself, and reads back what
// the renderer draws from the shaders cooked beside the test.
int main()
{
    Module::Register(Module::GetModule("CoreModule"));
    Module::Register(Module::GetModule("PlatformModule"));
    Module::Register(Module::GetModule("RHIModule"));

    Graphics_SetBackBufferExtent(Width, Height);
    Module::Register(Module::GetModule("GraphicsModule"));
    Module::Register(Module::GetModule("AssetModule"));
    AssetManager::Get().MountCooked(false);
    Module::Register(Module::GetModule("RenderingModule"));

    assert(RunBlocking(Graphics::CreateMesh(QuadKey, PrimitiveBuilder().BuildQuad()), JobLane::Main));

    const ViewHandle view = CreateView(MakeViewParams());
    assert(IsValid(view));

    CheckSky(view);
    CheckLitQuad(view);
    CheckPointLights(view);
    CheckEmissive(view);

    DestroyView(view);
    Graphics::DestroyMesh(QuadKey);

    Module::Unregister(Module::GetModule("RenderingModule"));
    Module::Unregister(Module::GetModule("AssetModule"));
    Module::Unregister(Module::GetModule("GraphicsModule"));
    Module::Unregister(Module::GetModule("RHIModule"));
    Module::Unregister(Module::GetModule("PlatformModule"));
    Module::Unregister(Module::GetModule("CoreModule"));

    std::printf("Rendering headless frames passed\n");
    return 0;
}
