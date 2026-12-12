#include "Game.h"

#include <Asset.h>
#include <Module.h>
#include <VM.h>

class GameModule final : public IModule
{
public:
	using IModule::IModule;

	void Init() override
	{
		VM::RunScript(AssetManager::Get().Find<Script>("Game/Scripts/StarterScene.script"));
	}
};

DECLARE_MODULE(GameModule);
