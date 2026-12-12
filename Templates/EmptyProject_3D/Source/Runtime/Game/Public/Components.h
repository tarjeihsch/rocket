#pragma once

#include <string_view>
#include <tuple>

#include <ComponentMetadata.h>
#include <Math/Quaternion.h>
#include <Math/Vector.h>

struct Transform
{
	Vector3 position;
	Quaternion rotation;
	Vector3 scale = Vector3(1.0f, 1.0f, 1.0f);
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
