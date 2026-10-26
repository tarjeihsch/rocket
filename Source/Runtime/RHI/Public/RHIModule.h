#pragma once

// The GPU driver the frames are rendered with. Registered after the platform, and
// before any module that creates GPU resources.
class IModule* GetRHIModule();
