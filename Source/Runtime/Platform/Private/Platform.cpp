#include "Platform.h"

#include <string_view>

#if RK_PLATFORM_WINDOWS
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#endif

#include <Input/Input.hpp>
#include <Module.h>
#include <TickScheduler.h>
#include "Window.h"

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
static_assert(u8(Key::F1) == 60 && u8(Key::F12) == 71 && u8(Key::Grave) == 72);
static_assert(u8(Button::Unknown) == 0 && u8(Button::Left) == 1 && u8(Button::Middle) == 2 && u8(Button::Right) == 3 && u8(Button::X1) == 4 && u8(Button::X2) == 5);
static_assert(u8(Input::ModifierKey::None) == 0 && u8(Input::ModifierKey::Ctrl) == 1 && u8(Input::ModifierKey::Shift) == 2 && u8(Input::ModifierKey::Alt) == 4);
static_assert(u8(Input::Context::Console) == 0 && u8(Input::Context::UI) == 1 && u8(Input::Context::Game) == 2);
static_assert(u8(Input::Device::Mouse) == 0 && u8(Input::Device::Keyboard) == 1 && u8(Input::Device::Gamepad) == 2);
static_assert(u8(GamepadButton::Unknown) == 0 && u8(GamepadButton::A) == 1 && u8(GamepadButton::DpadLeft) == 15 && u8(GamepadButton::LeftTrigger) == 16);
static_assert(u8(GamepadButton::LeftStickUp) == 18 && u8(GamepadButton::RightStickUp) == 22 && u8(GamepadButton::RightStickRight) == 25);
static_assert(u8(GamepadAxis::LeftX) == 0 && u8(GamepadAxis::RightX) == 2 && u8(GamepadAxis::LeftTrigger) == 4 && u8(GamepadAxis::RightTrigger) == 5);

// A script names a key or a button by its number, which has to be one of the enum, the
// last of which these name, or the arrays that hold their state would be read past the end.
static bool IsKey(uint32_t key)
{
    return key <= static_cast<uint32_t>(Key::Grave);
}

static bool IsButton(uint32_t button)
{
    return button <= static_cast<uint32_t>(Button::X2);
}

static bool IsGamepadButton(uint32_t button)
{
    return button <= static_cast<uint32_t>(GamepadButton::RightStickRight);
}

static bool IsGamepadAxis(uint32_t axis)
{
    return axis <= static_cast<uint32_t>(GamepadAxis::RightTrigger);
}

static Input::Context ToContext(uint32_t context)
{
    return static_cast<Input::Context>(context);
}

// The C bridge of the input module, declared in Platform.h. A key or a button that is not one
// of the enum is answered as one that is up.
extern "C"
{
PLATFORM_API void Input_GetAxis2D(float* axis)
{
    const Vector2 position = Input::GetAxis2D();

    axis[0] = position.x;
    axis[1] = position.y;
}

PLATFORM_API void Input_GetAxis2DDelta(float* axis, uint32_t context)
{
    const Vector2 delta = Input::GetAxis2DDelta(ToContext(context));

    axis[0] = delta.x;
    axis[1] = delta.y;
}

PLATFORM_API float Input_GetMouseWheelDelta(uint32_t context)
{
    return Input::GetMouseWheelDelta(ToContext(context));
}

// The text is good until the input of the frame is retired, and a script copies it.
PLATFORM_API const char* Input_GetTextInput(uint32_t context)
{
    return Input::GetTextInput(ToContext(context));
}

PLATFORM_API uint32_t Input_GetModifiers(uint32_t context)
{
    return static_cast<uint32_t>(Input::GetModifiers(ToContext(context)));
}

PLATFORM_API bool Input_IsModifierDown(uint32_t modifiers, uint32_t context)
{
    return Input::IsModifierDown(static_cast<Input::ModifierKey>(modifiers), ToContext(context));
}

PLATFORM_API bool Input_IsKeyDown(uint32_t key, uint32_t context)
{
    return IsKey(key) && Input::IsKeyDown(static_cast<Key>(key), ToContext(context));
}

PLATFORM_API bool Input_IsButtonDown(uint32_t button, uint32_t context)
{
    return IsButton(button) && Input::IsButtonDown(static_cast<Button>(button), ToContext(context));
}

PLATFORM_API bool Input_IsKeyPressed(uint32_t key, uint32_t context)
{
    return IsKey(key) && Input::IsKeyPressed(static_cast<Key>(key), ToContext(context));
}

PLATFORM_API bool Input_IsButtonPressed(uint32_t button, uint32_t context)
{
    return IsButton(button) && Input::IsButtonPressed(static_cast<Button>(button), ToContext(context));
}

PLATFORM_API bool Input_IsKeyReleased(uint32_t key, uint32_t context)
{
    return IsKey(key) && Input::IsKeyReleased(static_cast<Key>(key), ToContext(context));
}

PLATFORM_API bool Input_IsButtonReleased(uint32_t button, uint32_t context)
{
    return IsButton(button) && Input::IsButtonReleased(static_cast<Button>(button), ToContext(context));
}

// A key with the modifiers held, and only those.
PLATFORM_API bool Input_IsKeyDownWith(uint32_t key, uint32_t modifiers, uint32_t context)
{
    return IsKey(key) && Input::IsKeyDown(static_cast<Key>(key), static_cast<Input::ModifierKey>(modifiers), ToContext(context));
}

PLATFORM_API bool Input_IsKeyPressedWith(uint32_t key, uint32_t modifiers, uint32_t context)
{
    return IsKey(key) && Input::IsKeyPressed(static_cast<Key>(key), static_cast<Input::ModifierKey>(modifiers), ToContext(context));
}

PLATFORM_API bool Input_IsKeyReleasedWith(uint32_t key, uint32_t modifiers, uint32_t context)
{
    return IsKey(key) && Input::IsKeyReleased(static_cast<Key>(key), static_cast<Input::ModifierKey>(modifiers), ToContext(context));
}

PLATFORM_API bool Input_IsKeyHeldFor(uint32_t key, float seconds, uint32_t context)
{
    return IsKey(key) && Input::IsKeyHeldFor(static_cast<Key>(key), seconds, ToContext(context));
}

PLATFORM_API float Input_GetKeyHoldTime(uint32_t key, uint32_t context)
{
    return IsKey(key) ? Input::GetKeyHoldTime(static_cast<Key>(key), ToContext(context)) : 0.0f;
}

PLATFORM_API bool Input_IsButtonHeldFor(uint32_t button, float seconds, uint32_t context)
{
    return IsButton(button) && Input::IsButtonHeldFor(static_cast<Button>(button), seconds, ToContext(context));
}

PLATFORM_API bool Input_IsGamepadConnected()
{
    return Input::IsGamepadConnected();
}

PLATFORM_API float Input_GetGamepadAxis(uint32_t axis, uint32_t context)
{
    return IsGamepadAxis(axis) ? Input::GetGamepadAxis(static_cast<GamepadAxis>(axis), ToContext(context)) : 0.0f;
}

PLATFORM_API bool Input_IsGamepadButtonDown(uint32_t button, uint32_t context)
{
    return IsGamepadButton(button) && Input::IsGamepadButtonDown(static_cast<GamepadButton>(button), ToContext(context));
}

PLATFORM_API bool Input_IsGamepadButtonPressed(uint32_t button, uint32_t context)
{
    return IsGamepadButton(button) && Input::IsGamepadButtonPressed(static_cast<GamepadButton>(button), ToContext(context));
}

PLATFORM_API bool Input_IsGamepadButtonReleased(uint32_t button, uint32_t context)
{
    return IsGamepadButton(button) && Input::IsGamepadButtonReleased(static_cast<GamepadButton>(button), ToContext(context));
}

PLATFORM_API float Input_GetGamepadButtonValue(uint32_t button, uint32_t context)
{
    return IsGamepadButton(button) ? Input::GetGamepadButtonValue(static_cast<GamepadButton>(button), ToContext(context)) : 0.0f;
}

PLATFORM_API void Input_Capture(uint32_t context, uint32_t device)
{
    if (context <= static_cast<uint32_t>(Input::Context::Game) && device <= static_cast<uint32_t>(Input::Device::Gamepad))
    {
        Input::Capture(ToContext(context), static_cast<Input::Device>(device));
    }
}

PLATFORM_API float Input_GetButtonHoldTime(uint32_t button, uint32_t context)
{
    return IsButton(button) ? Input::GetButtonHoldTime(static_cast<Button>(button), ToContext(context)) : 0.0f;
}

PLATFORM_API void Input_PushEvent(const Event* event)
{
    if (event->type >= EventType::KeyDown && event->type <= EventType::MouseWheel)
    {
        Application::Get().EnqueueEvent(*event);
    }
}

// The C bridge of the main window, declared in Platform.h.
PLATFORM_API bool Window_Init(const WindowCreateInfo* create_info)
{
    return Application::Get().InitWindow(*create_info) != nullptr;
}

PLATFORM_API bool Window_ShouldCloseMainWindow()
{
    const OSWindow* window = Application::Get().GetMainWindow();
    return window == nullptr || window->ShouldClose();
}

PLATFORM_API void Window_CloseMainWindow()
{
    if (OSWindow* window = Application::Get().GetMainWindow())
    {
        window->RequestClose();
    }
}
}

#if RK_PLATFORM_WINDOWS
// A console reads the escape codes of the log only once it is told to, which the log of an
// error in red needs.
static void EnableEscapeCodes()
{
    const HANDLE console = GetStdHandle(STD_ERROR_HANDLE);
    DWORD mode = 0;

    if (GetConsoleMode(console, &mode))
    {
        SetConsoleMode(console, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
    }
}
#endif

// The window system: starts GLFW, pumps its message queue at the start of each
// frame, and stops GLFW at shutdown. Registered before any module that creates a
// window.
class PlatformModule final : public IModule
{
public:
    using IModule::IModule;

    void Init() override
    {
#if RK_PLATFORM_WINDOWS
        EnableEscapeCodes();
#endif

        Application::Get().Initialize();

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

DECLARE_MODULE(PlatformModule);
