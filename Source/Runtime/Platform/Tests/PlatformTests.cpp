// The asserts are the test, so they must not compile away in a release build.
#undef NDEBUG

#include <assert.h>
#include <cmath>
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
#include <Input/Input.hpp>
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

static std::filesystem::path s_asset_dir;

// Capturing a device from a script reaches the input, and a context or a device that is not one
// of the enum is ignored. The captures end with the frame.
static void CheckCapture()
{
    assert(VM::RunString("Capture(Context.UI, Device.Keyboard) Capture(Context.Game, Device.Mouse) Capture(7, 0) Capture(0, 9)", "=capture"));
    assert(VM::RunString("assert(not IsKeyDown(Key.A, nil, Context.Game) and not IsButtonDown(Button.Left, Context.Game))", "=captured"));
}

// The gamepads read as one, at rest within their deadzones, with the triggers and the directions of
// the sticks as buttons past the press point.
static void CheckGamepad()
{
    using Input::Internal::GamepadState;

    Input::Internal::PostUpdate(0.0f);

    GamepadState first;
    first.buttons[static_cast<size_t>(GamepadButton::A) - 1] = true;
    first.axes = { 0.1f, 0.1f, 0.0f, 0.0f, 0.05f, 1.0f };

    GamepadState second;
    second.axes = { -1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f };

    const GamepadState both[] = { first, second };
    Input::Internal::HandleGamepads(both);

    assert(Input::IsGamepadConnected());
    assert(Input::IsGamepadButtonPressed(GamepadButton::A) && Input::IsGamepadButtonDown(GamepadButton::A));
    assert(Input::GetGamepadAxis(GamepadAxis::LeftX) == -1.0f && Input::GetGamepadAxis(GamepadAxis::LeftY) == 0.0f);
    assert(Input::GetGamepadAxis(GamepadAxis::LeftTrigger) == 0.0f && Input::GetGamepadAxis(GamepadAxis::RightTrigger) == 1.0f);
    assert(Input::IsGamepadButtonDown(GamepadButton::LeftStickLeft) && !Input::IsGamepadButtonDown(GamepadButton::LeftStickRight));
    assert(Input::GetGamepadButtonValue(GamepadButton::LeftStickLeft) == 1.0f && Input::GetGamepadButtonValue(GamepadButton::A) == 1.0f);
    assert(VM::RunString("assert(IsGamepadButtonDown(GamepadButton.RightTrigger) and GetGamepadAxis(GamepadAxis.LeftX) == -1)", "=gamepad"));
    assert(VM::RunString("assert(not IsGamepadButtonDown(99) and GetGamepadAxis(99) == 0 and GetGamepadButtonValue(99) == 0)", "=unknown"));
    Input::Internal::PostUpdate(0.0f);

    // Past the deadzone the value starts from 0, so 0.6 of the way from its edge reads 0.6.
    GamepadState tilted;
    tilted.axes = { 0.0f, 0.24f + 0.76f * 0.6f, 0.0f, 0.0f, 0.0f, 0.0f };
    Input::Internal::HandleGamepads({ &tilted, 1 });

    assert(std::fabs(Input::GetGamepadAxis(GamepadAxis::LeftY) - 0.6f) < 1e-5f && Input::IsGamepadButtonPressed(GamepadButton::LeftStickUp));
    assert(Input::IsGamepadButtonReleased(GamepadButton::A) && Input::IsGamepadButtonReleased(GamepadButton::RightTrigger));

    Input::Capture(Input::Context::UI, Input::Device::Gamepad);
    assert(Input::GetGamepadAxis(GamepadAxis::LeftY) == 0.0f && !Input::IsGamepadButtonDown(GamepadButton::LeftStickUp));
    assert(Input::IsGamepadButtonDown(GamepadButton::LeftStickUp, Input::Context::UI));

    Input::Internal::HandleGamepads({});
    Input::Internal::PostUpdate(0.0f);
    assert(!Input::IsGamepadConnected() && !Input::IsGamepadButtonDown(GamepadButton::LeftStickUp));
}

int main(int argc, char** argv)
{
    CommandLine::Init(argc, argv);

    s_asset_dir = CommandLine::GetProgramPath().parent_path() / "Assets";

    // The asset manager mounts the manifest at start, and the test cooks an empty one.
    std::string manifest_error;
    assert(SaveRegistry(s_asset_dir, {}, manifest_error) != SaveResult::Failed);

    Log::SetSink(CaptureLog);

    // The platform comes up before the VM, as it does in the game.
    Module::Register(Module::GetModule("CoreModule"));
    Module::Register(Module::GetModule("PlatformModule"));
    Module::Register(Module::GetModule("AssetModule"));
    AssetManager::Get().MountCooked(false);
    Module::Register(Module::GetModule("VMModule"));

    CheckCapture();
    CheckGamepad();

    Module::Unregister(Module::GetModule("VMModule"));
    Module::Unregister(Module::GetModule("AssetModule"));
    Module::Unregister(Module::GetModule("PlatformModule"));
    Module::Unregister(Module::GetModule("CoreModule"));

    assert(g_log.find("[Ensure]") == std::string::npos);

    std::filesystem::remove_all(s_asset_dir);

    return 0;
}
