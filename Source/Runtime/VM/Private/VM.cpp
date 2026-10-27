#include "VM.h"

#include <algorithm>
#include <cstddef>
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

]]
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

static_assert(VMNoReference == LUA_NOREF);

// The globals of a script: a table of its own, which reads those of the VM where it has
// none. What the script defines goes into the table, so its Update is not that of another.
static int CreateEnvironment(lua_State* state)
{
    lua_newtable(state);

    lua_newtable(state);
    lua_pushvalue(state, LUA_GLOBALSINDEX);
    lua_setfield(state, -2, "__index");
    lua_setmetatable(state, -2);

    return luaL_ref(state, LUA_REGISTRYINDEX);
}

// Runs the script in its environment, and keeps the Update it defined. The Update is
// read from the table itself, as the one the globals of the VM have is not the script's.
static bool RunInEnvironment(lua_State* state, VMScript& script)
{
    const int status = LoadScript(state, *script.asset);

    if (status == 0)
    {
        lua_rawgeti(state, LUA_REGISTRYINDEX, script.environment);
        lua_setfenv(state, -2);
    }

    const bool ran = RunChunk(state, status);

    luaL_unref(state, LUA_REGISTRYINDEX, script.update);
    script.update = VMNoReference;
    script.update_failed = false;

    lua_rawgeti(state, LUA_REGISTRYINDEX, script.environment);
    lua_pushliteral(state, "Update");
    lua_rawget(state, -2);

    if (lua_isfunction(state, -1))
    {
        script.update = luaL_ref(state, LUA_REGISTRYINDEX);
    }
    else
    {
        lua_pop(state, 1);
    }

    lua_pop(state, 1);

    return ran;
}

// Makes a module of the VM's registry visible to require.
static void PreloadModule(std::string_view name, std::string_view source)
{
    lua_State* state = g_vm_context.state;

    // The chunk is named after the module, so its errors show where it is.
    const std::string module(name);
    const std::string chunk = "=" + module;

    lua_getglobal(state, "package");
    lua_getfield(state, -1, "preload");
    luaL_loadbuffer(state, source.data(), source.size(), chunk.c_str());
    lua_setfield(state, -2, module.c_str());

    lua_pop(state, 2);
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

        lua_pop(context.state, 2);

        for (const VMPreload& module : context.modules)
        {
            PreloadModule(module.name, module.source);
        }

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
        VMScript& entry = g_vm_context.scripts.try_emplace(script.id).first->second;

        // A script that runs again keeps its globals.
        if (entry.environment == VMNoReference)
        {
            entry.environment = CreateEnvironment(state);
            g_vm_context.run_order.push_back(script.id);
        }

        entry.asset = std::move(asset);
        entry.module.clear();

        const bool ran = RunInEnvironment(state, entry);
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

    void RegisterModule(std::string_view name, std::string_view source)
    {
        g_vm_context.modules.push_back({ name, source });

        if (g_vm_context.state != nullptr)
        {
            PreloadModule(name, source);
        }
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

// Runs a script of the VM again with the version its asset has now.
static void ReloadScript(AssetId id)
{
    VMScript& script = g_vm_context.scripts.at(id);
    lua_State* state = g_vm_context.state;

    Log::Printf("[VM] Reloading %s\n", script.asset->name.c_str());

    if (script.module.empty())
    {
        RunInEnvironment(state, script);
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

// Calls the Update of the globals of the VM, which a chunk run by RunString defines.
static void CallGlobalUpdate(float delta_time)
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

// Calls the Update of the globals, and then that of each script in the order they were run
// in, with the time of the frame. Scripts need not define one, so having none is not an
// error, and one that fails does not stop the others.
static void TickVMUpdate(float delta_time)
{
    lua_State* state = g_vm_context.state;

    CallGlobalUpdate(delta_time);

    for (const AssetId id : g_vm_context.run_order)
    {
        VMScript& script = g_vm_context.scripts.at(id);

        if (script.update == VMNoReference || script.update_failed)
        {
            continue;
        }

        lua_rawgeti(state, LUA_REGISTRYINDEX, script.update);
        lua_pushnumber(state, delta_time);

        if (!ProtectedCall(state, 1))
        {
            script.update_failed = true;
            Log::Error("[VM] The Update of %s stopped, until it is run or loaded again\n", script.asset->name.c_str());
        }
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
