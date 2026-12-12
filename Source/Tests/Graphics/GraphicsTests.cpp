#undef NDEBUG

#include <Graphics.h>
#include <GraphicsModule.h>
#include <GraphicsUtils.h>
#include <Module.h>

#include <BulkData.h>
#include <CVar.h>
#include <Common/RHI.h>
#include <Jobs/JobCounter.h>
#include <Jobs/JobResume.h>

#include <cassert>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <thread>
#include <vector>

namespace Graphics
{
    void InitializeGraphics();
    void ShutdownGraphics();
}

namespace
{
    using namespace Graphics;

    // The test runs without the asset module, so these assets never load: the test gives the
    // shaders their bytecode instead.

    // output[i] = input[i] * scale + bias for the first count elements.
    BEGIN_SHADER(TestScaleShader)
        SHADER_COMPUTE("Rocket/Tests/Scale.comp.shader")
        BEGIN_SHADER_PARAMETERS()
            SHADER_ARRAY(u32, input)
            SHADER_RW_ARRAY(u32, output)
            SHADER_VALUE(u32, count)
            SHADER_VALUE(u32, scale)
            SHADER_VALUE(u32, bias)
        END_SHADER_PARAMETERS()
    END_SHADER(TestScaleShader)

    // One parameter of each kind, in an order that needs padding, which the shader copies to
    // output as words.
    BEGIN_SHADER(TestLayoutShader)
        SHADER_COMPUTE("Rocket/Tests/Layout.comp.shader")
        BEGIN_SHADER_PARAMETERS()
            SHADER_VALUE(u32, first)
            SHADER_RW_ARRAY(u32, output)
            SHADER_VALUE(Vector3, position)
            SHADER_VALUE(float, scalar)
            SHADER_VALUE(Vector2, pair)
            SHADER_TEXTURE(texture)
            SHADER_STORAGE_IMAGE(storage)
            SHADER_VALUE(Vector4, color)
            SHADER_VALUE(u64, wide)
            SHADER_VALUE(i32, offset)
            SHADER_ARRAY(u32, input)
        END_SHADER_PARAMETERS()
    END_SHADER(TestLayoutShader)

    BEGIN_SHADER(TestMatrixShader)
        SHADER_COMPUTE("Rocket/Tests/Matrix.comp.shader")
        BEGIN_SHADER_PARAMETERS()
            SHADER_RW_ARRAY(u32, output)
            SHADER_VALUE(Matrix4x4, transform)
            SHADER_VALUE(float, after)
        END_SHADER_PARAMETERS()
    END_SHADER(TestMatrixShader)

    // Given Scale's bytecode, each differs from what it declares in one way.
    BEGIN_SHADER(TestRenamedShader)
        SHADER_COMPUTE("Rocket/Tests/Scale.comp.shader")
        BEGIN_SHADER_PARAMETERS()
            SHADER_ARRAY(u32, input)
            SHADER_RW_ARRAY(u32, output)
            SHADER_VALUE(u32, count)
            SHADER_VALUE(u32, scale)
            SHADER_VALUE(u32, offset)
        END_SHADER_PARAMETERS()
    END_SHADER(TestRenamedShader)

    BEGIN_SHADER(TestRetypedShader)
        SHADER_COMPUTE("Rocket/Tests/Scale.comp.shader")
        BEGIN_SHADER_PARAMETERS()
            SHADER_ARRAY(u32, input)
            SHADER_RW_ARRAY(u32, output)
            SHADER_VALUE(u32, count)
            SHADER_VALUE(float, scale)
            SHADER_VALUE(u32, bias)
        END_SHADER_PARAMETERS()
    END_SHADER(TestRetypedShader)

    BEGIN_SHADER(TestShortShader)
        SHADER_COMPUTE("Rocket/Tests/Scale.comp.shader")
        BEGIN_SHADER_PARAMETERS()
            SHADER_ARRAY(u32, input)
            SHADER_RW_ARRAY(u32, output)
            SHADER_VALUE(u32, count)
            SHADER_VALUE(u32, scale)
        END_SHADER_PARAMETERS()
    END_SHADER(TestShortShader)

    BEGIN_SHADER(TestWideElementShader)
        SHADER_COMPUTE("Rocket/Tests/Scale.comp.shader")
        BEGIN_SHADER_PARAMETERS()
            SHADER_ARRAY(u64, input)
            SHADER_RW_ARRAY(u32, output)
            SHADER_VALUE(u32, count)
            SHADER_VALUE(u32, scale)
            SHADER_VALUE(u32, bias)
        END_SHADER_PARAMETERS()
    END_SHADER(TestWideElementShader)

    struct TestQuad
    {
        Vector4 rect;
        Vector4 uv_rect;
        Vector4 color;
        Vector4 border_color;
        ShaderTextureReference texture;
        float border_radius;
        float border_width;
        Vector2 unit_range;
        u32 kind;
        u32 padding;
    };

    static_assert(sizeof(TestQuad) == 96);

    // The parameters of the UI's shader, which these draw with.
    BEGIN_SHADER(TestUIShader)
        SHADER_VERTEX("Rocket/Shaders/UI/UI.vert.shader")
        SHADER_FRAGMENT("Rocket/Shaders/UI/UI.frag.shader")
        SHADER_BLEND(Alpha)
        BEGIN_SHADER_PARAMETERS()
            SHADER_ARRAY(TestQuad, quads)
            SHADER_VALUE(Vector2, inverse_extent)
        END_SHADER_PARAMETERS()
    END_SHADER(TestUIShader)

    BEGIN_SHADER(TestClippedUIShader)
        SHADER_VERTEX("Rocket/Shaders/UI/UI.vert.shader")
        SHADER_FRAGMENT("Rocket/Shaders/UI/UI.frag.shader")
        SHADER_BLEND(Alpha)
        SHADER_SCISSOR(16, 16, 8, 8)
        BEGIN_SHADER_PARAMETERS()
            SHADER_ARRAY(TestQuad, quads)
            SHADER_VALUE(Vector2, inverse_extent)
        END_SHADER_PARAMETERS()
    END_SHADER(TestClippedUIShader)

    // Never given code, so it draws nothing.
    BEGIN_SHADER(TestMissingShader)
        SHADER_VERTEX("Rocket/Tests/Missing.vert.shader")
        SHADER_FRAGMENT("Rocket/Tests/Missing.frag.shader")
        BEGIN_SHADER_PARAMETERS()
            SHADER_ARRAY(TestQuad, quads)
            SHADER_VALUE(Vector2, inverse_extent)
        END_SHADER_PARAMETERS()
    END_SHADER(TestMissingShader)

    struct Shaders
    {
        std::vector<u8> ui_vertex;
        std::vector<u8> ui_fragment;
        std::vector<u8> scale;
        std::vector<u8> layout;
        std::vector<u8> matrix;
        std::vector<u8> row_major;
    };

    void GiveShaderCode(const Shaders& shaders)
    {
        const ShaderDesc scale = MakeShaderDesc<TestScaleShader>();
        assert(scale.kind == ShaderKind::Compute && scale.push_size == 28);
        assert(scale.compute == "Rocket/Tests/Scale.comp.shader" && scale.vertex.empty());

        const ShaderDesc ui = MakeShaderDesc<TestUIShader>();
        assert(ui.kind == ShaderKind::Raster && ui.blend == Blend::Alpha && ui.push_size == 16);
        assert(ui.cull == RHI::GPUCullMode::None && !ui.depth_test && ui.scissor.width == 0);
        assert(MakeShaderDesc<TestClippedUIShader>().scissor.x == 16 && MakeShaderDesc<TestClippedUIShader>().scissor.width == 8);
        assert(MakeShaderDesc<TestLayoutShader>().push_size == 104);
        assert(MakeShaderDesc<TestMatrixShader>().push_size == 84);
        assert(GetShaderIndex<TestUIShader>() == TestUIShaderRegistration);

        SetShaderCode(GetShaderIndex<TestScaleShader>(), ShaderStage::Compute, shaders.scale);
        SetShaderCode(GetShaderIndex<TestLayoutShader>(), ShaderStage::Compute, shaders.layout);
        SetShaderCode(GetShaderIndex<TestMatrixShader>(), ShaderStage::Compute, shaders.matrix);
        SetShaderCode(GetShaderIndex<TestUIShader>(), ShaderStage::Vertex, shaders.ui_vertex);
        SetShaderCode(GetShaderIndex<TestUIShader>(), ShaderStage::Fragment, shaders.ui_fragment);
        SetShaderCode(GetShaderIndex<TestClippedUIShader>(), ShaderStage::Vertex, shaders.ui_vertex);
        SetShaderCode(GetShaderIndex<TestClippedUIShader>(), ShaderStage::Fragment, shaders.ui_fragment);
    }

    // The same memory, as words.
    template <typename T>
    Array<u32> AsWords(const Array<T>& array)
    {
        return { array.handle, array.address, array.GetByteSize() / sizeof(u32), nullptr };
    }

    std::vector<u8> LoadBytes(const char* path)
    {
        std::ifstream file(path, std::ios::binary);
        assert(file.is_open());
        return std::vector<u8>((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    }

    void Submit(Device& device, CommandList& list)
    {
        device.Submit({ &list, 1 });
    }

    template <typename T>
    std::vector<T> ReadBack(Device& device, const Array<T>& source)
    {
        Array<T> readback = Malloc<T>(device, source.count, MemoryUsage::HostReadback, "ReadBack");
        CommandList list = device.CreateCommandList();
        list.Copy(source, readback);
        Submit(device, list);
        device.WaitIdle();

        std::vector<T> values(readback.host, readback.host + readback.count);
        Free(device, readback);
        return values;
    }

    template <typename T>
    Array<T> Upload(Device& device, const std::vector<T>& values, const char* name)
    {
        Array<T> staging = Malloc<T>(device, values.size(), MemoryUsage::HostUpload, "Staging");
        Array<T> array = Malloc<T>(device, values.size(), MemoryUsage::DeviceLocal, name);
        std::memcpy(staging.host, values.data(), values.size() * sizeof(T));

        CommandList list = device.CreateCommandList();
        list.Copy(staging, array);
        Submit(device, list);
        Free(device, staging);
        return array;
    }

    std::vector<u8> ReadImage(Device& device, const Image& image, u32 mip = 0)
    {
        const u64 size = static_cast<u64>(std::max(image.width >> mip, 1u)) * std::max(image.height >> mip, 1u) * 4;
        Array<u8> readback = Malloc<u8>(device, size, MemoryUsage::HostReadback, "ImageReadBack");

        CommandList list = device.CreateCommandList();
        list.Copy(image, readback, mip);
        Submit(device, list);
        device.WaitIdle();

        std::vector<u8> texels(readback.host, readback.host + readback.count);
        Free(device, readback);
        return texels;
    }

    // Only the parameters declare the arrays to the pass.
    void Scale(CommandList& list, const Array<u32>& input, Array<u32>& output, u32 scale, u32 bias)
    {
        const u32 count = static_cast<u32>(input.count);
        list.Dispatch<TestScaleShader>("Scale", { { input }, { output }, count, scale, bias }, GetGroupCount(count, 64));
    }

    void TestArrays(Device& device)
    {
        Array<u32> device_local = Malloc<u32>(device, 16);
        Array<u32> upload = Malloc<u32>(device, 16, MemoryUsage::HostUpload);
        Array<u32> readback = Malloc<u32>(device, 16, MemoryUsage::HostReadback);
        assert(device_local.IsValid() && device_local.address != 0 && device_local.host == nullptr);
        assert(upload.HostSpan().size() == 16 && readback.HostSpan().size() == 16);
        assert(device_local.GetByteSize() == 64);

        for (u32 index = 0; index < 16; ++index)
        {
            upload.host[index] = index * 3 + 1;
        }

        CommandList list = device.CreateCommandList();
        list.Copy(upload, device_local);
        list.Copy(device_local, readback, 8, 4, 0);
        list.Fill(upload, 0);
        Submit(device, list);
        assert(list.recording == nullptr);
        device.WaitIdle();

        for (u32 index = 0; index < 8; ++index)
        {
            assert(readback.host[index] == (index + 4) * 3 + 1);
        }

        Array<u32> filled = Malloc<u32>(device, 4);
        CommandList fill = device.CreateCommandList();
        fill.Fill(filled, 0xABCD1234u);
        Submit(device, fill);
        for (u32 value : ReadBack(device, filled))
        {
            assert(value == 0xABCD1234u);
        }

        Free(device, device_local);
        Free(device, upload);
        Free(device, readback);
        Free(device, filled);
        assert(!device_local.IsValid());
        device.WaitIdle();
    }

    void TestDeferredRelease(Device& device)
    {
        Array<u32> first = Malloc<u32>(device, 4);
        const Handle freed = first.handle;

        CommandList list = device.CreateCommandList();
        list.Fill(first, 7);
        Submit(device, list);
        Free(device, first);

        // The GPU has not run the fill yet, so the slot stays taken.
        device.GarbageCollect();
        Array<u32> second = Malloc<u32>(device, 4);
        assert(second.handle.index != freed.index);

        device.WaitIdle();
        Array<u32> third = Malloc<u32>(device, 4);
        assert(third.handle.index == freed.index && third.handle.generation == freed.generation + 1);

        Free(device, second);
        Free(device, third);
        device.WaitIdle();
    }

    void TestCompute(Device& device)
    {
        std::vector<u32> values(200);
        for (u32 index = 0; index < values.size(); ++index)
        {
            values[index] = index;
        }

        Array<u32> input = Upload(device, values, "Input");
        Array<u32> middle = Malloc<u32>(device, values.size(), MemoryUsage::DeviceLocal, "Middle");
        Array<u32> output = Malloc<u32>(device, values.size(), MemoryUsage::DeviceLocal, "Output");

        // Each pass reads what the one before wrote, and the last two write the same array.
        CommandList list = device.CreateCommandList();
        Scale(list, input, middle, 2, 1);
        Scale(list, middle, output, 3, 0);
        Scale(list, output, middle, 1, 5);
        Scale(list, middle, output, 1, 0);
        Submit(device, list);

        const std::vector<u32> result = ReadBack(device, output);
        for (u32 index = 0; index < values.size(); ++index)
        {
            assert(result[index] == (index * 2 + 1) * 3 + 5);
        }

        Free(device, input);
        Free(device, middle);
        Free(device, output);
        device.WaitIdle();
    }

    void TestImages(Device& device)
    {
        Image image = Malloc(device, ImageDesc{ 8, 4, 3, 1, RHI::GPUFormat::RGBA8_UNORM, ImageUsage::Sampled | ImageUsage::Storage, "Mips" });
        assert(image.IsValid() && image.mips == 3);
        assert(image.texture_index != InvalidResourceIndex && image.storage_index != InvalidResourceIndex);
        assert(image.GetReference(Sampler::PointClamp).sampler_index == static_cast<u32>(Sampler::PointClamp));

        Image unsampled = Malloc(device, ImageDesc{ 4, 4, 1, 1, RHI::GPUFormat::RGBA8_UNORM, ImageUsage::ColorTarget, "Target" });
        assert(unsampled.texture_index == InvalidResourceIndex && unsampled.storage_index == InvalidResourceIndex);

        std::vector<u8> mip0(8 * 4 * 4);
        std::vector<u8> mip1(4 * 2 * 4);
        for (size_t index = 0; index < mip0.size(); ++index)
        {
            mip0[index] = static_cast<u8>(index);
        }
        for (size_t index = 0; index < mip1.size(); ++index)
        {
            mip1[index] = static_cast<u8>(255 - index);
        }

        std::vector<u8> texels = mip0;
        texels.insert(texels.end(), mip1.begin(), mip1.end());
        Array<u8> staging = Malloc<u8>(device, texels.size(), MemoryUsage::HostUpload, "Texels");
        std::memcpy(staging.host, texels.data(), texels.size());

        CommandList list = device.CreateCommandList();
        list.Copy(staging, image, 0);
        list.Copy(staging, image, 1, 0, mip0.size());
        Submit(device, list);

        assert(ReadImage(device, image, 0) == mip0);
        assert(ReadImage(device, image, 1) == mip1);

        Image copy = Malloc(device, ImageDesc{ 8, 4, 1, 1, RHI::GPUFormat::RGBA8_UNORM, ImageUsage::Sampled, "Copy" });
        CommandList copy_list = device.CreateCommandList();
        copy_list.Copy(image, copy);
        Submit(device, copy_list);
        assert(ReadImage(device, copy) == mip0);

        Free(device, staging);
        Free(device, image);
        Free(device, unsampled);
        Free(device, copy);
        device.WaitIdle();
    }

    void ClearBackbuffer(Device& device, ClearColor color)
    {
        const ColorAttachment target = { device.Backbuffer(), LoadOp::Clear, StoreOp::Store, color };
        RasterPassDesc desc;
        desc.color_attachments = { &target, 1 };

        CommandList list = device.CreateCommandList();
        list.AddRasterPass("Clear", desc, [](RasterPass&)
        {
        });
        Submit(device, list);
    }

    void TestBackbuffer(Device& device)
    {
        Graphics_SetBackBufferExtent(64, 32);
        Image backbuffer = device.Backbuffer();
        assert(backbuffer.width == 64 && backbuffer.height == 32);

        for (u32 frame = 0; frame < FramesInFlight + 2; ++frame)
        {
            ClearBackbuffer(device, { 1.0f, 0.0f, 0.0f, 1.0f });
            if (frame == FramesInFlight + 1)
            {
                const std::vector<u8> pixels = ReadImage(device, device.Backbuffer());
                assert(pixels.size() == 64 * 32 * 4);
                for (size_t pixel = 0; pixel < 64 * 32; ++pixel)
                {
                    assert(pixels[pixel * 4 + 0] == 0 && pixels[pixel * 4 + 1] == 0 && pixels[pixel * 4 + 2] == 255);
                }
            }
            device.Present();
            device.GarbageCollect();
        }

        Graphics_SetBackBufferExtent(16, 8);
        backbuffer = device.Backbuffer();
        assert(backbuffer.width == 16 && backbuffer.height == 8);

        ClearBackbuffer(device, { 0.0f, 1.0f, 0.0f, 1.0f });
        const std::vector<u8> pixels = ReadImage(device, device.Backbuffer());
        assert(pixels.size() == 16 * 8 * 4 && pixels[1] == 255 && pixels[2] == 0);
        device.Present();
    }

    void TestDraws(Device& device)
    {
        constexpr u32 width = 128;
        constexpr u32 height = 128;
        Graphics_SetBackBufferExtent(width, height);
        const Image backbuffer = device.Backbuffer();
        assert(backbuffer.width == width && backbuffer.height == height);

        Image blue = Malloc(device, ImageDesc{ 4, 4, 1, 1, RHI::GPUFormat::RGBA8_UNORM, ImageUsage::Sampled, "Blue" });
        Array<u8> blue_texels = Malloc<u8>(device, 4 * 4 * 4, MemoryUsage::HostUpload, "BlueTexels");
        for (u32 texel = 0; texel < 16; ++texel)
        {
            blue_texels.host[texel * 4 + 0] = 0;
            blue_texels.host[texel * 4 + 1] = 0;
            blue_texels.host[texel * 4 + 2] = 255;
            blue_texels.host[texel * 4 + 3] = 255;
        }

        std::vector<TestQuad> quads(3);
        quads[0].rect = Vector4(16.0f, 16.0f, 32.0f, 32.0f);
        quads[0].color = Vector4(1.0f, 0.0f, 0.0f, 1.0f);
        quads[1].rect = Vector4(64.0f, 16.0f, 48.0f, 48.0f);
        quads[1].color = Vector4(0.0f, 1.0f, 0.0f, 1.0f);
        quads[2].rect = Vector4(16.0f, 64.0f, 32.0f, 32.0f);
        quads[2].uv_rect = Vector4(0.0f, 0.0f, 1.0f, 1.0f);
        quads[2].color = Vector4(1.0f, 1.0f, 1.0f, 1.0f);
        quads[2].texture = blue.GetReference();
        quads[2].kind = 1;
        Array<TestQuad> quad_array = Upload(device, quads, "Quads");

        Array<u32> indices = Upload(device, std::vector<u32>{ 0, 1, 2, 3, 4, 5 }, "Indices");

        // The draw arguments are written on the GPU, as a culling pass would.
        Array<u32> draw_values = Upload(device, std::vector<u32>{ 6, 1, 0, 0 }, "DrawValues");
        Array<u32> indexed_values = Upload(device, std::vector<u32>{ 6, 1, 0, 0, 0 }, "IndexedValues");
        Array<DrawIndirectCommand> draw_args = Malloc<DrawIndirectCommand>(device, 1, MemoryUsage::DeviceLocal, "DrawArgs");
        Array<DrawIndexedIndirectCommand> indexed_args = Malloc<DrawIndexedIndirectCommand>(device, 1, MemoryUsage::DeviceLocal, "IndexedArgs");

        CommandList setup = device.CreateCommandList();
        setup.Copy(blue_texels, blue);
        setup.AddComputePass("DrawArgs", [&](ComputePass& pass)
        {
            pass.Dispatch<TestScaleShader>({ { draw_values }, { AsWords(draw_args) }, 4, 1, 0 }, 1);
            pass.Dispatch<TestScaleShader>({ { indexed_values }, { AsWords(indexed_args) }, 5, 1, 0 }, 1);
        });
        Submit(device, setup);

        const auto quad = [&](u32 first)
        {
            TestUIShader::Parameters parameters;
            parameters.quads = { quad_array, first };
            parameters.inverse_extent = Vector2(1.0f / width, 1.0f / height);
            return parameters;
        };

        for (u32 variant = 0; variant < 4; ++variant)
        {
            ClearBackbuffer(device, { 0.0f, 0.0f, 0.0f, 1.0f });

            const ColorAttachment target = { device.Backbuffer(), LoadOp::Load };
            RasterPassDesc desc;
            desc.color_attachments = { &target, 1 };

            CommandList list = device.CreateCommandList();
            list.AddRasterPass("Quads", desc, [&](RasterPass& pass)
            {
                // The quads name the texture, so only the pass can declare it.
                pass.Read(blue);

                if (variant == 0)
                {
                    pass.Draw<TestUIShader>(quad(0), 6);
                }
                else if (variant == 1)
                {
                    pass.DrawIndexed<TestUIShader>(quad(0), indices, 6);
                }
                else if (variant == 2)
                {
                    pass.DrawIndirect<TestUIShader>(quad(0), draw_args, 1);
                }
                else
                {
                    pass.DrawIndexedIndirect<TestUIShader>(quad(0), indices, indexed_args, 1);
                }

                pass.SetScissor(64, 16, 24, 24);
                pass.Draw<TestUIShader>(quad(1), 6);

                pass.SetScissor(0, 0, width, height);
                pass.Draw<TestUIShader>(quad(2), 6);
            });
            Submit(device, list);

            const std::vector<u8> pixels = ReadImage(device, device.Backbuffer());
            const auto at = [&](u32 x, u32 y)
            {
                return &pixels[(y * width + x) * 4];
            };

            assert(at(4, 4)[0] == 0 && at(4, 4)[1] == 0 && at(4, 4)[2] == 0);
            assert(at(28, 28)[2] == 255 && at(28, 28)[1] == 0 && at(28, 28)[0] == 0);
            assert(at(76, 28)[1] == 255 && at(76, 28)[2] == 0);
            assert(at(96, 28)[1] == 0 && at(76, 48)[1] == 0);
            assert(at(28, 76)[0] == 255 && at(28, 76)[1] == 0 && at(28, 76)[2] == 0);

            device.Present();
        }

        // A shader whose assets are missing draws nothing, and a declared scissor clips.
        ClearBackbuffer(device, { 0.0f, 0.0f, 0.0f, 1.0f });
        {
            const ColorAttachment target = { device.Backbuffer(), LoadOp::Load };
            RasterPassDesc desc;
            desc.color_attachments = { &target, 1 };

            CommandList list = device.CreateCommandList();
            list.AddRasterPass("ShaderState", desc, [&](RasterPass& pass)
            {
                pass.Draw<TestMissingShader>({ { quad_array, 1 }, Vector2(1.0f / width, 1.0f / height) }, 6);
                pass.Draw<TestClippedUIShader>({ { quad_array, 0 }, Vector2(1.0f / width, 1.0f / height) }, 6);
            });
            Submit(device, list);

            const std::vector<u8> pixels = ReadImage(device, device.Backbuffer());
            const auto at = [&](u32 x, u32 y)
            {
                return &pixels[(y * width + x) * 4];
            };

            assert(at(20, 20)[2] == 255 && at(20, 20)[1] == 0);
            assert(at(28, 28)[2] == 0 && at(76, 28)[1] == 0);
            device.Present();
        }

        Free(device, blue);
        Free(device, blue_texels);
        Free(device, quad_array);
        Free(device, indices);
        Free(device, draw_values);
        Free(device, indexed_values);
        Free(device, draw_args);
        Free(device, indexed_args);
        device.WaitIdle();
    }

    void TestDepth(Device& device)
    {
        Image depth = Malloc(device, ImageDesc{ 8, 8, 1, 1, RHI::GPUFormat::D32_FLOAT, ImageUsage::DepthTarget, "Depth" });
        assert(depth.IsValid());

        DepthAttachment attachment;
        attachment.image = depth;
        attachment.clear_depth = 0.25f;

        RasterPassDesc desc;
        desc.depth_attachment = &attachment;

        CommandList list = device.CreateCommandList();
        list.AddRasterPass("DepthClear", desc, [](RasterPass&)
        {
        });
        Submit(device, list);

        const std::vector<u8> texels = ReadImage(device, depth);
        for (size_t texel = 0; texel < 64; ++texel)
        {
            float value = 0.0f;
            std::memcpy(&value, &texels[texel * 4], sizeof(value));
            assert(value == 0.25f);
        }

        Free(device, depth);
        device.WaitIdle();
    }

    void TestLayout(Device& device)
    {
        Image sampled = Malloc(device, ImageDesc{ 4, 4, 1, 1, RHI::GPUFormat::RGBA8_UNORM, ImageUsage::Sampled, "LayoutSampled" });
        Image storage = Malloc(device, ImageDesc{ 4, 4, 2, 1, RHI::GPUFormat::RGBA8_UNORM, ImageUsage::Storage, "LayoutStorage" });
        Array<u32> input = Upload(device, std::vector<u32>{ 11, 22 }, "LayoutInput");
        Array<u32> output = Malloc<u32>(device, 18, MemoryUsage::DeviceLocal, "LayoutOutput");

        TestLayoutShader::Parameters parameters;
        parameters.first = 7;
        parameters.output = { output };
        parameters.position = Vector3(1.0f, 2.0f, 3.0f);
        parameters.scalar = 4.0f;
        parameters.pair = Vector2(5.0f, 6.0f);
        parameters.texture = { sampled, Sampler::PointWrap };
        parameters.storage = { storage, 1 };
        parameters.color = Vector4(7.0f, 8.0f, 9.0f, 10.0f);
        parameters.wide = 0x0000000C0000000Bull;
        parameters.offset = -13;
        parameters.input = { input };

        CommandList list = device.CreateCommandList();
        list.Dispatch<TestLayoutShader>("Layout", parameters, 1);
        Submit(device, list);

        const auto word = [](float value)
        {
            u32 bits = 0;
            std::memcpy(&bits, &value, sizeof(bits));
            return bits;
        };

        const std::vector<u32> expected =
        {
            7, word(1.0f), word(2.0f), word(3.0f), word(4.0f), word(5.0f), word(6.0f),
            sampled.texture_index, static_cast<u32>(Sampler::PointWrap), storage.storage_index + 1,
            word(7.0f), word(8.0f), word(9.0f), word(10.0f), 0xB, 0xC, static_cast<u32>(-13), 22
        };
        assert(ReadBack(device, output) == expected);

        Free(device, sampled);
        Free(device, storage);
        Free(device, input);
        Free(device, output);
        device.WaitIdle();
    }

    void TestMatrix(Device& device, const Shaders& shaders)
    {
        const auto word = [](float value)
        {
            u32 bits = 0;
            std::memcpy(&bits, &value, sizeof(bits));
            return bits;
        };

        // Row r and column c hold 10r + c + 1, so transform[r][c] reads them back in the shader.
        Matrix4x4 transform;
        for (u32 row = 0; row < 4; ++row)
        {
            for (u32 column = 0; column < 4; ++column)
            {
                transform.Data[column][row] = static_cast<Real>(10 * row + column + 1);
            }
        }

        Array<u32> output = Upload(device, std::vector<u32>(18, 9), "MatrixOutput");
        TestMatrixShader::Parameters parameters;
        parameters.output = { output };
        parameters.transform = transform;
        parameters.after = 0.5f;

        CommandList list = device.CreateCommandList();
        list.Dispatch<TestMatrixShader>("Matrix", parameters, 1);
        Submit(device, list);

        std::vector<u32> expected;
        for (u32 row = 0; row < 4; ++row)
        {
            for (u32 column = 0; column < 4; ++column)
            {
                expected.push_back(word(static_cast<float>(10 * row + column + 1)));
            }
        }
        expected.push_back(word(1.0f * 1 + 2.0f * 2 + 3.0f * 3 + 4.0f * 4));
        expected.push_back(word(0.5f));
        assert(ReadBack(device, output) == expected);

        // A row_major matrix in the shader would read the transpose, so it is refused.
        Array<u32> untouched = Upload(device, std::vector<u32>(18, 9), "MatrixUntouched");
        parameters.output = { untouched };
        SetShaderCode(GetShaderIndex<TestMatrixShader>(), ShaderStage::Compute, shaders.row_major);
        list = device.CreateCommandList();
        list.Dispatch<TestMatrixShader>("RowMajor", parameters, 1);
        Submit(device, list);
        assert(ReadBack(device, untouched) == std::vector<u32>(18, 9));

        Free(device, output);
        Free(device, untouched);
        device.WaitIdle();
    }

    // Dispatches nothing, as the bytecode does not match the parameters.
    template <typename S>
    void ExpectMismatch(Device& device, const std::vector<u8>& code, const typename S::Parameters& parameters, const Array<u32>& output)
    {
        SetShaderCode(GetShaderIndex<S>(), ShaderStage::Compute, code);

        CommandList list = device.CreateCommandList();
        list.Dispatch<S>("Mismatch", parameters, 1);
        Submit(device, list);
        assert(ReadBack(device, output) == std::vector<u32>(4, 9));
    }

    void TestMismatch(Device& device, const Shaders& shaders)
    {
        Array<u32> input = Upload(device, std::vector<u32>{ 1, 2, 3, 4 }, "MismatchInput");
        Array<u32> output = Upload(device, std::vector<u32>(4, 9), "MismatchOutput");
        const Array<u64> wide_input = { input.handle, input.address, 2, nullptr };

        ExpectMismatch<TestRenamedShader>(device, shaders.scale, { { input }, { output }, 4, 2, 1 }, output);
        ExpectMismatch<TestRetypedShader>(device, shaders.scale, { { input }, { output }, 4, 2.0f, 1 }, output);
        ExpectMismatch<TestShortShader>(device, shaders.scale, { { input }, { output }, 4, 2 }, output);
        ExpectMismatch<TestWideElementShader>(device, shaders.scale, { { wide_input }, { output }, 4, 2, 1 }, output);

        Free(device, input);
        Free(device, output);
        device.WaitIdle();
    }

    std::vector<u32> MakeWords(size_t count, u32 seed)
    {
        std::vector<u32> words(count);
        for (size_t index = 0; index < count; ++index)
        {
            words[index] = static_cast<u32>(index) * 3 + seed;
        }
        return words;
    }

    std::vector<u8> MakeTexels(size_t count)
    {
        std::vector<u8> texels(count);
        for (size_t index = 0; index < count; ++index)
        {
            texels[index] = static_cast<u8>(index * 5);
        }
        return texels;
    }

    // A list that uses an upload straight away submits it and waits for it on the GPU.
    void TestUploadUsedAtOnce(Device& device)
    {
        Image image = Malloc(device, ImageDesc{ 8, 4, 2, 1, RHI::GPUFormat::RGBA8_UNORM, ImageUsage::Sampled, "Uploaded" });
        Image dropped = Malloc(device, ImageDesc{ 8, 4, 1, 1, RHI::GPUFormat::RGBA8_UNORM, ImageUsage::Sampled, "Dropped" });
        Array<u32> array = Malloc<u32>(device, 64, MemoryUsage::DeviceLocal, "UploadedArray");

        const std::vector<u8> texels = MakeTexels(8 * 4 * 4 + 4 * 2 * 4);
        const std::span<const u8> mips(texels);
        const std::vector<u32> words = MakeWords(64, 7);

        Upload(device, image, mips.first(8 * 4 * 4), 0);
        Upload(device, image, mips.subspan(8 * 4 * 4), 1);
        Upload(device, dropped, mips.first(8 * 4 * 4));
        Upload(device, array, words);

        // Freed before its copy is recorded.
        Free(device, dropped);

        assert(ReadImage(device, image, 0) == std::vector<u8>(texels.begin(), texels.begin() + 8 * 4 * 4));
        assert(ReadImage(device, image, 1) == std::vector<u8>(texels.begin() + 8 * 4 * 4, texels.end()));
        assert(ReadBack(device, array) == words);

        Free(device, image);
        Free(device, array);
        device.WaitIdle();
    }

    // Taken over in a frame after its copy is done, as a shader that reaches it by index needs.
    void TestUploadTakenOver(Device& device)
    {
        Image image = Malloc(device, ImageDesc{ 4, 4, 1, 1, RHI::GPUFormat::RGBA8_UNORM, ImageUsage::Sampled, "Streamed" });
        Image freed = Malloc(device, ImageDesc{ 4, 4, 1, 1, RHI::GPUFormat::RGBA8_UNORM, ImageUsage::Sampled, "Freed" });
        const std::vector<u8> texels = MakeTexels(4 * 4 * 4);

        Upload(device, image, texels);
        Upload(device, freed, texels);
        device.Present();

        // Freed after its copy is recorded and before it is taken over.
        Free(device, freed);
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        device.Present();

        assert(ReadImage(device, image) == texels);
        Free(device, image);
        device.WaitIdle();
    }

    // The first upload is done and its room reused while the second is staged, and the fourth
    // finds no room and stages apart.
    void TestUploadRing(Device& device)
    {
        const u64 count = GRAPHICS_UPLOAD_RING_SIZE * 3 / 8 / sizeof(u32);
        Array<u32> targets[4];
        std::vector<u32> words[4];
        for (u32 index = 0; index < 4; ++index)
        {
            targets[index] = Malloc<u32>(device, count, MemoryUsage::DeviceLocal, "RingTarget");
            words[index] = MakeWords(count, index + 1);
        }

        Upload(device, targets[0], words[0]);
        device.Present();
        Upload(device, targets[1], words[1]);

        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        device.GarbageCollect();

        Upload(device, targets[2], words[2]);
        Upload(device, targets[3], words[3]);
        device.WaitIdle();

        for (u32 index = 0; index < 4; ++index)
        {
            assert(ReadBack(device, targets[index]) == words[index]);
            Free(device, targets[index]);
        }
        device.WaitIdle();
    }

    // The second upload is past the frame's budget, so it waits for a later frame unless a list
    // uses it first.
    void TestUploadBudget(Device& device)
    {
        device.WaitIdle();
        device.Present();

        Array<u32> big = Malloc<u32>(device, GRAPHICS_UPLOAD_BUDGET / sizeof(u32), MemoryUsage::DeviceLocal, "Big");
        Array<u32> late = Malloc<u32>(device, 16, MemoryUsage::DeviceLocal, "Late");
        const std::vector<u32> big_words = MakeWords(big.count, 9);
        const std::vector<u32> late_words = MakeWords(late.count, 11);

        Upload(device, big, big_words);
        Upload(device, late, late_words);
        device.Present();

        assert(ReadBack(device, late) == late_words);
        assert(ReadBack(device, big) == big_words);

        Free(device, big);
        Free(device, late);
        device.WaitIdle();
    }

    struct MemorySource : IBulkSource
    {
        std::vector<u8> bytes;

        bool Read(u64 offset, void* destination, u64 size) const override
        {
            if (offset + size > bytes.size())
            {
                return false;
            }
            std::memcpy(destination, bytes.data() + offset, size);
            return true;
        }
    };

    // Runs a load the way the asset module does, on the main lane, with frames going by until it
    // is done.
    bool RunLoad(Device& device, Task<bool>&& load)
    {
        Task<bool> task = std::move(load);
        JobCounter done(1);
        task.GetPromise().SetCounter(&done);
        JobSystem::Get().Schedule(MakeResumeJob(task.GetHandle()), JobLane::Main);

        for (u32 frame = 0; frame < 5000 && !task.IsDone(); ++frame)
        {
            while (JobSystem::Get().RunOne(JobLane::Main))
            {
            }
            device.Present();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        assert(task.IsDone());
        return task.TakeResult();
    }

    void TestMesh(Device& device)
    {
        std::vector<Vertex> vertices(3);
        for (u32 index = 0; index < 3; ++index)
        {
            vertices[index].position = Vector3(static_cast<Real>(index), 1.0f, 2.0f);
            vertices[index].uv0 = Vector2(0.5f, static_cast<Real>(index));
        }
        const std::vector<u32> indices = { 2, 1, 0 };

        MemorySource source;
        source.bytes.resize(vertices.size() * sizeof(Vertex) + indices.size() * sizeof(u32));
        std::memcpy(source.bytes.data(), vertices.data(), vertices.size() * sizeof(Vertex));
        std::memcpy(source.bytes.data() + vertices.size() * sizeof(Vertex), indices.data(), indices.size() * sizeof(u32));

        const std::string path = "Tests/Triangle.mesh";
        const BulkReader reader = { path, 0, source };
        const u64 id = HashName(path);

        Mesh mesh;
        mesh.vertex_count = 3;
        mesh.index_count = 3;
        mesh.geometry = { 0, source.bytes.size() };
        assert(RunLoad(device, Mesh::OnLoaded(id, mesh, reader)));
        assert(mesh.vertex_array.count == 3 && mesh.index_array.count == 3);

        const std::vector<Vertex> loaded = ReadBack(device, mesh.vertex_array);
        assert(std::memcmp(loaded.data(), vertices.data(), vertices.size() * sizeof(Vertex)) == 0);
        assert(ReadBack(device, mesh.index_array) == indices);

        // A reload replaces the arrays, and the old ones are freed.
        Mesh reloaded = mesh;
        assert(RunLoad(device, Mesh::OnLoaded(id, reloaded, reader)));
        assert(reloaded.vertex_array.handle.index != InvalidResourceIndex && ReadBack(device, reloaded.index_array) == indices);

        // Geometry that is not what the counts say fails the load.
        Mesh short_mesh;
        short_mesh.vertex_count = 4;
        short_mesh.index_count = 3;
        short_mesh.geometry = { 0, source.bytes.size() };
        assert(!RunLoad(device, Mesh::OnLoaded(HashName("Tests/Short.mesh"), short_mesh, reader)));

        Mesh::OnUnloaded(id);
        device.WaitIdle();
    }

    // Frame arrays off the start of the ring, read by a dispatch and a copy.
    void TestFrameCompute(Device& device)
    {
        Array<u32> before = Malloc<u32>(device, 3, MemoryUsage::Frame);
        Array<u32> input = Malloc<u32>(device, 4, MemoryUsage::Frame);
        assert(input.handle.index == before.handle.index && input.address > before.address && input.host != nullptr);
        for (u32 index = 0; index < 4; ++index)
        {
            input.host[index] = index + 1;
        }

        Array<u32> output = Malloc<u32>(device, 4, MemoryUsage::DeviceLocal, "FrameOutput");
        Array<u32> copied = Malloc<u32>(device, 4, MemoryUsage::DeviceLocal, "FrameCopied");

        CommandList list = device.CreateCommandList();
        list.Dispatch<TestScaleShader>("FrameScale", { { input }, { output }, 4, 2, 1 }, 1);
        list.Copy(input, copied);
        Submit(device, list);

        assert(ReadBack(device, output) == std::vector<u32>({ 3, 5, 7, 9 }));
        assert(ReadBack(device, copied) == std::vector<u32>({ 1, 2, 3, 4 }));

        // Free leaves frame arrays alone, so the ring goes on.
        Free(device, before);
        assert(Malloc<u32>(device, 1, MemoryUsage::Frame).handle.index == input.handle.index);

        Free(device, output);
        Free(device, copied);
        device.Present();
    }

    // Quads, indices and indexed draw arguments, all written on the CPU this frame.
    void TestFrameDraw(Device& device)
    {
        constexpr u32 width = 128;
        constexpr u32 height = 128;
        Graphics_SetBackBufferExtent(width, height);
        ClearBackbuffer(device, { 0.0f, 0.0f, 0.0f, 1.0f });

        Array<TestQuad> quads = Malloc<TestQuad>(device, 1, MemoryUsage::Frame);
        quads.host[0] = {};
        quads.host[0].rect = Vector4(16.0f, 16.0f, 32.0f, 32.0f);
        quads.host[0].color = Vector4(1.0f, 0.0f, 0.0f, 1.0f);

        Array<u32> indices = Malloc<u32>(device, 6, MemoryUsage::Frame);
        for (u32 index = 0; index < 6; ++index)
        {
            indices.host[index] = index;
        }

        Array<DrawIndexedIndirectCommand> args = Malloc<DrawIndexedIndirectCommand>(device, 2, MemoryUsage::Frame);
        args.host[0] = {};
        args.host[1] = { 6, 1, 0, 0, 0 };

        TestUIShader::Parameters parameters;
        parameters.quads = { quads };
        parameters.inverse_extent = Vector2(1.0f / width, 1.0f / height);

        const ColorAttachment target = { device.Backbuffer(), LoadOp::Load };
        RasterPassDesc desc;
        desc.color_attachments = { &target, 1 };

        CommandList list = device.CreateCommandList();
        list.AddRasterPass("FrameQuads", desc, [&](RasterPass& pass)
        {
            pass.DrawIndexedIndirect<TestUIShader>(parameters, indices, args, 1, 1);
        });
        Submit(device, list);

        const std::vector<u8> pixels = ReadImage(device, device.Backbuffer());
        const u8* inside = &pixels[(28 * width + 28) * 4];
        const u8* outside = &pixels[(4 * width + 4) * 4];
        assert(inside[2] == 255 && inside[1] == 0 && inside[0] == 0);
        assert(outside[2] == 0);
        device.Present();
    }

    // Each Present makes the frame's arrays stale, and the ring is used again once the GPU is done.
    void TestFrameRing(Device& device)
    {
        const Array<u8> old = MallocBytes(device, 64, MemoryUsage::Frame);
        device.Present();

        const Array<u8> current = MallocBytes(device, 64, MemoryUsage::Frame);
        assert(current.handle.index == old.handle.index && current.handle.generation != old.handle.generation);

        Array<u8> stale = old;
        Free(device, stale);

        std::vector<u64> addresses;
        bool reused = false;
        for (u32 frame = 0; frame < 8 && !reused; ++frame)
        {
            const Array<u8> bytes = MallocBytes(device, GRAPHICS_FRAME_RING_SIZE / 4, MemoryUsage::Frame);
            assert(bytes.handle.index == old.handle.index);
            reused = std::find(addresses.begin(), addresses.end(), bytes.address) != addresses.end();
            addresses.push_back(bytes.address);
            device.Present();
        }
        assert(reused);

        // More than the ring holds gets a buffer of its own, which reads the same way.
        Array<u32> large = Malloc<u32>(device, GRAPHICS_FRAME_RING_SIZE / sizeof(u32) + 16, MemoryUsage::Frame);
        assert(large.IsValid() && large.handle.index != old.handle.index);
        large.host[large.count - 1] = 77;

        Array<u32> last = Malloc<u32>(device, 1, MemoryUsage::DeviceLocal, "FrameLast");
        CommandList list = device.CreateCommandList();
        list.Copy(large, last, 1, large.count - 1);
        Submit(device, list);
        assert(ReadBack(device, last) == std::vector<u32>({ 77 }));

        Free(device, large);
        Free(device, last);
        device.Present();
        device.WaitIdle();
    }

    void TestFrameArrays(Device& device)
    {
        TestFrameCompute(device);
        TestFrameDraw(device);
        TestFrameRing(device);
    }

    void TestUploads(Device& device)
    {
        TestUploadUsedAtOnce(device);
        TestUploadTakenOver(device);
        TestUploadRing(device);
        TestUploadBudget(device);
    }

    void TestBuilders()
    {
        const Mesh box = PrimitiveBuilder().BuildBox();
        assert(box.vertices.size() == 24 && box.faces.size() == 12);
        assert(box.submeshes.size() == 1 && box.submeshes[0].index_count == 36);
    }
}

int main(int argc, char** argv)
{
    assert(argc >= 7);
    Shaders shaders;
    shaders.ui_vertex = LoadBytes(argv[1]);
    shaders.ui_fragment = LoadBytes(argv[2]);
    shaders.scale = LoadBytes(argv[3]);
    shaders.layout = LoadBytes(argv[4]);
    shaders.matrix = LoadBytes(argv[5]);
    shaders.row_major = LoadBytes(argv[6]);
    GiveShaderCode(shaders);

    Module::Register(Module::GetModule("CoreModule"));
    Module::Register(Module::GetModule("PlatformModule"));
    Module::Register(Module::GetModule("RHIModule"));
    Module::Register(Module::GetModule("GraphicsModule"));

    Device device;

    TestArrays(device);
    TestDeferredRelease(device);
    TestCompute(device);
    TestImages(device);
    TestBackbuffer(device);
    TestDraws(device);
    TestLayout(device);
    TestMatrix(device, shaders);
    TestMismatch(device, shaders);
    TestDepth(device);
    TestUploads(device);
    TestMesh(device);
    TestFrameArrays(device);
    TestBuilders();

    std::printf("Uploads went through the %s queue\n", RHI::GetRHI()->GetAdapter().transfer_queue ? "copy" : "graphics");

    // Again through the graphics queue, which the device chooses as it starts.
    assert(CVarBase::SetFromLine("graphics_copy_queue 0"));
    ShutdownGraphics();
    InitializeGraphics();
    TestUploads(device);

    Module::Unregister(Module::GetModule("GraphicsModule"));
    Module::Unregister(Module::GetModule("RHIModule"));
    Module::Unregister(Module::GetModule("PlatformModule"));
    Module::Unregister(Module::GetModule("CoreModule"));

    std::printf("All graphics tests passed\n");
    return 0;
}
