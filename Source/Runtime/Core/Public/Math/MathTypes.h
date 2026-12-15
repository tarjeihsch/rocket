#pragma once

#include <cmath>
#include <cfloat>
#include <cstddef>
#include <type_traits>

#include "CoreTypes.h"

#ifdef MATH_REAL_64
    using Real = double;
    #define PI 3.14
    #define RAD(x) x * (PI / 180.0)
    #define DEG(x) x * (180.0 / PI)
#else
    using Real = float;
    #define PI 3.14f
    #define RAD(x) x * (PI / 180.0f)
    #define DEG(x) x * (180.0f / PI)
#endif

namespace Math
{
    inline constexpr uint8_t Min(uint8_t A, uint8_t B)
    {
        return A < B ? A : B;
    }

    inline constexpr uint8_t Max(uint8_t A, uint8_t B)
    {
        return A > B ? A : B;
    }

    inline constexpr int32_t Min(int32_t A, int32_t B)
    {
        return A + ((B - A) & ((B - A) >> 31));
    }

    inline constexpr int32_t Max(int32_t A, int32_t B)
    {
        return A - ((A - B) & ((A - B) >> 31));
    }

    inline constexpr uint32_t Min(uint32_t A, uint32_t B)
    {
        return A < B ? A : B;
    }

    inline constexpr uint32_t Max(uint32_t A, uint32_t B)
    {
        return A > B ? A : B;
    }

    inline constexpr uint64_t Min(uint64_t A, uint64_t B)
    {
        return A < B ? A : B;
    }

    inline constexpr uint64_t Max(uint64_t A, uint64_t B)
    {
        return A > B ? A : B;
    }

    inline constexpr int64_t Min(int64_t A, int64_t B)
    {
        return A < B ? A : B;
    }

    inline constexpr int64_t Max(int64_t A, int64_t B)
    {
        return A > B ? A : B;
    }

    inline float Min(float A, float B)
    {
        return A < B ? A : B;
    }

    inline float Max(float A, float B)
    {
        return A > B ? A : B;
    }

    inline constexpr double Min(double A, double B)
    {
        return A < B ? A : B;
    }

    inline constexpr double Max(double A, double B)
    {
        return A > B ? A : B;
    }

    template<typename T> requires std::is_enum_v<T>
    inline constexpr T Min(T A, T B)
    {
        return A < B ? A : B;
    }

    template<typename T> requires std::is_enum_v<T>
    inline constexpr T Max(T A, T B)
    {
        return A > B ? A : B;
    }

    // Vector.h defines it, and includes this. A vector is complete wherever one is passed in.
    template<typename T, size_t N>
    struct Vector;

    // Each component the smaller of the two, or the larger. Clamp below works on vectors through these.
    template<typename T, size_t N>
    inline Vector<T, N> Min(const Vector<T, N>& A, const Vector<T, N>& B)
    {
        Vector<T, N> Result;

        for (size_t Index = 0; Index < N; ++Index)
        {
            Result.data[Index] = A.data[Index] < B.data[Index] ? A.data[Index] : B.data[Index];
        }

        return Result;
    }

    template<typename T, size_t N>
    inline Vector<T, N> Max(const Vector<T, N>& A, const Vector<T, N>& B)
    {
        Vector<T, N> Result;

        for (size_t Index = 0; Index < N; ++Index)
        {
            Result.data[Index] = A.data[Index] > B.data[Index] ? A.data[Index] : B.data[Index];
        }

        return Result;
    }

    template <typename T>
    inline constexpr T Clamp(T Value, T Low, T High)
    {
        return Max(Low, Min(Value, High));
    }

    template<typename T>
    inline constexpr T Abs(T value) 
    {
        return value < T(0) ? -value : value;
    }
}
