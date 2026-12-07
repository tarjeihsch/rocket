#include "GraphicsTypes.h"

#include <cstring>
#include <utility>

#include <Log.h>

#include "Graphics.h"
#include "GraphicsGlobals.h"
#include "GraphicsUtils.h"

Archive& operator<<(Archive& archive, Bitmap& bitmap)
{
    archive << bitmap.width << bitmap.height << bitmap.format << bitmap.mip_count << bitmap.flags << bitmap.texels.offset << bitmap.texels.size;
    return archive;
}

Task<bool> Bitmap::OnLoaded(u64 id, Bitmap& bitmap, const BulkReader& bulk)
{
    // The texels are read from the file straight into the ring, or, for a bitmap the CPU reads
    // too, into the bitmap and copied from there.
    TextureUpload texture_upload = co_await BeginTextureUpload(bitmap);

    if (HasBitmapFlags(bitmap.flags, BitmapFlags::CpuReadable))
    {
        bitmap.cpu_texels.resize(bitmap.texels.size);
        co_await bulk.Read(bitmap.texels, bitmap.cpu_texels.data());
        std::memcpy(texture_upload.texels, bitmap.cpu_texels.data(), bitmap.cpu_texels.size());
    }
    else
    {
        co_await bulk.Read(bitmap.texels, texture_upload.texels);
    }

    const bool loaded = co_await EndTextureUpload(id, bitmap, std::move(texture_upload));

    if (loaded)
    {
        Log::Printf("[Asset] Loaded %s on the GPU\n", bulk.path.c_str());
    }

    co_return loaded;
}

void Bitmap::OnUnloaded(u64 id)
{
    Graphics::DestroyTexture(id);
}

u64 Bitmap::GetMemorySize(const Bitmap& bitmap)
{
    return sizeof(Bitmap) + bitmap.texels.size + bitmap.cpu_texels.size();
}

Archive& operator<<(Archive& archive, Shader& shader)
{
    archive << shader.stage << shader.format << shader.bytecode;
    return archive;
}

Task<bool> Shader::OnLoaded(u64 id, Shader& shader, const BulkReader& bulk)
{
    if (shader.format != ShaderFormat::SPIRV)
    {
        Log::Error("[Graphics] %s is not SPIR-V\n", bulk.path.c_str());
        co_return false;
    }

    if (!AddShader(id, shader))
    {
        Log::Error("[Graphics] Failed to create the shader of %s\n", bulk.path.c_str());
        co_return false;
    }

    co_return true;
}

void Shader::OnUnloaded(u64 id)
{
    RemoveShader(id);
}

u64 Shader::GetMemorySize(const Shader& shader)
{
    return sizeof(Shader) + shader.bytecode.size();
}

// The layout AssetCompiler::WriteMesh writes.
Archive& operator<<(Archive& archive, Mesh& mesh)
{
    archive << mesh.aabb.min << mesh.aabb.max << mesh.vertex_count << mesh.index_count << mesh.geometry.offset << mesh.geometry.size << mesh.submeshes << mesh.material_slots;
    return archive;
}

Task<bool> Mesh::OnLoaded(u64 id, Mesh& mesh, const BulkReader& bulk)
{
    Mesh resident = AllocateMesh(mesh, mesh.vertex_count, mesh.index_count);
    mesh.allocation = resident.allocation;

    StreamingUploader::Upload* upload = co_await AllocateUpload(mesh.geometry.size);
    co_await bulk.Read(mesh.geometry, GetUploadData(*upload));

    co_await UploadMesh(id, std::move(resident), upload);

    Log::Printf("[Asset] Loaded %s on the GPU\n", bulk.path.c_str());

    co_return true;
}

void Mesh::OnUnloaded(u64 id)
{
    Graphics::DestroyMesh(id);
}

u64 Mesh::GetMemorySize(const Mesh& mesh)
{
    return sizeof(Mesh) + mesh.geometry.size;
}
