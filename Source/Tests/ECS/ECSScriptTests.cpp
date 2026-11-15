// The asserts are the test, so they must not compile away in a release build.
#undef NDEBUG

#include <assert.h>
#include <cstdio>
#include <filesystem>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include <Utils/File.h>

#include <Archive.h>
#include <Asset.h>
#include <CommandLine.h>
#include <CoreModule.h>
#include <ECS.h>
#include <Hash.h>
#include <Log.h>
#include <Module.h>
#include <VM.h>

// Everything that was logged, to see that shutting the VM down did not report a leak.
// A failed ensure only logs in a release build.
static std::string g_log;

static void CaptureLog(Log::Level level, const char* message)
{
    g_log += message;
    std::fputs(message, level == Log::Level::Info ? stdout : stderr);
}

// The components the tests give the scripts. A body counts its destroys, so the test sees
// the ECS release a component.
struct TestBody
{
    float x;
    float y;
    float z;
    u32 flags;

    inline static int destroys = 0;
};

template<> struct ComponentMetadata<TestBody>
{
    static constexpr std::string_view ComponentName = "body";
    static constexpr auto members = std::tuple{ ComponentField{ "x", &TestBody::x }, ComponentField{ "y", &TestBody::y }, ComponentField{ "z", &TestBody::z }, ComponentField{ "flags", &TestBody::flags } };

    static void OnDestroy(ActorID, TestBody&) { ++TestBody::destroys; }
};

struct TestTag
{
    u32 id;
};

template<> struct ComponentMetadata<TestTag>
{
    static constexpr std::string_view ComponentName = "tag";
    static constexpr auto members = std::tuple{ ComponentField{ "id", &TestTag::id } };
};

// A component whose set holds four.
struct TestTiny
{
    float value;
};

template<> struct ComponentMetadata<TestTiny>
{
    static constexpr std::string_view ComponentName = "tiny";
    static constexpr u32 Capacity = 4;
    static constexpr auto members = std::tuple{ ComponentField{ "value", &TestTiny::value } };
};

// A transform, made of the math types of the engine, which the scripts know by their names.
struct TestTransform
{
    Vector3 location;
    Quaternion rotation;
    Vector3 scale;
};

template<> struct ComponentMetadata<TestTransform>
{
    static constexpr std::string_view ComponentName = "transform";
    static constexpr auto members = std::tuple{ ComponentField{ "location", &TestTransform::location }, ComponentField{ "rotation", &TestTransform::rotation }, ComponentField{ "scale", &TestTransform::scale } };
};

// A light, with an enum member and a member after it, which the layout has to place
// where the C++ type does.
struct TestLight
{
    enum class Kind : uint8_t
    {
        Directional,
        Point,
    };

    Kind kind;
    Vector3 color;
    float intensity;
};

template<> struct ComponentMetadata<TestLight>
{
    static constexpr std::string_view ComponentName = "light";
    static constexpr auto members = std::tuple{ ComponentField{ "kind", &TestLight::kind }, ComponentField{ "color", &TestLight::color }, ComponentField{ "intensity", &TestLight::intensity } };
};

// A component in level images that has no members, and one that has no name. Only the first
// is there to a script.
struct TestHidden
{
    u32 value;
};

template<> struct ComponentMetadata<TestHidden>
{
    static constexpr std::string_view ComponentName = "hidden";
};

struct TestPlain
{
    u32 value;
};

// 'MNFT' read as a little-endian u32, as AssetManager mounts it.
static constexpr u32 ManifestMagic = 0x54464E4Du;
static constexpr u32 ManifestVersion = 1;

static std::filesystem::path s_asset_dir;

// Cooks the manifest the way ManifestEncoder.py does.
static void WriteManifest(std::vector<std::string> paths)
{
    std::vector<u8> data;
    MemoryWriter writer(data);

    u32 magic = ManifestMagic;
    u32 version = ManifestVersion;
    u32 count = static_cast<u32>(paths.size());
    writer << magic << version << count;

    for (std::string& path : paths)
    {
        AssetId id = HashName(path);
        writer << id << path;
    }

    SaveFile((s_asset_dir / "Assets.manifest").string().c_str(), data);
}

// Empties the ECS, which releases the components it holds, and starts the count of
// released bodies again. The components of a test are the ones it adds.
static void ResetECS()
{
    ECS::Clear();

    TestBody::destroys = 0;
}

// Actors come and go by ID, and the ECS is full at MAX_ACTORS of them.
static void CheckActors()
{
    ResetECS();

    const std::string source = "local MaxActors = " + std::to_string(MAX_ACTORS) + R"(

        local a, b = AddActor(), AddActor()
        assert(a == 0 and b == 1)
        assert(IsValidActor(a) and GetActorCount() == 2)
        assert(not IsValidActor(2))

        -- The ID of a removed actor goes to the next one.
        RemoveActor(a)
        assert(not IsValidActor(a) and GetActorCount() == 1)
        assert(AddActor() == a)

        for i = 3, MaxActors do assert(AddActor() ~= nil) end
        assert(AddActor() == nil)
        assert(GetActorCount() == MaxActors)

        -- The math types of the components are what the engine has.
        local ffi = require('ffi')
        assert(ffi.sizeof('Vector2') == 8 and ffi.sizeof('Vector3') == 12 and ffi.sizeof('Vector4') == 16)
        assert(ffi.sizeof('Quaternion') == 16 and ffi.sizeof('LinearColor') == 16)
    )";

    assert(VM::RunString(source, "=actors"));
}

// A component is asked for by its name, and only those with members are there.
static void CheckComponentNames()
{
    ResetECS();

    assert(VM::RunString(R"(

        assert(Component('body') == Component('body'))
        assert(not pcall(Component, 'missing'))
        assert(not pcall(Component, nil))
        assert(not pcall(Component, 'hidden'))
    )", "=names"));
}

// A script writes the component in the ECS, and reads what the ECS wrote.
static void CheckComponentData()
{
    ResetECS();

    assert(VM::RunString(R"(
        local Body = Component('body')

        local actor = AddActor()
        local body = AddComponent(actor, Body)

        -- A new component has its default value.
        assert(body.x == 0 and body.flags == 0)

        body.x = 1.5
        body.flags = 7
        assert(GetComponent(actor, Body).x == 1.5)
    )", "=data"));

    TestBody& body = ECS::GetComponent<TestBody>(0);
    assert(body.x == 1.5f && body.flags == 7);

    body.y = 2.5f;
    assert(VM::RunString("assert(GetComponent(0, 'body').y == 2.5)", "=read"));
}

// The members of the math types are written from a script, and read by the ECS.
static void CheckTransform()
{
    ResetECS();

    assert(VM::RunString(R"(
        local Transform = Component('transform')

        local actor = AddActor()
        local transform = AddComponent(actor, Transform)

        transform.location.x = 1
        transform.rotation.w = 0.5
        transform.scale.z = 3
        assert(GetComponent(actor, Transform).scale.z == 3)
    )", "=transform"));

    const TestTransform& transform = ECS::GetComponent<TestTransform>(0);
    assert(transform.location.x == 1.0f && transform.rotation.w == 0.5f && transform.scale.z == 3.0f);
}

// A member that is an enum is its underlying type to the scripts, and the members after
// it are where the C++ type has them.
static void CheckLight()
{
    ResetECS();

    assert(VM::RunString(R"(

        local light = AddComponent(AddActor(), 'light')
        light.kind = 1
        light.color.y = 0.5
        light.intensity = 200
    )", "=light"));

    const TestLight& light = ECS::GetComponent<TestLight>(0);
    assert(light.kind == TestLight::Kind::Point && light.color.y == 0.5f && light.intensity == 200.0f);
}

// Only the components with a ComponentName are there to a script, whatever index it asks for.
static void CheckHiddenComponents()
{
    ResetECS();

    assert(VM::RunString(R"(
        local C = require('ffi').C

        local actor = AddActor()
        local added = 0

        for component = 0, 40 do
            if C.ECS_AddComponent(actor, component) ~= nil then
                added = added + 1
            end
        end

        assert(added == 6)
    )", "=hidden"));

    assert(ECS::FindComponent<TestHidden>(0) != nullptr && ECS::FindComponent<TestPlain>(0) == nullptr);
}

// Adding, removing and counting, and what the ECS releases on the way.
static void CheckAddAndRemove()
{
    ResetECS();

    assert(VM::RunString(R"(
        local Body, Tag = Component('body'), Component('tag')

        local a, b = AddActor(), AddActor()
        AddComponent(a, Body)
        AddComponent(b, Body)
        AddComponent(a, Tag)

        -- An actor has one of a kind.
        assert(AddComponent(a, Body) == nil)

        assert(RemoveComponent(a, Body) == true)
        assert(not HasComponent(a, Body) and GetComponent(a, Body) == nil)
        assert(RemoveComponent(a, Body) == false)
        assert(RemoveComponent(b, Tag) == false)
        assert(HasComponent(a, Tag) and HasComponent(b, Body))

        -- Removing an actor takes its components with it.
        RemoveActor(b)
        assert(not IsValidActor(b) and GetActorCount() == 1)
        assert(GetComponent(b, Body) == nil and not HasComponent(b, Body))
        assert(GetComponentCount(Body) == 0 and GetComponentCount(Tag) == 1)

        -- The ID goes to the next actor, which starts with no components.
        local c = AddActor()
        assert(c == b and not HasComponent(c, Body))
        assert(AddComponent(c, Body).flags == 0)
        assert(GetComponentCount(Body) == 1)
    )", "=remove"));

    // The ECS released the body of the removed component, and the one of the removed actor.
    assert(TestBody::destroys == 2);

    // The tag is the same component in C++, which is what makes it exist.
    assert(ECS::FindComponent<TestTag>(0) != nullptr && ECS::FindComponent<TestTag>(1) == nullptr);

    // A removed actor is not counted by a script.
    assert(VM::RunString("RemoveActor(1)", "=actor"));
    assert(TestBody::destroys == 3);
    assert(VM::RunString("assert(GetComponentCount('body') == 0)", "=count"));
}

// A set holds as many as its metadata says.
static void CheckCapacity()
{
    ResetECS();

    assert(VM::RunString(R"(
        local Tiny = Component('tiny')

        local actors = {}
        for i = 1, 5 do actors[i] = AddActor() end

        for i = 1, 4 do assert(AddComponent(actors[i], Tiny) ~= nil) end
        assert(AddComponent(actors[5], Tiny) == nil)

        RemoveComponent(actors[1], Tiny)
        assert(AddComponent(actors[5], Tiny) ~= nil)
    )", "=capacity"));

    assert(ECS::FindComponent<TestTiny>(0) == nullptr && ECS::FindComponent<TestTiny>(4) != nullptr);
}

// Nothing a script passes breaks the ECS or the debugger.
static void CheckBadInput()
{
    ResetECS();

    assert(VM::RunString(R"(
        local Body = Component('body')

        local actor = AddActor()
        AddComponent(actor, Body)

        for _, bad in ipairs({ 10000, 16000, 99999999, 0xFFFFFFFF, 4294967295 }) do
            assert(not IsValidActor(bad))
            assert(GetComponent(bad, Body) == nil)
            assert(AddComponent(bad, Body) == nil)
            assert(not HasComponent(bad, Body))
            assert(not RemoveComponent(bad, Body))
            RemoveActor(bad)
        end

        -- An actor that was never added, or was removed.
        assert(not IsValidActor(5) and GetComponent(5, Body) == nil)
        RemoveActor(actor)
        RemoveActor(actor)
        assert(GetComponent(actor, Body) == nil and AddComponent(actor, Body) == nil)

        assert(GetActorCount() == 0)

        -- A component the bridge does not know answers nothing.
        local C = require('ffi').C
        assert(C.ECS_GetComponent(0, 99) == nil and C.ECS_AddComponent(0, 99) == nil)
        assert(not C.ECS_HasComponent(0, 99) and not C.ECS_RemoveComponent(0, 99))
        assert(C.ECS_GetComponentCount(99) == 0 and C.ECS_GetComponentActors(99, nil, 0) == 0)
        assert(C.ECS_FindComponent('missing') == 0xFFFFFFFF)
    )", "=bad"));
}

// A query gives the actors that have every component, and survives the loop changing the
// ECS.
static void CheckEach()
{
    ResetECS();

    assert(VM::RunString(R"(
        local Body, Tag = Component('body'), Component('tag')

        -- Actors 0 to 4 have a body, and 0, 2 and 4 a tag.
        local actors = {}
        for i = 1, 5 do
            actors[i] = AddActor()
            AddComponent(actors[i], Body).flags = i
        end
        for i = 1, 5, 2 do AddComponent(actors[i], Tag) end

        local seen = 0
        for actor, body in Each(Body) do
            seen = seen + 1
            assert(body.flags == actor + 1)
        end
        assert(seen == 5)

        local both = {}
        for actor, body, tag in Each(Body, 'tag') do
            assert(body ~= nil and tag ~= nil)
            both[#both + 1] = actor
        end
        table.sort(both)
        assert(table.concat(both, ',') == '0,2,4')

        assert(not pcall(Each))
        for _ in Each(Component('tiny')) do error('no actor has one') end

        -- The loop removes the component of an actor and an actor it has not reached.
        local visited = {}
        for actor in Each(Body) do
            visited[#visited + 1] = actor
            if actor == 0 then
                RemoveComponent(actors[3], Body)
                RemoveActor(actors[4])
            end
        end
        assert(table.concat(visited, ',') == '0,1,4')

        -- The loop adds actors, which it does not reach.
        local count = GetComponentCount(Body)
        local reached = 0
        for actor in Each(Body) do
            reached = reached + 1
            AddComponent(AddActor(), Body)
        end
        assert(reached == count and GetComponentCount(Body) == count * 2)
    )", "=each"));
}

// Clearing the ECS leaves nothing for a script to find.
static void CheckClear()
{
    assert(VM::RunString("assert(GetActorCount() > 0)", "=before"));

    ECS::Clear();

    assert(VM::RunString(R"(
        assert(GetActorCount() == 0 and GetComponentCount('body') == 0)
        assert(not IsValidActor(0))
    )", "=after"));
}

int main(int argc, char** argv)
{
    CommandLine::Init(argc, argv);

    s_asset_dir = CommandLine::GetProgramPath().parent_path() / "Assets";

    // The asset manager mounts the manifest at start, and the test cooks an empty one.
    std::filesystem::create_directories(s_asset_dir);
    WriteManifest({});

    Log::SetSink(CaptureLog);

    Module::Register(GetCoreModule());
    Module::Register(GetAssetModule());
    Module::Register(GetVMModule());
    Module::Register(GetECSModule());

    CheckActors();
    CheckComponentNames();
    CheckComponentData();
    CheckTransform();
    CheckLight();
    CheckHiddenComponents();
    CheckAddAndRemove();
    CheckCapacity();
    CheckBadInput();
    CheckEach();
    CheckClear();

    Module::Unregister(GetECSModule());
    Module::Unregister(GetVMModule());
    Module::Unregister(GetAssetModule());
    Module::Unregister(GetCoreModule());

    assert(g_log.find("[Ensure]") == std::string::npos);

    std::filesystem::remove_all(s_asset_dir);

    return 0;
}
