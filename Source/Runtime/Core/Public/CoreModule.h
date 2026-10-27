#pragma once

#include <Math/MathUtils.h>

#include <cstring>

// The job system that runs the engine's asynchronous work, and the tick that runs the
// jobs of its main lane. Registered before any module that schedules work.
class IModule* GetCoreModule();

// Marks a function of the C bridge as exported from the executable, so that the FFI of
// a script finds it by name in ffi.C.
#ifndef CORE_API
#if defined(_WIN32)
#define CORE_API __declspec(dllexport)
#else
#define CORE_API __attribute__((visibility("default")))
#endif
#endif

namespace CoreMath
{
    // A vector is three floats, a quaternion four floats as w, x, y, z, and a matrix sixteen
    // floats, as the C bridge takes and returns them.
    inline Vector3f LoadVector3(const float* v)
    {
        return Vector3f(v[0], v[1], v[2]);
    }

    inline void StoreVector3(const Vector3f& v, float* result)
    {
        result[0] = v.x;
        result[1] = v.y;
        result[2] = v.z;
    }

    inline Math::Quaternion<float> LoadQuaternion(const float* q)
    {
        return Math::Quaternion<float>(q[0], q[1], q[2], q[3]);
    }

    inline void StoreQuaternion(const Math::Quaternion<float>& q, float* result)
    {
        result[0] = q.w;
        result[1] = q.wi;
        result[2] = q.wj;
        result[3] = q.wk;
    }

    inline void StoreMatrix(const Math::Matrix<float, 4, 4>& m, float* result)
    {
        std::memcpy(result, m.Data, sizeof(float) * 16);
    }
}

// The C bridge: the math helpers a script calls in the engine. The FFI trusts what it is
// told, so a script declares each function it uses. The math is in single precision, and
// each function that returns a vector, quaternion or matrix writes it to the pointer given last.
extern "C"
{
    CORE_API inline float Math_Clamp(float value, float low, float high)
    {
        return Math::Clamp(value, low, high);
    }

    CORE_API inline float Math_Lerp(float a, float b, float t)
    {
        return Math::Lerp(a, b, t);
    }

    CORE_API inline float Math_Vec3Dot(const float* a, const float* b)
    {
        return Math::DotProduct(CoreMath::LoadVector3(a), CoreMath::LoadVector3(b));
    }

    CORE_API inline void Math_Vec3Cross(const float* a, const float* b, float* result)
    {
        CoreMath::StoreVector3(Math::CrossProduct(CoreMath::LoadVector3(a), CoreMath::LoadVector3(b)), result);
    }

    CORE_API inline float Math_Vec3Length(const float* v)
    {
        return CoreMath::LoadVector3(v).Length();
    }

    CORE_API inline void Math_Vec3Normalize(const float* v, float* result)
    {
        CoreMath::StoreVector3(CoreMath::LoadVector3(v).Normalize(), result);
    }

    CORE_API inline void Math_Vec3Lerp(const float* a, const float* b, float t, float* result)
    {
        CoreMath::StoreVector3(Math::Lerp(CoreMath::LoadVector3(a), CoreMath::LoadVector3(b), t), result);
    }

    CORE_API inline float Math_Vec3Angle(const float* a, const float* b)
    {
        return Math::AngleBetween(CoreMath::LoadVector3(a), CoreMath::LoadVector3(b));
    }

    CORE_API inline void Math_QuatFromAxisAngle(const float* axis, float angle, float* result)
    {
        CoreMath::StoreQuaternion(Math::Quaternion<float>::FromAxisAngle(CoreMath::LoadVector3(axis), angle), result);
    }

    CORE_API inline void Math_QuatFromEuler(const float* euler, float* result)
    {
        CoreMath::StoreQuaternion(Math::Quaternion<float>::FromEulerAngles(CoreMath::LoadVector3(euler)), result);
    }

    CORE_API inline void Math_QuatMultiply(const float* a, const float* b, float* result)
    {
        CoreMath::StoreQuaternion(CoreMath::LoadQuaternion(a) * CoreMath::LoadQuaternion(b), result);
    }

    CORE_API inline void Math_QuatRotate(const float* q, const float* v, float* result)
    {
        CoreMath::StoreVector3(CoreMath::LoadQuaternion(q).Rotate(CoreMath::LoadVector3(v)), result);
    }

    CORE_API inline void Math_QuatToMatrix(const float* q, float* result)
    {
        CoreMath::StoreMatrix(CoreMath::LoadQuaternion(q).ToMatrix(), result);
    }

    CORE_API inline void Math_Perspective(float fov_y, float aspect_ratio, float near_plane, float far_plane, float* result)
    {
        CoreMath::StoreMatrix(Math::Perspective(fov_y, aspect_ratio, near_plane, far_plane), result);
    }

    CORE_API inline void Math_Orthographic(float left, float right, float bottom, float top, float near_plane, float far_plane, float* result)
    {
        CoreMath::StoreMatrix(Math::Orthographic(left, right, bottom, top, near_plane, far_plane), result);
    }
}
