#include <cassert>
#include <utility>

#include <World.hpp>

// Defined in the test translation unit: outside the World module, with no edit
// to World.hpp, to prove a module can register its own component.
static int g_destroy_count = 0;

struct ExternalComponent
{
    int value;

    void Destroy()
    {
        g_destroy_count++;
    }
};

struct SecondExternalComponent
{
    int value;
};

struct QueriedComponent
{
    int value;
};

int main()
{
    World world;

    ActorID actor_id = world.AddActor();
    assert(world.IsValidActor(actor_id));

    ExternalComponent first;
    first.value = 7;
    world.AddComponent<ExternalComponent>(actor_id, std::move(first));

    SecondExternalComponent second;
    second.value = 9;
    world.AddComponent<SecondExternalComponent>(actor_id, std::move(second));

    assert(world.HasComponent<ExternalComponent>(actor_id));
    assert(world.GetComponent<ExternalComponent>(actor_id).value == 7);
    assert(world.GetComponentCount<ExternalComponent>() == 1);
    assert(world.GetComponentCount<SecondExternalComponent>() == 1);

    // A type that was only queried must not have a set created for it.
    assert(world.GetComponentCount<QueriedComponent>() == 0);

    bool visited = false;
    world.ForEach<ExternalComponent, SecondExternalComponent>(
        [&](ActorID id, ExternalComponent& a, SecondExternalComponent& b)
    {
        visited = true;
        assert(id == actor_id);
        assert(a.value == 7);
        assert(b.value == 9);
    });
    assert(visited);

    world.RemoveActor(actor_id);
    assert(!world.IsValidActor(actor_id));
    assert(g_destroy_count == 1);

    world.Clear();

    return 0;
}
