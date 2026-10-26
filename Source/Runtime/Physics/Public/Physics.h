#pragma once

#include <span>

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

    RigidbodyHandle CreateBody(const RigidbodyDesc& desc);
    void DestroyBody(RigidbodyHandle body);

    // Replaces the box of the body, which keeps its velocity, and updates its
    // mass to the new box.
    void SetBox(RigidbodyHandle body, const Vector3& half_extent, const Vector3& center);
    bool IsValid(RigidbodyHandle body);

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

    // Casts a ray along the unit direction and returns the closest body it meets
    // within max_distance.
    RayCastHit RayCast(const Vector3& origin, const Vector3& direction, float max_distance);

    bool IsAwake(RigidbodyHandle body);
    void SetAwake(RigidbodyHandle body, bool awake);
}

class IModule* GetPhysicsModule();
