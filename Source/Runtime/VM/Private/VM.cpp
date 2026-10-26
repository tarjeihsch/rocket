#include "VM.h"

#include <algorithm>
#include <cstddef>
#include <format>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_set>
#include <utility>

#include <Asset.h>
#include <Assertion.h>
#include <CExec.h>
#include <Color.h>
#include <CVar.h>
#include <Log.h>
#include <Math/Quaternion.h>
#include <Math/Vector.h>
#include <Module.h>
#include <TickScheduler.h>

#include "VMGlobals.h"
#include "VMUtils.h"

// The math types the components are made of, as the declarations below lay them out.
static_assert(std::is_same_v<Real, float>);
static_assert(sizeof(Vector2) == 8 && sizeof(Vector3) == 12 && sizeof(Vector4) == 16);
static_assert(sizeof(Quaternion) == 16 && offsetof(Quaternion, w) == 0 && offsetof(Quaternion, wi) == 4 && offsetof(Quaternion, wj) == 8 && offsetof(Quaternion, wk) == 12);
static_assert(sizeof(LinearColor) == 16 && offsetof(LinearColor, R) == 0 && offsetof(LinearColor, A) == 12);

// Declares the math types and the C bridge of VM.h to the FFI of the scripts.
static constexpr std::string_view BridgeSource = R"lua(
local ffi = require("ffi")
ffi.cdef[[
typedef struct { float x, y; } Vector2;
typedef struct { float x, y, z; } Vector3;
typedef struct { float x, y, z, w; } Vector4;
typedef struct { float w, wi, wj, wk; } Quaternion;
typedef struct { float R, G, B, A; } LinearColor;

void VM_Log(const char* message);
void VM_LogWarning(const char* message);
void VM_LogError(const char* message);
bool VM_RunCommand(const char* line);

uint32_t VM_FindWorld(const char* name);
uint32_t VM_AddActor(uint32_t world);
void VM_RemoveActor(uint32_t world, uint32_t actor);
bool VM_IsValidActor(uint32_t world, uint32_t actor);
uint32_t VM_GetActorCount(uint32_t world);
uint32_t VM_FindComponent(uint32_t world, const char* name);
void* VM_AddComponent(uint32_t world, uint32_t actor, uint32_t component);
void* VM_GetComponent(uint32_t world, uint32_t actor, uint32_t component);
bool VM_HasComponent(uint32_t world, uint32_t actor, uint32_t component);
bool VM_RemoveComponent(uint32_t world, uint32_t actor, uint32_t component);
uint32_t VM_GetComponentCount(uint32_t world, uint32_t component);
uint32_t VM_GetComponentActors(uint32_t world, uint32_t component, uint32_t* actors, uint32_t capacity);
]]
)lua";

// The ecs module: the worlds and components the game registered, over the ecs functions
// of the bridge. A world handle holds the index of the world, and every call is a method
// of it, so the world a call works on is always in front of the reader. A component
// handle belongs to the world it was asked of.
static constexpr std::string_view EcsSource = R"lua(
local ffi = require("ffi")
local C = ffi.C

local Invalid = 0xFFFFFFFF

local World = {}
World.__index = World

local worlds = {}
local ecs = {}

-- The handle of a world, by the name the game registered it with.
function ecs.World(name)
    -- A nil would reach the bridge as a null string.
    if type(name) ~= "string" then
        error("a world is named by a string, not " .. type(name), 2)
    end

    local world = worlds[name]

    if world == nil then
        local id = C.VM_FindWorld(name)

        if id == Invalid then
            error("no world is registered as '" .. tostring(name) .. "'", 2)
        end

        world = setmetatable({ id = id, name = name, components = {} }, World)
        worlds[name] = world
    end

    return world
end

-- The handle of a component of the world, by name.
function World:Component(name)
    if type(name) ~= "string" then
        error("a component is named by a string, not " .. type(name), 2)
    end

    local component = self.components[name]

    if component == nil then
        local id = C.VM_FindComponent(self.id, name)

        if id == Invalid then
            error("world '" .. self.name .. "' has no component named '" .. tostring(name) .. "'", 2)
        end

        component = { id = id, world = self.name, name = name, ctype = ffi.typeof(name .. "*") }
        self.components[name] = component
    end

    return component
end

-- A component given by its name or its handle, as a handle of this world.
local function resolve(self, component)
    if type(component) == "string" then
        return self:Component(component)
    end

    if component.world ~= self.name then
        error("component '" .. component.name .. "' belongs to world '" .. component.world .. "', not to '" .. self.name .. "'", 3)
    end

    return component
end

-- The component at an address of the world, or nil. The pointer of nothing is not nil in
-- Lua, but it equals it.
local function pointer(component, address)
    if address == nil then
        return nil
    end

    return ffi.cast(component.ctype, address)
end

function World:AddActor()
    local actor = C.VM_AddActor(self.id)

    if actor == Invalid then
        return nil
    end

    return actor
end

function World:RemoveActor(actor)
    C.VM_RemoveActor(self.id, actor)
end

function World:IsValidActor(actor)
    return C.VM_IsValidActor(self.id, actor)
end

function World:GetActorCount()
    return C.VM_GetActorCount(self.id)
end

function World:AddComponent(actor, component)
    component = resolve(self, component)

    return pointer(component, C.VM_AddComponent(self.id, actor, component.id))
end

function World:GetComponent(actor, component)
    component = resolve(self, component)

    return pointer(component, C.VM_GetComponent(self.id, actor, component.id))
end

function World:HasComponent(actor, component)
    return C.VM_HasComponent(self.id, actor, resolve(self, component).id)
end

function World:RemoveComponent(actor, component)
    return C.VM_RemoveComponent(self.id, actor, resolve(self, component).id)
end

function World:GetComponentCount(component)
    return C.VM_GetComponentCount(self.id, resolve(self, component).id)
end

-- Goes through the actors that have all the components, giving the actor and its
-- components in the order they were asked for. The actors are the ones that have the
-- first component when the loop starts, and each is checked as it is reached, so the
-- loop can add and remove components and actors.
function World:Each(...)
    local count = select("#", ...)

    if count == 0 then
        error("Each needs a component", 2)
    end

    local components = { ... }

    for position = 1, count do
        components[position] = resolve(self, components[position])
    end

    local id = self.id
    local capacity = C.VM_GetComponentCount(id, components[1].id)
    local actors = ffi.new("uint32_t[?]", capacity)
    local total = C.VM_GetComponentActors(id, components[1].id, actors, capacity)

    local values = {}
    local index = 0

    return function()
        while index < total do
            local actor = actors[index]
            index = index + 1

            local complete = true

            for position = 1, count do
                local component = components[position]
                local address = C.VM_GetComponent(id, actor, component.id)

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

// Runs a module again, from its name and the chunk of its new version. The modules that
// required it hold its table, so the fields of the new one go into it, and the fields
// the new version dropped leave it.
static constexpr std::string_view ReloadModuleSource = R"lua(
local name, chunk = ...
local old = package.loaded[name]
local new = chunk(name)

if new == nil then
    new = package.loaded[name]
end

if type(old) == "table" and type(new) == "table" and old ~= new then
    for key in pairs(old) do
        old[key] = nil
    end

    for key, value in pairs(new) do
        old[key] = value
    end

    setmetatable(old, getmetatable(new))
    new = old
end

package.loaded[name] = new
)lua";

// The searcher of require, in place of the ones that look for files: the module a.b is
// the script asset Scripts/a/b.script. Returns the chunk of the module, or the reason
// there is none, as a searcher does.
static int SearchScripts(lua_State* state)
{
    const char* name = lua_tostring(state, 1);

    std::string path = name;
    std::ranges::replace(path, '.', '/');
    path = "Scripts/" + path + ".script";

    AssetManager& asset_manager = AssetManager::Get();
    const ScriptHandle handle = asset_manager.Find<Script>(path);

    if (!handle.IsValid())
    {
        lua_pushfstring(state, "\n\tno script asset '%s'", path.c_str());
        return 1;
    }

    AssetRef<Script> script = asset_manager.Get(asset_manager.Load<Script>(handle.id));

    if (!script.IsValid())
    {
        lua_pushfstring(state, "\n\tscript asset '%s' failed to load", path.c_str());
        return 1;
    }

    // A chunk that does not compile leaves its error where the chunk would be, which
    // require reports as the reason there is no module.
    LoadScript(state, *script);

    g_vm_context.scripts.insert_or_assign(handle.id, VMScript{ std::move(script), name });
    return 1;
}

// The index the bridge answers with when there is nothing under a name. It is also the
// ID of no actor, which the actor functions answer with.
static constexpr u32 InvalidIndex = 0xFFFFFFFFu;

static u32 FindWorld(std::string_view name)
{
    const std::vector<VMWorld>& worlds = g_vm_context.worlds;
    const auto found = std::ranges::find(worlds, name, &VMWorld::name);

    return found != worlds.end() ? static_cast<u32>(found - worlds.begin()) : InvalidIndex;
}

static u32 FindComponent(const VMWorld& world, std::string_view name)
{
    const auto found = std::ranges::find(world.components, name, &VMComponent::name);

    return found != world.components.end() ? static_cast<u32>(found - world.components.begin()) : InvalidIndex;
}

// The world an index of the bridge names, or nullptr.
static VMWorld* GetWorldEntry(u32 world)
{
    return world < g_vm_context.worlds.size() ? &g_vm_context.worlds[world] : nullptr;
}

// The component an index of the bridge names in a world, or nullptr.
static VMComponent* GetComponentEntry(VMWorld* world, u32 component)
{
    return world != nullptr && component < world->components.size() ? &world->components[component] : nullptr;
}

namespace VM
{
    void Initialize()
    {
        VMContext& context = g_vm_context;

        AssetManager::Get().RegisterAsset<Script>();

        // luaL_newstate would give the state the allocator of LuaJIT, which the heap
        // replaces, and so the panic function it installs is installed here.
        context.state = lua_newstate(VMAllocate, &context.heap);
        lua_atpanic(context.state, Panic);

        luaL_openlibs(context.state);

        // Scripts are assets, so require has the searcher of the preloaded modules and
        // the one of the assets, and none that look for files or libraries.
        lua_getglobal(context.state, "package");
        lua_getfield(context.state, -1, "loaders");

        lua_pushcfunction(context.state, SearchScripts);
        lua_rawseti(context.state, -2, 2);

        for (int index = 3; index <= 4; ++index)
        {
            lua_pushnil(context.state);
            lua_rawseti(context.state, -2, index);
        }

        lua_pop(context.state, 1);

        // The ecs module is the chunk preloaded under its name, which require runs once.
        lua_getfield(context.state, -1, "preload");
        luaL_loadbuffer(context.state, EcsSource.data(), EcsSource.size(), "=ecs");
        lua_setfield(context.state, -2, "ecs");

        lua_pop(context.state, 2);

        RunString(BridgeSource, "=VM");
    }

    void Shutdown()
    {
        lua_close(g_vm_context.state);

        // Closing the state frees all it allocated, so what is left is a block the
        // heap lost track of.
        ensure(g_vm_context.heap.used == 0, "The VM leaked %zu bytes", g_vm_context.heap.used);

        FreeHeap(g_vm_context.heap);

        // The scripts the VM kept loaded are released here, before the asset manager
        // shuts down.
        g_vm_context = VMContext();
    }

    bool RunScript(ScriptHandle script)
    {
        AssetManager& asset_manager = AssetManager::Get();
        AssetRef<Script> asset = asset_manager.Get(asset_manager.Load<Script>(script.id));

        // A load that failed has already said why.
        if (!asset.IsValid())
        {
            return false;
        }

        lua_State* state = g_vm_context.state;
        const bool ran = RunChunk(state, LoadScript(state, *asset));

        g_vm_context.scripts.insert_or_assign(script.id, VMScript{ std::move(asset) });
        g_vm_context.update_failed = false;

        return ran;
    }

    bool RunString(std::string_view source, const char* chunk_name)
    {
        lua_State* state = g_vm_context.state;

        return RunChunk(state, luaL_loadbuffer(state, source.data(), source.size(), chunk_name));
    }

    bool Call(std::string_view function, std::span<const VMValue> arguments)
    {
        lua_State* state = g_vm_context.state;

        lua_pushlstring(state, function.data(), function.size());
        lua_gettable(state, LUA_GLOBALSINDEX);

        for (const VMValue& argument : arguments)
        {
            PushValue(state, argument);
        }

        return ProtectedCall(state, static_cast<int>(arguments.size()));
    }

    size_t GetMemoryUsed()
    {
        return g_vm_context.heap.used;
    }

    size_t GetMemoryPeak()
    {
        return g_vm_context.heap.peak;
    }

    void SetMemoryLimit(size_t bytes)
    {
        g_vm_context.heap.limit = bytes;
    }

    void RegisterWorld(VMWorld world)
    {
        // A script picks the world by its name.
        ensure(FindWorld(world.name) == InvalidIndex, "The world %s is registered twice", world.name.c_str());

        g_vm_context.worlds.push_back(std::move(world));
    }

    void RegisterComponent(void* world, VMComponent component, std::string_view members)
    {
        const auto registered = std::ranges::find(g_vm_context.worlds, world, &VMWorld::world);
        ensure(registered != g_vm_context.worlds.end(), "The world of the component %s is not registered", component.name.c_str());

        // A script picks the component by its name in the world.
        ensure(FindComponent(*registered, component.name) == InvalidIndex, "The component %s is registered twice in the world %s", component.name.c_str(), registered->name.c_str());

        // The layout is declared to the FFI, unless the component was declared for another
        // world, and then checked against the C++ type.
        const std::string source = std::format(R"lua(
            local ffi = require("ffi")

            if not pcall(ffi.typeof, "{0}") then
                ffi.cdef([=[typedef struct {{ {1} }} {0};]=])
            end

            assert(ffi.sizeof("{0}") == {2}, "{0} is not laid out as the C++ type of {2} bytes")
        )lua", component.name, members, component.size);

        if (!RunString(source, "=VM"))
        {
            return;
        }

        registered->components.push_back(std::move(component));
    }
}

Task<bool> Script::OnLoaded(AssetId id, const Script& script, const BulkReader& bulk)
{
    lua_State* state = g_vm_context.state;

    if (!CheckLoaded(state, LoadScript(state, script)))
    {
        co_return false;
    }

    // The script is not run here, in the middle of the reload that is putting its new
    // version in place.
    if (g_vm_context.scripts.contains(id))
    {
        g_vm_context.reloads.insert(id);
    }

    co_return true;
}

void VM_Log(const char* message)
{
    Log::Printf(Log::Sinks::Terminal | Log::Sinks::Console, "[VM] %s\n", message);
}

void VM_LogWarning(const char* message)
{
    Log::Warning("[VM] %s\n", message);
}

void VM_LogError(const char* message)
{
    Log::Error("[VM] %s\n", message);
}

bool VM_RunCommand(const char* line)
{
    return CExec::Run(line) || CVarBase::SetFromLine(line);
}

uint32_t VM_FindWorld(const char* name)
{
    return FindWorld(name);
}

uint32_t VM_AddActor(uint32_t world)
{
    VMWorld* entry = GetWorldEntry(world);

    return entry != nullptr ? entry->add_actor(entry->world) : InvalidIndex;
}

void VM_RemoveActor(uint32_t world, uint32_t actor)
{
    VMWorld* entry = GetWorldEntry(world);

    // Removing an actor that is not live is a no-op, whatever its ID.
    if (entry != nullptr)
    {
        entry->remove_actor(entry->world, actor);
    }
}

bool VM_IsValidActor(uint32_t world, uint32_t actor)
{
    VMWorld* entry = GetWorldEntry(world);

    return entry != nullptr && entry->is_valid(entry->world, actor);
}

uint32_t VM_GetActorCount(uint32_t world)
{
    VMWorld* entry = GetWorldEntry(world);

    return entry != nullptr ? entry->actor_count(entry->world) : 0;
}

uint32_t VM_FindComponent(uint32_t world, const char* name)
{
    const VMWorld* entry = GetWorldEntry(world);

    return entry != nullptr ? FindComponent(*entry, name) : InvalidIndex;
}

// The component functions below only call the world for an actor that is live in it,
// since the world does not check that, and for the presence the call needs in the actor:
// none to add a component, and one to get or remove it.
void* VM_AddComponent(uint32_t world, uint32_t actor, uint32_t component)
{
    VMWorld* entry = GetWorldEntry(world);
    VMComponent* binding = GetComponentEntry(entry, component);

    if (binding == nullptr || !entry->is_valid(entry->world, actor) || binding->has(entry->world, actor))
    {
        return nullptr;
    }

    return binding->add(entry->world, actor);
}

void* VM_GetComponent(uint32_t world, uint32_t actor, uint32_t component)
{
    VMWorld* entry = GetWorldEntry(world);
    VMComponent* binding = GetComponentEntry(entry, component);

    if (binding == nullptr || !entry->is_valid(entry->world, actor) || !binding->has(entry->world, actor))
    {
        return nullptr;
    }

    return binding->get(entry->world, actor);
}

bool VM_HasComponent(uint32_t world, uint32_t actor, uint32_t component)
{
    VMWorld* entry = GetWorldEntry(world);
    VMComponent* binding = GetComponentEntry(entry, component);

    return binding != nullptr && entry->is_valid(entry->world, actor) && binding->has(entry->world, actor);
}

bool VM_RemoveComponent(uint32_t world, uint32_t actor, uint32_t component)
{
    VMWorld* entry = GetWorldEntry(world);
    VMComponent* binding = GetComponentEntry(entry, component);

    if (binding == nullptr || !entry->is_valid(entry->world, actor) || !binding->has(entry->world, actor))
    {
        return false;
    }

    binding->remove(entry->world, actor);
    return true;
}

uint32_t VM_GetComponentCount(uint32_t world, uint32_t component)
{
    VMWorld* entry = GetWorldEntry(world);
    VMComponent* binding = GetComponentEntry(entry, component);

    return binding != nullptr ? binding->count(entry->world) : 0;
}

uint32_t VM_GetComponentActors(uint32_t world, uint32_t component, uint32_t* actors, uint32_t capacity)
{
    VMWorld* entry = GetWorldEntry(world);
    VMComponent* binding = GetComponentEntry(entry, component);

    return binding != nullptr ? binding->actors(entry->world, actors, capacity) : 0;
}

// Runs a script of the VM again with the version its asset has now.
static void ReloadScript(AssetId id)
{
    const VMScript& script = g_vm_context.scripts.at(id);
    lua_State* state = g_vm_context.state;

    Log::Printf("[VM] Reloading %s\n", script.asset->name.c_str());

    if (script.module.empty())
    {
        RunChunk(state, LoadScript(state, *script.asset));
        return;
    }

    // The chunk of the module is an argument of the function that keeps its table.
    luaL_loadbuffer(state, ReloadModuleSource.data(), ReloadModuleSource.size(), "=VM");
    lua_pushstring(state, script.module.c_str());
    LoadScript(state, *script.asset);
    ProtectedCall(state, 2);
}

// Runs the scripts whose assets were loaded again. The asset manager reloads them before
// this, in the same frame. The modules run first, so a script that was cooked with them
// requires the new versions.
static void TickVMReload(float delta_time)
{
    // A script that runs can load another, which can be queued as this one is run.
    const std::unordered_set<AssetId> reloads = std::exchange(g_vm_context.reloads, {});

    // A script that was loaded again may have fixed the Update that stopped.
    if (!reloads.empty())
    {
        g_vm_context.update_failed = false;
    }

    for (const bool modules : { true, false })
    {
        for (const AssetId id : reloads)
        {
            if (g_vm_context.scripts.at(id).module.empty() != modules)
            {
                ReloadScript(id);
            }
        }
    }
}

// Calls the Update of the scripts with the time of the frame. Scripts need not define
// one, so having none is not an error.
static void TickVMUpdate(float delta_time)
{
    lua_State* state = g_vm_context.state;

    if (g_vm_context.update_failed)
    {
        return;
    }

    lua_getglobal(state, "Update");

    if (!lua_isfunction(state, -1))
    {
        lua_pop(state, 1);
        return;
    }

    lua_pushnumber(state, delta_time);

    if (!ProtectedCall(state, 1))
    {
        g_vm_context.update_failed = true;
        Log::Error("[VM] Update stopped, until a script is run or loaded again\n");
    }
}

static void TickVMStats(float delta_time)
{
    RecordHeapStats(g_vm_context.heap);
}

class VMModule final : public IModule
{
public:
    std::string_view GetName() const override
    {
        return "VMModule";
    }

    void Init() override
    {
        VM::Initialize();

        TickScheduler::Register(TickScheduler::Stage::PreSimulation, 14, "VMReload", TickVMReload);

        // After the physics step and the world's systems, which run at 0, 5 and 10, so
        // the scripts see what they did, and before the overlay of the stats at 20.
        TickScheduler::Register(TickScheduler::Stage::Simulation, 15, "VMUpdate", TickVMUpdate);
        TickScheduler::Register(TickScheduler::Stage::PostSimulation, 0, "VMStats", TickVMStats);
    }

    void Shutdown() override
    {
        TickScheduler::Unregister("VMStats");
        TickScheduler::Unregister("VMUpdate");
        TickScheduler::Unregister("VMReload");

        VM::Shutdown();
    }
};

IModule* GetVMModule()
{
    static VMModule s_vm_module;
    return &s_vm_module;
}
