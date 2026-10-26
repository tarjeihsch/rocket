#pragma once

#include <Archive.h>
#include <CoreTypes.h>
#include <Math/Quaternion.h>
#include <Math/Vector.h>

namespace Physics
{
    enum class BodyType : u32
    {
        Static,
        Kinematic,
        Dynamic
    };

    // Names a body in the physics world. It is a plain ID, so it can live in a
    // component, but unlike an asset ID it only exists once the body is created.
    struct RigidbodyHandle
    {
        u64 id = 0;

        bool operator==(const RigidbodyHandle&) const = default;
    };

    struct BodyPose
    {
        Vector3 position;
        Quaternion rotation;

        friend Archive& operator<<(Archive& archive, BodyPose& pose)
        {
            archive << pose.position << pose.rotation;
            return archive;
        }
    };

    struct RigidbodyDesc
    {
        BodyType type = BodyType::Dynamic;
        Vector3 position = Vector3::ZeroVector();
        Quaternion rotation = Quaternion::Identity();
        Vector3 half_extent = Vector3::OneVector();

        // Where the box is centered, in the space of the body.
        Vector3 center = Vector3::ZeroVector();
        float density = 1.0f;
        u64 user_data = 0;
    };

    // What a ray cast found. Nothing else is valid when hit is false.
    struct RayCastHit
    {
        bool hit = false;
        RigidbodyHandle body;
        Vector3 point;
        Vector3 normal;
        float distance = 0.0f;
    };

    // A body that moved during a fixed step.
    struct BodyMoveEvent
    {
        u64 user_data;
        BodyPose pose;
        bool asleep;
    };
}
