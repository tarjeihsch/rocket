#include "Platform.h"

#include <span>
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

// The values of the enums of the input by the names scripts know them by, in the groups
// that Input_GetConstant counts: the keys, the buttons, the modifiers and the contexts.
struct InputConstant
{
    std::string_view name;
    uint32_t value;
};

#define INPUT_KEY(name) { #name, static_cast<uint32_t>(Key::name) }

static constexpr InputConstant Keys[] =
{
    INPUT_KEY(Unknown),
    INPUT_KEY(A), INPUT_KEY(B), INPUT_KEY(C), INPUT_KEY(D), INPUT_KEY(E), INPUT_KEY(F), INPUT_KEY(G), INPUT_KEY(H), INPUT_KEY(I),
    INPUT_KEY(J), INPUT_KEY(K), INPUT_KEY(L), INPUT_KEY(M), INPUT_KEY(N), INPUT_KEY(O), INPUT_KEY(P), INPUT_KEY(Q), INPUT_KEY(R),
    INPUT_KEY(S), INPUT_KEY(T), INPUT_KEY(U), INPUT_KEY(V), INPUT_KEY(W), INPUT_KEY(X), INPUT_KEY(Y), INPUT_KEY(Z),
    INPUT_KEY(Num0), INPUT_KEY(Num1), INPUT_KEY(Num2), INPUT_KEY(Num3), INPUT_KEY(Num4),
    INPUT_KEY(Num5), INPUT_KEY(Num6), INPUT_KEY(Num7), INPUT_KEY(Num8), INPUT_KEY(Num9),
    INPUT_KEY(Escape), INPUT_KEY(Enter), INPUT_KEY(Tab), INPUT_KEY(Backspace), INPUT_KEY(Space),
    INPUT_KEY(Left), INPUT_KEY(Right), INPUT_KEY(Up), INPUT_KEY(Down),
    INPUT_KEY(Insert), INPUT_KEY(Delete), INPUT_KEY(Home), INPUT_KEY(End), INPUT_KEY(PageUp), INPUT_KEY(PageDown),
    INPUT_KEY(LeftShift), INPUT_KEY(RightShift), INPUT_KEY(LeftCtrl), INPUT_KEY(RightCtrl),
    INPUT_KEY(LeftAlt), INPUT_KEY(RightAlt), INPUT_KEY(LeftMeta), INPUT_KEY(RightMeta),
    INPUT_KEY(F1), INPUT_KEY(F2), INPUT_KEY(F3), INPUT_KEY(F4), INPUT_KEY(F5), INPUT_KEY(F6),
    INPUT_KEY(F7), INPUT_KEY(F8), INPUT_KEY(F9), INPUT_KEY(F10), INPUT_KEY(F11), INPUT_KEY(F12),
};

#define INPUT_BUTTON(name) { #name, static_cast<uint32_t>(Button::name) }

static constexpr InputConstant Buttons[] =
{
    INPUT_BUTTON(Unknown), INPUT_BUTTON(Left), INPUT_BUTTON(Middle), INPUT_BUTTON(Right), INPUT_BUTTON(X1), INPUT_BUTTON(X2),
};

#define INPUT_MODIFIER(name) { #name, static_cast<uint32_t>(Input::ModifierKey::name) }

static constexpr InputConstant Modifiers[] =
{
    INPUT_MODIFIER(None), INPUT_MODIFIER(Ctrl), INPUT_MODIFIER(Shift), INPUT_MODIFIER(Alt),
};

#define INPUT_CONTEXT(name) { #name, static_cast<uint32_t>(Input::Context::name) }

static constexpr InputConstant Contexts[] =
{
    INPUT_CONTEXT(UI), INPUT_CONTEXT(Game),
};

#undef INPUT_KEY
#undef INPUT_BUTTON
#undef INPUT_MODIFIER
#undef INPUT_CONTEXT

static constexpr std::span<const InputConstant> Groups[] = { Keys, Buttons, Modifiers, Contexts };

// The input module: the input of the frame, over the functions of the bridge. The module is
// registered before the VM starts, so it declares its bridge to the FFI when require runs
// it, and not when it registers. The constants are asked of the engine, so no number of an
// enum is written twice.
static constexpr std::string_view InputSource = R"lua(
local ffi = require("ffi")
local C = ffi.C

ffi.cdef[[
bool Input_GetConstant(uint32_t group, uint32_t index, const char** name, uint32_t* value);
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

-- The values of the enums of a group by name: the keys, the buttons, the modifiers and
-- the contexts are groups 0 to 3.
local function constants(group)
    local name = ffi.new("const char*[1]")
    local value = ffi.new("uint32_t[1]")
    local values = {}
    local index = 0

    while C.Input_GetConstant(group, index, name, value) do
        values[ffi.string(name[0])] = value[0]
        index = index + 1
    end

    return values
end

input.Key = constants(0)
input.Button = constants(1)
input.Modifier = constants(2)
input.Context = constants(3)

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
// Gives a name and the value of it at an index of a group, or false past the last one. The
// names are string literals.
INPUT_API bool Input_GetConstant(uint32_t group, uint32_t index, const char** name, uint32_t* value)
{
    if (group >= std::size(Groups) || index >= Groups[group].size())
    {
        return false;
    }

    const InputConstant& constant = Groups[group][index];

    *name = constant.name.data();
    *value = constant.value;

    return true;
}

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
