#include "GraphicsUtils.h"

#include <algorithm>
#include <Assertion.h>
#include <cstring>
#include <iterator>
#include <stdexcept>

#include "Macros.h"

MeshBuilder& MeshBuilder::AddTriangle(const Vertex& a, const Vertex& b, const Vertex& c)
{
    const u32 base = static_cast<u32>(mesh.vertices.size());

    mesh.vertices.push_back(a);
    mesh.vertices.push_back(b);
    mesh.vertices.push_back(c);

    mesh.faces.push_back(Face{ { base, base + 1, base + 2 } });

    return *this;
}

MeshBuilder& MeshBuilder::AddQuad(const Vertex& a, const Vertex& b, const Vertex& c, const Vertex& d)
{
    AddTriangle(a, b, c);
    AddTriangle(a, c, d);

    return *this;
}

Mesh MeshBuilder::Build() const
{
    Mesh result = mesh;
    result.aabb = ComputeSurfaceAABB(result);
    result.submeshes = { Submesh{ 0, static_cast<u32>(result.faces.size() * 3), result.aabb, 0 } };
    result.material_slots = { MaterialSlot{ 0, 0 } };

    return result;
}

void MeshBuilder::Clear()
{
    mesh = {};
}

// UV u runs along a to b, and v along a to d.
static void AddFace(MeshBuilder& builder, const Vector3& a, const Vector3& b, const Vector3& c, const Vector3& d, const Vector3& normal, Color32 color)
{
    const Vector3 tangent = (b - a).Normalize();
    const float sign = normal.Cross(tangent).Dot(d - a) < 0.0f ? -1.0f : 1.0f;
    const Vector4 tangent_sign(tangent.x, tangent.y, tangent.z, sign);

    builder.AddQuad(
        { a, normal, color, Vector2(0.0f, 0.0f), Vector2(0.0f, 0.0f), tangent_sign },
        { b, normal, color, Vector2(1.0f, 0.0f), Vector2(1.0f, 0.0f), tangent_sign },
        { c, normal, color, Vector2(1.0f, 1.0f), Vector2(1.0f, 1.0f), tangent_sign },
        { d, normal, color, Vector2(0.0f, 1.0f), Vector2(0.0f, 1.0f), tangent_sign });
}

PrimitiveBuilder::PrimitiveBuilder()
    : extent(1.0f, 1.0f, 1.0f)
{
}

PrimitiveBuilder& PrimitiveBuilder::SetColor(Color32 color)
{
    this->color = color;
    return *this;
}

PrimitiveBuilder& PrimitiveBuilder::SetExtent(Vector3 extent)
{
    this->extent = extent;
    return *this;
}

Mesh PrimitiveBuilder::BuildTriangle() const
{
    const float half_x = extent.x * 0.5f;
    const float half_y = extent.y * 0.5f;

    const Vector3 normal(0.0f, 0.0f, 1.0f);
    const Vector4 tangent(1.0f, 0.0f, 0.0f, 1.0f);

    return MeshBuilder()
        .AddTriangle(
            { Vector3(-half_x, -half_y, 0.0f), normal, color, Vector2(0.0f, 0.0f), Vector2(0.0f, 0.0f), tangent },
            { Vector3( half_x, -half_y, 0.0f), normal, color, Vector2(1.0f, 0.0f), Vector2(1.0f, 0.0f), tangent },
            { Vector3( 0.0f,   half_y, 0.0f), normal, color, Vector2(0.5f, 1.0f), Vector2(0.5f, 1.0f), tangent })
        .Build();
}

Mesh PrimitiveBuilder::BuildQuad() const
{
    const float half_x = extent.x * 0.5f;
    const float half_y = extent.y * 0.5f;

    MeshBuilder builder;
    AddFace(builder,
        Vector3(-half_x, -half_y, 0.0f),
        Vector3( half_x, -half_y, 0.0f),
        Vector3( half_x,  half_y, 0.0f),
        Vector3(-half_x,  half_y, 0.0f),
        Vector3(0.0f, 0.0f, 1.0f),
        color);

    return builder.Build();
}

Mesh PrimitiveBuilder::BuildBox() const
{
    const float half_x = extent.x * 0.5f;
    const float half_y = extent.y * 0.5f;
    const float half_z = extent.z * 0.5f;

    const Vector3 c000(-half_x, -half_y, -half_z);
    const Vector3 c100( half_x, -half_y, -half_z);
    const Vector3 c110( half_x,  half_y, -half_z);
    const Vector3 c010(-half_x,  half_y, -half_z);
    const Vector3 c001(-half_x, -half_y,  half_z);
    const Vector3 c101( half_x, -half_y,  half_z);
    const Vector3 c111( half_x,  half_y,  half_z);
    const Vector3 c011(-half_x,  half_y,  half_z);

    const Vector3 px(1.0f, 0.0f, 0.0f);
    const Vector3 py(0.0f, 1.0f, 0.0f);
    const Vector3 pz(0.0f, 0.0f, 1.0f);

    const Vector3 nx(-1.0f, 0.0f, 0.0f);
    const Vector3 ny(0.0f, -1.0f, 0.0f);
    const Vector3 nz(0.0f, 0.0f, -1.0f);

    MeshBuilder builder;
    AddFace(builder, c001, c101, c111, c011, pz, color);
    AddFace(builder, c000, c010, c110, c100, nz, color);
    AddFace(builder, c100, c110, c111, c101, px, color);
    AddFace(builder, c000, c001, c011, c010, nx, color);
    AddFace(builder, c010, c011, c111, c110, py, color);
    AddFace(builder, c000, c100, c101, c001, ny, color);

    return builder.Build();
}

ShaderBufferReference MakeBufferReference(const BufferSlice& slice)
{
    if (!slice.buffer || slice.index >= RHI::BUFFER_COUNT || (slice.offset & 3) != 0)
    {
        throw std::invalid_argument("Invalid shader buffer slice");
    }

    ShaderBufferReference reference;
    switch (RHI::GetDriver())
    {
        case RHI::GPUDriver::Vulkan:
            reference.address = slice.buffer->GetVirtualAddress() + slice.offset;
            break;
        case RHI::GPUDriver::Direct3D12:
            reference.descriptor = { slice.index, slice.offset };
            break;
        default:
            throw std::logic_error("Shader buffer references require an initialized RHI");
    }
    return reference;
}

ShaderBufferReference PackReference(u32 first, u32 second)
{
    ShaderBufferReference reference;
    reference.descriptor = { first, second };
    return reference;
}

UploadBuffer::~UploadBuffer()
{
    Reset();
}

void UploadBuffer::Initialize(u32 frame_capacity, u32 buffer_index, RHI::GPUMemoryPool* upload_pool)
{
    if (upload_buffer)
    {
        throw std::logic_error("Upload buffer is already initialized");
    }
    if (frame_capacity == 0 || frame_capacity % GRAPHICS_TRANSIENT_BUFFER_ALIGNMENT != 0 ||
        frame_capacity > UINT32_MAX / RHI::CONCURRENT_FRAME_COUNT || buffer_index >= RHI::BUFFER_COUNT)
    {
        throw std::invalid_argument("Invalid upload buffer capacity or slot");
    }
    if (!RHI::GetRHI())
    {
        throw std::logic_error("Upload buffers require an initialized RHI");
    }

    const u64 size = static_cast<u64>(frame_capacity) * RHI::CONCURRENT_FRAME_COUNT;
    const bool staging = RHI::GetDriver() == RHI::GPUDriver::Direct3D12;
    // Draws read their indirect arguments from the frame's slice too.
    auto desc = RHI::GPUBufferDesc::UploadBuffer(size, staging ? RHI::GPUBufferFlag::None : RHI::GPUBufferFlag::Storage | RHI::GPUBufferFlag::Indirect);
    desc.pool = upload_pool;
    std::unique_ptr<RHI::GPUBuffer> upload(RHI::GetRHI()->CreateBuffer(desc));
    std::unique_ptr<RHI::GPUBuffer> device;
    upload->SetDebugName("Frame Upload Buffer");
    if (staging)
    {
        device.reset(RHI::GetRHI()->CreateBuffer(RHI::GPUBufferDesc::DefaultBuffer(size, RHI::GPUBufferFlag::Storage | RHI::GPUBufferFlag::Indirect)));
        device->SetDebugName("Frame Shader Buffer");
    }
    RHI::GetRHI()->SetBuffer(buffer_index, device ? device.get() : upload.get());

    this->frame_capacity = frame_capacity;
    this->buffer_index = buffer_index;
    upload_buffer = std::move(upload);
    device_buffer = std::move(device);
}

void UploadBuffer::Reset()
{
    if (mapped)
    {
        upload_buffer->Unlock();
        mapped = nullptr;
    }
    device_buffer.reset();
    upload_buffer.reset();
    frame_capacity = 0;
    buffer_index = InvalidResourceIndex;
    frame = InvalidResourceIndex;
    offset = 0;
    flushed = true;
    device_initialized = false;
}

void UploadBuffer::BeginFrame(u32 frame)
{
    if (!upload_buffer || !flushed || frame >= RHI::CONCURRENT_FRAME_COUNT)
    {
        throw std::logic_error("BeginFrame requires an initialized, flushed upload buffer and a valid frame slot");
    }
    this->frame = frame;
    offset = 0;
    mapped = static_cast<u8*>(upload_buffer->Lock());
    flushed = false;
}

BufferSlice UploadBuffer::Upload(const void* data, u32 size, u32 alignment)
{
    if (!mapped || flushed)
    {
        throw std::logic_error("Uploads require an active frame before Flush");
    }
    if (!data || size == 0 || alignment == 0 || (alignment & (alignment - 1)) != 0)
    {
        throw std::invalid_argument("Invalid upload data, size or alignment");
    }
    alignment = std::max<u32>(alignment, GRAPHICS_TRANSIENT_BUFFER_ALIGNMENT);
    const u64 start = static_cast<u64>(frame) * frame_capacity;
    const u64 aligned = (start + offset + alignment - 1) & ~(static_cast<u64>(alignment) - 1);
    if (aligned + size > start + frame_capacity)
    {
        throw std::overflow_error("Frame upload buffer capacity exceeded");
    }
    std::memcpy(mapped + aligned, data, size);
    offset = static_cast<u32>(aligned - start + size);
    return GetBufferSlice(static_cast<u32>(aligned));
}

BufferSlice UploadBuffer::GetBufferSlice(u32 offset) const
{
    if (!upload_buffer || offset >= static_cast<u64>(frame_capacity) * RHI::CONCURRENT_FRAME_COUNT)
    {
        throw std::out_of_range("Invalid upload buffer slice");
    }
    return { device_buffer ? device_buffer.get() : upload_buffer.get(), buffer_index, offset };
}

bool UploadBuffer::HasPendingCopies() const
{
    return device_buffer && offset != 0 && !flushed;
}

void UploadBuffer::Flush(RHI::GPUCommandList* command_list)
{
    if (flushed)
    {
        return;
    }
    if (HasPendingCopies() && !command_list)
    {
        throw std::invalid_argument("D3D12 uploads require a command list for Flush");
    }
    upload_buffer->Unlock();
    mapped = nullptr;

    if (HasPendingCopies())
    {
        const u64 start = static_cast<u64>(frame) * frame_capacity;
        command_list->Barrier({ device_buffer.get(), device_initialized ? RHI::GPUAccessType::General : RHI::GPUAccessType::Undefined,
            RHI::GPUAccessType::TransferDst });
        command_list->CopyBufferToBuffer(upload_buffer.get(), device_buffer.get(), offset, start, start);
        command_list->Barrier({ device_buffer.get(), RHI::GPUAccessType::TransferDst, RHI::GPUAccessType::General });
        device_initialized = true;
    }
    flushed = true;
}

void UserBufferBuilder::Append(const void* source, size_t size, size_t alignment)
{
    if (!source || size == 0 || entries.size() >= MaxUserBufferEntries)
    {
        throw std::invalid_argument("Invalid user buffer entry or too many entries");
    }
    alignment = std::max<size_t>(alignment, GRAPHICS_TRANSIENT_BUFFER_ALIGNMENT);

    const size_t offset = (data.size() + alignment - 1) & ~(alignment - 1);
    if (size > UINT32_MAX || offset > UINT32_MAX - size)
    {
        throw std::overflow_error("User buffer exceeds the byte offset range");
    }
    data.resize(offset);

    const u8* bytes = static_cast<const u8*>(source);
    data.insert(data.end(), bytes, bytes + size);
    entries.push_back({ offset, {} });
    this->alignment = std::max<u32>(this->alignment, static_cast<u32>(alignment));
}

UserBufferBuilder& UserBufferBuilder::AddBuffer(const BufferSlice& buffer)
{
    if (!buffer.buffer || buffer.index >= RHI::BUFFER_COUNT || (buffer.offset & 3) != 0 || entries.size() >= MaxUserBufferEntries)
    {
        throw std::invalid_argument("Invalid external user buffer entry or too many entries");
    }
    entries.push_back({ 0, buffer });
    return *this;
}

UserBuffer UserBufferBuilder::Build(UploadBuffer& upload_buffer)
{
    BufferSlice base;
    if (!data.empty())
    {
        base = upload_buffer.Upload(data.data(), static_cast<u32>(data.size()), alignment);
    }

    UserBuffer user_buffer;
    user_buffer.references.reserve(entries.size());

    for (const Entry& entry : entries)
    {
        BufferSlice slice = entry.buffer;
        if (!slice.buffer)
        {
            slice = base;
            slice.offset += static_cast<u32>(entry.offset);
        }
        user_buffer.references.push_back(MakeBufferReference(slice));
    }

    return user_buffer;
}

void UserBufferBuilder::Clear()
{
    data.clear();
    entries.clear();
    alignment = GRAPHICS_TRANSIENT_BUFFER_ALIGNMENT;
}

u32 UserBufferBuilder::GetEntryCount() const
{
    return static_cast<u32>(entries.size());
}

void DeferredReleaseQueue::Add(u64 frame, Release release)
{
    // The releases are run from the front, so a frame earlier than the last would wait behind it.
    ensure(releases.empty() || frame >= releases.back().frame, "A deferred release in frame %llu after one in frame %llu",
        static_cast<unsigned long long>(frame), static_cast<unsigned long long>(releases.back().frame));

    releases.push_back({ frame, std::move(release) });
}

void DeferredReleaseQueue::RunUntil(u64 frame)
{
    // Each is taken out before it runs, so one that adds another leaves the queue whole.
    while (!releases.empty() && releases.front().frame <= frame)
    {
        Release release = std::move(releases.front().release);
        releases.pop_front();
        release();
    }
}

void DeferredReleaseQueue::RunAll()
{
    while (!releases.empty())
    {
        Release release = std::move(releases.front().release);
        releases.pop_front();
        release();
    }
}

u64 BufferUploadQueue::Queue(RHI::GPUBuffer* buffer, u64 offset, std::span<const u8> bytes)
{
    const u64 id = next_id++;

    Upload upload;
    upload.id = id;
    upload.buffer = buffer;
    upload.offset = offset;
    upload.bytes.assign(bytes.begin(), bytes.end());

    queued_bytes += upload.bytes.size();
    queues[buffer].push_back(std::move(upload));
    owners.emplace(id, buffer);
    return id;
}

bool BufferUploadQueue::Cancel(u64 id)
{
    const auto owner = owners.find(id);

    if (owner == owners.end())
    {
        return false;
    }

    // The copies of a buffer are in the order of their ids.
    std::deque<Upload>& queue = queues[owner->second];
    const auto upload = std::lower_bound(queue.begin(), queue.end(), id, [](const Upload& entry, u64 value)
    {
        return entry.id < value;
    });

    queued_bytes -= upload->bytes.size();
    queue.erase(upload);

    if (queue.empty())
    {
        queues.erase(owner->second);
    }

    owners.erase(owner);
    return true;
}

u64 BufferUploadQueue::Take(RHI::GPUBuffer* buffer, u64 budget, std::vector<Upload>& taken)
{
    const auto entry = queues.find(buffer);

    if (entry == queues.end())
    {
        return 0;
    }

    std::deque<Upload>& queue = entry->second;
    u64 size = 0;

    while (!queue.empty() && size + queue.front().bytes.size() <= budget)
    {
        size += queue.front().bytes.size();
        owners.erase(queue.front().id);
        taken.push_back(std::move(queue.front()));
        queue.pop_front();
    }

    queued_bytes -= size;

    if (queue.empty())
    {
        queues.erase(entry);
    }

    return size;
}

void BufferUploadQueue::CancelAll(RHI::GPUBuffer* buffer)
{
    const auto entry = queues.find(buffer);

    if (entry == queues.end())
    {
        return;
    }

    for (const Upload& upload : entry->second)
    {
        queued_bytes -= upload.bytes.size();
        owners.erase(upload.id);
    }

    queues.erase(entry);
}

void BufferUploadQueue::Move(RHI::GPUBuffer* from, RHI::GPUBuffer* to)
{
    const auto entry = queues.find(from);

    if (from == to || entry == queues.end())
    {
        return;
    }

    std::deque<Upload> moved = std::move(entry->second);
    queues.erase(entry);

    for (Upload& upload : moved)
    {
        upload.buffer = to;
        owners[upload.id] = to;
    }

    std::deque<Upload>& queue = queues[to];
    std::deque<Upload> merged;

    std::merge(std::make_move_iterator(queue.begin()), std::make_move_iterator(queue.end()),
        std::make_move_iterator(moved.begin()), std::make_move_iterator(moved.end()),
        std::back_inserter(merged), [](const Upload& a, const Upload& b)
    {
        return a.id < b.id;
    });

    queue = std::move(merged);
}

void BufferUploadQueue::Clear()
{
    queues.clear();
    owners.clear();
    queued_bytes = 0;
}

AABB ComputeSurfaceAABB(const Mesh& surface)
{
    AABB result = {};

    if (surface.vertices.empty())
    {
        return result;
    }

    result.min = surface.vertices[0].position;
    result.max = surface.vertices[0].position;

    for (uint32_t index = 0; index < surface.vertices.size(); ++index)
    {
        const Vertex& vertex = surface.vertices[index];

        result.min.x = Math::Min(result.min.x, vertex.position.x);
        result.min.y = Math::Min(result.min.y, vertex.position.y);
        result.min.z = Math::Min(result.min.z, vertex.position.z);

        result.max.x = Math::Max(result.max.x, vertex.position.x);
        result.max.y = Math::Max(result.max.y, vertex.position.y);
        result.max.z = Math::Max(result.max.z, vertex.position.z);
    }

    return result;
}

float ComputeSurfaceArea(const Mesh& surface)
{
    return 0.0f;
}

float ComputeSurfaceVolume(const Mesh& surface)
{
    return 0.0f;
}

bool ContainsAABB(const AABB& self, const AABB& other)
{
    return self.min.x <= other.min.x && self.min.y <= other.min.y &&
        self.min.z <= other.min.z && self.max.x >= other.max.x &&
        self.max.y >= other.max.y && self.max.z >= other.max.z;
}

bool IntersectsAABB(const AABB& self, const AABB& other)
{
    return self.min.x <= other.max.x && self.max.x >= other.min.x &&
        self.min.y <= other.max.y && self.max.y >= other.min.y &&
        self.min.z <= other.max.z && self.max.z >= other.min.z;
}

static Plane MakeFrustumPlane(float a, float b, float c, float d)
{
    Plane plane;

    Vector3 normal = Vector3(a, b, c);
    const float length = normal.Length();

    if (length > 1e-8f)
    {
        const float inverse_length = 1.0f / length;
        normal *= inverse_length;
        d *= inverse_length;
    }

    plane.normal = normal;
    plane.distance = d;

    return plane;
}

Frustum ComputeFrustum(const Matrix4x4& view_matrix, const Matrix4x4& projection_matrix)
{
    // Column-major matrix multiplication, matches usage in ConstructRayFromMouse
    const Matrix4x4 combined = projection_matrix * view_matrix;

    // Row i of the combined matrix, expressed as plane coefficients (a, b, c, d)
    // combined.Data[Column][Row] stores the element at (Row, Column)
    const float row0[4] = { combined.Data[0][0], combined.Data[1][0], combined.Data[2][0], combined.Data[3][0] };
    const float row1[4] = { combined.Data[0][1], combined.Data[1][1], combined.Data[2][1], combined.Data[3][1] };
    const float row2[4] = { combined.Data[0][2], combined.Data[1][2], combined.Data[2][2], combined.Data[3][2] };
    const float row3[4] = { combined.Data[0][3], combined.Data[1][3], combined.Data[2][3], combined.Data[3][3] };

    Frustum frustum;

    // Left, right, top, bottom, near, far - normals point towards frustum interior
    frustum.planes[0] = MakeFrustumPlane(row3[0] + row0[0], row3[1] + row0[1], row3[2] + row0[2], row3[3] + row0[3]);
    frustum.planes[1] = MakeFrustumPlane(row3[0] - row0[0], row3[1] - row0[1], row3[2] - row0[2], row3[3] - row0[3]);
    frustum.planes[2] = MakeFrustumPlane(row3[0] - row1[0], row3[1] - row1[1], row3[2] - row1[2], row3[3] - row1[3]);
    frustum.planes[3] = MakeFrustumPlane(row3[0] + row1[0], row3[1] + row1[1], row3[2] + row1[2], row3[3] + row1[3]);
    frustum.planes[4] = MakeFrustumPlane(row3[0] + row2[0], row3[1] + row2[1], row3[2] + row2[2], row3[3] + row2[3]);
    frustum.planes[5] = MakeFrustumPlane(row3[0] - row2[0], row3[1] - row2[1], row3[2] - row2[2], row3[3] - row2[3]);

    return frustum;
}

void ShrinkFrustum(Frustum& frustum, float inset)
{
    for (uint32_t index = 0; index < 4; ++index)
    {
        frustum.planes[index].distance -= inset;
    }
}

bool IntersectsFrustumAABB(const Frustum& frustum, const AABB& aabb)
{
    for (uint32_t index = 0; index < 6; ++index)
    {
        const Plane& plane = frustum.planes[index];

        // Positive vertex (p-vertex): the AABB corner furthest along the plane normal
        Vector3 p_vertex;
        p_vertex.x = plane.normal.x >= 0.0f ? aabb.max.x : aabb.min.x;
        p_vertex.y = plane.normal.y >= 0.0f ? aabb.max.y : aabb.min.y;
        p_vertex.z = plane.normal.z >= 0.0f ? aabb.max.z : aabb.min.z;

        if (Math::DotProduct(plane.normal, p_vertex) + plane.distance < 0.0f)
        {
            // AABB is entirely on the outside half-space of this plane
            return false;
        }
    }

    return true;
}

AABB TransformAABB(const Matrix4x4& matrix, const AABB& aabb)
{
    // Arvo's method: transform the center and extents using absolute matrix values
    // to produce a tight axis-aligned bounding box after transformation.
    const float* m = &matrix.Data[0][0];

    // Center of the original AABB
    const float cx = (aabb.min.x + aabb.max.x) * 0.5f;
    const float cy = (aabb.min.y + aabb.max.y) * 0.5f;
    const float cz = (aabb.min.z + aabb.max.z) * 0.5f;

    // Half-extents of the original AABB
    const float ex = (aabb.max.x - aabb.min.x) * 0.5f;
    const float ey = (aabb.max.y - aabb.min.y) * 0.5f;
    const float ez = (aabb.max.z - aabb.min.z) * 0.5f;

    // Transform center (column-major: Data[Column][Row])
    const float new_cx = m[0] * cx + m[4] * cy + m[8] * cz + m[12];
    const float new_cy = m[1] * cx + m[5] * cy + m[9] * cz + m[13];
    const float new_cz = m[2] * cx + m[6] * cy + m[10] * cz + m[14];

    // Transform extents using absolute values of the rotation/scale part
    const float new_ex = Math::Abs(m[0]) * ex + Math::Abs(m[4]) * ey + Math::Abs(m[8]) * ez;
    const float new_ey = Math::Abs(m[1]) * ex + Math::Abs(m[5]) * ey + Math::Abs(m[9]) * ez;
    const float new_ez = Math::Abs(m[2]) * ex + Math::Abs(m[6]) * ey + Math::Abs(m[10]) * ez;

    AABB result;
    result.min = Vector3(new_cx - new_ex, new_cy - new_ey, new_cz - new_ez);
    result.max = Vector3(new_cx + new_ex, new_cy + new_ey, new_cz + new_ez);

    return result;
}


void IntersectRayAABB(const Ray& ray, const AABB& aabb, RayHit& result)
{
    constexpr float epsilon = 1e-6f;

    float tmin = -FLT_MAX;
    float tmax = FLT_MAX;

    Vector3 normal;

    for (uint32_t axis = 0; axis < 3; ++axis)
    {
        const float origin = ray.origin[axis];
        const float direction = ray.direction[axis];
        const float bounds_min = aabb.min[axis];
        const float bounds_max = aabb.max[axis];

        if (Math::Abs(direction) < epsilon)
        {
            if (origin < bounds_min || origin > bounds_max)
            {
                return;
            }

            continue;
        }

        const float inverse = 1.0f / direction;

        float t0 = (bounds_min - origin) * inverse;
        float t1 = (bounds_max - origin) * inverse;
        if (t0 > t1)
        {
            std::swap(t0, t1);
        }

        tmin = Math::Max(tmin, t0);
        tmax = Math::Min(tmax, t1);

        if (tmin > tmax)
        {
            return;
        }
    }

    result.hit = true;
    result.distance = tmin;
    result.position = ray.origin + ray.direction * tmin;
}

void IntersectRayTriangle(const Ray& ray, const Vector3& v0, const Vector3& v1, const Vector3& v2, RayHit& result)
{
    constexpr float epsilon = 1e-6f;

    Vector3 edge_1 = v1 - v0;
    Vector3 edge_2 = v2 - v0;

    const Vector3 normal = Math::CrossProduct(edge_1, edge_2);
    if (Math::DotProduct(normal, ray.direction) > 0)
    {
        return;
    }

    const Vector3 h = Math::CrossProduct(ray.direction, edge_2);
    float a = Math::DotProduct(edge_1, h);
    if (Math::Abs(a) < epsilon)
    {
        return;
    }

    float f = 1.0f / a;
    Vector3 s = ray.origin - v0;
    float u = f * Math::DotProduct(s, h);
    if (u < -epsilon || u - 1.0f > epsilon)
    {
        return;
    }

    Vector3 q = Math::CrossProduct(s, edge_1);
    float v = f * Math::DotProduct(ray.direction, q);
    if (v < -epsilon || u + v - 1.0f > epsilon)
    {
        return;
    }

    result.hit = true;
    result.distance = f * Math::DotProduct(edge_2, q);
    result.position = ray.origin + ray.direction * result.distance;
    result.normal = normal.Normalize();
}

void IntersectRaySurface(const Ray& ray, const Mesh& surface, RayHit& result)
{
    for (uint32_t index = 0; index < surface.faces.size(); ++index)
    {
        const Face& face = surface.faces[index];

        const Vector3& v0 = surface.vertices[face.index_data[0]].position;
        const Vector3& v1 = surface.vertices[face.index_data[1]].position;
        const Vector3& v2 = surface.vertices[face.index_data[2]].position;

        RayHit temp_result;
        IntersectRayTriangle(ray, v0, v1, v2, temp_result);

        if (temp_result.hit && temp_result.distance < result.distance)
        {
            result = temp_result;
            result.face = &face;
        }
    }
}

Ray ConstructRayFromMouse(const Vector2& mouse_position, const Vector2& screen_extent, const Matrix4x4& view_matrix, const Matrix4x4& projection_matrix)
{
    float ndc_x = (2.0f * mouse_position.x / screen_extent.x) - 1.0f;
    float ndc_y = 1.0f - (2.0f * mouse_position.y / screen_extent.y);

    // Column-major matrix multiplication
    Matrix4x4 view_proj_inv = (projection_matrix * view_matrix).Inverse();

    Vector4 near_ndc(ndc_x, ndc_y, 1.0f, 1.0f);
    Vector4 far_ndc(ndc_x, ndc_y, 0.1f, 1.0f);

    Vector4 near_world = view_proj_inv * near_ndc;
    Vector4 far_world = view_proj_inv * far_ndc;

    near_world /= near_world.w;
    far_world /= far_world.w;

    Ray ray;
    ray.origin = Vector3(near_world.x, near_world.y, near_world.z);
    ray.direction = (Vector3(far_world.x, far_world.y, far_world.z) - ray.origin).Normalize();

    return ray;
}
