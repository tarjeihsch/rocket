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

    // What a shape is and what a query traces, in one list, as Unreal's ECollisionChannel. A shape has one
    // channel as its object type. A ray traces along one channel. Games name their own channels from
    // GameTraceChannel1 on, up to MaxCollisionChannels in all.
    enum class CollisionChannel : u8
    {
        WorldStatic,
        WorldDynamic,
        Pawn,
        Visibility,
        Camera,
        PhysicsBody,
        GameTraceChannel1,
    };

    constexpr u32 MaxCollisionChannels = 64;

    constexpr u64 ChannelBit(CollisionChannel channel)
    {
        return 1ull << static_cast<u32>(channel);
    }

    // How a shape takes part in collision: its object type, and the channels it blocks (one bit each, from
    // ChannelBit). Two shapes collide when each blocks the other's object type. A ray hits a shape that
    // blocks the ray's channel. The default is Unreal's BlockAll.
    struct CollisionProfile
    {
        CollisionChannel object_type = CollisionChannel::WorldStatic;
        u64 blocks = ~0ull;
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

    // A triangle of a submesh, counter-clockwise seen from outside.
    struct Triangle
    {
        Vector3 vertices[3];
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
