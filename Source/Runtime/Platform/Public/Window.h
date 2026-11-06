#pragma once

#include "CoreTypes.h"
#include "Delegate.h"
#include "PlatformTypes.h"
#include "Event.h"
#include "Math/Vector.h"

/* Borderless covers the primary monitor at its current video mode, so the display mode never changes */
enum class EWindowMode : uint8_t
{
    Window,
    Borderless
};

struct WindowCreateInfo
{
    const ANSICHAR* title;
    int32_t width;
    int32_t height;
    bool resizable;
    bool visible;
    bool hdpi;
    EWindowMode mode;
};

using OnWindowResize = Delegate<void(Vector2i)>;
using OnWindowResizeMulticast = MulticastDelegate<void(Vector2i)>;
DECLARE_DELEGATE(OnWindowClose, void);

class OSWindow
{
public:
    /* Both are called with the new size of the window when it is resized, the single delegate first */
    OnWindowResize on_window_resize;
    OnWindowResizeMulticast on_window_resize_multicast;
    OnWindowClose on_window_close;

    OSWindow();
    ~OSWindow();

    OSWindow(const OSWindow&) = delete;
    OSWindow& operator=(const OSWindow&) = delete;

    bool Create(const WindowCreateInfo& createInfo);
    void Destroy();

    void Show();
    void Hide();

    void SetTitle(const ANSICHAR* title);

    /* Resizes the window to the size in screen coordinates, which reports the resize as a user resizing it does */
    void SetSize(int32_t width, int32_t height);

    /* Window returns to the last windowed position and size */
    void SetFullscreenMode(EWindowMode mode);

    void WaitEvents();

    /* Size in screen coordinates, which is not the size in pixels on a scaled display */
    Vector2i GetSize() const;

    /* Size of the drawable area in pixels, which is what a swapchain is sized to. Zero when minimized */
    Vector2i GetFramebufferSize() const;

    Vector2i GetPosition() const;

    uint64_t GetWindowHandleID() const;
    ENativePlatformBackend GetNativeBackend() const;
    RNativeWindowSystemHandle GetNativeWindowSystemHandle() const;
    RNativeWindowHandle GetNativeWindowHandle() const;

    bool IsValid() const;
    bool ShouldClose() const;
    void RequestClose();
    bool ShouldResize() const;
    void RequestResize();
    void ClearResize();
    bool IsFocused() const;

private:
    void* WindowHandle;
    uint64_t WindowHandleID;
    bool ResizeRequested;
    Vector2i WindowedPosition;
    Vector2i WindowedSize;

    ENativePlatformBackend NativeBackend;
    RNativeWindowSystemHandle NativeWindowSystemHandle = nullptr;
    RNativeWindowHandle NativeWindowHandle = nullptr;

    friend class Application;
};
