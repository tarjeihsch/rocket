#include "UI/UIGlobals.h"

UIContext g_ui_context;

// A dark theme with blue highlights. The back buffer is sRGB, so these linear
// colors appear lighter on screen.
UITheme g_ui_theme =
{
    .font_size = 20.0f,
    .text_color = LinearColor(0.9f, 0.9f, 0.9f, 1.0f),

    .window_color = Vector4(0.007f, 0.007f, 0.008f, 0.94f),
    .title_color = Vector4(0.022f, 0.069f, 0.196f, 1.0f),
    .border_color = Vector4(0.155f, 0.155f, 0.214f, 0.5f),

    .frame_color = Vector4(0.022f, 0.069f, 0.196f, 0.54f),
    .frame_hot_color = Vector4(0.055f, 0.31f, 0.96f, 0.4f),
    .frame_active_color = Vector4(0.055f, 0.31f, 0.96f, 0.67f),

    .button_color = Vector4(0.055f, 0.31f, 0.96f, 0.4f),
    .button_hot_color = Vector4(0.055f, 0.31f, 0.96f, 1.0f),
    .button_active_color = Vector4(0.005f, 0.245f, 0.96f, 1.0f),

    .accent_color = Vector4(0.055f, 0.31f, 0.96f, 1.0f),

    .border_radius = 4.0f,
    .border_width = 1.0f,

    .window_padding = Vector4(10.0f, 10.0f, 10.0f, 10.0f),
    .frame_padding = Vector4(8.0f, 4.0f, 8.0f, 4.0f),

    .spacing = 6.0f,
    .indent = 16.0f,
    .item_width = 200.0f,
    .scroll_speed = 40.0f,

    .window_position = Vector2(60.0f, 60.0f),
};
