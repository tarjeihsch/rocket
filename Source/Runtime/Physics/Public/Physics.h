#pragma once

#include <span>
#include <vector>

#include <PhysicsTypes.h>

namespace Physics
{
    void Initialize();
    void Shutdown();

    // Advances the simulation by one fixed step and records the bodies that
    // moved. The physics tick calls this as many times as the frame's time
    // holds whole steps.
    void Step();

    // The bodies that moved in the steps of the current frame, in step order. A
    // body that moved in several steps appears once per step, so the poses of
    // consecutive steps stay available for interpolation.
    std::span<const BodyMoveEvent> GetMoveEvents();

    // How far the frame has advanced from the last step towards the next one,
    // from 0 to 1.
    float GetInterpolationAlpha();

    // A body with no shapes, at the pose. The user data comes back in its move events.
    RigidbodyHandle CreateBody(BodyType type, const BodyPose& pose, u64 user_data);
    void DestroyBody(RigidbodyHandle body);
    bool IsValid(RigidbodyHandle body);

    // The user data the body was created with.
    u64 GetUserData(RigidbodyHandle body);

    // Set before the body's submeshes are uploaded, which take their form from the type.
    void SetBodyType(RigidbodyHandle body, BodyType type);

    // Gives the body the submesh that has the key, made of the triangles in the space of the body times
    // the scale, colliding as the profile says. It replaces the one the body had, and no triangles take it
    // away. Returns false when the submesh cannot be made, which keeps the old one. A static body collides
    // with the triangles, and any other body with their convex hull.
    bool UploadSubmesh(RigidbodyHandle body, u64 key, std::span<const Triangle> triangles, const Vector3& scale, const CollisionProfile& profile = {});

    // The triangles of the body's submeshes as they collide, in the world, which it clears first. For
    // drawing what a body is to the physics.
    void GetTriangles(RigidbodyHandle body, std::vector<Triangle>& triangles);

    // Moves the body without simulating the way there, and wakes it.
    void Teleport(RigidbodyHandle body, const Vector3& position, const Quaternion& rotation);

    BodyPose GetPose(RigidbodyHandle body);

    Vector3 GetLinearVelocity(RigidbodyHandle body);
    void SetLinearVelocity(RigidbodyHandle body, const Vector3& velocity);

    Vector3 GetAngularVelocity(RigidbodyHandle body);
    void SetAngularVelocity(RigidbodyHandle body, const Vector3& velocity);

    void ApplyForce(RigidbodyHandle body, const Vector3& force);
    void ApplyTorque(RigidbodyHandle body, const Vector3& torque);
    void ApplyImpulse(RigidbodyHandle body, const Vector3& impulse);

    float GetMass(RigidbodyHandle body);

    // Casts a ray along the unit direction and returns the closest body within max_distance with a shape
    // that blocks the channel, as Unreal's LineTraceSingleByChannel.
    RayCastHit RayCast(const Vector3& origin, const Vector3& direction, float max_distance, CollisionChannel channel);

    bool IsAwake(RigidbodyHandle body);
    void SetAwake(RigidbodyHandle body, bool awake);
}

class IModule* GetPhysicsModule();
