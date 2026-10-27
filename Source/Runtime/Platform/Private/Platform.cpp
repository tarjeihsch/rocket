#include "Platform.h"

#include <string_view>

#include <Input/Input.hpp>
#include <Module.h>
#include <TickScheduler.h>
#include <VM.h>

// Marks a function of the C bridge as exported from the executable, so that the FFI of
// a script finds it by name in ffi.C.
#ifndef INPUT_API
#if defined(_WIN32)
#define INPUT_API __declspec(dllexport)
#else
#define INPUT_API __attribute__((visibility("default")))
#endif
#endif

void Platform::SetThreadName(const char* P_Thread_Name)
{
#if RK_PLATFORM_WINDOWS
        const std::string Name(P_Thread_Name);
        const std::wstring Wide(Name.begin(), Name.end());
        SetThreadDescription(GetCurrentThread(), Wide.c_str());
#elif PLATFORM_APPLE
        pthread_setname_np(P_Name.c_str());
#elif PLATFORM_LINUX
        pthread_setname_np(pthread_self(), P_Name.substr(0, 15).c_str());
#endif
}

static void TickPumpMessages(float delta_time)
{
    Application::Get().PumpMessageQueue();
}

// Retires the input of the frame once everything has read it.
static void TickInputPostUpdate(float delta_time)
{
    Input::Internal::PostUpdate(delta_time);
}

// The enums of the input as the values in the Lua source below number them. The keys run from A to
// Z, from Num0 to Num9 and from F1 to F12, so those are pinned by their ends.
static_assert(u8(Key::Unknown) == 0 && u8(Key::A) == 1 && u8(Key::Z) == 26 && u8(Key::Num0) == 27 && u8(Key::Num9) == 36);
static_assert(u8(Key::Escape) == 37 && u8(Key::Enter) == 38 && u8(Key::Tab) == 39 && u8(Key::Backspace) == 40 && u8(Key::Space) == 41);
static_assert(u8(Key::Left) == 42 && u8(Key::Right) == 43 && u8(Key::Up) == 44 && u8(Key::Down) == 45);
static_assert(u8(Key::Insert) == 46 && u8(Key::Delete) == 47 && u8(Key::Home) == 48 && u8(Key::End) == 49 && u8(Key::PageUp) == 50 && u8(Key::PageDown) == 51);
static_assert(u8(Key::LeftShift) == 52 && u8(Key::RightShift) == 53 && u8(Key::LeftCtrl) == 54 && u8(Key::RightCtrl) == 55);
static_assert(u8(Key::LeftAlt) == 56 && u8(Key::RightAlt) == 57 && u8(Key::LeftMeta) == 58 && u8(Key::RightMeta) == 59);
static_assert(u8(Key::F1) == 60 && u8(Key::F12) == 71);
static_assert(u8(Button::Unknown) == 0 && u8(Button::Left) == 1 && u8(Button::Middle) == 2 && u8(Button::Right) == 3 && u8(Button::X1) == 4 && u8(Button::X2) == 5);
static_assert(u8(Input::ModifierKey::None) == 0 && u8(Input::ModifierKey::Ctrl) == 1 && u8(Input::ModifierKey::Shift) == 2 && u8(Input::ModifierKey::Alt) == 4);
static_assert(u8(Input::Context::UI) == 0 && u8(Input::Context::Game) == 1);

// The input module: the input of the frame, over the functions of the bridge. The module is
// registered before the VM starts, so it declares its bridge to the FFI when require runs
// it, and not when it registers.
static constexpr std::string_view InputSource = R"lua(
local ffi = require("ffi")
local C = ffi.C

ffi.cdef[[
void Input_GetAxis2D(float* axis);
void Input_GetAxis2DDelta(float* axis, uint32_t context);
float Input_GetMouseWheelDelta(uint32_t context);
const char* Input_GetTextInput(uint32_t context);
uint32_t Input_GetModifiers(uint32_t context);
bool Input_IsModifierDown(uint32_t modifiers, uint32_t context);
bool Input_IsKeyDown(uint32_t key, uint32_t context);
bool Input_IsButtonDown(uint32_t button, uint32_t context);
bool Input_IsKeyPressed(uint32_t key, uint32_t context);
bool Input_IsButtonPressed(uint32_t button, uint32_t context);
bool Input_IsKeyReleased(uint32_t key, uint32_t context);
bool Input_IsButtonReleased(uint32_t button, uint32_t context);
bool Input_IsKeyDownWith(uint32_t key, uint32_t modifiers, uint32_t context);
bool Input_IsKeyPressedWith(uint32_t key, uint32_t modifiers, uint32_t context);
bool Input_IsKeyReleasedWith(uint32_t key, uint32_t modifiers, uint32_t context);
bool Input_IsKeyHeldFor(uint32_t key, float seconds, uint32_t context);
float Input_GetKeyHoldTime(uint32_t key, uint32_t context);
bool Input_IsButtonHeldFor(uint32_t button, float seconds, uint32_t context);
float Input_GetButtonHoldTime(uint32_t button, uint32_t context);
]]

local input = {}

-- The values of an enum by name, from its names in the order of its enumerators.
local function enum(names)
    local values = {}

    for index, name in ipairs(names) do
        values[name] = index - 1
    end

    return values
end

input.Key = enum({
    "Unknown",
    "A", "B", "C", "D", "E", "F", "G", "H", "I", "J", "K", "L", "M", "N", "O", "P", "Q", "R", "S", "T", "U", "V", "W", "X", "Y", "Z",
    "Num0", "Num1", "Num2", "Num3", "Num4", "Num5", "Num6", "Num7", "Num8", "Num9",
    "Escape", "Enter", "Tab", "Backspace", "Space",
    "Left", "Right", "Up", "Down",
    "Insert", "Delete", "Home", "End", "PageUp", "PageDown",
    "LeftShift", "RightShift", "LeftCtrl", "RightCtrl", "LeftAlt", "RightAlt", "LeftMeta", "RightMeta",
    "F1", "F2", "F3", "F4", "F5", "F6", "F7", "F8", "F9", "F10", "F11", "F12",
})

input.Button = enum({ "Unknown", "Left", "Middle", "Right", "X1", "X2" })

-- The modifiers are flags, which a set of them is made of with bit.bor.
input.Modifier = { None = 0, Ctrl = 1, Shift = 2, Alt = 4 }
input.Context = { UI = 0, Game = 1 }

local Game = input.Context.Game
local axis = ffi.new("float[2]")

function input.GetAxis2D()
    C.Input_GetAxis2D(axis)

    return axis[0], axis[1]
end

function input.GetAxis2DDelta(context)
    C.Input_GetAxis2DDelta(axis, context or Game)

    return axis[0], axis[1]
end

function input.GetMouseWheelDelta(context)
    return C.Input_GetMouseWheelDelta(context or Game)
end

function input.GetTextInput(context)
    return ffi.string(C.Input_GetTextInput(context or Game))
end

function input.GetModifiers(context)
    return C.Input_GetModifiers(context or Game)
end

function input.IsModifierDown(modifiers, context)
    return C.Input_IsModifierDown(modifiers, context or Game)
end

function input.IsKeyDown(key, modifiers, context)
    if modifiers == nil then
        return C.Input_IsKeyDown(key, context or Game)
    end

    return C.Input_IsKeyDownWith(key, modifiers, context or Game)
end

function input.IsKeyPressed(key, modifiers, context)
    if modifiers == nil then
        return C.Input_IsKeyPressed(key, context or Game)
    end

    return C.Input_IsKeyPressedWith(key, modifiers, context or Game)
end

function input.IsKeyReleased(key, modifiers, context)
    if modifiers == nil then
        return C.Input_IsKeyReleased(key, context or Game)
    end

    return C.Input_IsKeyReleasedWith(key, modifiers, context or Game)
end

function input.IsButtonDown(button, context)
    return C.Input_IsButtonDown(button, context or Game)
end

function input.IsButtonPressed(button, context)
    return C.Input_IsButtonPressed(button, context or Game)
end

function input.IsButtonReleased(button, context)
    return C.Input_IsButtonReleased(button, context or Game)
end

function input.IsKeyHeldFor(key, seconds, context)
    return C.Input_IsKeyHeldFor(key, seconds, context or Game)
end

function input.GetKeyHoldTime(key, context)
    return C.Input_GetKeyHoldTime(key, context or Game)
end

function input.IsButtonHeldFor(button, seconds, context)
    return C.Input_IsButtonHeldFor(button, seconds, context or Game)
end

function input.GetButtonHoldTime(button, context)
    return C.Input_GetButtonHoldTime(button, context or Game)
end

return input
)lua";

// A script names a key or a button by its number, which has to be one of the enum, the
// last of which these name, or the arrays that hold their state would be read past the end.
static bool IsKey(uint32_t key)
{
    return key <= static_cast<uint32_t>(Key::F12);
}

static bool IsButton(uint32_t button)
{
    return button <= static_cast<uint32_t>(Button::X2);
}

static Input::Context ToContext(uint32_t context)
{
    return static_cast<Input::Context>(context);
}

// The C bridge of the input module. Its functions are only named by the Lua source above, so
// they are declared there and not in a header, and they are exported to the FFI by name. A key
// or a button that is not one of the enum is answered as one that is up.
extern "C"
{
INPUT_API void Input_GetAxis2D(float* axis)
{
    const Vector2 position = Input::GetAxis2D();

    axis[0] = position.x;
    axis[1] = position.y;
}

INPUT_API void Input_GetAxis2DDelta(float* axis, uint32_t context)
{
    const Vector2 delta = Input::GetAxis2DDelta(ToContext(context));

    axis[0] = delta.x;
    axis[1] = delta.y;
}

INPUT_API float Input_GetMouseWheelDelta(uint32_t context)
{
    return Input::GetMouseWheelDelta(ToContext(context));
}

// The text is good until the input of the frame is retired, and a script copies it.
INPUT_API const char* Input_GetTextInput(uint32_t context)
{
    return Input::GetTextInput(ToContext(context));
}

INPUT_API uint32_t Input_GetModifiers(uint32_t context)
{
    return static_cast<uint32_t>(Input::GetModifiers(ToContext(context)));
}

INPUT_API bool Input_IsModifierDown(uint32_t modifiers, uint32_t context)
{
    return Input::IsModifierDown(static_cast<Input::ModifierKey>(modifiers), ToContext(context));
}

INPUT_API bool Input_IsKeyDown(uint32_t key, uint32_t context)
{
    return IsKey(key) && Input::IsKeyDown(static_cast<Key>(key), ToContext(context));
}

INPUT_API bool Input_IsButtonDown(uint32_t button, uint32_t context)
{
    return IsButton(button) && Input::IsButtonDown(static_cast<Button>(button), ToContext(context));
}

INPUT_API bool Input_IsKeyPressed(uint32_t key, uint32_t context)
{
    return IsKey(key) && Input::IsKeyPressed(static_cast<Key>(key), ToContext(context));
}

INPUT_API bool Input_IsButtonPressed(uint32_t button, uint32_t context)
{
    return IsButton(button) && Input::IsButtonPressed(static_cast<Button>(button), ToContext(context));
}

INPUT_API bool Input_IsKeyReleased(uint32_t key, uint32_t context)
{
    return IsKey(key) && Input::IsKeyReleased(static_cast<Key>(key), ToContext(context));
}

INPUT_API bool Input_IsButtonReleased(uint32_t button, uint32_t context)
{
    return IsButton(button) && Input::IsButtonReleased(static_cast<Button>(button), ToContext(context));
}

// A key with the modifiers held, and only those.
INPUT_API bool Input_IsKeyDownWith(uint32_t key, uint32_t modifiers, uint32_t context)
{
    return IsKey(key) && Input::IsKeyDown(static_cast<Key>(key), static_cast<Input::ModifierKey>(modifiers), ToContext(context));
}

INPUT_API bool Input_IsKeyPressedWith(uint32_t key, uint32_t modifiers, uint32_t context)
{
    return IsKey(key) && Input::IsKeyPressed(static_cast<Key>(key), static_cast<Input::ModifierKey>(modifiers), ToContext(context));
}

INPUT_API bool Input_IsKeyReleasedWith(uint32_t key, uint32_t modifiers, uint32_t context)
{
    return IsKey(key) && Input::IsKeyReleased(static_cast<Key>(key), static_cast<Input::ModifierKey>(modifiers), ToContext(context));
}

INPUT_API bool Input_IsKeyHeldFor(uint32_t key, float seconds, uint32_t context)
{
    return IsKey(key) && Input::IsKeyHeldFor(static_cast<Key>(key), seconds, ToContext(context));
}

INPUT_API float Input_GetKeyHoldTime(uint32_t key, uint32_t context)
{
    return IsKey(key) ? Input::GetKeyHoldTime(static_cast<Key>(key), ToContext(context)) : 0.0f;
}

INPUT_API bool Input_IsButtonHeldFor(uint32_t button, float seconds, uint32_t context)
{
    return IsButton(button) && Input::IsButtonHeldFor(static_cast<Button>(button), seconds, ToContext(context));
}

INPUT_API float Input_GetButtonHoldTime(uint32_t button, uint32_t context)
{
    return IsButton(button) ? Input::GetButtonHoldTime(static_cast<Button>(button), ToContext(context)) : 0.0f;
}
}

class PlatformModule final : public IModule
{
public:
    std::string_view GetName() const override
    {
        return "PlatformModule";
    }

    void Init() override
    {
        Application::Get().Initialize();

        // The input module is the chunk preloaded under its name, which require runs once.
        // The VM comes up after the platform, and loads it as it does.
        VM::RegisterModule("input", InputSource);

        // The platform owns the queue, so it is pumped before anything reads the frame.
        TickScheduler::Register(TickScheduler::Stage::PreSimulation, 0, "PumpMessages", TickPumpMessages);
        TickScheduler::Register(TickScheduler::Stage::PostSimulation, 0, "InputPostUpdate", TickInputPostUpdate);
    }

    void Shutdown() override
    {
        TickScheduler::Unregister("InputPostUpdate");
        TickScheduler::Unregister("PumpMessages");

        Application::Get().Shutdown();
    }
};

IModule* GetPlatformModule()
{
    static PlatformModule module;
    return &module;
}
