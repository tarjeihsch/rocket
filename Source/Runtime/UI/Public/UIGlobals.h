#pragma once

#include "UITypes.h"

// The state of the UI. See UI.h.
extern UIContext g_ui_context;

// The look of the widgets. A change shows on the next frame, as every widget is
// declared again with it.
extern UITheme g_ui_theme;
