// The asserts are the test, so they must not compile away in a release build.
#undef NDEBUG

#include <assert.h>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <functional>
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

static std::filesystem::path s_asset_dir;

// A cooked script named after the source it would be cooked from.
static void WriteScript(std::string_view path, std::string_view source)
{
    Script script{ std::filesystem::path(path).replace_extension(".lua").generic_string(), std::string(source) };

    assert(SaveAsset(s_asset_dir / path, script) != SaveResult::Failed);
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
    assert(VM::RunScript(FindScript("Game/Scripts/Main.script")));
    assert(g_reports == "7,");

    // A script that does not compile does not load.
    assert(!VM::RunScript(FindScript("Game/Scripts/Broken.script")));

    // One that compiles and fails when it runs does load.
    assert(!VM::RunScript(FindScript("Game/Scripts/Fail.script")));
    assert(AssetManager::Get().Get(FindScript("Game/Scripts/Fail.script")).IsValid());

    // A script the manifest does not list is no asset.
    assert(!FindScript("Game/Scripts/Missing.script").IsValid());
    assert(!VM::RunScript(FindScript("Game/Scripts/Missing.script")));
}

static void CheckRequire()
{
    // A module is the script at its name under the Scripts of the mount its name starts
    // with, with the dots of a nested name as folders, and it runs once.
    g_reports.clear();
    assert(VM::RunString(R"(
        local lib = require('Game.Lib')
        assert(lib.value == 7)
        assert(require('Game.Lib') == lib)
        assert(require('Game.Nested.Util').name == 'util')
        require('ffi').C.VM_RunCommand('vm_report ' .. lib.value)
    )", "=require"));
    assert(g_reports == "7,");

    assert(!VM::RunString("require('Game.NoSuchModule')", "=missing"));
    assert(!VM::RunString("require('Game.Broken')", "=broken"));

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
    assert(VM::RunString("Update = nil", "=cleared"));

    // The Update of a script is the script's, and the globals of the VM have none of it. It
    // is logged once as well, and not called again.
    WriteScript("Game/Scripts/Update.script", "function Update(dt) error('script update boom') end");
    assert(VM::RunScript(FindScript("Game/Scripts/Update.script")));
    assert(VM::RunString("assert(Update == nil)", "=none"));

    for (int frame = 0; frame < 3; ++frame)
    {
        TickScheduler::Run(0.016f);
    }

    assert(CountLogged("script update boom") == 1);

    // The script being cooked again, with the error fixed, calls its Update again.
    g_reports.clear();
    WriteScript("Game/Scripts/Update.script", "function Update(dt) require('ffi').C.VM_RunCommand('vm_report recovered') end");
    assert(RunFramesUntil([] { return g_reports.find("recovered,") != std::string::npos; }));

    // A script drops its Update by leaving it undefined.
    g_reports.clear();
    WriteScript("Game/Scripts/Update.script", "Update = nil require('ffi').C.VM_RunCommand('vm_report dropped')");
    assert(RunFramesUntil([] { return g_reports.find("dropped,") != std::string::npos; }));

    g_reports.clear();
    TickScheduler::Run(0.016f);
    assert(g_reports.empty());
}

// A script that is cooked again while the game runs runs again with its new version, a
// module keeps its table, and a version that does not compile changes nothing.
static void CheckHotReload()
{
    const std::string script_source = "Held = require('Game.ReloadLib') require('ffi').C.VM_RunCommand('vm_report script ' .. Held.value)";

    WriteScript("Game/Scripts/Reload.script", script_source);
    WriteScript("Game/Scripts/ReloadLib.script", "return { value = 1, old = true }");

    g_reports.clear();
    assert(VM::RunScript(FindScript("Game/Scripts/Reload.script")));
    assert(g_reports == "script,1,");

    // Both are cooked again. The module reloads before the script runs, whichever the
    // asset manager reloads first.
    g_reports.clear();
    WriteScript("Game/Scripts/ReloadLib.script", "return { value = 2 }");
    // The table the script holds is the one of the module, and has its new fields.
    WriteScript("Game/Scripts/Reload.script", script_source + " require('ffi').C.VM_RunCommand('vm_report again ' .. tostring(Held == require('Game.ReloadLib') and Held.value == 2 and Held.old == nil))");

    assert(RunFramesUntil([] { return g_reports.find("again,") != std::string::npos; }));
    assert(g_reports.find("script,2,") != std::string::npos);
    assert(g_reports.find("again,true,") != std::string::npos);

    // A script that does not compile is not loaded, and the version that runs stays.
    g_reports.clear();
    WriteScript("Game/Scripts/Reload.script", "x = = 1");
    RunFramesQuietly();
    assert(g_reports.empty());
    assert(g_log.find("Failed to reload") != std::string::npos);

    // Cooked right again, it runs again.
    WriteScript("Game/Scripts/Reload.script", "require('ffi').C.VM_RunCommand('vm_report fixed')");
    assert(RunFramesUntil([] { return g_reports.find("fixed,") != std::string::npos; }));
}

// Scripts have globals of their own, each has its own Update, and one that fails or is
// cooked again leaves the others as they were. It runs last, as the Update of these are
// called by every frame after it.
static void CheckEnvironments()
{
    assert(VM::RunScript(FindScript("Game/Scripts/Failing.script")));
    assert(VM::RunScript(FindScript("Game/Scripts/First.script")));
    assert(VM::RunScript(FindScript("Game/Scripts/Second.script")));

    // What a script defines is its, and the globals of the VM have none of it.
    assert(VM::RunString("assert(Runs == nil and Update == nil)", "=globals"));

    // Each Update is called in the order the scripts were run in, and the one that failed
    // is logged once and then left out.
    g_reports.clear();
    TickScheduler::Run(0.1f);
    TickScheduler::Run(0.1f);
    assert(g_reports == "first1,second,first1,second,");
    assert(CountLogged("failing boom") == 1);

    // A script that runs again keeps its globals.
    assert(VM::RunScript(FindScript("Game/Scripts/First.script")));

    g_reports.clear();
    TickScheduler::Run(0.1f);
    assert(g_reports == "first2,second,");

    // One that is cooked again has the new Update, and the other has the old.
    g_reports.clear();
    WriteScript("Game/Scripts/Second.script", "function Update(dt) require('ffi').C.VM_RunCommand('vm_report newer') end");
    assert(RunFramesUntil([] { return g_reports.find("newer,") != std::string::npos; }));

    g_reports.clear();
    TickScheduler::Run(0.1f);
    assert(g_reports == "first2,newer,");
}

// CallScripts calls the function of every script that has it, in the order they ran, past one
// that fails.
static void CheckCallScripts()
{
    assert(VM::RunScript(FindScript("Game/Scripts/CallA.script")));
    assert(VM::RunScript(FindScript("Game/Scripts/CallFail.script")));
    assert(VM::RunScript(FindScript("Game/Scripts/CallB.script")));

    g_reports.clear();
    const VMValue arguments[] = { std::string_view("x"), 2.0 };
    assert(!VM::CallScripts("OnCall", arguments));
    assert(g_reports == "callax2,callbx2,");
    assert(CountLogged("call boom") == 1);

    assert(VM::CallScripts("NoneDefineThis"));
}

// A script's Init is called once when it first runs, before its Update, and its Shutdown is
// called when the VM shuts down, which CheckShutdown sees. It runs after CheckEnvironments.
static void CheckInit()
{
    // Init is called once, after the chunk, and can define the Update. The Init that fails is logged.
    g_reports.clear();
    assert(VM::RunScript(FindScript("Game/Scripts/LifeA.script")));
    assert(g_reports == "chunka,inita,");

    assert(VM::RunScript(FindScript("Game/Scripts/LifeFail.script")));
    assert(CountLogged("init boom") == 1);

    // A script that runs again is not initialized again.
    g_reports.clear();
    assert(VM::RunScript(FindScript("Game/Scripts/LifeA.script")));
    assert(g_reports == "chunka,");

    // Init was called before the Update was read, so the Update it defined is called.
    g_reports.clear();
    TickScheduler::Run(0.1f);
    assert(g_reports.find("updatea,") != std::string::npos);

    // A chunk that fails is not initialized.
    g_reports.clear();
    assert(!VM::RunScript(FindScript("Game/Scripts/LifeBroken.script")));
    assert(g_reports.empty());

    assert(VM::RunScript(FindScript("Game/Scripts/LifeB.script")));
}

// The assets of the game from a script: found by path, loaded in the call or in the background, and
// kept loaded for as long as they are retained.
static void CheckAssets()
{
    AssetManager& asset_manager = AssetManager::Get();
    const AssetId plain = HashName("Game/Scripts/Plain.script");
    const AssetId background = HashName("Game/Scripts/PlainAsync.script");

    assert(asset_manager.GetState(plain) == AssetState::Unloaded);

    assert(VM::RunString(R"(
        plain = FindAsset('Game/Scripts/Plain.script')
        assert(plain ~= nil)
        assert(FindAsset('Game/Scripts/NoSuch.script') == nil)
        assert(GetAssetState(plain) == AssetState.Unloaded)
        assert(GetAssetState(0x1234ULL) == AssetState.Missing)
        assert(LoadAsset(plain))
        assert(GetAssetState(plain) == AssetState.Loaded)
        assert(not LoadAsset(0x1234ULL))
        RetainAsset(plain)
    )", "=assets"));

    // What a script retains stays loaded, and what it let go of is free to unload. A release
    // that has no retain is ignored.
    asset_manager.UnloadUnused();
    assert(asset_manager.GetState(plain) == AssetState::Loaded);

    assert(VM::RunString("ReleaseAsset(plain) ReleaseAsset(plain)", "=release"));
    asset_manager.UnloadUnused();
    assert(asset_manager.GetState(plain) == AssetState::Unloaded);

    // A load in the background is in progress when the call returns, and the script reads when it is done.
    assert(VM::RunString(R"(
        background = FindAsset('Game/Scripts/PlainAsync.script')
        LoadAssetAsync(background)
        RetainAsset(background)
        RetainAsset(background)
        assert(GetAssetState(background) == AssetState.Loading)
    )", "=background"));
    assert(RunFramesUntil([&] { return asset_manager.GetState(background) == AssetState::Loaded; }));

    // The VM lets go of the pins that are left as it shuts down.
    asset_manager.UnloadUnused();
    assert(asset_manager.GetState(background) == AssetState::Loaded);

    ReleaseRetainedAssets();
    asset_manager.UnloadUnused();
    assert(asset_manager.GetState(background) == AssetState::Unloaded);
}

// The messages sent to the console are queued for a script while the queue is on, the oldest
// first, and the queue keeps the most recent ones.
static void CheckLogQueue()
{
    Log::Printf(Log::Sinks::Console, "before the queue");

    assert(VM::RunString("SetConsoleQueue(true) assert(PopConsoleMessage() == nil)", "=queue"));

    Log::Printf(Log::Sinks::Console, "queued %d", 1);
    Log::Printf(Log::Sinks::Terminal, "terminal only");
    Log::Printf(Log::Sinks::Terminal | Log::Sinks::Console, "both\nlines");

    assert(VM::RunString(R"(
        local message, level, time = PopConsoleMessage()
        assert(message == 'queued 1' and level == LogLevel.Info)
        assert(time >= 0 and time <= GetLogTime())

        local later
        message, level, later = PopConsoleMessage()
        assert(message == 'both\nlines')
        assert(later >= time and later <= GetLogTime())
        assert(PopConsoleMessage() == nil)
    )", "=pop"));

    for (int index = 0; index < 300; ++index)
    {
        Log::Printf(Log::Sinks::Console, "m%d", index);
    }

    assert(VM::RunString(R"(
        local count = 0
        local first = PopConsoleMessage()
        assert(first == 'm44')

        while PopConsoleMessage() do count = count + 1 end
        assert(count == 255)

        SetConsoleQueue(false)
    )", "=cap"));

    Log::Printf(Log::Sinks::Console, "after the queue");
    assert(VM::RunString("assert(PopConsoleMessage() == nil)", "=off"));
}

// PreUpdate runs every frame in the PreSimulation stage, before the Update of the scripts, and
// one that fails stops as an Update does.
static void CheckPreUpdate()
{
    assert(VM::RunScript(FindScript("Game/Scripts/Pre.script")));
    assert(VM::RunScript(FindScript("Game/Scripts/PreFail.script")));

    g_reports.clear();
    TickScheduler::Run(0.1f);

    const size_t pre = g_reports.find("pre,");
    assert(pre != std::string::npos && pre < g_reports.find("update,"));
    assert(CountLogged("pre boom") == 1);

    g_reports.clear();
    TickScheduler::Run(0.1f);
    assert(g_reports.find("pre,") != std::string::npos);
    assert(CountLogged("pre boom") == 1);
}

// The VM has shut down: Shutdown was called for each script in the reverse of the order they
// were run in, and the one that failed did not stop the others.
static void CheckShutdown()
{
    assert(g_reports.find("shutdownb,shutdowna,") != std::string::npos);
    assert(CountLogged("shutdown boom") == 1);
    assert(g_reports.find("shutdownbroken") == std::string::npos);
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

    // A variable is set by name, and a command is not one.
    assert(VM::RunString("assert(require('ffi').C.VM_SetVariable('vm_value 4.5'))", "=set"));
    assert(s_cvar_value.Get() == 4.5f);
    assert(VM::RunString("assert(not require('ffi').C.VM_SetVariable('vm_report a'))", "=notvariable"));

    // A variable's value is read by name, ignoring case, and a name that is none has no value.
    assert(VM::RunString(
        "local ffi = require('ffi') local buffer = ffi.new('char[32]') "
        "assert(ffi.C.VM_GetVariableValue('VM_Value', buffer, 32)) assert(ffi.string(buffer) == '4.5') "
        "assert(not ffi.C.VM_GetVariableValue('vm_missing', buffer, 32))", "=value"));

    assert(VM::RunString("require('ffi').C.VM_LogTerminal('terminal')", "=terminal"));
}

int main(int argc, char** argv)
{
    CommandLine::Init(argc, argv);

    s_asset_dir = CommandLine::GetProgramPath().parent_path() / "Assets";

    WriteScript("Game/Scripts/Main.script", "require('ffi').C.VM_RunCommand('vm_report ' .. require('Game.Lib').value)");
    WriteScript("Game/Scripts/Lib.script", "return { value = 7 }");
    WriteScript("Game/Scripts/Nested/Util.script", "return { name = 'util' }");
    WriteScript("Game/Scripts/Broken.script", "x = = 1");
    WriteScript("Game/Scripts/Fail.script", "error('boom')");
    WriteScript("Game/Scripts/Update.script", "");
    WriteScript("Game/Scripts/Reload.script", "");
    WriteScript("Game/Scripts/ReloadLib.script", "");
    WriteScript("Game/Scripts/Failing.script", "function Update(dt) error('failing boom') end");
    WriteScript("Game/Scripts/First.script", "Runs = (Runs or 0) + 1 function Update(dt) require('ffi').C.VM_RunCommand('vm_report first' .. Runs) end");
    WriteScript("Game/Scripts/Second.script", "function Update(dt) require('ffi').C.VM_RunCommand('vm_report second') end");
    WriteScript("Game/Scripts/LifeA.script", R"(
        local C = require('ffi').C
        C.VM_RunCommand('vm_report chunka')
        function Init() C.VM_RunCommand('vm_report inita') function Update(dt) C.VM_RunCommand('vm_report updatea') end end
        function Shutdown() C.VM_RunCommand('vm_report shutdowna') end
    )");
    WriteScript("Game/Scripts/Plain.script", "");
    WriteScript("Game/Scripts/CallA.script", "function OnCall(a, b) require('ffi').C.VM_RunCommand('vm_report calla' .. a .. b) end");
    WriteScript("Game/Scripts/CallFail.script", "function OnCall(a, b) error('call boom') end");
    WriteScript("Game/Scripts/CallB.script", "function OnCall(a, b) require('ffi').C.VM_RunCommand('vm_report callb' .. a .. b) end");
    WriteScript("Game/Scripts/PlainAsync.script", "");
    WriteScript("Game/Scripts/Pre.script", R"(
        local C = require('ffi').C
        function PreUpdate(dt) C.VM_RunCommand('vm_report pre') end
        function Update(dt) C.VM_RunCommand('vm_report update') end
    )");
    WriteScript("Game/Scripts/PreFail.script", "function PreUpdate(dt) error('pre boom') end");
    WriteScript("Game/Scripts/LifeB.script", "function Shutdown() require('ffi').C.VM_RunCommand('vm_report shutdownb') end");
    WriteScript("Game/Scripts/LifeFail.script", "function Init() error('init boom') end function Shutdown() error('shutdown boom') end");
    WriteScript("Game/Scripts/LifeBroken.script", "error('chunk boom') function Init() require('ffi').C.VM_RunCommand('vm_report initbroken') end function Shutdown() require('ffi').C.VM_RunCommand('vm_report shutdownbroken') end");
    const std::string scripts[] = {
        "Game/Scripts/Plain.script",
        "Game/Scripts/PlainAsync.script",
        "Game/Scripts/Pre.script",
        "Game/Scripts/PreFail.script",
        "Game/Scripts/LifeA.script",
        "Game/Scripts/LifeB.script",
        "Game/Scripts/LifeFail.script",
        "Game/Scripts/LifeBroken.script",
        "Game/Scripts/Main.script",
        "Game/Scripts/Lib.script",
        "Game/Scripts/Nested/Util.script",
        "Game/Scripts/Broken.script",
        "Game/Scripts/Fail.script",
        "Game/Scripts/Update.script",
        "Game/Scripts/Reload.script",
        "Game/Scripts/ReloadLib.script",
        "Game/Scripts/Failing.script",
        "Game/Scripts/First.script",
        "Game/Scripts/Second.script",
        "Game/Scripts/CallA.script",
        "Game/Scripts/CallFail.script",
        "Game/Scripts/CallB.script"
    };
    std::string manifest_error;
    assert(SaveRegistry(s_asset_dir, scripts, manifest_error) != SaveResult::Failed);

    Log::SetSink(CaptureLog);

    Module::Register(Module::GetModule("CoreModule"));
    Module::Register(Module::GetModule("AssetModule"));
    AssetManager::Get().MountCooked(false);
    Module::Register(Module::GetModule("VMModule"));

    CheckRunString();
    CheckCall();
    CheckRunScript();
    CheckRequire();
    CheckBridge();
    CheckMemory();
    CheckMemoryLimit();
    CheckUpdate();
    CheckHotReload();
    CheckEnvironments();
    CheckInit();
    CheckCallScripts();
    CheckAssets();
    CheckLogQueue();
    CheckPreUpdate();

    g_reports.clear();
    Module::Unregister(Module::GetModule("VMModule"));
    CheckShutdown();

    Module::Unregister(Module::GetModule("AssetModule"));
    Module::Unregister(Module::GetModule("CoreModule"));

    assert(g_log.find("[Ensure]") == std::string::npos);

    std::filesystem::remove_all(s_asset_dir);

    return 0;
}
