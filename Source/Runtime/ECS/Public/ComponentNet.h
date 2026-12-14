#pragma once

#include <array>
#include <bit>
#include <span>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>

#include <Archive.h>
#include <CoreTypes.h>
#include <Hash.h>
#include <Math/Quaternion.h>
#include <Math/Vector.h>

#include "ComponentMetadata.h"

// Which members of a component go over the network, and how. A component lists them in its
// metadata, and a replication system sends any component through the codec made from them:
//
//     template<>
//     struct ComponentMetadata<Body>
//     {
//         static constexpr std::string_view ComponentName = "body";
//
//         static constexpr auto replicated = std::tuple{
//             NetField{ "position", &Body::position, Encoding::Quantize{ -2048.0f, 2048.0f, 0.001f } },
//             NetField{ "target", &Body::target, NetActorRef{} },
//             NetField{ "visible", &Body::visible },
//         };
//
//         // To whom the component is sent. Always when left out.
//         static constexpr NetPolicy Replication = NetPolicy::SkipOwner;
//
//         // Whether to send it for this actor once the actor exists on a client.
//         static bool NetCondition(ActorID actor, const Body& body);
//
//         // The state of the actor's simulation that is not in the component, which a client
//         // that predicts the actor saves each tick, and restores from the server.
//         static void NetSaveState(ActorID actor, const Body& body, ArchiveWriter& writer);
//         static void NetRestoreState(ActorID actor, Body& body, ArchiveReader& reader);
//     };
//
// An empty tuple replicates that the actor has the component, and nothing of it.
enum class NetPolicy : u8
{
    Always,
    InitialOnly,
    OwnerOnly,
    SkipOwner,
};

template<typename Class, typename Type, typename E = Encoding::Default>
struct NetField
{
    std::string_view name;
    Type Class::* pointer;
    E encoding = {};
};

template<typename Class, typename Type>
NetField(std::string_view, Type Class::*) -> NetField<Class, Type, Encoding::Default>;

template<typename Class, typename Type, typename E>
NetField(std::string_view, Type Class::*, E) -> NetField<Class, Type, E>;

// The encoding of an ActorID member. A local ID means nothing to another process, so every
// member that holds an actor takes it: the actor goes as its network ID, through the map the
// replication system gives the codec, or as none when the map has no ID for it.
struct NetActorRef {};

inline constexpr u32 NetNoActor = 0xFFFFFFFFu;

struct NetActorMap
{
    // NetNoActor for an actor that has no network ID.
    u32 (*to_net)(ActorID actor);

    // InvalidActorID for an ID with no actor.
    ActorID (*to_local)(u32 id);

    // The width of a network ID, 1 to 32.
    u32 id_bits;
};

// What the replication system needs of a component, made from its metadata, as plain
// function pointers. The fields are a mask with a bit for each NetField, in their order.
struct ComponentNetCodec
{
    // The component's name, its fields, their types and encodings, and its policy.
    u64 schema_hash;
    u32 field_count;

    // Of all the fields, or ArchiveUnbounded.
    u32 max_bits;
    NetPolicy policy;

    void (*write)(ArchiveWriter& writer, const void* component, u32 fields, const NetActorMap& map);

    // Leaves the fields not in the mask as they are.
    void (*read)(ArchiveReader& reader, void* component, u32 fields, const NetActorMap& map);

    // The fields whose encoded value differs from the shadow's, which are copied into it. The
    // others keep the value last copied, so a drift below the precision adds up until it shows.
    u32 (*detect)(const void* component, void* shadow);

    // Null when the metadata has none of the hook.
    bool (*condition)(ActorID actor, const void* component);
    void (*save_state)(ActorID actor, const void* component, ArchiveWriter& writer);
    void (*restore_state)(ActorID actor, void* component, ArchiveReader& reader);

    // Writes the actors the NetActorRef fields hold, up to the capacity, and answers how many
    // there are. Null when the component has no such field.
    u32 (*collect_refs)(const void* component, ActorID* actors, u32 capacity);
};

template<typename T>
concept ComponentReplicated = requires { ComponentMetadata<T>::replicated; };

template<typename T>
concept ComponentHasNetCondition = requires(ActorID actor, const T& component) { { ComponentMetadata<T>::NetCondition(actor, component) } -> std::same_as<bool>; };

template<typename T>
concept ComponentHasNetState = requires(ActorID actor, T& component, const T& constant, ArchiveWriter& writer, ArchiveReader& reader)
{
    ComponentMetadata<T>::NetSaveState(actor, constant, writer);
    ComponentMetadata<T>::NetRestoreState(actor, component, reader);
};

namespace ECS
{
    template<typename Field>
    struct NetFieldTraits;

    template<typename Class, typename Type, typename E>
    struct NetFieldTraits<NetField<Class, Type, E>>
    {
        using Value = Type;
        using EncodingType = E;

        static constexpr bool IsRef = std::same_as<E, NetActorRef>;

        // An enum the levels name the values of goes as the index of its name.
        static constexpr bool IsNamedEnum = std::same_as<E, ::Encoding::Default> && std::is_enum_v<Type> && ECSEnumNamed<Type>;

        static_assert(!IsRef || std::same_as<Type, ActorID>, "NetActorRef is for ActorID members");

        static constexpr ::Encoding::Range NamedRange()
        {
            return { 0, static_cast<i64>(ECSEnum<Type>::names.size()) - 1 };
        }

        static constexpr u32 MaxBits(const E& encoding)
        {
            if constexpr (IsRef)
            {
                return 1 + 32;
            }
            else if constexpr (IsNamedEnum)
            {
                return GetMaxBits<Type>(NamedRange());
            }
            else
            {
                return GetMaxBits<Type>(encoding);
            }
        }

        static void Write(ArchiveWriter& writer, const Type& value, const E& encoding, const NetActorMap& map)
        {
            if constexpr (IsRef)
            {
                const u32 id = value == InvalidActorID ? NetNoActor : map.to_net(value);
                writer.WriteBool(id != NetNoActor);

                if (id != NetNoActor)
                {
                    writer.WriteBits(id, map.id_bits);
                }
            }
            else if constexpr (IsNamedEnum)
            {
                writer.Serialize(value, NamedRange());
            }
            else
            {
                writer.Serialize(value, encoding);
            }
        }

        static void Read(ArchiveReader& reader, Type& value, const E& encoding, const NetActorMap& map)
        {
            if constexpr (IsRef)
            {
                value = reader.ReadBool() ? map.to_local(reader.ReadBits(map.id_bits)) : InvalidActorID;

                if (reader.IsError())
                {
                    value = InvalidActorID;
                }
            }
            else if constexpr (IsNamedEnum)
            {
                reader.Serialize(value, NamedRange());
            }
            else
            {
                reader.Serialize(value, encoding);
            }
        }

        static bool Same(const Type& a, const Type& b, const E& encoding)
        {
            if constexpr (IsRef)
            {
                return a == b;
            }
            else if constexpr (IsNamedEnum)
            {
                return a == b;
            }
            else
            {
                return SerializesSame(a, b, encoding);
            }
        }
    };

    // The name of each encoding, which the schema hash holds so that two encodings with the
    // same parameters are told apart.
    template<typename E>
    struct NetEncodingName
    {
        static_assert(ECSDependentFalse<E>, "Name the encoding for the schema hash: specialize NetEncodingName for it");
    };

    template<> struct NetEncodingName<Encoding::Default> { static constexpr std::string_view name = "default"; };
    template<> struct NetEncodingName<Encoding::VarUInt> { static constexpr std::string_view name = "varuint"; };
    template<> struct NetEncodingName<Encoding::Raw> { static constexpr std::string_view name = "raw"; };
    template<> struct NetEncodingName<Encoding::Bits> { static constexpr std::string_view name = "bits"; };
    template<> struct NetEncodingName<Encoding::Range> { static constexpr std::string_view name = "range"; };
    template<> struct NetEncodingName<Encoding::Quantize> { static constexpr std::string_view name = "quantize"; };
    template<> struct NetEncodingName<Encoding::UnitQuat> { static constexpr std::string_view name = "unitquat"; };
    template<> struct NetEncodingName<NetActorRef> { static constexpr std::string_view name = "actor"; };

    template<typename T>
    u64 HashNetValue(const T& value, u64 seed)
    {
        static_assert(std::has_unique_object_representations_v<T> || std::is_floating_point_v<T>);
        return HashBytes({ reinterpret_cast<const u8*>(&value), sizeof(T) }, seed);
    }

    inline u64 HashNetEncoding(const Encoding::Bits& encoding, u64 seed) { return HashNetValue(encoding.bits, seed); }
    inline u64 HashNetEncoding(const Encoding::UnitQuat& encoding, u64 seed) { return HashNetValue(encoding.bits, seed); }
    inline u64 HashNetEncoding(const Encoding::Range& encoding, u64 seed) { return HashNetValue(encoding.max, HashNetValue(encoding.min, seed)); }

    inline u64 HashNetEncoding(const Encoding::Quantize& encoding, u64 seed)
    {
        return HashNetValue(encoding.precision, HashNetValue(encoding.max, HashNetValue(encoding.min, seed)));
    }

    template<typename E> requires std::is_empty_v<E>
    u64 HashNetEncoding(const E&, u64 seed)
    {
        return seed;
    }

    // The shape of a type, which is what decides its encoding: the same on every compiler, so a
    // server built by one and a client built by another agree.
    template<typename T>
    struct NetTypeHash
    {
        static u64 Get(u64 seed)
        {
            if constexpr (std::same_as<T, bool>)
            {
                return HashName("bool", seed);
            }
            else if constexpr (std::is_enum_v<T>)
            {
                u64 hash = NetTypeHash<std::underlying_type_t<T>>::Get(HashName("enum", seed));

                if constexpr (ECSEnumNamed<T>)
                {
                    for (std::string_view name : ECSEnum<T>::names)
                    {
                        hash = HashName(name, hash);
                    }
                }

                return hash;
            }
            else if constexpr (std::is_floating_point_v<T>)
            {
                return HashNetValue(static_cast<u32>(sizeof(T)), HashName("float", seed));
            }
            else if constexpr (std::is_integral_v<T>)
            {
                return HashNetValue(static_cast<u32>(sizeof(T)), HashName(std::is_signed_v<T> ? "int" : "uint", seed));
            }
            else
            {
                return HashNetValue(static_cast<u32>(sizeof(T)), HashName("type", seed));
            }
        }
    };

    template<typename T, size_t N>
    struct NetTypeHash<std::array<T, N>>
    {
        static u64 Get(u64 seed) { return NetTypeHash<T>::Get(HashNetValue(static_cast<u64>(N), HashName("array", seed))); }
    };

    template<typename T, size_t N>
    struct NetTypeHash<Math::Vector<T, N>>
    {
        static u64 Get(u64 seed) { return NetTypeHash<T>::Get(HashNetValue(static_cast<u64>(N), HashName("vector", seed))); }
    };

    template<typename T>
    struct NetTypeHash<Math::Quaternion<T>>
    {
        static u64 Get(u64 seed) { return NetTypeHash<T>::Get(HashName("quaternion", seed)); }
    };

    template<typename T>
    struct NetCodecOf
    {
        static constexpr auto& Fields = ComponentMetadata<T>::replicated;
        static constexpr size_t Count = std::tuple_size_v<std::remove_cvref_t<decltype(Fields)>>;

        template<size_t I>
        using Traits = NetFieldTraits<std::remove_cvref_t<std::tuple_element_t<I, std::remove_cvref_t<decltype(Fields)>>>>;

        template<size_t I>
        static auto& Member(T& component) { return component.*std::get<I>(Fields).pointer; }

        template<size_t I>
        static const auto& Member(const T& component) { return component.*std::get<I>(Fields).pointer; }

        template<size_t I, size_t J>
        static constexpr bool IsSameMember()
        {
            using A = typename Traits<I>::Value;
            using B = typename Traits<J>::Value;

            if constexpr (std::same_as<A, B>)
            {
                return std::get<I>(Fields).pointer == std::get<J>(Fields).pointer;
            }
            else
            {
                return false;
            }
        }

        template<size_t I, size_t... J>
        static constexpr bool IsListedAgain(std::index_sequence<J...>)
        {
            return ((J > I && IsSameMember<I, J>()) || ...);
        }

        template<size_t... I>
        static constexpr bool HasDuplicates(std::index_sequence<I...> indices)
        {
            return (IsListedAgain<I>(indices) || ...);
        }

        static constexpr bool HasRefs()
        {
            return []<size_t... I>(std::index_sequence<I...>) { return (Traits<I>::IsRef || ...); }(std::make_index_sequence<Count>{});
        }

        static constexpr u32 MaxBits()
        {
            return []<size_t... I>(std::index_sequence<I...>)
            {
                u32 bits = 0;
                ((bits = ArchiveAddBits(bits, Traits<I>::MaxBits(std::get<I>(Fields).encoding))), ...);
                return bits;
            }(std::make_index_sequence<Count>{});
        }

        static void Write(ArchiveWriter& writer, const void* data, u32 fields, const NetActorMap& map)
        {
            const T& component = *static_cast<const T*>(data);

            [&]<size_t... I>(std::index_sequence<I...>)
            {
                ((fields >> I & 1 ? Traits<I>::Write(writer, Member<I>(component), std::get<I>(Fields).encoding, map) : void()), ...);
            }(std::make_index_sequence<Count>{});
        }

        static void Read(ArchiveReader& reader, void* data, u32 fields, const NetActorMap& map)
        {
            T& component = *static_cast<T*>(data);

            [&]<size_t... I>(std::index_sequence<I...>)
            {
                ((fields >> I & 1 ? Traits<I>::Read(reader, Member<I>(component), std::get<I>(Fields).encoding, map) : void()), ...);
            }(std::make_index_sequence<Count>{});
        }

        static u32 Detect(const void* data, void* shadow_data)
        {
            const T& component = *static_cast<const T*>(data);
            T& shadow = *static_cast<T*>(shadow_data);
            u32 changed = 0;

            [&]<size_t... I>(std::index_sequence<I...>)
            {
                ((Traits<I>::Same(Member<I>(component), Member<I>(shadow), std::get<I>(Fields).encoding)
                    ? void()
                    : (Member<I>(shadow) = Member<I>(component), changed |= 1u << I, void())), ...);
            }(std::make_index_sequence<Count>{});

            return changed;
        }

        template<size_t I>
        static void CollectRef(const T& component, ActorID* actors, u32 capacity, u32& count)
        {
            if constexpr (Traits<I>::IsRef)
            {
                const ActorID actor = Member<I>(component);

                if (actor != InvalidActorID)
                {
                    if (count < capacity)
                    {
                        actors[count] = actor;
                    }

                    ++count;
                }
            }
        }

        static u32 CollectRefs(const void* data, ActorID* actors, u32 capacity)
        {
            const T& component = *static_cast<const T*>(data);
            u32 count = 0;

            [&]<size_t... I>(std::index_sequence<I...>)
            {
                (CollectRef<I>(component, actors, capacity, count), ...);
            }(std::make_index_sequence<Count>{});

            return count;
        }

        static u64 SchemaHash(NetPolicy policy)
        {
            u64 hash = HashName(ComponentMetadata<T>::ComponentName);
            hash = HashNetValue(static_cast<u8>(policy), hash);

            [&]<size_t... I>(std::index_sequence<I...>)
            {
                ((hash = HashName(std::get<I>(Fields).name, hash),
                  hash = NetTypeHash<typename Traits<I>::Value>::Get(hash),
                  hash = HashName(NetEncodingName<typename Traits<I>::EncodingType>::name, hash),
                  hash = HashNetEncoding(std::get<I>(Fields).encoding, hash)), ...);
            }(std::make_index_sequence<Count>{});

            return hash;
        }
    };

    // The codec of a component, from the replicated fields of its metadata.
    template<ComponentReplicated T>
    ComponentNetCodec MakeNetCodec()
    {
        using Codec = NetCodecOf<T>;

        static_assert(ComponentNamed<T>, "A replicated component needs a ComponentName, which identifies it to the other end");
        static_assert(Codec::Count <= 32, "A replicated component has at most 32 fields, a bit each in a u32");
        static_assert(!Codec::HasDuplicates(std::make_index_sequence<Codec::Count>{}), "A member is replicated twice");

        ComponentNetCodec codec{};
        codec.policy = NetPolicy::Always;

        if constexpr (requires { ComponentMetadata<T>::Replication; })
        {
            codec.policy = ComponentMetadata<T>::Replication;
        }

        codec.schema_hash = Codec::SchemaHash(codec.policy);
        codec.field_count = static_cast<u32>(Codec::Count);
        codec.max_bits = Codec::MaxBits();
        codec.write = &Codec::Write;
        codec.read = &Codec::Read;
        codec.detect = &Codec::Detect;

        if constexpr (ComponentHasNetCondition<T>)
        {
            codec.condition = [](ActorID actor, const void* component) { return ComponentMetadata<T>::NetCondition(actor, *static_cast<const T*>(component)); };
        }

        if constexpr (ComponentHasNetState<T>)
        {
            codec.save_state = [](ActorID actor, const void* component, ArchiveWriter& writer) { ComponentMetadata<T>::NetSaveState(actor, *static_cast<const T*>(component), writer); };
            codec.restore_state = [](ActorID actor, void* component, ArchiveReader& reader) { ComponentMetadata<T>::NetRestoreState(actor, *static_cast<T*>(component), reader); };
        }

        if constexpr (Codec::HasRefs())
        {
            codec.collect_refs = &Codec::CollectRefs;
        }

        return codec;
    }
}
