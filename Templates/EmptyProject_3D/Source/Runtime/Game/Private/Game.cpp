#include "Game.h"

#include <Module.h>

class GameModule final : public IModule
{
public:
	using IModule::IModule;

	void Init() override
	{
	}

	void Shutdown() override
	{
	}
};

DECLARE_MODULE(GameModule);
