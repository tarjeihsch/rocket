// The asserts are the test, so they must not compile away in a release build.
#undef NDEBUG

#include <assert.h>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

#include <Utils/File.h>

#include <Archive.h>
#include <Asset.h>
#include <CommandLine.h>
#include <CoreModule.h>
#include <Hash.h>
#include <Log.h>
#include <Module.h>
#include <Platform.h>
#include <VM.h>

// Everything that was logged, to see that shutting the VM down did not report a leak.
// A failed ensure only logs in a release build.
static std::string g_log;

static void CaptureLog(Log::Level level, const char* message)
{
    g_log += message;
    std::fputs(message, level == Log::Level::Info ? stdout : stderr);
}

// 'MNFT' read as a little-endian u32, as AssetManager mounts it.
static constexpr u32 ManifestMagic = 0x54464E4Du;
static constexpr u32 ManifestVersion = 1;

static std::filesystem::path s_asset_dir;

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

// Capturing a device from a script reaches the input, and a context or a device that is not one
// of the enum is ignored. The captures end with the frame.
static void CheckCapture()
{
    assert(VM::RunString("Capture(Context.UI, Device.Keyboard) Capture(Context.Game, Device.Mouse) Capture(7, 0) Capture(0, 9)", "=capture"));
    assert(VM::RunString("assert(not IsKeyDown(Key.A, nil, Context.Game) and not IsButtonDown(Button.Left, Context.Game))", "=captured"));
}

int main(int argc, char** argv)
{
    CommandLine::Init(argc, argv);

    s_asset_dir = CommandLine::GetProgramPath().parent_path() / "Assets";

    // The asset manager mounts the manifest at start, and the test cooks an empty one.
    std::filesystem::create_directories(s_asset_dir);
    WriteManifest({});

    Log::SetSink(CaptureLog);

    // The platform comes up before the VM, as it does in the game.
    Module::Register(GetCoreModule());
    Module::Register(GetPlatformModule());
    Module::Register(GetAssetModule());
    Module::Register(GetVMModule());

    CheckCapture();

    Module::Unregister(GetVMModule());
    Module::Unregister(GetAssetModule());
    Module::Unregister(GetPlatformModule());
    Module::Unregister(GetCoreModule());

    assert(g_log.find("[Ensure]") == std::string::npos);

    std::filesystem::remove_all(s_asset_dir);

    return 0;
}
