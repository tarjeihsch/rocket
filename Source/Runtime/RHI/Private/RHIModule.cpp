#include <RHIModule.h>

#include <Common/RHI.h>
#include <Module.h>

class RHIModule final : public IModule
{
public:
    std::string_view GetName() const override
    {
        return "RHIModule";
    }

    void Init() override
    {
        RHI::Initialize(RHI::GPUDriver::Vulkan);
    }

    void Shutdown() override
    {
        RHI::Shutdown();
    }
};

IModule* GetRHIModule()
{
    static RHIModule module;
    return &module;
}
