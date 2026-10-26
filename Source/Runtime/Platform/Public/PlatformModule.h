#pragma once

// The window system: starts GLFW, pumps its message queue at the start of each
// frame, and stops GLFW at shutdown. Registered before any module that creates a
// window.
class IModule* GetPlatformModule();
