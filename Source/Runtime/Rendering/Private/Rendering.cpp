#include "Rendering.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <optional>
#include <string>

#include <Asset.h>
#include <Graphics.h>
#include <GraphicsUtils.h>
#include <Log.h>
#include <Math/MathUtils.h>
#include <Module.h>

#include "RenderingGlobals.h"
#include "RenderingUtils.h"

namespace Rendering
{
    MulticastDelegate<void(const PassContext&)> OnAfterGBuffer;
    MulticastDelegate<void(const PassContext&)> OnAfterLighting;
    MulticastDelegate<void(const PassContext&)> OnBeforeTonemap;
    MulticastDelegate<void(const PassContext&)> OnAfterTonemap;

    namespace
    {
        constexpr u64 InitialInstanceCapacity = 1024;
        constexpr u64 InitialDrawRecordCapacity = 4096;
        constexpr u64 InitialMaterialCapacity = 256;

        u32 AcquireMaterial(u64 asset);
        void ReleaseMaterial(u64 asset);

        bool IsCooked(u64 asset)
        {
            return asset != 0 && AssetManager::Get().Exists(asset);
        }

        void UploadMaterial(const MaterialEntry& entry, const GPUMaterial& material)
        {
            g_rendering_scene.material_pool.Upload(entry.block, std::span<const GPUMaterial>(&material, 1));
        }

        // Draws with DefaultMaterial until the asset and its bitmaps are resident.
        u32 AcquireMaterial(u64 asset)
        {
            const auto [found, inserted] = g_rendering_scene.materials.try_emplace(asset);
            MaterialEntry& entry = found->second;

            if (inserted)
            {
                entry.block = g_rendering_scene.material_pool.Allocate(1);

                GPUMaterial placeholder;
                ResolveMaterial(DefaultMaterial, FindTexture, placeholder);
                UploadMaterial(entry, placeholder);

                if (IsCooked(asset))
                {
                    AssetManager::Get().Pin(asset);
                    AssetManager::Get().LoadInBackground(asset);
                }

                g_rendering_scene.unresolved_materials.push_back(asset);
            }

            ++entry.references;

            return static_cast<u32>(entry.block.offset);
        }

        // DefaultMaterial stays.
        void ReleaseMaterial(u64 asset)
        {
            const auto found = g_rendering_scene.materials.find(asset);

            if (found == g_rendering_scene.materials.end() || --found->second.references > 0 || asset == 0)
            {
                return;
            }

            if (IsCooked(asset))
            {
                AssetManager::Get().Unpin(asset);
            }

            DeferRelease([block = found->second.block]
            {
                if (g_rendering_scene.initialized)
                {
                    g_rendering_scene.material_pool.Free(block);
                }
            });

            std::erase(g_rendering_scene.unresolved_materials, asset);
            g_rendering_scene.materials.erase(found);
        }

        // The asset of a material, DefaultMaterial when it has none or failed to load, or nullptr
        // while it loads.
        const Material* FindMaterial(u64 asset, AssetRef<Material>& ref)
        {
            if (asset == 0 || !AssetManager::Get().Exists(asset))
            {
                return &DefaultMaterial;
            }

            switch (AssetManager::Get().GetState(asset))
            {
                case AssetState::Loaded:
                    ref = AssetManager::Get().Get(AssetHandle<Material>{ asset });
                    return ref.IsValid() ? &*ref : &DefaultMaterial;

                case AssetState::Failed:
                    return &DefaultMaterial;

                default:
                    return nullptr;
            }
        }

        void ResolveMaterials()
        {
            std::erase_if(g_rendering_scene.unresolved_materials, [](u64 asset)
            {
                AssetRef<Material> ref;
                const Material* material = FindMaterial(asset, ref);

                if (material == nullptr)
                {
                    return false;
                }

                MaterialEntry& entry = g_rendering_scene.materials.at(asset);

                GPUMaterial resolved;
                entry.resolved = ResolveMaterial(*material, FindTexture, resolved);
                UploadMaterial(entry, resolved);

                return entry.resolved;
            });
        }

        // Pools grow into memory nothing wrote, which culling must read as empty records.
        template<typename T>
        BufferHandle ImportPool(RenderGraph& graph, std::string_view name, BufferPool<T>& pool, u64& zeroed)
        {
            const BufferHandle handle = graph.ImportBuffer(name, pool.GetBuffer(), RHI::GPUAccessType::General, RHI::GPUAccessType::General);
            const u64 capacity = pool.GetCapacity();

            if (capacity > zeroed)
            {
                const u64 offset = zeroed * sizeof(T);
                const u64 size = (capacity - zeroed) * sizeof(T);
                const BufferUse use = { handle, RHI::GPUAccessType::TransferDst, ResourceUsage::Write };

                PassDesc desc;
                desc.info = { "ZeroScenePool", true };
                desc.buffers = std::span<const BufferUse>(&use, 1);

                graph.AddCopyPass(desc, [handle, offset, size](CopyPassContext& context)
                {
                    context.GetCommandList()->FillBuffer(context.GetBuffer(handle), size, offset, 0);
                });

                zeroed = capacity;
            }

            static std::vector<u64> copied;
            copied.clear();

            AddBufferUploadPass(handle, BufferUploadFrameCapacity, copied);

            return handle;
        }

        BufferSlice UploadLights(u32& count)
        {
            static std::vector<GPULight> lights;
            lights.clear();

            g_rendering_scene.lights.ForEach([](u32, const LightRecord& record)
            {
                if (lights.size() < MaxShadedLights)
                {
                    lights.push_back(MakeGPULight(record.params));
                }
            });

            count = static_cast<u32>(lights.size());

            if (lights.empty())
            {
                return {};
            }

            return GetFrameUploadBuffer().Upload(lights.data(), static_cast<u32>(lights.size() * sizeof(GPULight)));
        }
    }

    static void MarkInstanceDirty(u32 id, InstanceRecord& record)
    {
        if (!record.dirty)
        {
            record.dirty = true;
            g_rendering_scene.dirty_instances.push_back(id);
        }
    }

    static void PinModel(u64 model)
    {
        if (IsCooked(model))
        {
            AssetManager::Get().Pin(model);
            AssetManager::Get().LoadInBackground(model);
        }
    }

    static void UnpinModel(u64 model)
    {
        if (IsCooked(model))
        {
            AssetManager::Get().Unpin(model);
        }
    }

    static void InitializeScene()
    {
        const RHI::GPUBufferDesc desc = RHI::GPUBufferDesc::DefaultBuffer(0, RHI::GPUBufferFlag::Storage);

        g_rendering_scene.instance_pool.Initialize(InitialInstanceCapacity, desc, "Rendering Instances");
        g_rendering_scene.draw_record_pool.Initialize(InitialDrawRecordCapacity, desc, "Rendering Draw Records");
        g_rendering_scene.material_pool.Initialize(InitialMaterialCapacity, desc, "Rendering Materials");

        // DefaultMaterial is GPU material 0.
        const u32 default_material = AcquireMaterial(0);
        ensure(default_material == 0);

        g_rendering_scene.initialized = true;
    }

    static void ShutdownScene()
    {
        if (!g_rendering_scene.initialized)
        {
            return;
        }

        RHI::GetRHI()->WaitIdle();

        g_rendering_scene.instances.ForEach([](u32, InstanceRecord& record)
        {
            UnpinModel(record.model);
        });

        for (const auto& [asset, entry] : g_rendering_scene.materials)
        {
            if (IsCooked(asset))
            {
                AssetManager::Get().Unpin(asset);
            }
        }

        g_rendering_scene.initialized = false;
        g_rendering_scene.instance_pool.Reset();
        g_rendering_scene.draw_record_pool.Reset();
        g_rendering_scene.material_pool.Reset();
        g_rendering_scene.instances.Clear();
        g_rendering_scene.lights.Clear();
        g_rendering_scene.views.Clear();
        g_rendering_scene.materials.clear();
        g_rendering_scene.unresolved_materials.clear();
        g_rendering_scene.dirty_instances.clear();
        g_rendering_scene.pending_instances.clear();
        g_rendering_scene.zeroed_instances = 0;
        g_rendering_scene.zeroed_draw_records = 0;
        g_rendering_scene.zeroed_materials = 0;
        g_rendering_scene.uploaded_frame = ~0ull;
        g_rendering_scene.buffers = {};
        g_rendering_scene.environment = {};
    }

    // Draw records of an instance whose model is resident, or a place on the pending list.
    static void BuildInstanceDraws(u32 id, InstanceRecord& record)
    {
        const Model* model = FindModel(record.model);

        if (model == nullptr)
        {
            if (!record.pending)
            {
                record.pending = true;
                g_rendering_scene.pending_instances.push_back(id);
            }

            return;
        }

        record.pending = false;

        std::vector<u32> slot_materials;
        slot_materials.reserve(model->materials.size());

        for (u32 slot = 0; slot < model->materials.size(); ++slot)
        {
            const u64 asset = slot < record.material_overrides.size() && record.material_overrides[slot] != 0
                ? record.material_overrides[slot]
                : model->materials[slot];

            record.materials.push_back(asset);
            slot_materials.push_back(AcquireMaterial(asset));
        }

        std::vector<GPUDrawRecord> records;
        BuildDrawRecords(*model, static_cast<u32>(record.gpu_instance.offset), slot_materials, records);

        if (records.empty())
        {
            return;
        }

        record.draw_records = g_rendering_scene.draw_record_pool.Allocate(records.size());
        records.resize(record.draw_records.size);
        g_rendering_scene.draw_record_pool.Upload(record.draw_records, records);
    }

    // The records are zeroed before their block is freed, so culling never draws them again.
    static void ReleaseInstanceDraws(InstanceRecord& record)
    {
        if (record.draw_records.IsValid())
        {
            const std::vector<GPUDrawRecord> empty(record.draw_records.size);
            g_rendering_scene.draw_record_pool.Upload(record.draw_records, empty);

            DeferRelease([block = record.draw_records]
            {
                if (g_rendering_scene.initialized)
                {
                    g_rendering_scene.draw_record_pool.Free(block);
                }
            });

            record.draw_records = {};
        }

        for (const u64 asset : record.materials)
        {
            ReleaseMaterial(asset);
        }

        record.materials.clear();
    }

    // Brings the GPU scene up to date and imports it into the graph, once a frame.
    static const SceneBuffers& UpdateScene(RenderGraph& graph)
    {
        const u64 frame = RHI::GetFrameCounter();

        if (g_rendering_scene.uploaded_frame == frame)
        {
            return g_rendering_scene.buffers;
        }

        g_rendering_scene.uploaded_frame = frame;

        std::erase_if(g_rendering_scene.pending_instances, [](u32 id)
        {
            InstanceRecord* record = g_rendering_scene.instances.Find(id);

            if (record == nullptr || !record->pending)
            {
                return true;
            }

            if (FindModel(record->model) == nullptr)
            {
                return false;
            }

            BuildInstanceDraws(id, *record);
            return true;
        });

        ResolveMaterials();

        for (const u32 id : g_rendering_scene.dirty_instances)
        {
            if (InstanceRecord* record = g_rendering_scene.instances.Find(id))
            {
                record->dirty = false;

                const GPUInstance instance = MakeGPUInstance(record->transform, record->params);
                g_rendering_scene.instance_pool.Upload(record->gpu_instance, std::span<const GPUInstance>(&instance, 1));
            }
        }

        g_rendering_scene.dirty_instances.clear();

        SceneBuffers& buffers = g_rendering_scene.buffers;
        buffers.instances = ImportPool(graph, "RenderingInstances", g_rendering_scene.instance_pool, g_rendering_scene.zeroed_instances);
        buffers.draw_records = ImportPool(graph, "RenderingDrawRecords", g_rendering_scene.draw_record_pool, g_rendering_scene.zeroed_draw_records);
        buffers.materials = ImportPool(graph, "RenderingMaterials", g_rendering_scene.material_pool, g_rendering_scene.zeroed_materials);
        buffers.draw_record_count = static_cast<u32>(g_rendering_scene.draw_record_pool.GetHighWaterMark());
        buffers.lights = UploadLights(buffers.light_count);

        return buffers;
    }

    static bool AreShadersLoaded()
    {
        return std::ranges::all_of(ShaderKeys, [](u64 key) { return AssetManager::Get().GetState(key) == AssetState::Loaded; });
    }

    InstanceHandle CreateInstance(u64 model, const Matrix4x4& transform, const InstanceParams& params)
    {
        Scene& scene = g_rendering_scene;

        if (!scene.initialized)
        {
            return {};
        }

        InstanceRecord record;
        record.model = model;
        record.transform = transform;
        record.params = params;
        record.gpu_instance = scene.instance_pool.Allocate(1);

        const BlockAllocator::Block block = record.gpu_instance;
        const u32 id = scene.instances.Add(std::move(record));

        if (id == 0)
        {
            scene.instance_pool.Free(block);
            return {};
        }

        InstanceRecord& stored = *scene.instances.Find(id);

        PinModel(model);
        MarkInstanceDirty(id, stored);
        BuildInstanceDraws(id, stored);

        return { id };
    }

    void DestroyInstance(InstanceHandle instance)
    {
        Scene& scene = g_rendering_scene;
        InstanceRecord* record = scene.instances.Find(instance.id);

        if (record == nullptr)
        {
            return;
        }

        ReleaseInstanceDraws(*record);
        UnpinModel(record->model);

        DeferRelease([block = record->gpu_instance]
        {
            if (g_rendering_scene.initialized)
            {
                g_rendering_scene.instance_pool.Free(block);
            }
        });

        scene.instances.Remove(instance.id);
    }

    bool IsValid(InstanceHandle instance)
    {
        return g_rendering_scene.instances.Find(instance.id) != nullptr;
    }

    void SetTransform(InstanceHandle instance, const Matrix4x4& transform)
    {
        if (InstanceRecord* record = g_rendering_scene.instances.Find(instance.id); record != nullptr && std::memcmp(record->transform.Data, transform.Data, sizeof(transform.Data)) != 0)
        {
            record->transform = transform;
            MarkInstanceDirty(instance.id, *record);
        }
    }

    void SetModel(InstanceHandle instance, u64 model)
    {
        InstanceRecord* record = g_rendering_scene.instances.Find(instance.id);

        if (record == nullptr || record->model == model)
        {
            return;
        }

        ReleaseInstanceDraws(*record);
        UnpinModel(record->model);

        record->model = model;

        PinModel(model);
        BuildInstanceDraws(instance.id, *record);
    }

    void SetMaterial(InstanceHandle instance, u32 slot, u64 material)
    {
        InstanceRecord* record = g_rendering_scene.instances.Find(instance.id);

        if (record == nullptr)
        {
            return;
        }

        if (record->material_overrides.size() <= slot)
        {
            record->material_overrides.resize(slot + 1, 0);
        }

        if (record->material_overrides[slot] == material)
        {
            return;
        }

        record->material_overrides[slot] = material;

        if (!record->pending)
        {
            ReleaseInstanceDraws(*record);
            BuildInstanceDraws(instance.id, *record);
        }
    }

    void SetVisible(InstanceHandle instance, bool visible)
    {
        if (InstanceRecord* record = g_rendering_scene.instances.Find(instance.id); record != nullptr && record->params.visible != visible)
        {
            record->params.visible = visible;
            MarkInstanceDirty(instance.id, *record);
        }
    }

    void SetCastShadows(InstanceHandle instance, bool cast_shadows)
    {
        if (InstanceRecord* record = g_rendering_scene.instances.Find(instance.id); record != nullptr && record->params.cast_shadows != cast_shadows)
        {
            record->params.cast_shadows = cast_shadows;
            MarkInstanceDirty(instance.id, *record);
        }
    }

    void SetLayers(InstanceHandle instance, u32 layers)
    {
        if (InstanceRecord* record = g_rendering_scene.instances.Find(instance.id); record != nullptr && record->params.layers != layers)
        {
            record->params.layers = layers;
            MarkInstanceDirty(instance.id, *record);
        }
    }

    LightHandle CreateLight(const LightParams& params)
    {
        return { g_rendering_scene.lights.Add({ params }) };
    }

    void DestroyLight(LightHandle light)
    {
        g_rendering_scene.lights.Remove(light.id);
    }

    bool IsValid(LightHandle light)
    {
        return g_rendering_scene.lights.Find(light.id) != nullptr;
    }

    LightParams GetLight(LightHandle light)
    {
        const LightRecord* record = g_rendering_scene.lights.Find(light.id);
        return record != nullptr ? record->params : LightParams();
    }

    void SetLight(LightHandle light, const LightParams& params)
    {
        if (LightRecord* record = g_rendering_scene.lights.Find(light.id))
        {
            record->params = params;
        }
    }

    void SetLightTransform(LightHandle light, const Vector3& position, const Vector3& direction)
    {
        if (LightRecord* record = g_rendering_scene.lights.Find(light.id))
        {
            record->params.position = position;
            record->params.direction = direction;
        }
    }

    ViewHandle CreateView(const ViewParams& params)
    {
        return { g_rendering_scene.views.Add({ params }) };
    }

    void DestroyView(ViewHandle view)
    {
        g_rendering_scene.views.Remove(view.id);
    }

    bool IsValid(ViewHandle view)
    {
        return g_rendering_scene.views.Find(view.id) != nullptr;
    }

    ViewParams GetView(ViewHandle view)
    {
        const ViewRecord* record = g_rendering_scene.views.Find(view.id);
        return record != nullptr ? record->params : ViewParams();
    }

    void SetView(ViewHandle view, const ViewParams& params)
    {
        if (ViewRecord* record = g_rendering_scene.views.Find(view.id))
        {
            if (record->params.target != params.target || record->params.extent.x != params.extent.x || record->params.extent.y != params.extent.y)
            {
                record->texture = nullptr;
            }

            record->params = params;
        }
    }

    void SetCamera(ViewHandle view, const Matrix4x4& camera)
    {
        if (ViewRecord* record = g_rendering_scene.views.Find(view.id))
        {
            record->params.camera = camera;
        }
    }

    ViewMatrices GetViewMatrices(ViewHandle view)
    {
        const ViewRecord* record = g_rendering_scene.views.Find(view.id);

        if (record == nullptr)
        {
            return {};
        }

        const Vector2i extent = record->params.target == ViewTarget::BackBuffer ? GetViewport().extent : record->params.extent;

        return ComputeViewMatrices(record->params, extent);
    }

    const Texture2D* GetViewTexture(ViewHandle view)
    {
        const ViewRecord* record = g_rendering_scene.views.Find(view.id);
        return record != nullptr ? record->texture : nullptr;
    }

    void SetEnvironment(const EnvironmentParams& params)
    {
        g_rendering_scene.environment = params;
    }

    namespace
    {
        constexpr RHI::GPUFormat GBufferAFormat = RHI::GPUFormat::RGBA8_SRGB;
        constexpr RHI::GPUFormat GBufferBFormat = RHI::GPUFormat::RG16_FLOAT;
        constexpr RHI::GPUFormat GBufferCFormat = RHI::GPUFormat::RGBA8_UNORM;
        constexpr RHI::GPUFormat SceneColorFormat = RHI::GPUFormat::RGBA16_FLOAT;
        constexpr RHI::GPUFormat SceneDepthFormat = RHI::GPUFormat::D32_FLOAT;

        // A view's target, whether the back buffer or a texture of its own.
        constexpr RHI::GPUFormat ViewTargetFormat = BackBufferFormat;

        constexpr u32 CullingGroupSize = 64;
        constexpr u32 TileSize = 8;

        // Draw buffers grow in powers of two from here, so they are rarely made again.
        constexpr u32 MinDrawCapacity = 256;

        struct ViewState
        {
            ViewHandle handle;
            ViewParams params;
            ViewMatrices matrices;

            u32 width = 0;
            u32 height = 0;

            // Back-buffer views share their transient resources. A texture view has its own.
            std::string suffix;

            TextureHandle target;
            SceneBuffers scene;

            // The GPUView of the frame.
            ShaderBufferReference data;

            BufferHandle draw_args;
            BufferHandle draw_count;
        };
    }

    static ShaderBufferReference Address(const RHI::GPUBuffer* buffer)
    {
        ShaderBufferReference reference;
        reference.address = buffer->GetVirtualAddress();
        return reference;
    }

    // Two values that ride in one slot of the push constants.
    static ShaderBufferReference Pack(u32 first, u32 second)
    {
        ShaderBufferReference reference;
        reference.descriptor = { first, second };
        return reference;
    }

    static std::string GetName(std::string_view name, const ViewState& view)
    {
        return std::string(name) + view.suffix;
    }

    static void StoreColumns(const Matrix4x4& matrix, Vector4f columns[4])
    {
        for (u32 column = 0; column < 4; ++column)
        {
            columns[column] = Vector4f(
                static_cast<float>(matrix.Data[column][0]),
                static_cast<float>(matrix.Data[column][1]),
                static_cast<float>(matrix.Data[column][2]),
                static_cast<float>(matrix.Data[column][3]));
        }
    }

    static Vector4f ToRadiance(const Vector3& color, float intensity)
    {
        return Vector4f(static_cast<float>(color.x) * intensity, static_cast<float>(color.y) * intensity, static_cast<float>(color.z) * intensity, 0.0f);
    }

    static std::optional<ViewState> PrepareView(RenderGraph& graph, ViewHandle handle, TextureHandle target)
    {
        Scene& scene = g_rendering_scene;
        ViewRecord* record = scene.views.Find(handle.id);

        if (record == nullptr || !target.IsValid())
        {
            return std::nullopt;
        }

        const Vector2i extent = record->params.target == ViewTarget::BackBuffer ? GetViewport().extent : record->params.extent;

        if (extent.x <= 0 || extent.y <= 0)
        {
            return std::nullopt;
        }

        ViewState view;
        view.handle = handle;
        view.params = record->params;
        view.matrices = ComputeViewMatrices(record->params, extent);
        view.width = static_cast<u32>(extent.x);
        view.height = static_cast<u32>(extent.y);
        view.suffix = record->params.target == ViewTarget::Texture ? "#" + std::to_string(GetHandleSlot(handle.id)) : "";
        view.target = target;
        view.scene = UpdateScene(graph);

        record->matrices = view.matrices;

        const EnvironmentParams& environment = scene.environment;
        const FrustumPlanes planes = ComputeFrustumPlanes(view.matrices.view_projection);

        GPUView data;
        StoreColumns(view.matrices.view_projection, data.view_projection);
        StoreColumns(view.matrices.inverse_view_projection, data.inverse_view_projection);
        std::copy(planes.begin(), planes.end(), data.frustum_planes);
        data.camera = Vector4f(
            static_cast<float>(view.matrices.position.x),
            static_cast<float>(view.matrices.position.y),
            static_cast<float>(view.matrices.position.z),
            ComputeExposure(view.params.exposure));
        data.sky_zenith = ToRadiance(environment.sky_zenith, environment.intensity);
        data.sky_horizon = ToRadiance(environment.sky_horizon, environment.intensity);
        data.ground = ToRadiance(environment.ground, environment.intensity);
        data.width = view.width;
        data.height = view.height;
        data.layers = view.params.layers;
        data.light_count = view.scene.light_count;

        view.data = MakeBufferReference(GetFrameUploadBuffer().Upload(&data, sizeof(data)));

        if (view.scene.draw_record_count > 0)
        {
            const u32 capacity = std::bit_ceil((std::max)(view.scene.draw_record_count, MinDrawCapacity));

            view.draw_args = graph.CreateBuffer(GetName("DrawArgs", view), RHI::GPUBufferDesc::DefaultBuffer(capacity * sizeof(GPUDrawArgs), RHI::GPUBufferFlag::Indirect | RHI::GPUBufferFlag::Storage));
            view.draw_count = graph.CreateBuffer(GetName("DrawCount", view), RHI::GPUBufferDesc::DefaultBuffer(sizeof(u32), RHI::GPUBufferFlag::Indirect | RHI::GPUBufferFlag::Storage));

            if (!view.draw_args.IsValid() || !view.draw_count.IsValid())
            {
                return std::nullopt;
            }
        }

        return view;
    }

    static SceneTextures CreateSceneTextures(RenderGraph& graph, const ViewState& view)
    {
        const auto create = [&](std::string_view name, RHI::GPUFormat format, RHI::GPUTextureFlags flags)
        {
            return graph.CreateTexture(
                GetName(name, view),
                RHI::GPUTextureDesc::Texture2D(format, view.width, view.height, flags | RHI::GPUTextureFlag::SRV | RHI::GPUTextureFlag::TransferSrc),
                RHI::GPUSamplerDesc::PointClamp());
        };

        SceneTextures textures;
        textures.depth = create("SceneDepth", SceneDepthFormat, RHI::GPUTextureFlag::DepthTarget);
        textures.gbuffer_a = create("GBufferA", GBufferAFormat, RHI::GPUTextureFlag::RenderTarget);
        textures.gbuffer_b = create("GBufferB", GBufferBFormat, RHI::GPUTextureFlag::RenderTarget);
        textures.gbuffer_c = create("GBufferC", GBufferCFormat, RHI::GPUTextureFlag::RenderTarget);
        textures.scene_color = create("SceneColor", SceneColorFormat, RHI::GPUTextureFlag::RenderTarget | RHI::GPUTextureFlag::UAV);
        textures.target = view.target;

        return textures;
    }

    static bool IsValid(const SceneTextures& textures)
    {
        return textures.depth.IsValid() && textures.gbuffer_a.IsValid() && textures.gbuffer_b.IsValid() &&
            textures.gbuffer_c.IsValid() && textures.scene_color.IsValid() && textures.target.IsValid();
    }

    // Zeroes the draw count, then appends the indirect draw of every visible record.
    static void AddCullingPass(RenderGraph& graph, const ViewState& view)
    {
        const u32 record_count = view.scene.draw_record_count;
        const RHI::GPUComputePipeline* pipeline = GetComputePipeline(CullingShaderKey).pipeline.get();

        if (record_count == 0 || pipeline == nullptr)
        {
            return;
        }

        const BufferUse reset_uses[] = { { view.draw_count, RHI::GPUAccessType::TransferDst, ResourceUsage::Write } };

        PassDesc reset;
        reset.info = { "CullingReset" };
        reset.buffers = reset_uses;

        graph.AddCopyPass(reset, [count = view.draw_count](CopyPassContext& context)
        {
            context.GetCommandList()->FillBuffer(context.GetBuffer(count), sizeof(u32), 0, 0);
        });

        const BufferUse uses[] =
        {
            { view.scene.instances, RHI::GPUAccessType::ComputeShaderRead, ResourceUsage::Read },
            { view.scene.draw_records, RHI::GPUAccessType::ComputeShaderRead, ResourceUsage::Read },
            { view.draw_args, RHI::GPUAccessType::ComputeShaderWrite, ResourceUsage::Write },
            { view.draw_count, RHI::GPUAccessType::ComputeShaderReadWrite, ResourceUsage::ReadWrite }
        };

        PassDesc desc;
        desc.info = { "Culling" };
        desc.buffers = uses;

        graph.AddComputePass(desc, [view, pipeline, record_count](ComputePassContext& context)
        {
            UserBuffer push;
            push.references =
            {
                view.data,
                Address(context.GetBuffer(view.scene.instances)),
                Address(context.GetBuffer(view.scene.draw_records)),
                Address(context.GetBuffer(view.draw_args)),
                Address(context.GetBuffer(view.draw_count)),
                Pack(record_count, 0)
            };

            context.Dispatch({ pipeline, (record_count + CullingGroupSize - 1) / CullingGroupSize, 1, 1 }, push);
        });
    }

    static void AddGBufferPass(RenderGraph& graph, const ViewState& view, const SceneTextures& textures)
    {
        GraphicsPipelineKey key;
        key.vertex_shader = GBufferVertexShaderKey;
        key.fragment_shader = GBufferFragmentShaderKey;
        key.color_formats[0] = GBufferAFormat;
        key.color_formats[1] = GBufferBFormat;
        key.color_formats[2] = GBufferCFormat;
        key.color_formats[3] = SceneColorFormat;
        key.color_format_count = 4;
        key.depth_format = SceneDepthFormat;

        const RHI::GPUGraphicsPipeline* pipeline = GetPipeline(key).pipeline.get();
        const u32 record_count = view.scene.draw_record_count;
        const bool draws = pipeline != nullptr && record_count > 0 && view.draw_args.IsValid();

        RenderPassDesc desc;
        desc.info = { "GBuffer" };
        desc.width = view.width;
        desc.height = view.height;
        desc.color_attachment_count = 4;

        const TextureHandle targets[] = { textures.gbuffer_a, textures.gbuffer_b, textures.gbuffer_c, textures.scene_color };

        for (u32 index = 0; index < 4; ++index)
        {
            desc.color_attachments[index] = { targets[index], RHI::GPULoadOp::Clear, RHI::GPUStoreOp::Store, RHI::GPUClearValue::Color(0.0f, 0.0f, 0.0f, 0.0f) };
        }

        desc.depth_attachment = { textures.depth, RHI::GPULoadOp::Clear, RHI::GPUStoreOp::Store, RHI::GPUClearValue::Depth(0.0f) };

        const BufferUse uses[] =
        {
            { view.scene.instances, RHI::GPUAccessType::VertexShaderRead, ResourceUsage::Read },
            { view.scene.draw_records, RHI::GPUAccessType::VertexShaderRead, ResourceUsage::Read },
            { view.scene.materials, RHI::GPUAccessType::FragmentShaderRead, ResourceUsage::Read },
            { view.draw_args, RHI::GPUAccessType::IndirectArgument, ResourceUsage::Read },
            { view.draw_count, RHI::GPUAccessType::IndirectArgument, ResourceUsage::Read }
        };

        desc.buffers = std::span<const BufferUse>(uses, draws ? 5 : 3);

        graph.AddRenderPass(desc, [view, pipeline, record_count, draws](RenderPassContext& context)
        {
            if (!draws)
            {
                return;
            }

            UserBuffer push;
            push.references =
            {
                view.data,
                ShaderBufferReference{ GetVertexPoolAddress() },
                Address(context.GetBuffer(view.scene.instances)),
                Address(context.GetBuffer(view.scene.draw_records)),
                Address(context.GetBuffer(view.scene.materials))
            };

            DrawCommand command;
            command.pipeline = pipeline;
            command.indirect_buffer = context.GetBuffer(view.draw_args);
            command.count_buffer = context.GetBuffer(view.draw_count);
            command.max_draw_count = record_count;

            context.GetDrawList().Add(command, push);
        });
    }

    // Direct light from every light, and ambient light from the environment, added to SceneColor.
    static void AddLightingPass(RenderGraph& graph, const ViewState& view, const SceneTextures& textures)
    {
        const RHI::GPUComputePipeline* pipeline = GetComputePipeline(LightingShaderKey).pipeline.get();

        if (pipeline == nullptr)
        {
            return;
        }

        const TextureUse uses[] =
        {
            { textures.gbuffer_a, RHI::GPUTextureLayout::ShaderReadOnly, ResourceUsage::Read },
            { textures.gbuffer_b, RHI::GPUTextureLayout::ShaderReadOnly, ResourceUsage::Read },
            { textures.gbuffer_c, RHI::GPUTextureLayout::ShaderReadOnly, ResourceUsage::Read },
            { textures.depth, RHI::GPUTextureLayout::ShaderReadOnly, ResourceUsage::Read },
            { textures.scene_color, RHI::GPUTextureLayout::General, ResourceUsage::ReadWrite }
        };

        PassDesc desc;
        desc.info = { "Lighting" };
        desc.textures = uses;

        const ShaderBufferReference lights = view.scene.light_count > 0 ? MakeBufferReference(view.scene.lights) : view.data;

        graph.AddComputePass(desc, [view, textures, pipeline, lights](ComputePassContext& context)
        {
            UserBuffer push;
            push.references =
            {
                view.data,
                lights,
                Pack(context.GetTexture(textures.gbuffer_a).texture_index, context.GetTexture(textures.gbuffer_b).texture_index),
                Pack(context.GetTexture(textures.gbuffer_c).texture_index, context.GetTexture(textures.depth).texture_index),
                Pack(context.GetTexture(textures.scene_color).rw_texture_indices[0], 0)
            };

            context.Dispatch({ pipeline, (view.width + TileSize - 1) / TileSize, (view.height + TileSize - 1) / TileSize, 1 }, push);
        });
    }

    // The environment where nothing was drawn.
    static void AddSkyPass(RenderGraph& graph, const ViewState& view, const SceneTextures& textures)
    {
        const RHI::GPUComputePipeline* pipeline = GetComputePipeline(SkyShaderKey).pipeline.get();

        if (pipeline == nullptr)
        {
            return;
        }

        const TextureUse uses[] =
        {
            { textures.depth, RHI::GPUTextureLayout::ShaderReadOnly, ResourceUsage::Read },
            { textures.scene_color, RHI::GPUTextureLayout::General, ResourceUsage::ReadWrite }
        };

        PassDesc desc;
        desc.info = { "Sky" };
        desc.textures = uses;

        graph.AddComputePass(desc, [view, textures, pipeline](ComputePassContext& context)
        {
            UserBuffer push;
            push.references =
            {
                view.data,
                Pack(context.GetTexture(textures.depth).texture_index, context.GetTexture(textures.scene_color).rw_texture_indices[0])
            };

            context.Dispatch({ pipeline, (view.width + TileSize - 1) / TileSize, (view.height + TileSize - 1) / TileSize, 1 }, push);
        });
    }

    // Exposure, then AgX, into the view's target, whose sRGB format encodes the result.
    static void AddTonemapPass(RenderGraph& graph, const ViewState& view, const SceneTextures& textures)
    {
        GraphicsPipelineKey key;
        key.vertex_shader = FullscreenVertexShaderKey;
        key.fragment_shader = TonemapFragmentShaderKey;
        key.cull = RHI::GPUCullMode::None;
        key.depth_test = false;
        key.depth_write = false;
        key.color_formats[0] = ViewTargetFormat;

        const RHI::GPUGraphicsPipeline* pipeline = GetPipeline(key).pipeline.get();

        const TextureUse uses[] = { { textures.scene_color, RHI::GPUTextureLayout::ShaderReadOnly, ResourceUsage::Read } };

        // A texture view's target is the graph's own, which nothing in the frame may read.
        RenderPassDesc desc;
        desc.info = { "Tonemap", true };
        desc.width = view.width;
        desc.height = view.height;
        desc.color_attachments[0] = { textures.target, RHI::GPULoadOp::DontCare, RHI::GPUStoreOp::Store };
        desc.color_attachment_count = 1;
        desc.textures = uses;

        const bool texture_view = view.params.target == ViewTarget::Texture;

        graph.AddRenderPass(desc, [view, textures, pipeline, texture_view](RenderPassContext& context)
        {
            if (texture_view)
            {
                if (ViewRecord* record = g_rendering_scene.views.Find(view.handle.id))
                {
                    record->texture = &context.GetTexture(textures.target);
                }
            }

            if (pipeline == nullptr)
            {
                return;
            }

            UserBuffer push;
            push.references = { view.data, Pack(context.GetTexture(textures.scene_color).texture_index, 0) };

            DrawCommand command;
            command.pipeline = pipeline;
            command.vertex_count = 3;

            context.GetDrawList().Add(command, push);
        });
    }

    static PassContext MakePassContext(RenderGraph& graph, const ViewState& view, const SceneTextures& textures)
    {
        PassContext context;
        context.graph = &graph;
        context.view = view.handle;
        context.matrices = &view.matrices;
        context.textures = &textures;
        return context;
    }

    static TextureHandle ImportViewTexture(RenderGraph& graph, ViewHandle handle, const ViewParams& params)
    {
        if (params.extent.x <= 0 || params.extent.y <= 0)
        {
            return {};
        }

        return graph.CreateTexture(
            "ViewTexture#" + std::to_string(GetHandleSlot(handle.id)),
            RHI::GPUTextureDesc::Texture2D(
                ViewTargetFormat,
                static_cast<u32>(params.extent.x),
                static_cast<u32>(params.extent.y),
                RHI::GPUTextureFlag::RenderTarget | RHI::GPUTextureFlag::SRV | RHI::GPUTextureFlag::TransferSrc),
            RHI::GPUSamplerDesc::LinearClamp());
    }

    SceneTextures RecordView(RenderGraph& graph, ViewHandle handle, TextureHandle target)
    {
        if (!g_rendering_scene.initialized || !AreShadersLoaded())
        {
            return {};
        }

        const std::optional<ViewState> prepared = PrepareView(graph, handle, target);

        if (!prepared)
        {
            return {};
        }

        const ViewState& view = *prepared;
        const SceneTextures textures = CreateSceneTextures(graph, view);

        if (!IsValid(textures))
        {
            return {};
        }

        const PassContext context = MakePassContext(graph, view, textures);

        AddCullingPass(graph, view);
        AddGBufferPass(graph, view, textures);
        OnAfterGBuffer.Broadcast(context);

        AddLightingPass(graph, view, textures);
        AddSkyPass(graph, view, textures);
        OnAfterLighting.Broadcast(context);

        OnBeforeTonemap.Broadcast(context);
        AddTonemapPass(graph, view, textures);
        OnAfterTonemap.Broadcast(context);

        return textures;
    }

    // The OnRecordFrame listener: every texture view, then every back-buffer view.
    static void RecordFrame(RenderGraph& graph)
    {
        Scene& scene = g_rendering_scene;

        if (!scene.initialized)
        {
            return;
        }

        UpdateScene(graph);

        std::vector<std::pair<ViewHandle, ViewParams>> views;
        scene.views.ForEach([&views](u32 id, const ViewRecord& record) { views.emplace_back(ViewHandle{ id }, record.params); });

        for (const auto& [handle, params] : views)
        {
            if (params.target == ViewTarget::Texture)
            {
                RecordView(graph, handle, ImportViewTexture(graph, handle, params));
            }
        }

        for (const auto& [handle, params] : views)
        {
            if (params.target == ViewTarget::BackBuffer)
            {
                RecordView(graph, handle, graph.GetBackBuffer());
            }
        }
    }
}

class RenderingModule final : public IModule
{
public:
    using IModule::IModule;

    void Init() override
    {
        Rendering::InitializeScene();

        for (const u64 key : Rendering::ShaderKeys)
        {
            if (!AssetManager::Get().Exists(key))
            {
                Log::Error("[Rendering] The shader %016llx is not cooked, so nothing is rendered. Cook the Rocket mount.\n", static_cast<unsigned long long>(key));
                continue;
            }

            AssetManager::Get().Pin(key);
            AssetManager::Get().LoadInBackground(key);
        }

        record_frame = OnRecordFrame.Add(Rendering::RecordFrame);
    }

    void Shutdown() override
    {
        OnRecordFrame.Remove(record_frame);

        for (const u64 key : Rendering::ShaderKeys)
        {
            if (AssetManager::Get().Exists(key))
            {
                AssetManager::Get().Unpin(key);
            }
        }

        Rendering::ShutdownScene();
    }

private:
    DelegateHandle record_frame;
};

DECLARE_MODULE(RenderingModule);

namespace
{
    Matrix4x4 MakeTransform(const float* position, const float* rotation, const float* scale)
    {
        return Math::TRS(
            Vector3(position[0], position[1], position[2]),
            Quaternion(rotation[0], rotation[1], rotation[2], rotation[3]),
            Vector3(scale[0], scale[1], scale[2]));
    }
}

extern "C"
{
RENDERING_API uint32_t Rendering_CreateInstance(uint64_t model, const float* position, const float* rotation, const float* scale)
{
    return Rendering::CreateInstance(model, MakeTransform(position, rotation, scale)).id;
}

RENDERING_API void Rendering_DestroyInstance(uint32_t instance)
{
    Rendering::DestroyInstance({ instance });
}

RENDERING_API void Rendering_SetTransform(uint32_t instance, const float* position, const float* rotation, const float* scale)
{
    Rendering::SetTransform({ instance }, MakeTransform(position, rotation, scale));
}

RENDERING_API void Rendering_SetMaterial(uint32_t instance, uint32_t slot, uint64_t material)
{
    Rendering::SetMaterial({ instance }, slot, material);
}

RENDERING_API void Rendering_SetVisible(uint32_t instance, bool visible)
{
    Rendering::SetVisible({ instance }, visible);
}

RENDERING_API uint32_t Rendering_CreateLight(const Rendering::LightParams* params)
{
    return Rendering::CreateLight(*params).id;
}

RENDERING_API void Rendering_DestroyLight(uint32_t light)
{
    Rendering::DestroyLight({ light });
}

RENDERING_API void Rendering_SetLight(uint32_t light, const Rendering::LightParams* params)
{
    Rendering::SetLight({ light }, *params);
}

RENDERING_API void Rendering_GetDefaultLightParams(Rendering::LightParams* params)
{
    *params = Rendering::LightParams();
}

RENDERING_API void Rendering_SetEnvironment(const Rendering::EnvironmentParams* params)
{
    Rendering::SetEnvironment(*params);
}

RENDERING_API void Rendering_SetDebugView(uint32_t view, uint32_t debug_view)
{
    Rendering::ViewParams params = Rendering::GetView({ view });

    if (Rendering::IsValid(Rendering::ViewHandle{ view }) && debug_view < static_cast<uint32_t>(Rendering::DebugView::Count))
    {
        params.debug_view = static_cast<Rendering::DebugView>(debug_view);
        Rendering::SetView({ view }, params);
    }
}
}
