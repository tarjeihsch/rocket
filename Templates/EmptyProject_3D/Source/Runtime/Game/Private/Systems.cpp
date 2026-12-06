#include "Systems.h"

#include <ECS.h>
#include <Math/MathUtils.h>
#include <Rendering.h>

#include "Components.h"

namespace
{
	const Vector3 Forward = Vector3(0.0f, 0.0f, 1.0f);

	Matrix4x4 GetWorldMatrix(ActorID actor)
	{
		const Transform* transform = ECS::FindComponent<Transform>(actor);
		return transform != nullptr ? Math::TRS(transform->position, transform->rotation, transform->scale) : Matrix4x4::Identity();
	}

	Rendering::LightParams MakeLightParams(ActorID actor, const Light& light)
	{
		Rendering::LightParams params;
		params.type = light.type;
		params.color = light.color;
		params.intensity = light.intensity;
		params.range = light.range;
		params.inner_angle = light.inner_angle;
		params.outer_angle = light.outer_angle;

		if (const Transform* transform = ECS::FindComponent<Transform>(actor))
		{
			params.position = transform->position;
			params.direction = transform->rotation.Rotate(Forward);
		}

		return params;
	}

	Rendering::ViewParams MakeViewParams(ActorID actor, const Camera& camera)
	{
		Rendering::ViewParams params;
		params.camera = GetWorldMatrix(actor);
		params.vertical_fov = camera.vertical_fov;
		params.near_plane = camera.near_plane;
		params.exposure = camera.exposure;
		return params;
	}
}

void RenderSystem(float)
{
	ECS::ForEach<Renderable>([](ActorID actor, Renderable& renderable)
	{
		Rendering::SetTransform(renderable.handle, GetWorldMatrix(actor));
		Rendering::SetModel(renderable.handle, renderable.model);
		Rendering::SetMaterial(renderable.handle, 0, renderable.material);
		Rendering::SetVisible(renderable.handle, renderable.visible);
		Rendering::SetCastShadows(renderable.handle, renderable.cast_shadows);
	});

	ECS::ForEach<Light>([](ActorID actor, Light& light)
	{
		Rendering::SetLight(light.handle, MakeLightParams(actor, light));
	});

	ECS::ForEach<Camera>([](ActorID actor, Camera& camera)
	{
		Rendering::SetView(camera.handle, MakeViewParams(actor, camera));
	});
}
