#include "ECS.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <span>
#include <string_view>

#include <Asset.h>
#include <Module.h>
#include <VM.h>

#include "ECSGlobals.h"

// Marks a function of the C bridge as exported from the executable, so that the FFI of
// a script finds it by name in ffi.C.
#ifndef ECS_API
#if defined(_WIN32)
#define ECS_API __declspec(dllexport)
#else
#define ECS_API __attribute__((visibility("default")))
#endif
#endif

// 'WRLD' read as a little-endian u32: the header of the ECS in a level image.
static constexpr u32 ImageMagic = 0x444C5257u;
static constexpr u32 ImageVersion = 2;

// The answer of the bridge to a component that is not there.
static constexpr uint32_t InvalidIndex = 0xFFFFFFFFu;

// Declares the functions of the ecs bridge to the FFI of the scripts.
static constexpr std::string_view EcsBridgeSource = R"lua(
local ffi = require("ffi")
ffi.cdef[[
uint32_t ECS_AddActor();
void ECS_RemoveActor(uint32_t actor);
bool ECS_IsValidActor(uint32_t actor);
uint32_t ECS_GetActorCount();
uint32_t ECS_FindComponent(const char* name);
uint32_t ECS_GetComponentSize(uint32_t component);
bool ECS_GetField(uint32_t component, uint32_t index, const char** name, const char** type, uint32_t* offset);
void* ECS_AddComponent(uint32_t actor, uint32_t component);
void* ECS_GetComponent(uint32_t actor, uint32_t component);
bool ECS_HasComponent(uint32_t actor, uint32_t component);
bool ECS_RemoveComponent(uint32_t actor, uint32_t component);
uint32_t ECS_GetComponentCount(uint32_t component);
uint32_t ECS_GetComponentActors(uint32_t component, uint32_t* actors, uint32_t capacity);
]]
)lua";

// The ecs module: the actors and the components of the game, over the functions of the
// bridge. A component is named by its ComponentName, and its layout is declared to the FFI
// from what the engine says of the C++ type the first time a script asks for it.
static constexpr std::string_view EcsSource = R"lua(
local ffi = require("ffi")
local C = ffi.C

local Invalid = 0xFFFFFFFF

local ecs = {}
local handles = {}

-- Declares the layout of a component, and checks it against the C++ type by the size and
-- by the offset of each member.
local function declare(id, name)
    local field_name = ffi.new("const char*[1]")
    local field_type = ffi.new("const char*[1]")
    local field_offset = ffi.new("uint32_t[1]")

    local members = {}
    local offsets = {}
    local index = 0

    while C.ECS_GetField(id, index, field_name, field_type, field_offset) do
        local member = ffi.string(field_name[0])

        members[#members + 1] = ffi.string(field_type[0]) .. " " .. member .. ";"
        offsets[member] = field_offset[0]
        index = index + 1
    end

    ffi.cdef("typedef struct { " .. table.concat(members, " ") .. " } " .. name .. ";")

    assert(ffi.sizeof(name) == C.ECS_GetComponentSize(id), name .. " is not laid out as the C++ type")

    for member, offset in pairs(offsets) do
        assert(ffi.offsetof(name, member) == offset, name .. "." .. member .. " is not laid out as the C++ type")
    end
end

-- The handle of a component, by its name.
function ecs.Component(name)
    -- A nil would reach the bridge as a null string.
    if type(name) ~= "string" then
        error("a component is named by a string, not " .. type(name), 2)
    end

    local handle = handles[name]

    if handle == nil then
        local id = C.ECS_FindComponent(name)

        if id == Invalid then
            error("no component is named '" .. name .. "'", 2)
        end

        declare(id, name)

        handle = { id = id, name = name, ctype = ffi.typeof(name .. "*") }
        handles[name] = handle
    end

    return handle
end

-- A component given by its name or its handle, as a handle.
local function resolve(component)
    if type(component) == "string" then
        return ecs.Component(component)
    end

    return component
end

-- The component at an address, or nil. The pointer of nothing is not nil in Lua, but it
-- equals it.
local function pointer(component, address)
    if address == nil then
        return nil
    end

    return ffi.cast(component.ctype, address)
end

function ecs.AddActor()
    local actor = C.ECS_AddActor()

    if actor == Invalid then
        return nil
    end

    return actor
end

function ecs.RemoveActor(actor)
    C.ECS_RemoveActor(actor)
end

function ecs.IsValidActor(actor)
    return C.ECS_IsValidActor(actor)
end

function ecs.GetActorCount()
    return C.ECS_GetActorCount()
end

function ecs.AddComponent(actor, component)
    component = resolve(component)

    return pointer(component, C.ECS_AddComponent(actor, component.id))
end

function ecs.GetComponent(actor, component)
    component = resolve(component)

    return pointer(component, C.ECS_GetComponent(actor, component.id))
end

function ecs.HasComponent(actor, component)
    return C.ECS_HasComponent(actor, resolve(component).id)
end

function ecs.RemoveComponent(actor, component)
    return C.ECS_RemoveComponent(actor, resolve(component).id)
end

function ecs.GetComponentCount(component)
    return C.ECS_GetComponentCount(resolve(component).id)
end

-- Goes through the actors that have all the components, giving the actor and its
-- components in the order they were asked for. The actors are the ones that have the
-- first component when the loop starts, and each is checked as it is reached, so the
-- loop can add and remove components and actors.
function ecs.Each(...)
    local count = select("#", ...)

    if count == 0 then
        error("Each needs a component", 2)
    end

    local components = { ... }

    for position = 1, count do
        components[position] = resolve(components[position])
    end

    local id = components[1].id
    local capacity = C.ECS_GetComponentCount(id)
    local actors = ffi.new("uint32_t[?]", capacity)
    local total = C.ECS_GetComponentActors(id, actors, capacity)

    local values = {}
    local index = 0

    return function()
        while index < total do
            local actor = actors[index]
            index = index + 1

            local complete = true

            for position = 1, count do
                local component = components[position]
                local address = C.ECS_GetComponent(actor, component.id)

                if address == nil then
                    complete = false
                    break
                end

                values[position] = ffi.cast(component.ctype, address)
            end

            if complete then
                return actor, unpack(values, 1, count)
            end
        end
    end
end

return ecs
)lua";

void* ComponentStorage::Add(ActorID actor, const void* value)
{
    if (count == capacity)
    {
        return nullptr;
    }

    std::byte* component = dense + count * stride;

    sparse[actor] = count;
    actors[count] = actor;
    ++count;

    std::memcpy(component, value, stride);

    if (on_create != nullptr)
    {
        on_create(actor, component);
    }

    return component;
}

bool ComponentStorage::Remove(ActorID actor)
{
    if (!Contains(actor))
    {
        return false;
    }

    const u32 index = sparse[actor];
    std::byte* component = dense + index * stride;

    if (on_destroy != nullptr)
    {
        on_destroy(actor, component);
    }

    // The last component takes the place of the one that went.
    const u32 last = --count;

    if (index != last)
    {
        std::memcpy(component, dense + last * stride, stride);
        actors[index] = actors[last];
        sparse[actors[index]] = index;
    }

    return true;
}

void ComponentStorage::Clear()
{
    if (on_destroy != nullptr)
    {
        for (u32 index = 0; index < count; ++index)
        {
            on_destroy(actors[index], dense + index * stride);
        }
    }

    count = 0;
}

namespace ECS
{
    void Attach(ComponentStorage& storage)
    {
        ensure(g_ecs_component_count < MAX_COMPONENTS);

        g_ecs_components[g_ecs_component_count++] = &storage;
    }

    ActorID AddActor()
    {
        for (u32 word = 0; word < std::size(g_ecs_actors); ++word)
        {
            if (g_ecs_actors[word] == ~0ull)
            {
                continue;
            }

            const ActorID actor = word * 64 + std::countr_one(g_ecs_actors[word]);

            if (actor >= MAX_ACTORS)
            {
                break;
            }

            g_ecs_actors[word] |= 1ull << (actor % 64);
            return actor;
        }

        return InvalidActorID;
    }

    void RemoveActor(ActorID actor)
    {
        if (!IsValidActor(actor))
        {
            return;
        }

        for (u32 index = 0; index < g_ecs_component_count; ++index)
        {
            g_ecs_components[index]->Remove(actor);
        }

        g_ecs_actors[actor / 64] &= ~(1ull << (actor % 64));
    }

    bool IsValidActor(ActorID actor)
    {
        return actor < MAX_ACTORS && (g_ecs_actors[actor / 64] >> (actor % 64) & 1) != 0;
    }

    u32 GetActorCount()
    {
        u32 actor_count = 0;

        for (const u64 word : g_ecs_actors)
        {
            actor_count += std::popcount(word);
        }

        return actor_count;
    }

    void Clear()
    {
        for (u32 index = 0; index < g_ecs_component_count; ++index)
        {
            g_ecs_components[index]->Clear();
        }

        std::memset(g_ecs_actors, 0, sizeof(g_ecs_actors));
    }

    void Serialize(Archive& archive)
    {
        u32 magic = ImageMagic;
        u32 version = ImageVersion;
        archive << magic << version;

        if (magic != ImageMagic || version != ImageVersion)
        {
            archive.SetError();
            return;
        }

        // The components of the image, in the order of their names.
        std::array<ComponentStorage*, MAX_COMPONENTS> named;
        u32 named_count = 0;

        for (u32 index = 0; index < g_ecs_component_count; ++index)
        {
            if (!g_ecs_components[index]->name.empty())
            {
                named[named_count++] = g_ecs_components[index];
            }
        }

        std::sort(named.begin(), named.begin() + named_count, [](const ComponentStorage* a, const ComponentStorage* b) { return a->hash < b->hash; });

        u32 stored_count = named_count;
        archive << stored_count;

        if (stored_count != named_count)
        {
            archive.SetError();
            return;
        }

        // Components release what they own before they are overwritten.
        if (archive.IsLoading())
        {
            Clear();
        }

        archive.Serialize(g_ecs_actors, sizeof(g_ecs_actors));

        const std::span<ComponentStorage*> components(named.data(), named_count);

        for (ComponentStorage* storage : components)
        {
            u64 hash = storage->hash;
            u32 count = storage->count;
            archive << hash << count;

            if (hash != storage->hash || count > storage->capacity)
            {
                archive.SetError();
                return;
            }

            archive.Serialize(storage->actors, count * sizeof(ActorID));
            archive.Serialize(storage->dense, count * storage->stride);

            if (!archive.IsLoading())
            {
                continue;
            }

            storage->count = count;

            for (u32 index = 0; index < count; ++index)
            {
                if (storage->actors[index] >= MAX_ACTORS)
                {
                    archive.SetError();
                    return;
                }

                storage->sparse[storage->actors[index]] = index;
            }
        }

        if (!archive.IsLoading() || archive.IsError())
        {
            return;
        }

        // The components are all in, so a hook finds the others of its actor.
        for (ComponentStorage* storage : components)
        {
            if (storage->on_create == nullptr)
            {
                continue;
            }

            for (u32 index = 0; index < storage->count; ++index)
            {
                storage->on_create(storage->actors[index], storage->dense + index * storage->stride);
            }
        }
    }
}

// The set of a component a script names by its index, or nullptr. Only those with members
// are there to a script.
static ComponentStorage* GetScriptStorage(uint32_t component)
{
    return component < g_ecs_component_count && !g_ecs_components[component]->fields.empty() ? g_ecs_components[component] : nullptr;
}

// The C bridge of the ecs module. Its functions are only named by the Lua source above, so
// they are declared there and not in a header, and they are exported to the FFI by name.
extern "C"
{
ECS_API uint32_t ECS_AddActor()
{
    return ECS::AddActor();
}

ECS_API void ECS_RemoveActor(uint32_t actor)
{
    ECS::RemoveActor(actor);
}

ECS_API bool ECS_IsValidActor(uint32_t actor)
{
    return ECS::IsValidActor(actor);
}

ECS_API uint32_t ECS_GetActorCount()
{
    return ECS::GetActorCount();
}

ECS_API uint32_t ECS_FindComponent(const char* name)
{
    for (uint32_t component = 0; component < g_ecs_component_count; ++component)
    {
        if (GetScriptStorage(component) != nullptr && g_ecs_components[component]->name == name)
        {
            return component;
        }
    }

    return InvalidIndex;
}

ECS_API uint32_t ECS_GetComponentSize(uint32_t component)
{
    const ComponentStorage* storage = GetScriptStorage(component);

    return storage != nullptr ? storage->stride : 0;
}

// Gives the member of a component at an index, or false past the last one. The names are
// the string literals of the metadata.
ECS_API bool ECS_GetField(uint32_t component, uint32_t index, const char** name, const char** type, uint32_t* offset)
{
    const ComponentStorage* storage = GetScriptStorage(component);

    if (storage == nullptr || index >= storage->fields.size())
    {
        return false;
    }

    const ECSField& field = storage->fields[index];

    *name = field.name.data();
    *type = field.type.data();
    *offset = static_cast<uint32_t>(field.offset);

    return true;
}

// Adds a component with its default value, and answers null if the actor is not live, has
// one already, or the set of the component is full.
ECS_API void* ECS_AddComponent(uint32_t actor, uint32_t component)
{
    ComponentStorage* storage = GetScriptStorage(component);

    if (storage == nullptr || !ECS::IsValidActor(actor) || storage->Contains(actor))
    {
        return nullptr;
    }

    return storage->Add(actor, storage->initial);
}

ECS_API void* ECS_GetComponent(uint32_t actor, uint32_t component)
{
    const ComponentStorage* storage = GetScriptStorage(component);

    return storage != nullptr ? storage->Get(actor) : nullptr;
}

ECS_API bool ECS_HasComponent(uint32_t actor, uint32_t component)
{
    const ComponentStorage* storage = GetScriptStorage(component);

    return storage != nullptr && storage->Contains(actor);
}

ECS_API bool ECS_RemoveComponent(uint32_t actor, uint32_t component)
{
    ComponentStorage* storage = GetScriptStorage(component);

    return storage != nullptr && storage->Remove(actor);
}

ECS_API uint32_t ECS_GetComponentCount(uint32_t component)
{
    const ComponentStorage* storage = GetScriptStorage(component);

    return storage != nullptr ? storage->count : 0;
}

// Writes the actors that have the component, up to the capacity of the array, and answers
// how many it wrote.
ECS_API uint32_t ECS_GetComponentActors(uint32_t component, uint32_t* actors, uint32_t capacity)
{
    const ComponentStorage* storage = GetScriptStorage(component);

    if (storage == nullptr)
    {
        return 0;
    }

    const uint32_t written = std::min(storage->count, capacity);
    std::copy_n(storage->actors, written, actors);

    return written;
}
}

class ECSModule final : public IModule
{
public:
    std::string_view GetName() const override
    {
        return "ECSModule";
    }

    void Init() override
    {
        AssetManager::Get().RegisterAsset<Level>();

        // The ecs module is the chunk preloaded under its name, which require runs once.
        // The bridge is declared to the FFI after the one of the VM, which it needs.
        VM::RegisterModule("ecs", EcsSource);
        VM::RunString(EcsBridgeSource, "=ECS");
    }

    void Shutdown() override
    {
        // The components release what they own before the asset manager shuts down.
        ECS::Clear();
    }
};

IModule* GetECSModule()
{
    static ECSModule s_ecs_module;
    return &s_ecs_module;
}
