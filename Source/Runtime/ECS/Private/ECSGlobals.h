#pragma once

#include <ECSTypes.h>

// A bit for each actor ID, which is set while the actor is live.
extern u64 g_ecs_actors[(MAX_ACTORS + 63) / 64];

// The sparse set of each component type there is. The sets add themselves as the program
// starts, so the table has to need no construction of its own.
extern ComponentStorage* g_ecs_components[MAX_COMPONENTS];
extern u32 g_ecs_component_count;
