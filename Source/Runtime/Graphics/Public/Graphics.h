#pragma once

#include <optional>
#include <span>
#include <string_view>
#include <type_traits>

#include "GraphicsShader.h"
#include "GraphicsTypes.h"

namespace Graphics
{
    struct Recording;

    class RasterPass
    {
    public:
        template <typename T>
        void Read(const Array<T>& array)
        {
            Use(array.handle, ResourceAccess::GraphicsRead);
        }

        void Read(const Image& image);

        void SetViewport(float x, float y, float width, float height, float min_depth = 0.0f, float max_depth = 1.0f);
        void SetScissor(i32 x, i32 y, u32 width, u32 height);

        template <typename S>
        void Draw(const typename S::Parameters& parameters, u32 vertex_count, u32 instance_count = 1, u32 first_vertex = 0,
                  u32 first_instance = 0)
        {
            BindShader<S>(parameters);
            DrawRaw(vertex_count, instance_count, first_vertex, first_instance);
        }

        template <typename S>
        void DrawIndexed(const typename S::Parameters& parameters, const Array<u32>& indices, u32 index_count, u32 instance_count = 1,
                         u32 first_index = 0, i32 vertex_offset = 0, u32 first_instance = 0)
        {
            BindShader<S>(parameters);
            DrawIndexedRaw(indices, index_count, instance_count, first_index, vertex_offset, first_instance);
        }

        template <typename S>
        void DrawIndirect(const typename S::Parameters& parameters, const Array<DrawIndirectCommand>& args, u32 draw_count, u64 first = 0)
        {
            BindShader<S>(parameters);
            DrawIndirectRaw(args, draw_count, first);
        }

        template <typename S>
        void DrawIndexedIndirect(const typename S::Parameters& parameters, const Array<u32>& indices,
                                 const Array<DrawIndexedIndirectCommand>& args, u32 draw_count, u64 first = 0)
        {
            BindShader<S>(parameters);
            DrawIndexedIndirectRaw(indices, args, draw_count, first);
        }

        template <typename S>
        void BindShader(const typename S::Parameters& parameters)
        {
            u8 data[PushConstantSize];
            const u32 size = PackParameters(parameters, data, [this](Handle handle, bool)
            {
                Use(handle, ResourceAccess::GraphicsRead);
            });
            SetShaderRaw(GetShaderIndex<S>(), data, size);
        }

        void SetShaderRaw(u32 shader, const void* parameters, u32 size);
        void DrawRaw(u32 vertex_count, u32 instance_count, u32 first_vertex, u32 first_instance);
        void DrawIndexedRaw(const Array<u32>& indices, u32 index_count, u32 instance_count, u32 first_index, i32 vertex_offset, u32 first_instance);
        void DrawIndirectRaw(const Array<DrawIndirectCommand>& args, u32 draw_count, u64 first);
        void DrawIndexedIndirectRaw(const Array<u32>& indices, const Array<DrawIndexedIndirectCommand>& args, u32 draw_count, u64 first);
        void Use(Handle handle, ResourceAccess access);

        Recording* recording = nullptr;
    };

    // Each dispatch takes its shader and the shader's parameters, as a raster pass's draws do.
    // The dispatches of one pass are not ordered against each other.
    class ComputePass
    {
    public:
        template <typename T>
        void Read(const Array<T>& array)
        {
            Use(array.handle, ResourceAccess::ComputeRead);
        }

        template <typename T>
        void ReadWrite(Array<T>& array)
        {
            Use(array.handle, ResourceAccess::ComputeReadWrite);
        }

        void Read(const Image& image);
        void ReadWrite(Image& image);

        template <typename S>
        void Dispatch(const typename S::Parameters& parameters, u32 groups_x, u32 groups_y = 1, u32 groups_z = 1)
        {
            BindShader<S>(parameters);
            DispatchRaw(groups_x, groups_y, groups_z);
        }

        template <typename S>
        void DispatchIndirect(const typename S::Parameters& parameters, const Array<DispatchIndirectCommand>& args, u64 first = 0)
        {
            BindShader<S>(parameters);
            DispatchIndirectRaw(args, first);
        }

        template <typename S>
        void BindShader(const typename S::Parameters& parameters)
        {
            u8 data[PushConstantSize];
            const u32 size = PackParameters(parameters, data, [this](Handle handle, bool write)
            {
                Use(handle, write ? ResourceAccess::ComputeReadWrite : ResourceAccess::ComputeRead);
            });
            SetShaderRaw(GetShaderIndex<S>(), data, size);
        }

        void SetShaderRaw(u32 shader, const void* parameters, u32 size);
        void DispatchRaw(u32 groups_x, u32 groups_y, u32 groups_z);
        void DispatchIndirectRaw(const Array<DispatchIndirectCommand>& args, u64 first);
        void Use(Handle handle, ResourceAccess access);

        Recording* recording = nullptr;
    };

    class CommandList
    {
    public:
        template <typename T>
        void Copy(const Array<T>& src, Array<T>& dst, u64 count = 0, u64 src_first = 0, u64 dst_first = 0)
        {
            const u64 copied = count != 0 ? count : src.count - src_first;
            CopyArray(src.handle, src.address + src_first * sizeof(T), dst.handle, dst.address + dst_first * sizeof(T), copied * sizeof(T));
        }

        template <typename T>
        void Copy(const Array<T>& src, Image& dst, u32 mip = 0, u32 layer = 0, u64 src_first = 0)
        {
            CopyArrayToImage(src.handle, src.address + src_first * sizeof(T), dst, mip, layer);
        }

        template <typename T>
        void Copy(const Image& src, Array<T>& dst, u32 mip = 0, u32 layer = 0, u64 dst_first = 0)
        {
            CopyImageToArray(src, mip, layer, dst.handle, dst.address + dst_first * sizeof(T));
        }

        void Copy(const Image& src, Image& dst);

        template <typename T>
        void Fill(Array<T>& dst, u32 value)
        {
            FillArray(dst.handle, dst.address, dst.GetByteSize(), value);
        }

        // A compute pass of one dispatch.
        template <typename S>
        void Dispatch(std::string_view name, const typename S::Parameters& parameters, u32 groups_x, u32 groups_y = 1, u32 groups_z = 1)
        {
            ComputePass pass = BeginComputePass(name);
            pass.Dispatch<S>(parameters, groups_x, groups_y, groups_z);
            EndPass();
        }

        template <typename Fn>
        void AddComputePass(std::string_view name, Fn&& record)
        {
            ComputePass pass = BeginComputePass(name);
            record(pass);
            EndPass();
        }

        template <typename Fn>
        void AddRasterPass(std::string_view name, const RasterPassDesc& desc, Fn&& record)
        {
            RasterPass pass = BeginRasterPass(name, desc);
            record(pass);
            EndPass();
        }

        // Arrays are given by the GPU address of their first byte, as frame arrays share a buffer.
        void CopyArray(Handle src, u64 src_address, Handle dst, u64 dst_address, u64 size);
        void CopyArrayToImage(Handle src, u64 src_address, const Image& dst, u32 mip, u32 layer);
        void CopyImageToArray(const Image& src, u32 mip, u32 layer, Handle dst, u64 dst_address);
        void FillArray(Handle dst, u64 address, u64 size, u32 value);

        ComputePass BeginComputePass(std::string_view name);
        RasterPass BeginRasterPass(std::string_view name, const RasterPassDesc& desc);
        void EndPass();

        Recording* recording = nullptr;
    };

    class Device
    {
    public:
        CommandList CreateCommandList();

        void Submit(std::span<CommandList> command_lists);
        void Present();
        void WaitIdle();
        void GarbageCollect();

        Image Backbuffer();
    };

    Array<u8> MallocBytes(Device& device, u64 size, MemoryUsage usage = MemoryUsage::DeviceLocal, const char* name = nullptr);
    Image Malloc(Device& device, const ImageDesc& desc);

    void Free(Device& device, Handle handle);
    void Free(Device& device, Image& image);

    template <typename T>
    Array<T> Malloc(Device& device, u64 count, MemoryUsage usage = MemoryUsage::DeviceLocal, const char* name = nullptr)
    {
        const Array<u8> bytes = MallocBytes(device, count * sizeof(T), usage, name);
        return { bytes.handle, bytes.address, bytes.IsValid() ? count : 0, reinterpret_cast<T*>(bytes.host) };
    }

    template <typename T>
    void Free(Device& device, Array<T>& array)
    {
        Free(device, array.handle);
        array = {};
    }

    // Copies into an image or array that nothing has used yet, through the copy queue, and
    // returns once the data is staged. Lists that use it afterwards wait for the copy. An image
    // takes the whole of each mip it is given, all within one frame.
    void Upload(Device& device, Image& image, std::span<const u8> texels, u32 mip = 0, u32 layer = 0);
    void UploadBytes(Device& device, Handle array, std::span<const u8> bytes, u64 offset);

    template <typename T>
    void Upload(Device& device, Array<T>& array, std::type_identity_t<std::span<const T>> values, u64 first = 0)
    {
        UploadBytes(device, array.handle, { reinterpret_cast<const u8*>(values.data()), values.size_bytes() }, first * sizeof(T));
    }

    // The sprite of the name in the sprite sheet of the asset ID, or none while the sheet is not
    // loaded or has no such sprite.
    std::optional<Sprite> FindSprite(u64 sheet, std::string_view name);
}
