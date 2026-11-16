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

enum class EVSyncMode : uint8_t
{
    /* Presents immediately, which may tear */
    Off,
    /* Waits for the vertical blank */
    On,
    /* Waits for the vertical blank, but tears when a frame arrives late */
    Adaptive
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
    EVSyncMode vsync = EVSyncMode::Off;
};

using OnWindowResize = Delegate<void(Vector2i)>;
using OnWindowResizeMulticast = MulticastDelegate<void(Vector2i)>;
using OnVSyncChanged = Delegate<void(EVSyncMode)>;
using OnVSyncChangedMulticast = MulticastDelegate<void(EVSyncMode)>;
DECLARE_DELEGATE(OnWindowClose, void);

class OSWindow
{
public:
    /* Both are called with the new size of the window when it is resized, the single delegate first */
    OnWindowResize on_window_resize;
    OnWindowResizeMulticast on_window_resize_multicast;
    /* Both are called with the new mode when SetVSyncMode changes it, the single delegate first */
    OnVSyncChanged on_vsync_changed;
    OnVSyncChangedMulticast on_vsync_changed_multicast;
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

    /* Calls the vsync delegates before returning when the mode changes. The swapchain presenting
       the window picks the new mode up when it is next rebuilt */
    void SetVSyncMode(EVSyncMode mode);

    /* The window only records the mode, the swapchain is what presents with it */
    EVSyncMode GetVSyncMode() const;

    uint64_t GetWindowHandleID() const;
    ENativePlatformBackend GetNativeBackend() const;
    RNativeWindowSystemHandle GetNativeWindowSystemHandle() const;
    RNativeWindowHandle GetNativeWindowHandle() const;

    bool IsValid() const;
    PLATFORM_API bool ShouldClose() const;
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
    EVSyncMode VSyncMode = EVSyncMode::Off;

    ENativePlatformBackend NativeBackend;
    RNativeWindowSystemHandle NativeWindowSystemHandle = nullptr;
    RNativeWindowHandle NativeWindowHandle = nullptr;

    friend class Application;
};
