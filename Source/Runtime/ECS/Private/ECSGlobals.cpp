#include "ECSGlobals.h"

u64 g_ecs_actors[(MAX_ACTORS + 63) / 64];

ComponentStorage* g_ecs_components[MAX_COMPONENTS];
u32 g_ecs_component_count;
