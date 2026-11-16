#include <Common/RHI.h>
#include <Module.h>
#include <format>

// The GPU driver the frames are rendered with. Registered after the platform, and
// before any module that creates GPU resources.
class RHIModule final : public IModule
{
public:
    using IModule::IModule;

    void Init() override
    {
        RHI::Initialize(RHI::GPUDriver::Vulkan);

        const RHI::GPUAdapter& adapter = RHI::GetRHI()->GetAdapater();
        std::string string;
        string += "[RHI] Adapter information:\n";
        string += std::format("\tName: {}\n", adapter.device_name);
        string += std::format("\tVendor: {}\n", LexToString(adapter.vendor));
        string += std::format("\tID: {}\n", adapter.device_id);
        string += std::format("\tCompute queue: {}\n", (u32)adapter.compute_queue);
        string += std::format("\tTransfer queue: {}\n", (u32)adapter.transfer_queue);
        string += std::format("\tBindless support: {}\n", (u32)adapter.bindless_support);
        string += std::format("\tRaytracing support: {}\n", (u32)adapter.raytracing_support);
        Log::Printf("%s", string.c_str());
    }

    void Shutdown() override
    {
        RHI::Shutdown();
    }
};

DECLARE_MODULE(RHIModule);
