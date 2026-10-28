#pragma once

#include <Log.h>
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

// The C bridge: the math helpers a script calls in the engine. The FFI trusts what it is
// told, so a script declares each function it uses. The math is in single precision. A
// vector is three floats, a quaternion four floats as w, x, y, z, and a matrix sixteen
// floats, and each function that returns one writes it to the pointer given last.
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
        return Math::DotProduct(Vector3f(a[0], a[1], a[2]), Vector3f(b[0], b[1], b[2]));
    }

    CORE_API inline void Math_Vec3Cross(const float* a, const float* b, float* result)
    {
        const Vector3f cross = Math::CrossProduct(Vector3f(a[0], a[1], a[2]), Vector3f(b[0], b[1], b[2]));

        result[0] = cross.x;
        result[1] = cross.y;
        result[2] = cross.z;
    }

    CORE_API inline float Math_Vec3Length(const float* v)
    {
        return Vector3f(v[0], v[1], v[2]).Length();
    }

    CORE_API inline void Math_Vec3Normalize(const float* v, float* result)
    {
        const Vector3f normal = Vector3f(v[0], v[1], v[2]).Normalize();

        result[0] = normal.x;
        result[1] = normal.y;
        result[2] = normal.z;
    }

    CORE_API inline void Math_Vec3Lerp(const float* a, const float* b, float t, float* result)
    {
        const Vector3f lerped = Math::Lerp(Vector3f(a[0], a[1], a[2]), Vector3f(b[0], b[1], b[2]), t);

        result[0] = lerped.x;
        result[1] = lerped.y;
        result[2] = lerped.z;
    }

    CORE_API inline float Math_Vec3Angle(const float* a, const float* b)
    {
        return Math::AngleBetween(Vector3f(a[0], a[1], a[2]), Vector3f(b[0], b[1], b[2]));
    }

    CORE_API inline void Math_QuatFromAxisAngle(const float* axis, float angle, float* result)
    {
        const Math::Quaternion<float> q = Math::Quaternion<float>::FromAxisAngle(Vector3f(axis[0], axis[1], axis[2]), angle);

        result[0] = q.w;
        result[1] = q.wi;
        result[2] = q.wj;
        result[3] = q.wk;
    }

    CORE_API inline void Math_QuatFromEuler(const float* euler, float* result)
    {
        const Math::Quaternion<float> q = Math::Quaternion<float>::FromEulerAngles(Vector3f(euler[0], euler[1], euler[2]));

        result[0] = q.w;
        result[1] = q.wi;
        result[2] = q.wj;
        result[3] = q.wk;
    }

    CORE_API inline void Math_QuatMultiply(const float* a, const float* b, float* result)
    {
        const Math::Quaternion<float> product = Math::Quaternion<float>(a[0], a[1], a[2], a[3]) * Math::Quaternion<float>(b[0], b[1], b[2], b[3]);

        result[0] = product.w;
        result[1] = product.wi;
        result[2] = product.wj;
        result[3] = product.wk;
    }

    CORE_API inline void Math_QuatRotate(const float* q, const float* v, float* result)
    {
        const Vector3f rotated = Math::Quaternion<float>(q[0], q[1], q[2], q[3]).Rotate(Vector3f(v[0], v[1], v[2]));

        result[0] = rotated.x;
        result[1] = rotated.y;
        result[2] = rotated.z;
    }

    CORE_API inline void Math_QuatToMatrix(const float* q, float* result)
    {
        const Math::Matrix<float, 4, 4> matrix = Math::Quaternion<float>(q[0], q[1], q[2], q[3]).ToMatrix();

        std::memcpy(result, matrix.Data, sizeof(float) * 16);
    }

    CORE_API inline void Math_Perspective(float fov_y, float aspect_ratio, float near_plane, float far_plane, float* result)
    {
        const Math::Matrix<float, 4, 4> matrix = Math::Perspective(fov_y, aspect_ratio, near_plane, far_plane);

        std::memcpy(result, matrix.Data, sizeof(float) * 16);
    }

    CORE_API inline void Math_Orthographic(float left, float right, float bottom, float top, float near_plane, float far_plane, float* result)
    {
        const Math::Matrix<float, 4, 4> matrix = Math::Orthographic(left, right, bottom, top, near_plane, far_plane);

        std::memcpy(result, matrix.Data, sizeof(float) * 16);
    }

    CORE_API inline void Math_TRS(const float* location, const float* rotation, const float* scale, float* result)
    {
        const Math::Matrix<float, 4, 4> matrix = Math::TRS(
            Vector3f(location[0], location[1], location[2]),
            Math::Quaternion<float>(rotation[0], rotation[1], rotation[2], rotation[3]),
            Vector3f(scale[0], scale[1], scale[2]));

        std::memcpy(result, matrix.Data, sizeof(float) * 16);
    }

    // The queue of the log for a console in a script. While it is on, the messages sent to
    // the console are kept, and Log_PopConsoleMessage takes the oldest out into the buffer,
    // cut to its capacity, with 0 an info, 1 a warning and 2 an error written to level.
    // Returns false when there is none.
    CORE_API inline void Log_SetConsoleQueue(bool enabled)
    {
        Log::SetConsoleQueue(enabled);
    }

    CORE_API inline bool Log_PopConsoleMessage(char* message, uint32_t capacity, uint8_t* level)
    {
        Log::Level popped = Log::Level::Info;
        const bool found = Log::PopConsoleMessage(popped, message, capacity);

        if (found)
        {
            *level = static_cast<uint8_t>(popped);
        }

        return found;
    }

    CORE_API inline void Math_TRSEuler(const float* location, const float* euler, const float* scale, float* result)
    {
        const Math::Matrix<float, 4, 4> matrix = Math::TRSEuler(
            Vector3f(location[0], location[1], location[2]),
            Vector3f(euler[0], euler[1], euler[2]),
            Vector3f(scale[0], scale[1], scale[2]));

        std::memcpy(result, matrix.Data, sizeof(float) * 16);
    }
}
