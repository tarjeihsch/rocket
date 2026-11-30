#include <cstdint>

#include <Asset.h>
#include <Module.h>
#include <Platform.h>
#include <TickScheduler.h>
#include <Utils/Time.h>
#include <Window.h>

#include <CommandLine.h>
#include <ECS.h>

class MainModule final : public IModule
{
public:
	using IModule::IModule;

	void Init() override
	{
		WindowCreateInfo window_create_info = {};
		window_create_info.title = "{{Name}}";
		window_create_info.width = 1600;
		window_create_info.height = 900;
		window_create_info.mode = EWindowMode::Window;
		window_create_info.vsync = EVSyncMode::On;
		window_create_info.resizable = true;
		window_create_info.visible = true;
		window_create_info.hdpi = true;
		Window_Init(&window_create_info);

		// The assets this configuration cooked beside the program, mounted before any
		// module that comes up after this one loads them.
		Asset_MountCooked(ROCKET_ASSET_PACKAGE);
	}
};

DECLARE_MODULE(MainModule);

int main(int argc, char** argv)
{
	CommandLine::Init(argc, argv);

	if (CommandLine::HasArg("-export_schema"))
	{
		return ECS::SaveSchema(CommandLine::GetArgValue("-export_schema")) ? 0 : 1;
	}

	// The boot order. Each module registers the work it owns with the tick
	// scheduler as it comes up, so the frame order is decided there and not here.
	Module::Register(Module::GetModule("CoreModule"));
	Module::Register(Module::GetModule("PlatformModule"));
	Module::Register(Module::GetModule("RHIModule"));
	Module::Register(Module::GetModule("MainModule"));
	Module::Register(Module::GetModule("GraphicsModule"));
	Module::Register(Module::GetModule("PhysicsModule"));
	Module::Register(Module::GetModule("AudioModule"));
	Module::Register(Module::GetModule("AssetModule"));
	Module::Register(Module::GetModule("UIModule"));
	Module::Register(Module::GetModule("VMModule"));
	Module::Register(Module::GetModule("ECSModule"));
	Module::Register(Module::GetModule("GameModule"));

	uint64_t last_frame_time = Clock::GetTicks();

	while (!Window_ShouldCloseMainWindow())
	{
		uint64_t new_frame_time = Clock::GetTicks();
		Timespan delta_frame_time = Clock::GetDelta(last_frame_time, new_frame_time);
		float delta_time = static_cast<float>(delta_frame_time.ToSeconds());
		last_frame_time = new_frame_time;

		TickScheduler::Run(delta_time);
	}

	Module::Unregister(Module::GetModule("UIModule"));
	Module::Unregister(Module::GetModule("GameModule"));
	Module::Unregister(Module::GetModule("ECSModule"));
	Module::Unregister(Module::GetModule("VMModule"));
	Module::Unregister(Module::GetModule("AssetModule"));
	Module::Unregister(Module::GetModule("AudioModule"));
	Module::Unregister(Module::GetModule("PhysicsModule"));
	Module::Unregister(Module::GetModule("GraphicsModule"));
	Module::Unregister(Module::GetModule("MainModule"));
	Module::Unregister(Module::GetModule("RHIModule"));
	Module::Unregister(Module::GetModule("PlatformModule"));
	Module::Unregister(Module::GetModule("CoreModule"));
}
