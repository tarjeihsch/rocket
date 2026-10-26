// The asserts are the test, so they must not compile away in a release build.
#undef NDEBUG

#include <assert.h>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <Utils/File.h>

#include <Archive.h>
#include <Asset.h>
#include <CExec.h>
#include <CVar.h>
#include <CommandLine.h>
#include <CoreModule.h>
#include <Hash.h>
#include <Log.h>
#include <Module.h>
#include <TickScheduler.h>
#include <VM.h>

// Everything that was logged, to see that shutting the VM down did not report a leak.
// A failed ensure only logs in a release build.
static std::string g_log;

static void CaptureLog(Log::Level level, const char* message)
{
    g_log += message;
    std::fputs(message, level == Log::Level::Info ? stdout : stderr);
}

// The scripts report what they did by running this command through the C bridge, so
// the test sees what reached the engine and not only that a script ran.
static std::string g_reports;

static void ExecReport(std::span<const std::string_view> arguments)
{
    for (const std::string_view argument : arguments)
    {
        g_reports += argument;
        g_reports += ',';
    }
}
static CExec s_exec_report("vm_report", ExecReport);

static CVar<float> s_cvar_value("vm_value", 1.0f);

// The components the tests give their worlds. A body counts its Destroy calls, so the
// test sees the world release a component.
struct TestBody
{
    float x;
    float y;
    float z;
    u32 flags;

    void Destroy()
    {
        ++destroys;
    }

    inline static int destroys = 0;
};

struct TestTag
{
    u32 id;
};

// A component whose set holds four.
struct TestTiny
{
    float value;
};

template<> struct SparseComponentSetTypeTraits<TestTiny> { static constexpr size_t count = 4; };

// Two worlds of different sizes, so a script has to say which it works on.
static std::unique_ptr<World> s_large_world;
static std::unique_ptr<TWorld<16>> s_small_world;

// 'MNFT' read as a little-endian u32, as AssetManager mounts it.
static constexpr u32 ManifestMagic = 0x54464E4Du;
static constexpr u32 ManifestVersion = 1;

static std::filesystem::path s_asset_dir;

// Cooks a script the way ScriptEncoder.py does: the asset header, then the path of the
// source and the source. The file is written aside and renamed into place, so a reader
// never meets it half written.
static void WriteScript(std::string_view path, std::string_view source)
{
    std::vector<u8> data;
    MemoryWriter writer(data);

    u32 magic = Script::AssetMagic;
    u32 version = Script::AssetVersion;
    u64 bulk_size = 0;
    std::vector<AssetId> dependencies;
    std::vector<AssetId> streamed;
    std::string name = std::filesystem::path(path).replace_extension(".lua").generic_string();
    std::string text(source);
    writer << magic << version << bulk_size << dependencies << streamed << name << text;

    const std::filesystem::path file = s_asset_dir / path;
    const std::filesystem::path temporary = file.string() + ".tmp";

    std::filesystem::create_directories(file.parent_path());
    SaveFile(temporary.string().c_str(), data);
    std::filesystem::rename(temporary, file);
}

// Cooks the manifest the way ManifestEncoder.py does.
static void WriteManifest(std::vector<std::string> paths)
{
    std::vector<u8> data;
    MemoryWriter writer(data);

    u32 magic = ManifestMagic;
    u32 version = ManifestVersion;
    u32 count = static_cast<u32>(paths.size());
    writer << magic << version << count;

    for (std::string& path : paths)
    {
        AssetId id = HashName(path);
        writer << id << path;
    }

    SaveFile((s_asset_dir / "Assets.manifest").string().c_str(), data);
}

static ScriptHandle FindScript(std::string_view path)
{
    return AssetManager::Get().Find<Script>(path);
}

static void CheckRunString()
{
    assert(VM::RunString("x = 1 + 1", "=sum"));

    // The state is kept between runs.
    g_reports.clear();
    assert(VM::RunString("require('ffi').C.VM_RunCommand('vm_report ' .. x)", "=report"));
    assert(g_reports == "2,");

    assert(!VM::RunString("x = = 1", "=syntax"));
    assert(!VM::RunString("error('boom')", "=boom"));
}

static void CheckCall()
{
    assert(VM::RunString("function Report(number, flag, text) require('ffi').C.VM_RunCommand('vm_report ' .. number .. ' ' .. tostring(flag) .. ' ' .. text) end", "=report"));

    g_reports.clear();
    const VMValue arguments[] = { 1.5, true, std::string_view("text") };
    assert(VM::Call("Report", arguments));
    assert(g_reports == "1.5,true,text,");

    assert(!VM::Call("Missing"));

    // An error in the function is an error of the call.
    assert(VM::RunString("function Fail() error('boom') end", "=fail"));
    assert(!VM::Call("Fail"));
}

static void CheckRunScript()
{
    g_reports.clear();
    assert(VM::RunScript(FindScript("Scripts/Main.script")));
    assert(g_reports == "7,");

    // A script that does not compile does not load.
    assert(!VM::RunScript(FindScript("Scripts/Broken.script")));

    // One that compiles and fails when it runs does load.
    assert(!VM::RunScript(FindScript("Scripts/Fail.script")));
    assert(AssetManager::Get().Get(FindScript("Scripts/Fail.script")).IsValid());

    // A script the manifest does not list is no asset.
    assert(!FindScript("Scripts/Missing.script").IsValid());
    assert(!VM::RunScript(FindScript("Scripts/Missing.script")));
}

static void CheckRequire()
{
    // A module is the script at its name, with the dots of a nested name as folders,
    // and it runs once.
    g_reports.clear();
    assert(VM::RunString(R"(
        local lib = require('Lib')
        assert(lib.value == 7)
        assert(require('Lib') == lib)
        assert(require('Nested.Util').name == 'util')
        require('ffi').C.VM_RunCommand('vm_report ' .. lib.value)
    )", "=require"));
    assert(g_reports == "7,");

    assert(!VM::RunString("require('NoSuchModule')", "=missing"));
    assert(!VM::RunString("require('Broken')", "=broken"));

    // The searchers that look for files and libraries are gone.
    assert(VM::RunString("assert(#package.loaders == 2)", "=loaders"));
}

// The strings span the pooled size classes and reach the C heap, and the table of them
// grows through every size, so the heap moves blocks between its classes.
static void CheckMemory()
{
    assert(VM::GetMemoryUsed() > 0);
    assert(VM::GetMemoryPeak() >= VM::GetMemoryUsed());

    const size_t used = VM::GetMemoryUsed();

    constexpr int count = 20000;
    double expected = 1000000.0;

    for (int i = 1; i <= count; ++i)
    {
        expected += i % 700 + i;
    }

    g_reports.clear();
    assert(VM::RunString(R"(
        local entries = {}
        for i = 1, 20000 do
            entries[i] = { string.rep('x', i % 700), i }
        end

        local total = #string.rep('y', 1000000)
        for i = 1, 20000 do
            total = total + #entries[i][1] + entries[i][2]
        end

        require('ffi').C.VM_RunCommand('vm_report ' .. total)
    )", "=churn"));
    assert(g_reports == std::to_string(static_cast<long long>(expected)) + ",");
    assert(VM::GetMemoryPeak() >= used + 1000000);

    // What the script let go of is freed, and the heap takes it back. The string table
    // shrinks by half in each cycle, so it takes a few for the memory to settle.
    assert(VM::RunString("for i = 1, 8 do collectgarbage() end", "=collect"));
    assert(VM::GetMemoryUsed() < used + 64 * 1024);
}

// A script that runs past the limit fails with an error, and the VM goes on.
static void CheckMemoryLimit()
{
    VM::SetMemoryLimit(VM::GetMemoryUsed() + 1024 * 1024);
    assert(!VM::RunString("local entries = {} for i = 1, 1e7 do entries[i] = {} end", "=exhaust"));

    VM::SetMemoryLimit(VM_MEMORY_LIMIT);
    assert(VM::RunString("collectgarbage()", "=collect"));

    g_reports.clear();
    assert(VM::RunString("require('ffi').C.VM_RunCommand('vm_report after')", "=after"));
    assert(g_reports == "after,");
}

// Empties both worlds, which releases the components they hold, and starts the count of
// released bodies again.
static void ResetWorlds()
{
    s_large_world->Clear();
    s_small_world->Clear();

    TestBody::destroys = 0;
}

// A script picks the world it works on by name, and what it does there does not reach
// the other.
static void CheckWorlds()
{
    ResetWorlds();

    assert(VM::RunString(R"(
        local ecs = require('ecs')
        local large, small = ecs.World('Large'), ecs.World('Small')

        assert(ecs.World('Large') == large)
        assert(not pcall(ecs.World, 'Missing'))
        assert(not pcall(ecs.World, nil))
        assert(not pcall(large.Component, large, 'Missing'))
        assert(not pcall(large.Component, large, nil))

        -- The same ID in two worlds is two actors.
        local a, b = large:AddActor(), small:AddActor()
        assert(a == 0 and b == 0)

        local Body = large:Component('Body')
        large:AddComponent(a, Body)

        assert(large:HasComponent(a, Body))
        assert(not small:HasComponent(b, 'Body'))
        assert(large:GetActorCount() == 1 and small:GetActorCount() == 1)
        assert(large:GetComponentCount(Body) == 1 and small:GetComponentCount('Body') == 0)

        -- The handle of a component works in its own world only, and says so.
        local ok, message = pcall(small.GetComponent, small, b, Body)
        assert(not ok and message:find('Large') and message:find('Small'))

        -- A component the registration refused is not there.
        assert(not pcall(small.Component, small, 'Wrong'))

        -- The worlds are different sizes.
        for i = 2, 16 do assert(small:AddActor() ~= nil) end
        assert(small:AddActor() == nil)
        assert(small:GetActorCount() == 16)
        assert(large:GetActorCount() == 1)

        -- The math types of the components are what the engine has.
        local ffi = require('ffi')
        assert(ffi.sizeof('Vector2') == 8 and ffi.sizeof('Vector3') == 12 and ffi.sizeof('Vector4') == 16)
        assert(ffi.sizeof('Quaternion') == 16 and ffi.sizeof('LinearColor') == 16)
    )", "=worlds"));

    assert(g_log.find("Wrong is not laid out") != std::string::npos);
}

// A script writes the component in the world, and reads what the world wrote.
static void CheckComponentData()
{
    ResetWorlds();

    assert(VM::RunString(R"(
        local large = require('ecs').World('Large')
        local Body = large:Component('Body')

        local actor = large:AddActor()
        local body = large:AddComponent(actor, Body)

        -- A new component has its default value.
        assert(body.x == 0 and body.flags == 0)

        body.x = 1.5
        body.flags = 7
        assert(large:GetComponent(actor, Body).x == 1.5)
    )", "=data"));

    TestBody& body = s_large_world->GetComponent<TestBody>(0);
    assert(body.x == 1.5f && body.flags == 7);

    body.y = 2.5f;
    assert(VM::RunString("assert(require('ecs').World('Large'):GetComponent(0, 'Body').y == 2.5)", "=read"));
}

// Adding, removing and counting, and what the world releases on the way.
static void CheckAddAndRemove()
{
    ResetWorlds();

    assert(VM::RunString(R"(
        local large = require('ecs').World('Large')
        local Body, Tag = large:Component('Body'), large:Component('Tag')

        local a, b = large:AddActor(), large:AddActor()
        large:AddComponent(a, Body)
        large:AddComponent(b, Body)
        large:AddComponent(a, Tag)

        -- An actor has one of a kind.
        assert(large:AddComponent(a, Body) == nil)

        assert(large:RemoveComponent(a, Body) == true)
        assert(not large:HasComponent(a, Body) and large:GetComponent(a, Body) == nil)
        assert(large:RemoveComponent(a, Body) == false)
        assert(large:RemoveComponent(b, Tag) == false)
        assert(large:HasComponent(a, Tag) and large:HasComponent(b, Body))

        -- Removing an actor takes its components with it.
        large:RemoveActor(b)
        assert(not large:IsValidActor(b) and large:GetActorCount() == 1)
        assert(large:GetComponent(b, Body) == nil and not large:HasComponent(b, Body))
        assert(large:GetComponentCount(Body) == 0 and large:GetComponentCount(Tag) == 1)

        -- The ID goes to the next actor, which starts with no components.
        local c = large:AddActor()
        assert(c == b and not large:HasComponent(c, Body))
        assert(large:AddComponent(c, Body).flags == 0)
        assert(large:GetComponentCount(Body) == 1)
    )", "=remove"));

    // The world released the body of the removed component, and the one of the removed actor.
    assert(TestBody::destroys == 2);

    // The set keeps the position of a removed actor's component, and the count of a script
    // does not include it.
    assert(VM::RunString("require('ecs').World('Large'):RemoveActor(1)", "=stale"));
    assert(s_large_world->GetComponentCount<TestBody>() == 1);
    assert(VM::RunString("assert(require('ecs').World('Large'):GetComponentCount('Body') == 0)", "=exact"));
}

// A set holds as many as its traits say, and a world as many actors as it was sized for.
static void CheckCapacity()
{
    ResetWorlds();

    assert(VM::RunString(R"(
        local large = require('ecs').World('Large')
        local Tiny = large:Component('Tiny')

        local actors = {}
        for i = 1, 5 do actors[i] = large:AddActor() end

        for i = 1, 4 do assert(large:AddComponent(actors[i], Tiny) ~= nil) end
        assert(large:AddComponent(actors[5], Tiny) == nil)

        large:RemoveComponent(actors[1], Tiny)
        assert(large:AddComponent(actors[5], Tiny) ~= nil)
    )", "=capacity"));
}

// Nothing a script passes breaks the world or the debugger.
static void CheckBadInput()
{
    ResetWorlds();

    assert(VM::RunString(R"(
        local ecs = require('ecs')
        local large = ecs.World('Large')
        local Body = large:Component('Body')

        local actor = large:AddActor()
        large:AddComponent(actor, Body)

        for _, bad in ipairs({ 10000, 16000, 99999999, 0xFFFFFFFF, 4294967295 }) do
            assert(not large:IsValidActor(bad))
            assert(large:GetComponent(bad, Body) == nil)
            assert(large:AddComponent(bad, Body) == nil)
            assert(not large:HasComponent(bad, Body))
            assert(not large:RemoveComponent(bad, Body))
            large:RemoveActor(bad)
        end

        -- An actor that was never added, or was removed.
        assert(not large:IsValidActor(5) and large:GetComponent(5, Body) == nil)
        large:RemoveActor(actor)
        large:RemoveActor(actor)
        assert(large:GetComponent(actor, Body) == nil and large:AddComponent(actor, Body) == nil)

        assert(large:GetActorCount() == 0)

        -- A world or a component the bridge is not registered with answers nothing.
        local C = require('ffi').C
        assert(C.VM_AddActor(99) == 0xFFFFFFFF)
        assert(not C.VM_IsValidActor(99, 0) and C.VM_GetActorCount(99) == 0)
        assert(C.VM_GetComponent(99, 0, 0) == nil and C.VM_AddComponent(99, 0, 0) == nil)
        assert(C.VM_GetComponent(0, 0, 99) == nil and C.VM_AddComponent(0, 0, 99) == nil)
        assert(not C.VM_HasComponent(0, 0, 99) and not C.VM_RemoveComponent(0, 0, 99))
        assert(C.VM_GetComponentCount(0, 99) == 0 and C.VM_GetComponentActors(0, 99, nil, 0) == 0)
        assert(C.VM_FindComponent(99, 'Body') == 0xFFFFFFFF)
        C.VM_RemoveActor(99, 0)
    )", "=bad"));
}

// A query gives the actors that have every component, and survives the loop changing the
// world.
static void CheckEach()
{
    ResetWorlds();

    assert(VM::RunString(R"(
        local large = require('ecs').World('Large')
        local Body, Tag = large:Component('Body'), large:Component('Tag')

        -- Actors 0 to 4 have a body, and 0, 2 and 4 a tag.
        local actors = {}
        for i = 1, 5 do
            actors[i] = large:AddActor()
            large:AddComponent(actors[i], Body).flags = i
        end
        for i = 1, 5, 2 do large:AddComponent(actors[i], Tag) end

        local seen = 0
        for actor, body in large:Each(Body) do
            seen = seen + 1
            assert(body.flags == actor + 1)
        end
        assert(seen == 5)

        local both = {}
        for actor, body, tag in large:Each(Body, 'Tag') do
            assert(body ~= nil and tag ~= nil)
            both[#both + 1] = actor
        end
        table.sort(both)
        assert(table.concat(both, ',') == '0,2,4')

        assert(not pcall(large.Each, large))
        for _ in large:Each(large:Component('Tiny')) do error('no actor has one') end

        -- The loop removes the component of an actor and an actor it has not reached.
        local visited = {}
        for actor in large:Each(Body) do
            visited[#visited + 1] = actor
            if actor == 0 then
                large:RemoveComponent(actors[3], Body)
                large:RemoveActor(actors[4])
            end
        end
        assert(table.concat(visited, ',') == '0,1,4')

        -- The loop adds actors, which it does not reach.
        local count = large:GetComponentCount(Body)
        local reached = 0
        for actor in large:Each(Body) do
            reached = reached + 1
            large:AddComponent(large:AddActor(), Body)
        end
        assert(reached == count and large:GetComponentCount(Body) == count * 2)
    )", "=each"));
}

// Clearing the world leaves nothing for a script to find.
static void CheckClear()
{
    assert(VM::RunString("assert(require('ecs').World('Large'):GetActorCount() > 0)", "=before"));

    s_large_world->Clear();

    assert(VM::RunString(R"(
        local large = require('ecs').World('Large')
        assert(large:GetActorCount() == 0 and large:GetComponentCount('Body') == 0)
        assert(not large:IsValidActor(0))
    )", "=after"));
}

// Runs frames until the condition holds, and returns whether it did before a few seconds
// went by. The watcher of the asset manager reports a change from a thread of its own, and
// the reload waits for the file to stay quiet.
static bool RunFramesUntil(const std::function<bool()>& condition)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);

    while (std::chrono::steady_clock::now() < deadline)
    {
        TickScheduler::Run(0.016f);

        if (condition())
        {
            return true;
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    return false;
}

// Runs frames for as long as a reload would take to be seen, and returns once it is clear
// that no reload followed.
static void RunFramesQuietly()
{
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(700);

    while (std::chrono::steady_clock::now() < end)
    {
        TickScheduler::Run(0.016f);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}

// The number of times the text was logged.
static size_t CountLogged(std::string_view text)
{
    size_t count = 0;

    for (size_t at = g_log.find(text); at != std::string::npos; at = g_log.find(text, at + 1))
    {
        ++count;
    }

    return count;
}

// The Update of the scripts is called every frame with the time of the frame, and a frame
// is fine without one.
static void CheckUpdate()
{
    const size_t logged = g_log.size();
    TickScheduler::Run(0.016f);
    assert(g_log.size() == logged);

    g_reports.clear();
    assert(VM::RunString("function Update(dt) require('ffi').C.VM_RunCommand('vm_report update ' .. dt) end", "=update"));
    TickScheduler::Run(0.5f);
    TickScheduler::Run(0.25f);
    assert(g_reports == "update,0.5,update,0.25,");

    // An Update that raises an error is logged once and is not called again.
    assert(VM::RunString("function Update(dt) error('update boom') end", "=boom"));

    for (int frame = 0; frame < 3; ++frame)
    {
        TickScheduler::Run(0.016f);
    }

    assert(CountLogged("update boom") == 1);

    // Running a script stops that from holding, and its Update is the one that is called.
    WriteScript("Scripts/Update.script", "function Update(dt) error('script update boom') end");
    assert(VM::RunScript(FindScript("Scripts/Update.script")));

    for (int frame = 0; frame < 3; ++frame)
    {
        TickScheduler::Run(0.016f);
    }

    assert(CountLogged("script update boom") == 1);

    // So does the script being cooked again, with the error fixed.
    g_reports.clear();
    WriteScript("Scripts/Update.script", "function Update(dt) require('ffi').C.VM_RunCommand('vm_report recovered') end");
    assert(RunFramesUntil([] { return g_reports.find("recovered,") != std::string::npos; }));

    assert(VM::RunString("Update = nil", "=cleared"));
}

// A script that is cooked again while the game runs runs again with its new version, a
// module keeps its table, and a version that does not compile changes nothing.
static void CheckHotReload()
{
    const std::string script_source = "Held = require('ReloadLib') require('ffi').C.VM_RunCommand('vm_report script ' .. Held.value)";

    WriteScript("Scripts/Reload.script", script_source);
    WriteScript("Scripts/ReloadLib.script", "return { value = 1, old = true }");

    g_reports.clear();
    assert(VM::RunScript(FindScript("Scripts/Reload.script")));
    assert(g_reports == "script,1,");

    // Both are cooked again. The module reloads before the script runs, whichever the
    // asset manager reloads first.
    g_reports.clear();
    WriteScript("Scripts/ReloadLib.script", "return { value = 2 }");
    WriteScript("Scripts/Reload.script", script_source + " require('ffi').C.VM_RunCommand('vm_report again')");

    assert(RunFramesUntil([] { return g_reports.find("again,") != std::string::npos; }));
    assert(g_reports.find("script,2,") != std::string::npos);

    // The table the script holds is the one of the module, and has its new fields.
    assert(VM::RunString("assert(Held == require('ReloadLib') and Held.value == 2 and Held.old == nil)", "=held"));

    // A script that does not compile is not loaded, and the version that runs stays.
    g_reports.clear();
    WriteScript("Scripts/Reload.script", "x = = 1");
    RunFramesQuietly();
    assert(g_reports.empty());
    assert(g_log.find("Failed to reload") != std::string::npos);

    // Cooked right again, it runs again.
    WriteScript("Scripts/Reload.script", "require('ffi').C.VM_RunCommand('vm_report fixed')");
    assert(RunFramesUntil([] { return g_reports.find("fixed,") != std::string::npos; }));
}

// Calls each function of the C bridge from a script, which fails if the FFI does not
// find the function in the executable or the declaration does not match it.
static void CheckBridge()
{
    assert(VM::RunString("local C = require('ffi').C C.VM_Log('log') C.VM_LogWarning('warning') C.VM_LogError('error')", "=bridge"));

    g_reports.clear();
    assert(VM::RunString("assert(require('ffi').C.VM_RunCommand('vm_report a b'))", "=command"));
    assert(g_reports == "a,b,");

    assert(VM::RunString("assert(require('ffi').C.VM_RunCommand('vm_value 3.5'))", "=variable"));
    assert(s_cvar_value.Get() == 3.5f);

    assert(VM::RunString("assert(not require('ffi').C.VM_RunCommand('vm_missing'))", "=missing"));
}

int main(int argc, char** argv)
{
    CommandLine::Init(argc, argv);

    s_asset_dir = CommandLine::GetProgramPath().parent_path() / "Assets";

    WriteScript("Scripts/Main.script", "require('ffi').C.VM_RunCommand('vm_report ' .. require('Lib').value)");
    WriteScript("Scripts/Lib.script", "return { value = 7 }");
    WriteScript("Scripts/Nested/Util.script", "return { name = 'util' }");
    WriteScript("Scripts/Broken.script", "x = = 1");
    WriteScript("Scripts/Fail.script", "error('boom')");
    WriteScript("Scripts/Update.script", "");
    WriteScript("Scripts/Reload.script", "");
    WriteScript("Scripts/ReloadLib.script", "");
    WriteManifest({
        "Scripts/Main.script",
        "Scripts/Lib.script",
        "Scripts/Nested/Util.script",
        "Scripts/Broken.script",
        "Scripts/Fail.script",
        "Scripts/Update.script",
        "Scripts/Reload.script",
        "Scripts/ReloadLib.script"
    });

    Log::SetSink(CaptureLog);

    Module::Register(GetCoreModule());
    Module::Register(GetAssetModule());
    Module::Register(GetVMModule());

    s_large_world = std::make_unique<World>();
    s_small_world = std::make_unique<TWorld<16>>();

    VM::RegisterWorld("Large", *s_large_world);
    VM::RegisterWorld("Small", *s_small_world);

    VM::RegisterComponent<TestBody>(*s_large_world, "Body", "float x; float y; float z; uint32_t flags;");
    VM::RegisterComponent<TestTag>(*s_large_world, "Tag", "uint32_t id;");
    VM::RegisterComponent<TestTiny>(*s_large_world, "Tiny", "float value;");

    // The same component in another world shares its declaration. One that is not laid
    // out as its type is refused.
    VM::RegisterComponent<TestBody>(*s_small_world, "Body", "float x; float y; float z; uint32_t flags;");
    VM::RegisterComponent<TestBody>(*s_small_world, "Wrong", "float x;");

    CheckRunString();
    CheckCall();
    CheckRunScript();
    CheckRequire();
    CheckBridge();
    CheckMemory();
    CheckMemoryLimit();
    CheckWorlds();
    CheckComponentData();
    CheckAddAndRemove();
    CheckCapacity();
    CheckBadInput();
    CheckEach();
    CheckClear();
    CheckUpdate();
    CheckHotReload();

    Module::Unregister(GetVMModule());
    Module::Unregister(GetAssetModule());
    Module::Unregister(GetCoreModule());

    assert(g_log.find("[Ensure]") == std::string::npos);

    std::filesystem::remove_all(s_asset_dir);

    return 0;
}
