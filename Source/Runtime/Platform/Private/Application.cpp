#include "Application.h"

#include "CoreTypes.h"
#include "Event.h"
#include "Input/Input.hpp"
#include "Window.h"
#include "EventSink.h"

#include <array>
#include <mutex>
#include <deque>
#include <GLFW/glfw3.h>

void RegisterPlatformWindow(void* nativeWindow, uint64_t WindowHandleID, EventSink* eventSink);

class EventQueue : public EventSink
{
public:
    void Enqueue(const Event& event) override
    {
        std::scoped_lock lock(mutex);
        queue.push_back(event);
    }

    bool Dequeue(Event& event)
    {
        std::scoped_lock lock(mutex);
        if (queue.empty())
        {
            return false;
        }

        event = queue.front();
        queue.pop_front();
        return true;
    }

    void Clear()
    {
        std::scoped_lock lock(mutex);
        queue.clear();
    }

private:
    std::mutex mutex;
    std::deque<Event> queue;
};

static EventQueue eventQueue;

// GLFW reads gamepads when asked instead of sending events, so they are read with each pump. It
// has +Y down on the sticks, and the triggers at rest at -1.
static void PollGamepads()
{
    static_assert(GLFW_GAMEPAD_BUTTON_LAST + 1 == std::tuple_size_v<decltype(Input::Internal::GamepadState::buttons)>);

    std::array<Input::Internal::GamepadState, GLFW_JOYSTICK_LAST + 1> gamepads;
    size_t count = 0;

    for (int joystick = GLFW_JOYSTICK_1; joystick <= GLFW_JOYSTICK_LAST; ++joystick)
    {
        GLFWgamepadstate state;

        if (glfwGetGamepadState(joystick, &state) != GLFW_TRUE)
        {
            continue;
        }

        Input::Internal::GamepadState& gamepad = gamepads[count++];

        for (int button = 0; button <= GLFW_GAMEPAD_BUTTON_LAST; ++button)
        {
            gamepad.buttons[button] = state.buttons[button] == GLFW_PRESS;
        }

        gamepad.axes = {
            state.axes[GLFW_GAMEPAD_AXIS_LEFT_X], -state.axes[GLFW_GAMEPAD_AXIS_LEFT_Y],
            state.axes[GLFW_GAMEPAD_AXIS_RIGHT_X], -state.axes[GLFW_GAMEPAD_AXIS_RIGHT_Y],
            (state.axes[GLFW_GAMEPAD_AXIS_LEFT_TRIGGER] + 1.0f) * 0.5f, (state.axes[GLFW_GAMEPAD_AXIS_RIGHT_TRIGGER] + 1.0f) * 0.5f,
        };
    }

    Input::Internal::HandleGamepads(std::span(gamepads.data(), count));
}

Application::Application()
{
    M_IsValid = false;
}

Application& Application::Get()
{
    static Application platform;
    return platform;
}

bool Application::Initialize()
{
    if (M_IsValid)
    {
        return true;
    }

#if defined(_WIN32)
    glfwInitHint(GLFW_PLATFORM, GLFW_PLATFORM_WIN32);
#endif

#if defined(__linux__)
    glfwInitHint(GLFW_PLATFORM, GLFW_PLATFORM_X11);
#endif

    if (glfwInit() != GLFW_TRUE)
    {
        return false;
    }

    M_IsValid = true;
    return true;
}

void Application::Shutdown()
{
    if (!M_IsValid)
    {
        return;
    }

    eventQueue.Clear();

    M_Windows.clear();
    M_IsValid = false;

    glfwTerminate();
}

void Application::PumpMessageQueue()
{
    glfwPollEvents();

    Event event = {};
    while (eventQueue.Dequeue(event))
    {
        ProcessDeferredEvent(event);
    }

    PollGamepads();
}

void Application::EnqueueEvent(const Event& event)
{
    eventQueue.Enqueue(event);
}

void Application::WaitForEvents(double timeout)
{
    glfwWaitEventsTimeout(timeout);
}

void Application::ProcessDeferredEvent(const Event &event)
{
    OSWindow* window = FindWindowByHandle(event.WindowHandleID);
    
    switch (event.type)
    {
        case EventType::Quit:
        {
            //message_controller->OnExit();
            break;
        }

        case EventType::WindowCloseRequested:
        {
            if (window->on_window_close)
            {
                window->on_window_close();
            }
            break;
        }

        case EventType::WindowResized:
        {
            window->RequestResize();

            //const bool is_minimized = event.windowResize.value.x == 0 || event.windowResize.value.y == 0;
            //message_controller->OnWindowSizeChanged(window, event.windowResize.value.x, event.windowResize.value.y, is_minimized);
            const Vector2i size(event.windowResize.value.x, event.windowResize.value.y);

            if (window->on_window_resize)
            {
                window->on_window_resize(size);
            }

            window->on_window_resize_multicast.Broadcast(size);
            break;
        }

        case EventType::WindowMoved:
        {
            //message_controller->OnWindowMoved(window, event.windowMove.value.x, event.windowMove.value.y);
            break;
        }

        case EventType::WindowFocusGained:
        {
            //message_controller->OnWindowFocusGained();
            break;
        }

        case EventType::WindowFocusLost:
        {
            //message_controller->OnWindowFocusLost();
            break;
        }

        case EventType::KeyDown:
        {
            Input::Internal::HandleKeyDown(event.key.value, event.key.repeat);

            if (event.key.value == Key::Backspace)
            {
                //message_controller->OnKeyChar('\b', repeat);
            }
            else if (event.key.value == Key::Enter)
            {
                //message_controller->OnKeyChar('\r', repeat);
            }
            break;
        }

        case EventType::KeyUp:
        {
            const uint32_t charcode = 0;
            //message_controller->OnKeyUp(event.key.value, charcode, false);
            Input::Internal::HandleKeyUp(event.key.value);
            break;
        }

        case EventType::TextInput:
        {
            Input::Internal::HandleTextInput(event.text.value.buffer);
            break;
        }

        case EventType::MouseMove:
        {
            Input::Internal::HandleMoveEvent(Vector2(event.axis.position.x, event.axis.position.y));
            Input::Internal::HandleMoveDeltaEvent(Vector2(event.axis.delta.x, event.axis.delta.y));
            break;
        }

        case EventType::MouseButtonDown:
        {
            Input::Internal::HandleButtonDownEvent(event.button.value, event.button.repeat);
            //message_controller->OnMouseDown(window, event.button.value);
            break;
        }

        case EventType::MouseButtonUp:
        {
            Input::Internal::HandleButtonUpEvent(event.button.value);
            //message_controller->OnMouseUp(window, event.button.value);
            break;
        }

        case EventType::MouseWheel:
        {
            Input::Internal::HandleScrollEvent(Vector2(event.wheel.value.x, event.wheel.value.y));
            break;
        }

        default:
        {
            break;
        }
    }
}

OSWindow* Application::InitWindow(WindowCreateInfo windowCreateInfo)
{
    std::unique_ptr<OSWindow> window = std::make_unique<OSWindow>();
    if (!window->Create(windowCreateInfo))
    {
        return nullptr;
    }

    RegisterPlatformWindow(window->WindowHandle, window->GetWindowHandleID(), &eventQueue);

    M_Windows.emplace_back(std::move(window));

    return M_Windows.back().get();
}

OSWindow* Application::GetMainWindow() const
{
    return M_Windows.empty() ? nullptr : M_Windows.front().get();
}

OSWindow* Application::FindWindowByHandle(uint64_t WindowHandleID)
{
    for (const std::unique_ptr<OSWindow>& window : M_Windows)
    {
        if (window && window->GetWindowHandleID() == WindowHandleID)
        {
            return window.get();
        }
    }

    return nullptr;
}

std::vector<const char*> Application::GetSurfaceExtensions() const
{
    uint32_t surfaceExtensionCount = 0;
    const char** surfaceExtensionData = glfwGetRequiredInstanceExtensions(&surfaceExtensionCount);

    std::vector<const char*> data;
    data.insert(data.end(), surfaceExtensionData, surfaceExtensionData + surfaceExtensionCount);

    return data;
}
