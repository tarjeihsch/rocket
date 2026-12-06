#pragma once

#include <array>
#include <string_view>
#include <tuple>

#include <ComponentMetadata.h>
#include <ECSTypes.h>
#include <Math/Quaternion.h>
#include <Math/Vector.h>
#include <RenderingTypes.h>

struct Transform
{
	Vector3 position;
	Quaternion rotation;
	Vector3 scale = Vector3(1.0f, 1.0f, 1.0f);
};

struct Renderable
{
	u64 model = 0;
	u64 material = 0;
	bool visible = true;
	bool cast_shadows = true;
	Rendering::InstanceHandle handle;
};

struct Camera
{
	float vertical_fov = 1.0f;
	float near_plane = 0.1f;
	float exposure = 15.0f;
	Rendering::ViewHandle handle;
};

struct Light
{
	Rendering::LightType type = Rendering::LightType::Point;
	Vector3 color = Vector3(1.0f, 1.0f, 1.0f);
	float intensity = 100.0f;
	float range = 10.0f;
	float inner_angle = 0.4f;
	float outer_angle = 0.6f;
	Rendering::LightHandle handle;
};

template<> struct ECSCType<Rendering::InstanceHandle> : ECSCType<u32> {};
template<> struct ECSCType<Rendering::LightHandle> : ECSCType<u32> {};
template<> struct ECSCType<Rendering::ViewHandle> : ECSCType<u32> {};

template<>
struct ECSEnum<Rendering::LightType>
{
	static constexpr std::array names = { 
		std::string_view("directional"), 
		std::string_view("point"), 
		std::string_view("spot") 
	};
};

template<>
struct ComponentMetadata<Transform>
{
	static constexpr std::string_view ComponentName = "transform";

	static constexpr auto members = std::tuple{
		ComponentField{ "position", &Transform::position },
		ComponentField{ "rotation", &Transform::rotation },
		ComponentField{ "scale", &Transform::scale }
	};
};

template<>
struct ComponentMetadata<Renderable>
{
	static constexpr std::string_view ComponentName = "mesh_renderer";

	static constexpr auto members = std::tuple{
		ComponentField{ "model", &Renderable::model },
		ComponentField{ "material", &Renderable::material },
		ComponentField{ "visible", &Renderable::visible },
		ComponentField{ "cast_shadows", &Renderable::cast_shadows },
		ComponentField{ "instance", &Renderable::handle }
	};

	static void OnCreate(ActorID actor, Renderable& renderer);
	static void OnDestroy(ActorID actor, Renderable& renderer);
};

template<>
struct ComponentMetadata<Camera>
{
	static constexpr std::string_view ComponentName = "camera";

	static constexpr auto members = std::tuple{
		ComponentField{ "vertical_fov", &Camera::vertical_fov },
		ComponentField{ "near_plane", &Camera::near_plane },
		ComponentField{ "exposure", &Camera::exposure },
		ComponentField{ "view", &Camera::handle }
	};

	static void OnCreate(ActorID actor, Camera& camera);
	static void OnDestroy(ActorID actor, Camera& camera);
};

template<>
struct ComponentMetadata<Light>
{
	static constexpr std::string_view ComponentName = "light";

	static constexpr auto members = std::tuple{
		ComponentField{ "type", &Light::type },
		ComponentField{ "color", &Light::color },
		ComponentField{ "intensity", &Light::intensity },
		ComponentField{ "range", &Light::range },
		ComponentField{ "inner_angle", &Light::inner_angle },
		ComponentField{ "outer_angle", &Light::outer_angle },
		ComponentField{ "light", &Light::handle }
	};

	static void OnCreate(ActorID actor, Light& light);
	static void OnDestroy(ActorID actor, Light& light);
};
