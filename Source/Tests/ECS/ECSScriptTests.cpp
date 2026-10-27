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

// A component in level images that has no members, and one that says nothing. Neither is
// there to a script.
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

    assert(VM::RunString(R"(
        local ecs = require('ecs')

        local a, b = ecs.AddActor(), ecs.AddActor()
        assert(a == 0 and b == 1)
        assert(ecs.IsValidActor(a) and ecs.GetActorCount() == 2)
        assert(not ecs.IsValidActor(2))

        -- The ID of a removed actor goes to the next one.
        ecs.RemoveActor(a)
        assert(not ecs.IsValidActor(a) and ecs.GetActorCount() == 1)
        assert(ecs.AddActor() == a)

        for i = 3, 10000 do assert(ecs.AddActor() ~= nil) end
        assert(ecs.AddActor() == nil)
        assert(ecs.GetActorCount() == 10000)

        -- The math types of the components are what the engine has.
        local ffi = require('ffi')
        assert(ffi.sizeof('Vector2') == 8 and ffi.sizeof('Vector3') == 12 and ffi.sizeof('Vector4') == 16)
        assert(ffi.sizeof('Quaternion') == 16 and ffi.sizeof('LinearColor') == 16)
    )", "=actors"));
}

// A component is asked for by its name, and only those with members are there.
static void CheckComponentNames()
{
    ResetECS();

    assert(VM::RunString(R"(
        local ecs = require('ecs')

        assert(ecs.Component('body') == ecs.Component('body'))
        assert(not pcall(ecs.Component, 'missing'))
        assert(not pcall(ecs.Component, nil))
        assert(not pcall(ecs.Component, 'hidden'))
    )", "=names"));
}

// A script writes the component in the ECS, and reads what the ECS wrote.
static void CheckComponentData()
{
    ResetECS();

    assert(VM::RunString(R"(
        local ecs = require('ecs')
        local Body = ecs.Component('body')

        local actor = ecs.AddActor()
        local body = ecs.AddComponent(actor, Body)

        -- A new component has its default value.
        assert(body.x == 0 and body.flags == 0)

        body.x = 1.5
        body.flags = 7
        assert(ecs.GetComponent(actor, Body).x == 1.5)
    )", "=data"));

    TestBody& body = ECS::GetComponent<TestBody>(0);
    assert(body.x == 1.5f && body.flags == 7);

    body.y = 2.5f;
    assert(VM::RunString("assert(require('ecs').GetComponent(0, 'body').y == 2.5)", "=read"));
}

// The members of the math types are written from a script, and read by the ECS.
static void CheckTransform()
{
    ResetECS();

    assert(VM::RunString(R"(
        local ecs = require('ecs')
        local Transform = ecs.Component('transform')

        local actor = ecs.AddActor()
        local transform = ecs.AddComponent(actor, Transform)

        transform.location.x = 1
        transform.rotation.w = 0.5
        transform.scale.z = 3
        assert(ecs.GetComponent(actor, Transform).scale.z == 3)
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
        local ecs = require('ecs')

        local light = ecs.AddComponent(ecs.AddActor(), 'light')
        light.kind = 1
        light.color.y = 0.5
        light.intensity = 200
    )", "=light"));

    const TestLight& light = ECS::GetComponent<TestLight>(0);
    assert(light.kind == TestLight::Kind::Point && light.color.y == 0.5f && light.intensity == 200.0f);
}

// Only the components that have members are there to a script, whatever index it asks for.
static void CheckHiddenComponents()
{
    ResetECS();

    assert(VM::RunString(R"(
        local ecs = require('ecs')
        local C = require('ffi').C

        local actor = ecs.AddActor()
        local added = 0

        for component = 0, 40 do
            if C.ECS_AddComponent(actor, component) ~= nil then
                added = added + 1
            end
        end

        assert(added == 5)
    )", "=hidden"));

    assert(ECS::FindComponent<TestHidden>(0) == nullptr && ECS::FindComponent<TestPlain>(0) == nullptr);
}

// Adding, removing and counting, and what the ECS releases on the way.
static void CheckAddAndRemove()
{
    ResetECS();

    assert(VM::RunString(R"(
        local ecs = require('ecs')
        local Body, Tag = ecs.Component('body'), ecs.Component('tag')

        local a, b = ecs.AddActor(), ecs.AddActor()
        ecs.AddComponent(a, Body)
        ecs.AddComponent(b, Body)
        ecs.AddComponent(a, Tag)

        -- An actor has one of a kind.
        assert(ecs.AddComponent(a, Body) == nil)

        assert(ecs.RemoveComponent(a, Body) == true)
        assert(not ecs.HasComponent(a, Body) and ecs.GetComponent(a, Body) == nil)
        assert(ecs.RemoveComponent(a, Body) == false)
        assert(ecs.RemoveComponent(b, Tag) == false)
        assert(ecs.HasComponent(a, Tag) and ecs.HasComponent(b, Body))

        -- Removing an actor takes its components with it.
        ecs.RemoveActor(b)
        assert(not ecs.IsValidActor(b) and ecs.GetActorCount() == 1)
        assert(ecs.GetComponent(b, Body) == nil and not ecs.HasComponent(b, Body))
        assert(ecs.GetComponentCount(Body) == 0 and ecs.GetComponentCount(Tag) == 1)

        -- The ID goes to the next actor, which starts with no components.
        local c = ecs.AddActor()
        assert(c == b and not ecs.HasComponent(c, Body))
        assert(ecs.AddComponent(c, Body).flags == 0)
        assert(ecs.GetComponentCount(Body) == 1)
    )", "=remove"));

    // The ECS released the body of the removed component, and the one of the removed actor.
    assert(TestBody::destroys == 2);

    // The tag is the same component in C++, which is what makes it exist.
    assert(ECS::FindComponent<TestTag>(0) != nullptr && ECS::FindComponent<TestTag>(1) == nullptr);

    // A removed actor is not counted by a script.
    assert(VM::RunString("require('ecs').RemoveActor(1)", "=actor"));
    assert(TestBody::destroys == 3);
    assert(VM::RunString("assert(require('ecs').GetComponentCount('body') == 0)", "=count"));
}

// A set holds as many as its metadata says.
static void CheckCapacity()
{
    ResetECS();

    assert(VM::RunString(R"(
        local ecs = require('ecs')
        local Tiny = ecs.Component('tiny')

        local actors = {}
        for i = 1, 5 do actors[i] = ecs.AddActor() end

        for i = 1, 4 do assert(ecs.AddComponent(actors[i], Tiny) ~= nil) end
        assert(ecs.AddComponent(actors[5], Tiny) == nil)

        ecs.RemoveComponent(actors[1], Tiny)
        assert(ecs.AddComponent(actors[5], Tiny) ~= nil)
    )", "=capacity"));

    assert(ECS::FindComponent<TestTiny>(0) == nullptr && ECS::FindComponent<TestTiny>(4) != nullptr);
}

// Nothing a script passes breaks the ECS or the debugger.
static void CheckBadInput()
{
    ResetECS();

    assert(VM::RunString(R"(
        local ecs = require('ecs')
        local Body = ecs.Component('body')

        local actor = ecs.AddActor()
        ecs.AddComponent(actor, Body)

        for _, bad in ipairs({ 10000, 16000, 99999999, 0xFFFFFFFF, 4294967295 }) do
            assert(not ecs.IsValidActor(bad))
            assert(ecs.GetComponent(bad, Body) == nil)
            assert(ecs.AddComponent(bad, Body) == nil)
            assert(not ecs.HasComponent(bad, Body))
            assert(not ecs.RemoveComponent(bad, Body))
            ecs.RemoveActor(bad)
        end

        -- An actor that was never added, or was removed.
        assert(not ecs.IsValidActor(5) and ecs.GetComponent(5, Body) == nil)
        ecs.RemoveActor(actor)
        ecs.RemoveActor(actor)
        assert(ecs.GetComponent(actor, Body) == nil and ecs.AddComponent(actor, Body) == nil)

        assert(ecs.GetActorCount() == 0)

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
        local ecs = require('ecs')
        local Body, Tag = ecs.Component('body'), ecs.Component('tag')

        -- Actors 0 to 4 have a body, and 0, 2 and 4 a tag.
        local actors = {}
        for i = 1, 5 do
            actors[i] = ecs.AddActor()
            ecs.AddComponent(actors[i], Body).flags = i
        end
        for i = 1, 5, 2 do ecs.AddComponent(actors[i], Tag) end

        local seen = 0
        for actor, body in ecs.Each(Body) do
            seen = seen + 1
            assert(body.flags == actor + 1)
        end
        assert(seen == 5)

        local both = {}
        for actor, body, tag in ecs.Each(Body, 'tag') do
            assert(body ~= nil and tag ~= nil)
            both[#both + 1] = actor
        end
        table.sort(both)
        assert(table.concat(both, ',') == '0,2,4')

        assert(not pcall(ecs.Each))
        for _ in ecs.Each(ecs.Component('tiny')) do error('no actor has one') end

        -- The loop removes the component of an actor and an actor it has not reached.
        local visited = {}
        for actor in ecs.Each(Body) do
            visited[#visited + 1] = actor
            if actor == 0 then
                ecs.RemoveComponent(actors[3], Body)
                ecs.RemoveActor(actors[4])
            end
        end
        assert(table.concat(visited, ',') == '0,1,4')

        -- The loop adds actors, which it does not reach.
        local count = ecs.GetComponentCount(Body)
        local reached = 0
        for actor in ecs.Each(Body) do
            reached = reached + 1
            ecs.AddComponent(ecs.AddActor(), Body)
        end
        assert(reached == count and ecs.GetComponentCount(Body) == count * 2)
    )", "=each"));
}

// Clearing the ECS leaves nothing for a script to find.
static void CheckClear()
{
    assert(VM::RunString("assert(require('ecs').GetActorCount() > 0)", "=before"));

    ECS::Clear();

    assert(VM::RunString(R"(
        local ecs = require('ecs')
        assert(ecs.GetActorCount() == 0 and ecs.GetComponentCount('body') == 0)
        assert(not ecs.IsValidActor(0))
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
