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

// Lets go of what a check held, and ends the frame, so the next one starts with no input.
static void ResetInput()
{
    for (const Key key : { Key::W, Key::S, Key::LeftCtrl, Key::LeftShift })
    {
        Input::Internal::HandleKeyUp(key);
    }

    for (const Button button : { Button::Left, Button::Right })
    {
        Input::Internal::HandleButtonUpEvent(button);
    }

    Input::Internal::PostUpdate(0.0f);
}

// Gives the scripts the value of an enum of the engine, to compare the module with.
static void SetGlobal(const char* name, u32 value)
{
    assert(VM::RunString(std::string(name) + " = " + std::to_string(value), "=global"));
}

// The module holds the values of the enums by name, as the engine has them.
static void CheckConstants()
{
    SetGlobal("KeyUnknown", static_cast<u32>(Key::Unknown));
    SetGlobal("KeyW", static_cast<u32>(Key::W));
    SetGlobal("KeySpace", static_cast<u32>(Key::Space));
    SetGlobal("KeyF12", static_cast<u32>(Key::F12));
    SetGlobal("ButtonLeft", static_cast<u32>(Button::Left));
    SetGlobal("ButtonX2", static_cast<u32>(Button::X2));
    SetGlobal("ModifierCtrl", static_cast<u32>(Input::ModifierKey::Ctrl));
    SetGlobal("ModifierShift", static_cast<u32>(Input::ModifierKey::Shift));
    SetGlobal("ModifierAlt", static_cast<u32>(Input::ModifierKey::Alt));
    SetGlobal("ContextUI", static_cast<u32>(Input::Context::UI));
    SetGlobal("ContextGame", static_cast<u32>(Input::Context::Game));

    assert(VM::RunString(R"(
        local input = require('input')

        assert(input.Key.Unknown == KeyUnknown and input.Key.W == KeyW)
        assert(input.Key.Space == KeySpace and input.Key.F12 == KeyF12)
        assert(input.Button.Left == ButtonLeft and input.Button.X2 == ButtonX2)
        assert(input.Modifier.None == 0 and input.Modifier.Ctrl == ModifierCtrl)
        assert(input.Modifier.Shift == ModifierShift and input.Modifier.Alt == ModifierAlt)
        assert(input.Context.UI == ContextUI and input.Context.Game == ContextGame)

        -- A name the engine does not have is not there.
        assert(input.Key.Nothing == nil)

        -- The module is the same one for every script.
        assert(require('input') == input)
    )", "=constants"));
}

// The cursor, how far it moved, and the wheel.
static void CheckAxes()
{
    ResetInput();

    Input::Internal::HandleMoveEvent(Vector2(10.0f, 20.0f));
    Input::Internal::HandleMoveDeltaEvent(Vector2(3.0f, -4.0f));
    Input::Internal::HandleScrollEvent(Vector2(0.0f, 2.0f));

    assert(VM::RunString(R"(
        local input = require('input')

        local x, y = input.GetAxis2D()
        assert(x == 10 and y == 20)

        x, y = input.GetAxis2DDelta()
        assert(x == 3 and y == -4)

        assert(input.GetMouseWheelDelta() == 2)
    )", "=axes"));

    // The frame ends, and the move and the wheel with it, and the cursor stays.
    Input::Internal::PostUpdate(0.0f);

    assert(VM::RunString(R"(
        local input = require('input')

        local x, y = input.GetAxis2D()
        assert(x == 10 and y == 20)

        x, y = input.GetAxis2DDelta()
        assert(x == 0 and y == 0)

        assert(input.GetMouseWheelDelta() == 0)
    )", "=frame"));
}

// A key goes down, is held, and goes up, and the script sees each of them in its frame.
static void CheckKeys()
{
    ResetInput();

    Input::Internal::HandleKeyDown(Key::W, false);

    assert(VM::RunString(R"(
        local input = require('input')
        local W, S = input.Key.W, input.Key.S

        assert(input.IsKeyDown(W) and input.IsKeyPressed(W) and not input.IsKeyReleased(W))
        assert(not input.IsKeyDown(S) and not input.IsKeyPressed(S))
    )", "=down"));

    // The frame ends with the key down, which is half a second of holding it.
    Input::Internal::PostUpdate(0.5f);

    assert(VM::RunString(R"(
        local input = require('input')
        local W = input.Key.W

        assert(input.IsKeyDown(W) and not input.IsKeyPressed(W))
        assert(input.GetKeyHoldTime(W) == 0.5)
        assert(input.IsKeyHeldFor(W, 0.4) and not input.IsKeyHeldFor(W, 0.6))
    )", "=held"));

    Input::Internal::HandleKeyUp(Key::W);

    assert(VM::RunString(R"(
        local input = require('input')
        local W = input.Key.W

        assert(not input.IsKeyDown(W) and input.IsKeyReleased(W))
        assert(input.GetKeyHoldTime(W) == 0 and not input.IsKeyHeldFor(W, 0.1))
    )", "=up"));
}

// A key with the modifiers held, and only those, and the calls that ignore them.
static void CheckModifiers()
{
    ResetInput();

    Input::Internal::HandleKeyDown(Key::LeftCtrl, false);
    Input::Internal::HandleKeyDown(Key::S, false);

    assert(VM::RunString(R"(
        local input = require('input')
        local S, Ctrl, Shift = input.Key.S, input.Modifier.Ctrl, input.Modifier.Shift

        assert(input.GetModifiers() == Ctrl)
        assert(input.IsModifierDown(Ctrl) and not input.IsModifierDown(bit.bor(Ctrl, Shift)))

        -- Without modifiers the key is the key, whatever else is held.
        assert(input.IsKeyDown(S) and input.IsKeyPressed(S))

        -- With them, those are held and no others.
        assert(input.IsKeyDown(S, Ctrl) and input.IsKeyPressed(S, Ctrl))
        assert(not input.IsKeyDown(S, bit.bor(Ctrl, Shift)) and not input.IsKeyPressed(S, bit.bor(Ctrl, Shift)))
        assert(not input.IsKeyDown(S, input.Modifier.None))
        assert(not input.IsKeyReleased(S, Ctrl))
    )", "=modifiers"));

    // A key is released in the frame after the one it was down in.
    Input::Internal::PostUpdate(0.0f);
    Input::Internal::HandleKeyUp(Key::S);

    assert(VM::RunString(R"(
        local input = require('input')
        local S, Ctrl = input.Key.S, input.Modifier.Ctrl

        assert(input.IsKeyReleased(S, Ctrl) and not input.IsKeyReleased(S, input.Modifier.Shift))
    )", "=released"));
}

static void CheckButtons()
{
    ResetInput();

    Input::Internal::HandleButtonDownEvent(Button::Left, false);

    assert(VM::RunString(R"(
        local input = require('input')
        local Left, Right = input.Button.Left, input.Button.Right

        assert(input.IsButtonDown(Left) and input.IsButtonPressed(Left) and not input.IsButtonReleased(Left))
        assert(not input.IsButtonDown(Right))
    )", "=button"));

    // The frame ends with the button down, which is half a second of holding it.
    Input::Internal::PostUpdate(0.5f);

    assert(VM::RunString(R"(
        local input = require('input')
        local Left = input.Button.Left

        assert(input.IsButtonDown(Left) and not input.IsButtonPressed(Left))
        assert(input.GetButtonHoldTime(Left) == 0.5)
        assert(input.IsButtonHeldFor(Left, 0.4) and not input.IsButtonHeldFor(Left, 0.6))
    )", "=held"));

    Input::Internal::HandleButtonUpEvent(Button::Left);

    assert(VM::RunString(R"(
        local input = require('input')
        local Left = input.Button.Left

        assert(not input.IsButtonDown(Left) and input.IsButtonReleased(Left))
        assert(input.GetButtonHoldTime(Left) == 0 and not input.IsButtonHeldFor(Left, 0.1))
    )", "=released"));
}

// The text typed in a frame, as the UTF-8 it came in.
static void CheckText()
{
    ResetInput();

    Input::Internal::HandleTextInput("h\xC3\xA9llo");

    assert(VM::RunString(R"(
        local input = require('input')

        assert(input.GetTextInput() == 'h\195\169llo')
    )", "=text"));

    Input::Internal::PostUpdate(0.0f);

    assert(VM::RunString("assert(require('input').GetTextInput() == '')", "=cleared"));
}

// A context that captures a device hides it from the contexts after it, and a script can
// read as any of them.
static void CheckContexts()
{
    ResetInput();

    Input::Capture(Input::Context::UI, Input::Device::Keyboard);
    Input::Internal::HandleKeyDown(Key::W, false);
    Input::Internal::HandleTextInput("a");

    assert(VM::RunString(R"(
        local input = require('input')
        local W, UI = input.Key.W, input.Context.UI

        assert(not input.IsKeyDown(W) and input.IsKeyDown(W, nil, UI))
        assert(input.GetTextInput() == '' and input.GetTextInput(UI) == 'a')
        assert(not input.IsKeyHeldFor(W, 0) and input.IsKeyHeldFor(W, 0, UI))
    )", "=contexts"));

    Input::Internal::PostUpdate(0.0f);

    // The capture ends with the frame.
    assert(VM::RunString("assert(require('input').IsKeyDown(require('input').Key.W))", "=released"));
}

// Nothing a script passes breaks the input or the debugger.
static void CheckBadInput()
{
    ResetInput();

    assert(VM::RunString(R"(
        local input = require('input')
        local C = require('ffi').C

        -- A key or a button that is not one of the engine's is a key that is up.
        for _, bad in ipairs({ 100, 255, 256, 1000, 0xFFFFFFFF }) do
            assert(not C.Input_IsKeyDown(bad, 1) and not C.Input_IsKeyPressed(bad, 1) and not C.Input_IsKeyReleased(bad, 1))
            assert(not C.Input_IsKeyDownWith(bad, 0, 1) and not C.Input_IsKeyHeldFor(bad, 0, 1))
            assert(C.Input_GetKeyHoldTime(bad, 1) == 0)
        end

        for _, bad in ipairs({ 6, 8, 255, 1000, 0xFFFFFFFF }) do
            assert(not C.Input_IsButtonDown(bad, 1) and not C.Input_IsButtonPressed(bad, 1) and not C.Input_IsButtonReleased(bad, 1))
            assert(not C.Input_IsButtonHeldFor(bad, 0, 1))
            assert(C.Input_GetButtonHoldTime(bad, 1) == 0)
        end

        -- A context that is not one of the engine's reads nothing.
        assert(not C.Input_IsKeyDown(input.Key.W, 9))

        -- A group or an index with nothing in it.
        local name = require('ffi').new('const char*[1]')
        local value = require('ffi').new('uint32_t[1]')
        assert(not C.Input_GetConstant(9, 0, name, value) and not C.Input_GetConstant(0, 1000, name, value))

        -- A name that is not there is an error of the script, not of the engine.
        assert(not pcall(input.IsKeyDown, input.Key.Nothing))
    )", "=bad"));
}

int main(int argc, char** argv)
{
    CommandLine::Init(argc, argv);

    s_asset_dir = CommandLine::GetProgramPath().parent_path() / "Assets";

    // The asset manager mounts the manifest at start, and the test cooks an empty one.
    std::filesystem::create_directories(s_asset_dir);
    WriteManifest({});

    Log::SetSink(CaptureLog);

    // The platform comes up before the VM, as it does in the game, and registers its input
    // module with a VM that has not started.
    Module::Register(GetCoreModule());
    Module::Register(GetPlatformModule());
    Module::Register(GetAssetModule());
    Module::Register(GetVMModule());

    CheckConstants();
    CheckAxes();
    CheckKeys();
    CheckModifiers();
    CheckButtons();
    CheckText();
    CheckContexts();
    CheckBadInput();

    Module::Unregister(GetVMModule());
    Module::Unregister(GetAssetModule());
    Module::Unregister(GetPlatformModule());
    Module::Unregister(GetCoreModule());

    assert(g_log.find("[Ensure]") == std::string::npos);

    std::filesystem::remove_all(s_asset_dir);

    return 0;
}
