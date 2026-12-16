#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <vector>

#include <Color.h>
#include <CoreTypes.h>
#include <Math/Quaternion.h>
#include <Math/Vector.h>

using ActorID = u32;

constexpr ActorID InvalidActorID = 0xFFFFFFFFu;

// A member of a component, by the pointer to it. The compiler checks that the member
// exists and has the type it has, so the metadata cannot name a field the component lost.
template<typename Class, typename Type>
struct ComponentField
{
    std::string_view name;
    Type Class::* pointer;
};

// What a component says of itself, by specializing ComponentMetadata beside its type. Each
// piece is optional, and a component that has none is held in the same way and stays in C++:
//
//     template<>
//     struct ComponentMetadata<Body>
//     {
//         // In level images, under this name. Also the name of the component in scripts.
//         static constexpr std::string_view ComponentName = "body";
//
//         // The members scripts see, in order. Needs a ComponentName.
//         static constexpr auto members = std::tuple{ ComponentField{ "x", &Body::x } };
//
//         // How many of the component there can be. 1024 when left out.
//         static constexpr u32 Capacity = 64;
//
//         // After the component is added, or its level image is loaded, and before it is
//         // removed, or its actor is, or the ECS is cleared. A hook can read the other
//         // components of the actor, but not those a removal has already taken away.
//         static void OnCreate(ActorID actor, Body& body);
//         static void OnDestroy(ActorID actor, Body& body);
//     };
//
// Every name here is a string literal, as scripts read them as C strings.
template<typename T>
struct ComponentMetadata {};

template<typename T>
concept ComponentNamed = requires { ComponentMetadata<T>::ComponentName; };

template<typename T>
concept ComponentScriptable = requires { ComponentMetadata<T>::members; };

// The C name of the type of a component member, which the FFI declares the layout with.
// A member of another type needs its name declared here.
template<typename T>
inline constexpr bool ECSDependentFalse = false;

template<typename T>
struct ECSCType
{
    static_assert(ECSDependentFalse<T>, "The C name of this member type is not declared: specialize ECSCType for it");
};

// An enum is its underlying type to the scripts.
template<typename T> requires std::is_enum_v<T>
struct ECSCType<T> : ECSCType<std::underlying_type_t<T>> {};

template<> struct ECSCType<bool> { static constexpr std::string_view name = "bool"; };
template<> struct ECSCType<float> { static constexpr std::string_view name = "float"; };
template<> struct ECSCType<double> { static constexpr std::string_view name = "double"; };
template<> struct ECSCType<int8_t> { static constexpr std::string_view name = "int8_t"; };
template<> struct ECSCType<int16_t> { static constexpr std::string_view name = "int16_t"; };
template<> struct ECSCType<int32_t> { static constexpr std::string_view name = "int32_t"; };
template<> struct ECSCType<int64_t> { static constexpr std::string_view name = "int64_t"; };
template<> struct ECSCType<uint8_t> { static constexpr std::string_view name = "uint8_t"; };
template<> struct ECSCType<uint16_t> { static constexpr std::string_view name = "uint16_t"; };
template<> struct ECSCType<uint32_t> { static constexpr std::string_view name = "uint32_t"; };
template<> struct ECSCType<uint64_t> { static constexpr std::string_view name = "uint64_t"; };

// The math types are declared to the FFI by the VM, under these names.
template<> struct ECSCType<Vector2> { static constexpr std::string_view name = "Vector2"; };
template<> struct ECSCType<Vector3> { static constexpr std::string_view name = "Vector3"; };
template<> struct ECSCType<Vector4> { static constexpr std::string_view name = "Vector4"; };
template<> struct ECSCType<Quaternion> { static constexpr std::string_view name = "Quaternion"; };
template<> struct ECSCType<LinearColor> { static constexpr std::string_view name = "LinearColor"; };

// An array member is a fixed number of its element, which the scripts index from 0.
template<typename T>
struct ECSArray
{
    using Element = T;
    static constexpr u32 count = 0;
};

template<typename T, size_t N>
struct ECSArray<std::array<T, N>>
{
    static_assert(N > 0 && ECSArray<T>::count == 0, "An array member holds at least one element, which is not an array");

    using Element = T;
    static constexpr u32 count = static_cast<u32>(N);
};

// The names of the values of an enum, which a level names them by. A game specializes it
// beside the enum, with a name for every enumerator, at the index of its value:
//
//     template<> struct ECSEnum<Mode>
//     {
//         static constexpr std::array names = { std::string_view("off"), std::string_view("on") };
//     };
template<typename T>
struct ECSEnum {};

template<typename T>
concept ECSEnumNamed = requires { ECSEnum<T>::names; };

// A member of a component as the scripts see it: its name, the C name of its type, where it
// is in the component, and the names of its values when it is an enum that has them. An array
// has the type of its element and the number of them, which is 0 for a member of one value.
struct ECSField
{
    std::string_view name;
    std::string_view type;
    size_t offset;
    std::span<const std::string_view> enumerators;
    u32 count = 0;
};

namespace ECS
{
    template<typename Class, typename Type>
    ECSField DescribeMember(const ComponentField<Class, Type>& field, const Class& sample)
    {
        const char* base = reinterpret_cast<const char*>(&sample);
        const char* address = reinterpret_cast<const char*>(&(sample.*field.pointer));

        using Element = typename ECSArray<Type>::Element;
        std::span<const std::string_view> enumerators;

        if constexpr (ECSEnumNamed<Element>)
        {
            enumerators = ECSEnum<Element>::names;
        }

        return ECSField{ field.name, ECSCType<Element>::name, static_cast<size_t>(address - base), enumerators, ECSArray<Type>::count };
    }

    // The fields of a component, from the members its metadata names.
    template<ComponentScriptable T>
    std::vector<ECSField> DescribeComponent()
    {
        static_assert(std::is_standard_layout_v<T>);

        // The offsets are taken from a value of the type, which the members point into.
        const T sample{};
        std::vector<ECSField> fields;

        std::apply([&](const auto&... field)
        {
            (fields.push_back(DescribeMember(field, sample)), ...);
        }, ComponentMetadata<T>::members);

        return fields;
    }
}
