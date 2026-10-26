#pragma once

#include <Archive.h>
#include <CoreTypes.h>
#include <Hash.h>

#include <vector>
#include <array>
#include <iterator>
#include <bitset>
#include <memory>
#include <functional>
#include <tuple>
#include <type_traits>
#include <Assertion.h>

constexpr size_t MAX_ACTORS = 10000;
constexpr size_t MAX_COMPONENTS = 32;

using ActorStorage = std::bitset<MAX_COMPONENTS>;
using ActorID = uint32_t;

constexpr ActorID InvalidActorID = 0xFFFFFFFFu;


// The top presence bit marks the actor as reserved and live. Component IDs are
// handed out from zero by ComponentID, so a component can only claim this bit if
// the world ever grows past MAX_COMPONENTS - 1 component types.
constexpr size_t ACTOR_LIVE_BIT = MAX_COMPONENTS - 1;

class ComponentID
{
public:
    template <typename T>
    static uint32_t Get() 
    {
        static uint32_t id = GetNextID();
        return id;
    }

private:
    static uint32_t GetNextID() 
    {
        static uint32_t counter = 0;

        // Component IDs must stay clear of the actor live bit. The registry
        // accepts any type, so this is no longer provable at compile time.
        ensure(counter < ACTOR_LIVE_BIT);

        return counter++;
    }
};

template<typename T>
struct SparseComponentSetTypeTraits
{
    static constexpr size_t count = 1024;
};

// A component is registry-capable when the sparse set can own, move and reset
// it: Add moves a value in, Remove default-constructs one to vacate a slot.
template<typename T>
concept ComponentRegistryCapable =
    std::is_object_v<T> &&
    std::is_move_assignable_v<T> &&
    std::is_default_constructible_v<T>;

// A component that owns something outside the world releases it from a Destroy
// method. Detection keeps the dispatch static: a component without one costs
// nothing to destroy, and no base class or vtable is involved. Calling through
// the instance means the method may be static or not.
template<typename T>
inline constexpr bool has_component_destroy = requires(T& component) { component.Destroy(); };

// The registry holds sets through this handle, so clearing the world and
// removing an actor reach every registered set without knowing its component
// type. The set owns its components; the virtual destructor is what frees them.
struct ComponentSetBase
{
    virtual ~ComponentSetBase() = default;

    virtual void Clear() = 0;
    virtual void Destroy(ActorID actor_id) = 0;
    virtual void Serialize(Archive& archive) = 0;

    u64 hash = 0;
};

template<typename T, size_t MaxActorCount, size_t Count = SparseComponentSetTypeTraits<T>::count>
class SparseComponentSet : public ComponentSetBase
{
public:
    ~SparseComponentSet()
    {
        // The set owns the components it holds, so destroying it releases what
        // they own as well.
        for (size_t index = 0; index < storage.count; ++index)
        {
            DestroyValue(storage.dense_data[index]);
        }
    }

    void Add(ActorID actor_id, T component)
    {
        // An actor ID that was removed still owns the position its component
        // occupied, so re-adding overwrites it instead of growing the set.
        if (Contains(actor_id))
        {
            storage.dense_data[storage.sparse_data[actor_id]] = std::move(component);
            return;
        }

        uint32_t dense_id = storage.count;
        storage.dense_data[dense_id] = std::move(component);
        storage.dense_to_actor[dense_id] = actor_id;
        storage.sparse_data[actor_id] = dense_id;
        storage.count++;
    }

    void Remove(ActorID actor_id)
    {
        // The dense ID to remove
        uint32_t pending_dense_id = storage.sparse_data[actor_id];
        uint32_t last_dense_id = storage.count - 1;

        // The component being removed releases what it owns here instead of
        // waiting for its position to be overwritten.
        DestroyValue(storage.dense_data[pending_dense_id]);

        if (pending_dense_id != last_dense_id)
        {
            // Perform removal by swap-and-pop
            storage.dense_data[pending_dense_id] = storage.dense_data[last_dense_id];

            ActorID new_actor_id = storage.dense_to_actor[last_dense_id];
            storage.dense_to_actor[pending_dense_id] = new_actor_id;
            storage.sparse_data[new_actor_id] = pending_dense_id;
        }

        // The vacated position no longer holds a live component, so it is reset
        // to release anything it still owns.
        storage.dense_data[last_dense_id] = T();

        storage.count--;
    }

    T& Get(ActorID actor_id)
    {
        return storage.dense_data[storage.sparse_data[actor_id]];
    }

    uint32_t Size() const
    {
        return storage.count;
    }

    ActorID GetActorID(uint32_t dense_id) const
    {
        return storage.dense_to_actor[dense_id];
    }

    // Calls the component's own Destroy, if it has one. A component without a hook
    // owns nothing outside the world, so its value simply stays in its position
    // until the next actor that takes the ID overwrites it.
    void Destroy(ActorID actor_id) override
    {
        if constexpr (has_component_destroy<T>)
        {
            if (Contains(actor_id))
            {
                storage.dense_data[storage.sparse_data[actor_id]].Destroy();
            }
        }
    }

    bool Contains(ActorID actor_id) const 
    {
        uint32_t dense_id = storage.sparse_data[actor_id];
        return dense_id < storage.count && storage.dense_to_actor[dense_id] == actor_id;
    }

    void Clear() override
    {
        // Every live component releases what it owns and its position is reset, so
        // nothing stays held. Positions past count are already empty, and dropping
        // count to zero is what makes Contains false for every actor, so the
        // lookup arrays do not have to be cleared.
        for (size_t index = 0; index < storage.count; ++index)
        {
            DestroyValue(storage.dense_data[index]);
            storage.dense_data[index] = T();
        }

        storage.count = 0;
    }

    // Copies the whole set as one block. The stored size rejects an image
    // written by a build whose layout of this set differs.
    void Serialize(Archive& archive) override
    {
        u64 size = sizeof(storage);
        archive << size;

        if (size != sizeof(storage))
        {
            archive.SetError();
            return;
        }

        archive.Serialize(&storage, sizeof(storage));
    }

private:
    static void DestroyValue(T& component)
    {
        if constexpr (has_component_destroy<T>)
        {
            component.Destroy();
        }
    }

    struct Storage
    {
        T           dense_data          [Count];
        uint32_t    sparse_data         [MaxActorCount];
        uint32_t    dense_to_actor      [MaxActorCount];
        uint32_t    count;
    };

    Storage storage = {};
};

template<size_t MaxActorCount>
class ComponentRegistry
{
public:
    template<typename T>
    SparseComponentSet<T, MaxActorCount>& GetSet()
    {
        std::unique_ptr<ComponentSetBase>& set = sets[ComponentID::Get<T>()];

        if (set == nullptr)
        {
            set = std::make_unique<SparseComponentSet<T, MaxActorCount>>();
        }

        return static_cast<SparseComponentSet<T, MaxActorCount>&>(*set);
    }

    // Non-creating access for reads: querying a type does not register it.
    template<typename T>
    SparseComponentSet<T, MaxActorCount>* FindSet() const
    {
        return static_cast<SparseComponentSet<T, MaxActorCount>*>(sets[ComponentID::Get<T>()].get());
    }

    template<typename T>
    void Register()
    {
        static_assert(std::is_trivially_copyable_v<T>);

        GetSet<T>().hash = HashName(T::LevelID);
    }

    ActorStorage GetRegisteredMask() const
    {
        ActorStorage mask;

        for (size_t id = 0; id < MAX_COMPONENTS; ++id)
        {
            mask.set(id, sets[id] != nullptr && sets[id]->hash != 0);
        }

        return mask;
    }

    void Serialize(Archive& archive)
    {
        std::array<u64, MAX_COMPONENTS> names = {};

        for (size_t id = 0; id < MAX_COMPONENTS; ++id)
        {
            if (sets[id] != nullptr)
            {
                names[id] = sets[id]->hash;
            }
        }

        std::array<u64, MAX_COMPONENTS> stored_names = names;
        archive.Serialize(stored_names.data(), sizeof(stored_names));

        if (stored_names != names)
        {
            archive.SetError();
            return;
        }

        for (size_t id = 0; id < MAX_COMPONENTS; ++id)
        {
            if (names[id] != 0)
            {
                sets[id]->Serialize(archive);
            }
        }
    }

    void Clear()
    {
        for (const std::unique_ptr<ComponentSetBase>& set : sets)
        {
            if (set != nullptr)
            {
                set->Clear();
            }
        }
    }

    void Destroy(ActorID actor_id)
    {
        for (const std::unique_ptr<ComponentSetBase>& set : sets)
        {
            if (set != nullptr)
            {
                set->Destroy(actor_id);
            }
        }
    }

private:
    std::array<std::unique_ptr<ComponentSetBase>, MAX_COMPONENTS> sets;
};

/**
 * A system runs one self-contained slice of frame logic. The world and the
 * frame loop drive systems, so a system executes and forgets instead of holding
 * state that belongs in the world.
 */
class ISystem
{
public:
    virtual ~ISystem() = default;

    // Identifies the system, so the same system is only registered once.
    virtual u64 GetHashCode() const = 0;

    // Runs when the system is registered, so it can set up what the world owns.
    virtual void Initialize() {}

    virtual void Update(float delta_time) {}

    virtual void LateUpdate(float delta_time) {}

    // Runs before the registry releases the system. Releasing what it owns in
    // the world belongs here, because the world is destroyed afterwards.
    virtual void Shutdown() {}
};

struct SingletonBase
{
    virtual ~SingletonBase() = default;
};

template<typename T>
struct SingletonHolder final : SingletonBase
{
    T value;
};

// Owns one value per singleton type. A type is registered the first time the
// world stores one, like the component sets.
class SingletonRegistry
{
public:
    // Creating access for writes.
    template<typename T>
    T& Get()
    {
        std::unique_ptr<SingletonBase>& singleton = values[ComponentID::Get<T>()];

        if (singleton == nullptr)
        {
            singleton = std::make_unique<SingletonHolder<T>>();
        }

        return static_cast<SingletonHolder<T>&>(*singleton).value;
    }

    // Non-creating access for reads: querying a type does not register it.
    template<typename T>
    T* Find() const
    {
        SingletonHolder<T>* singleton = static_cast<SingletonHolder<T>*>(values[ComponentID::Get<T>()].get());

        return singleton != nullptr ? &singleton->value : nullptr;
    }

    void Clear()
    {
        for (std::unique_ptr<SingletonBase>& singleton : values)
        {
            singleton.reset();
        }
    }

private:
    std::array<std::unique_ptr<SingletonBase>, MAX_COMPONENTS> values;
};

// One registered system. The hash identifies the system so it cannot be
// registered twice, and the flag says whether the frame loop runs it.
struct SystemEntry
{
    u64 hash;

    std::unique_ptr<ISystem> system;

    bool active = true;
};

// Owns the systems of a world in registration order, which is the order they
// update in.
class SystemRegistry
{
public:
    void Register(std::unique_ptr<ISystem> system)
    {
        if (FindEntry(system->GetHashCode()) != nullptr)
        {
            return;
        }

        SystemEntry entry;
        entry.hash = system->GetHashCode();
        entry.system = std::move(system);
        entry.system->Initialize();

        entries.push_back(std::move(entry));
    }

    void Activate(u64 hash)
    {
        SystemEntry* entry = FindEntry(hash);
        ensure(entry != nullptr); // Activating a system that was never registered.

        entry->active = true;
    }

    void Deactivate(u64 hash)
    {
        SystemEntry* entry = FindEntry(hash);
        ensure(entry != nullptr); // Deactivating a system that was never registered.

        entry->active = false;
    }

    bool IsActive(u64 hash) const
    {
        const SystemEntry* entry = FindEntry(hash);

        return entry != nullptr && entry->active;
    }

    u32 GetSystemActiveCount() const
    {
        u32 active_count = 0;

        for (const SystemEntry& entry : entries)
        {
            active_count += entry.active ? 1 : 0;
        }

        return active_count;
    }

    u32 GetSystemTotalCount() const
    {
        return static_cast<u32>(entries.size());
    }

    void Update(float delta_time)
    {
        for (const SystemEntry& entry : entries)
        {
            if (entry.active)
            {
                entry.system->Update(delta_time);
            }
        }
    }

    void LateUpdate(float delta_time)
    {
        for (const SystemEntry& entry : entries)
        {
            if (entry.active)
            {
                entry.system->LateUpdate(delta_time);
            }
        }
    }

    void Clear()
    {
        for (auto iterator = entries.rbegin(); iterator != entries.rend(); ++iterator)
        {
            iterator->system->Shutdown();
        }

        entries.clear();
    }

private:
    SystemEntry* FindEntry(u64 hash)
    {
        for (SystemEntry& entry : entries)
        {
            if (entry.hash == hash)
            {
                return &entry;
            }
        }

        return nullptr;
    }

    const SystemEntry* FindEntry(u64 hash) const
    {
        for (const SystemEntry& entry : entries)
        {
            if (entry.hash == hash)
            {
                return &entry;
            }
        }

        return nullptr;
    }

    std::vector<SystemEntry> entries;
};

template<typename... Components, size_t MaxActorCount, typename Func>
void ForEach(ComponentRegistry<MaxActorCount>& storage, const ActorStorage* actor_data, Func&& func)
{
    using FirstComponent = std::tuple_element_t<0, std::tuple<Components...>>;

    SparseComponentSet<FirstComponent, MaxActorCount>* first_set = storage.template FindSet<FirstComponent>();

    if (first_set == nullptr)
    {
        return;
    }

    for (uint32_t index = 0; index < first_set->Size(); ++index)
    {
        ActorID actor_id = first_set->GetActorID(index);

        // The presence bits, not set membership, decide what an actor holds:
        // removing an actor clears them and leaves the position to be reused by
        // the next actor that is handed the ID.
        if ((actor_data[actor_id].test(ComponentID::Get<Components>()) && ...))
        {
            func(actor_id, storage.template GetSet<Components>().Get(actor_id)...);
        }
    }
}

/**
 * The storage a world is built on: the actor masks and the component sets. It is
 * data only. World is a friend and is the only thing that reads or mutates it.
 */
template<size_t MaxActorCount>
struct WorldData
{
    template<size_t> friend class TWorld;

private:
    // One presence mask per actor, including the live bit that marks it reserved.
    ActorStorage actor_data[MaxActorCount];
    ComponentRegistry<MaxActorCount> component_storage;
    SingletonRegistry singleton_storage;
    SystemRegistry system_storage;
};

/**
 * A cooked level: the image of a world LevelEncoder.py writes. The asset stays
 * as it was cooked; spawning it copies the image into the sets of a world with
 * World::Serialize, which checks it against the components the world registered.
 */
struct Level
{
    // 'LEVL' read as a little-endian u32: the header of a cooked level.
    static constexpr u32 AssetMagic = 0x4C56454Cu;
    static constexpr u32 AssetVersion = 2;

    std::vector<u8> image;

    friend Archive& operator<<(Archive& archive, Level& level)
    {
        archive << level.image;
        return archive;
    }
};

// Holds at most MaxActorCount actors, which sizes the actor masks and the lookups
// of every component set.
template<size_t MaxActorCount>
class TWorld
{
    // 'WRLD' read as a little-endian u32.
    static constexpr u32 WorldMagic = 0x444C5257u;
    static constexpr u32 WorldVersion = 1;

public:
    void Clear();

    void Serialize(Archive& archive);

    template<typename T>
    void RegisterComponent()
    {
        data.component_storage.template Register<T>();
    }

    SystemRegistry& GetSystemRegistry()
    {
        return data.system_storage;
    }

    ActorID AddActor();
    void RemoveActor(ActorID actor_id);
    bool IsValidActor(ActorID actor_id);

    template<typename T>
    void AddComponent(ActorID actor_id, T&& component);

    template<typename T>
    void RemoveComponent(ActorID actor_id);

    template<typename T>
    T& GetComponent(ActorID actor_id);

    template<typename T>
    bool HasComponent(ActorID actor_id) const;

    template<typename T>
    uint32_t GetComponentCount() const
    {
        SparseComponentSet<T, MaxActorCount>* set = data.component_storage.template FindSet<T>();
        return set != nullptr ? set->Size() : 0;
    }

    template<typename... Components, typename Func>
    void ForEach(Func&& func)
    {
        ::ForEach<Components...>(data.component_storage, data.actor_data, std::forward<Func>(func));
    }

    // Returns the first actor holding a T for which predicate returns true, or
    // InvalidActorID when no actor matches.
    template<typename T, typename Predicate>
    ActorID FindActorByPredicate(Predicate&& predicate)
    {
        SparseComponentSet<T, MaxActorCount>* set = data.component_storage.template FindSet<T>();

        if (set == nullptr)
        {
            return InvalidActorID;
        }

        for (uint32_t index = 0; index < set->Size(); ++index)
        {
            const ActorID actor_id = set->GetActorID(index);

            if (data.actor_data[actor_id].test(ComponentID::Get<T>()) &&
                predicate(actor_id, data.component_storage.template GetSet<T>().Get(actor_id)))
            {
                return actor_id;
            }
        }

        return InvalidActorID;
    }

    template<typename T>
    void SetSingleton(T&& singleton)
    {
        data.singleton_storage.Get<T>() = std::move(singleton);
    }

    template<typename T>
    T& GetSingleton()
    {
        T* singleton = data.singleton_storage.Find<T>();
        ensure(singleton != nullptr);

        return *singleton;
    }

    template<typename T>
    bool TryGetSingleton(T*& out_singleton)
    {
        out_singleton = data.singleton_storage.Find<T>();

        return out_singleton != nullptr;
    }

    template<typename T>
    bool HasSingleton() const
    {
        return data.singleton_storage.Find<T>() != nullptr;
    }

    inline size_t GetActorCount() const
    {
        size_t actor_count = 0;

        for (const ActorStorage& storage : data.actor_data)
        {
            actor_count += storage.test(ACTOR_LIVE_BIT) ? 1 : 0;
        }

        return actor_count;
    }

private:
    WorldData<MaxActorCount> data;
};

template <size_t MaxActorCount>
inline void TWorld<MaxActorCount>::Clear()
{
    data.component_storage.Clear();
    data.singleton_storage.Clear();

    // Resetting every mask also clears the live bit, so the IDs can be handed
    // out again from zero.
    for (ActorStorage& storage : data.actor_data)
    {
        storage.reset();
    }
}

template <size_t MaxActorCount>
inline void TWorld<MaxActorCount>::Serialize(Archive& archive)
{
    u32 magic = WorldMagic;
    u32 version = WorldVersion;
    archive << magic << version;

    if (magic != WorldMagic || version != WorldVersion)
    {
        archive.SetError();
        return;
    }

    if (archive.IsLoading())
    {
        // Components release what they own before their sets are overwritten.
        data.component_storage.Clear();
    }

    data.component_storage.Serialize(archive);

    if (archive.IsError())
    {
        return;
    }

    if (archive.IsLoading())
    {
        archive.Serialize(data.actor_data, sizeof(data.actor_data));
        return;
    }

    // Unregistered components keep their sets out of the image, so their
    // presence bits are dropped instead of pointing at nothing once loaded.
    ActorStorage mask = data.component_storage.GetRegisteredMask();
    mask.set(ACTOR_LIVE_BIT);

    std::vector<ActorStorage> actor_data(std::begin(data.actor_data), std::end(data.actor_data));

    for (ActorStorage& storage : actor_data)
    {
        storage &= mask;
    }

    archive.Serialize(actor_data.data(), sizeof(data.actor_data));
}

template <size_t MaxActorCount>
inline ActorID TWorld<MaxActorCount>::AddActor()
{
    for (size_t actor_id = 0; actor_id < MaxActorCount; ++actor_id)
    {
        if (data.actor_data[actor_id].test(ACTOR_LIVE_BIT))
        {
            continue;
        }

        // The actor is reserved immediately, so consecutive calls return
        // different IDs even before any component is attached.
        data.actor_data[actor_id].set(ACTOR_LIVE_BIT);

        return actor_id;
    }

    return InvalidActorID;
}

template <size_t MaxActorCount>
inline void TWorld<MaxActorCount>::RemoveActor(ActorID actor_id)
{
    if (actor_id >= MaxActorCount || !data.actor_data[actor_id].test(ACTOR_LIVE_BIT))
    {
        return;
    }

    // Components that own something outside the world release it here. Clearing
    // the mask drops the live bit and every component bit at once, and the
    // positions they occupied are reused when the actor ID is handed out again.
    data.component_storage.Destroy(actor_id);

    data.actor_data[actor_id].reset();
}

template <size_t MaxActorCount>
inline bool TWorld<MaxActorCount>::IsValidActor(ActorID actor_id)
{
    if (actor_id >= MaxActorCount)
    {
        return false;
    }

    return data.actor_data[actor_id].test(ACTOR_LIVE_BIT);
}

template <size_t MaxActorCount>
template <typename T>
inline void TWorld<MaxActorCount>::AddComponent(ActorID actor_id, T &&component)
{
    static_assert(ComponentRegistryCapable<T>);

    ensure(!HasComponent<T>(actor_id)); // Attempting to add a duplicate component (try removing the old one first!).
    auto& component_set = data.component_storage.template GetSet<T>();
    component_set.Add(actor_id, std::move(component));
    data.actor_data[actor_id].set(ComponentID::Get<T>(), true);
}

template <size_t MaxActorCount>
template <typename T>
inline void TWorld<MaxActorCount>::RemoveComponent(ActorID actor_id)
{
    ensure(HasComponent<T>(actor_id));
    auto& component_set = data.component_storage.template GetSet<T>();
    component_set.Remove(actor_id);
    data.actor_data[actor_id].set(ComponentID::Get<T>(), false);
}

template <size_t MaxActorCount>
template <typename T>
inline T& TWorld<MaxActorCount>::GetComponent(ActorID actor_id)
{
    auto& component_set = data.component_storage.template GetSet<T>();
    return component_set.Get(actor_id);
}

template <size_t MaxActorCount>
template <typename T>
inline bool TWorld<MaxActorCount>::HasComponent(ActorID actor_id) const
{
    return data.actor_data[actor_id].test(ComponentID::Get<T>());
}

// The world the level spawns into. LevelEncoder.py cooks its image for MAX_ACTORS
// actors.
using World = TWorld<MAX_ACTORS>;
