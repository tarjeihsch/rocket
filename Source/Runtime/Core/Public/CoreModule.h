#pragma once

// The job system that runs the engine's asynchronous work, and the tick that runs the
// jobs of its main lane. Registered before any module that schedules work.
class IModule* GetCoreModule();
