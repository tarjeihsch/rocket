#include "Game.h"

#include <Asset.h>
#include <Module.h>
#include <TickScheduler.h>
#include <VM.h>

#include "Systems.h"

class GameModule final : public IModule
{
public:
	using IModule::IModule;

	void Init() override
	{
		TickScheduler::Register(TickScheduler::Stage::PostSimulation, 0, "RenderSystem", RenderSystem);

		VM::RunScript(AssetManager::Get().Find<Script>("Game/Scripts/StarterScene.script"));
		VM::RunScript(AssetManager::Get().Find<Script>("Game/Scripts/FlyCamera.script"));
	}

	void Shutdown() override
	{
		TickScheduler::Unregister("RenderSystem");
	}
};

DECLARE_MODULE(GameModule);
