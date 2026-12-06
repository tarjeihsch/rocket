#include "Components.h"

#include <Math/Matrix.h>
#include <Rendering.h>

// RenderSystem gives each handle its transform and parameters before the frame renders.

void ComponentMetadata<Renderable>::OnCreate(ActorID, Renderable& renderer)
{
	Rendering::InstanceParams params;
	params.visible = renderer.visible;
	params.cast_shadows = renderer.cast_shadows;

	renderer.handle = Rendering::CreateInstance(renderer.model, Matrix4x4::Identity(), params);
	Rendering::SetMaterial(renderer.handle, 0, renderer.material);
}

void ComponentMetadata<Renderable>::OnDestroy(ActorID, Renderable& renderer)
{
	Rendering::DestroyInstance(renderer.handle);
	renderer.handle = {};
}

void ComponentMetadata<Camera>::OnCreate(ActorID, Camera& camera)
{
	camera.handle = Rendering::CreateView({});
}

void ComponentMetadata<Camera>::OnDestroy(ActorID, Camera& camera)
{
	Rendering::DestroyView(camera.handle);

	camera.handle = {};
}

void ComponentMetadata<Light>::OnCreate(ActorID, Light& light)
{
	light.handle = Rendering::CreateLight({});
}

void ComponentMetadata<Light>::OnDestroy(ActorID, Light& light)
{
	Rendering::DestroyLight(light.handle);

	light.handle = {};
}
