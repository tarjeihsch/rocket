#include "Physics.h"

#include <cstdint>
#include <format>
#include <string>
#include <vector>

#include <box3d/box3d.h>

#include <Module.h>
#include <Stats.h>
#include <TickScheduler.h>
#include <Utils/Time.h>

// The simulation always advances by this much, so it behaves the same at any
// frame rate.
static constexpr Timespan FixedTimeStep(TICK_S / 60);

// A longer frame, such as the load before the first one, is simulated as this
// long. Paying it all back in steps would make the next frame longer still.
static constexpr Timespan MaxFrameTime(TICK_S / 4);

static uint64_t s_last_ticks;
static Timespan s_accumulator;
static std::vector<Physics::BodyMoveEvent> s_move_events;

DECLARE_STAT_GROUP(Physics, "Physics");
DECLARE_CYCLE_STAT(Step, "Step", Physics);
DECLARE_COUNTER_STAT(MoveEvents, "Move Events", Physics);
DECLARE_FLOAT_STAT(Accumulator, "Accumulator (ms)", Physics);

namespace Physics
{
    static b3WorldId s_world;

    void Initialize()
    {
        b3WorldDef world_def = b3DefaultWorldDef();
        world_def.gravity = { 0.0f, -9.81f, 0.0f };

        s_world = b3CreateWorld(&world_def);
    }

    void Shutdown()
    {
        b3DestroyWorld(s_world);
        s_world = {};
    }

    b3WorldId GetWorld()
    {
        return s_world;
    }

    static b3Vec3 ToB3Vec3(const Vector3& vector)
    {
        return { vector.x, vector.y, vector.z };
    }

    static Vector3 FromB3Vec3(b3Vec3 vector)
    {
        return Vector3(vector.x, vector.y, vector.z);
    }

    static b3Quat ToB3Quat(const Quaternion& quaternion)
    {
        return { { quaternion.wi, quaternion.wj, quaternion.wk }, quaternion.w };
    }

    static Quaternion FromB3Quat(b3Quat quaternion)
    {
        return Quaternion(quaternion.s, quaternion.v.x, quaternion.v.y, quaternion.v.z);
    }

    static b3BodyType ToB3BodyType(BodyType type)
    {
        switch (type)
        {
            case BodyType::Static: return b3_staticBody;
            case BodyType::Kinematic: return b3_kinematicBody;
            case BodyType::Dynamic: return b3_dynamicBody;
        }

        return b3_dynamicBody;
    }

    static u64 PackBodyId(b3BodyId id)
    {
        return static_cast<u64>(static_cast<u32>(id.index1))
            | (static_cast<u64>(id.world0) << 32)
            | (static_cast<u64>(id.generation) << 48);
    }

    static b3BodyId UnpackBodyId(u64 handle)
    {
        b3BodyId id = {};
        id.index1 = static_cast<int32_t>(static_cast<u32>(handle));
        id.world0 = static_cast<uint16_t>((handle >> 32) & 0xFFFFu);
        id.generation = static_cast<uint16_t>((handle >> 48) & 0xFFFFu);
        return id;
    }

    void Step()
    {
        SCOPE_CYCLE_COUNTER(Step);

        b3World_Step(s_world, static_cast<float>(FixedTimeStep.ToSeconds()), 4);

        const b3BodyEvents events = b3World_GetBodyEvents(s_world);

        ADD_COUNTER_STAT(MoveEvents, events.moveCount);

        for (int index = 0; index < events.moveCount; ++index)
        {
            const b3BodyMoveEvent& event = events.moveEvents[index];

            s_move_events.push_back({
                static_cast<u64>(reinterpret_cast<uintptr_t>(event.userData)),
                { FromB3Vec3(b3ToVec3(event.transform.p)), FromB3Quat(event.transform.q) },
                event.fellAsleep });
        }
    }

    std::span<const BodyMoveEvent> GetMoveEvents()
    {
        return s_move_events;
    }

    float GetInterpolationAlpha()
    {
        return static_cast<float>(s_accumulator.ToSeconds() / FixedTimeStep.ToSeconds());
    }

    RigidbodyHandle CreateBody(const RigidbodyDesc& desc)
    {
        b3BodyDef body_def = b3DefaultBodyDef();
        body_def.type = ToB3BodyType(desc.type);
        body_def.position = b3ToPos(ToB3Vec3(desc.position));
        body_def.rotation = ToB3Quat(desc.rotation);
        body_def.userData = reinterpret_cast<void*>(static_cast<uintptr_t>(desc.user_data));

        b3BodyId body_id = b3CreateBody(GetWorld(), &body_def);

        b3BoxHull box_hull = b3MakeOffsetBoxHull(desc.half_extent.x, desc.half_extent.y, desc.half_extent.z, ToB3Vec3(desc.center));

        b3ShapeDef shape_def = b3DefaultShapeDef();
        shape_def.density = desc.density;
        b3CreateHullShape(body_id, &shape_def, &box_hull.base);

        return { PackBodyId(body_id) };
    }

    void DestroyBody(RigidbodyHandle body)
    {
        if (IsValid(body))
        {
            b3DestroyBody(UnpackBodyId(body.id));
        }
    }

    void SetBox(RigidbodyHandle body, const Vector3& half_extent, const Vector3& center)
    {
        b3BodyId id = UnpackBodyId(body.id);

        b3ShapeId shape_id;
        b3Body_GetShapes(id, &shape_id, 1);

        b3BoxHull box_hull = b3MakeOffsetBoxHull(half_extent.x, half_extent.y, half_extent.z, ToB3Vec3(center));
        b3Shape_SetHull(shape_id, &box_hull.base);
        b3Body_ApplyMassFromShapes(id);
    }

    bool IsValid(RigidbodyHandle body)
    {
        return b3Body_IsValid(UnpackBodyId(body.id));
    }

    void Teleport(RigidbodyHandle body, const Vector3& position, const Quaternion& rotation)
    {
        b3BodyId id = UnpackBodyId(body.id);
        b3Body_SetTransform(id, b3ToPos(ToB3Vec3(position)), ToB3Quat(rotation));

        // Setting the transform leaves a sleeping body asleep where it was put.
        b3Body_SetAwake(id, true);
    }

    BodyPose GetPose(RigidbodyHandle body)
    {
        b3WorldTransform transform = b3Body_GetTransform(UnpackBodyId(body.id));
        return { FromB3Vec3(b3ToVec3(transform.p)), FromB3Quat(transform.q) };
    }

    Vector3 GetLinearVelocity(RigidbodyHandle body)
    {
        return FromB3Vec3(b3Body_GetLinearVelocity(UnpackBodyId(body.id)));
    }

    void SetLinearVelocity(RigidbodyHandle body, const Vector3& velocity)
    {
        b3Body_SetLinearVelocity(UnpackBodyId(body.id), ToB3Vec3(velocity));
    }

    Vector3 GetAngularVelocity(RigidbodyHandle body)
    {
        return FromB3Vec3(b3Body_GetAngularVelocity(UnpackBodyId(body.id)));
    }

    void SetAngularVelocity(RigidbodyHandle body, const Vector3& velocity)
    {
        b3Body_SetAngularVelocity(UnpackBodyId(body.id), ToB3Vec3(velocity));
    }

    void ApplyForce(RigidbodyHandle body, const Vector3& force)
    {
        b3Body_ApplyForceToCenter(UnpackBodyId(body.id), ToB3Vec3(force), true);
    }

    void ApplyTorque(RigidbodyHandle body, const Vector3& torque)
    {
        b3Body_ApplyTorque(UnpackBodyId(body.id), ToB3Vec3(torque), true);
    }

    void ApplyImpulse(RigidbodyHandle body, const Vector3& impulse)
    {
        b3Body_ApplyLinearImpulseToCenter(UnpackBodyId(body.id), ToB3Vec3(impulse), true);
    }

    float GetMass(RigidbodyHandle body)
    {
        return b3Body_GetMass(UnpackBodyId(body.id));
    }

    RayCastHit RayCast(const Vector3& origin, const Vector3& direction, float max_distance)
    {
        const b3RayResult result = b3World_CastRayClosest(s_world, b3ToPos(ToB3Vec3(origin)), ToB3Vec3(direction * max_distance), b3DefaultQueryFilter());

        if (!result.hit)
        {
            return {};
        }

        return { true, { PackBodyId(b3Shape_GetBody(result.shapeId)) }, FromB3Vec3(b3ToVec3(result.point)), FromB3Vec3(result.normal), result.fraction * max_distance };
    }

    bool IsAwake(RigidbodyHandle body)
    {
        return b3Body_IsAwake(UnpackBodyId(body.id));
    }

    void SetAwake(RigidbodyHandle body, bool awake)
    {
        b3Body_SetAwake(UnpackBodyId(body.id), awake);
    }

    static void AppendTime(std::string& text, const char* label, float time_ms)
    {
        text += std::format("\n{:<16}{:>7.3f} ms", label, time_ms);
    }

    static void AppendCount(std::string& text, const char* label, i64 value)
    {
        text += std::format("\n{:<16}{:>7}", label, value);
    }

    const char* GetMetricsText()
    {
        const b3Profile profile = b3World_GetProfile(s_world);
        const b3Counters counters = b3World_GetCounters(s_world);

        static std::string text;
        text = "======= [Physics] =======";

        AppendTime(text, "step", profile.step);
        AppendTime(text, "pairs", profile.pairs);
        AppendTime(text, "collide", profile.collide);
        AppendTime(text, "solve", profile.solve);
        AppendTime(text, "setup", profile.solverSetup);
        AppendTime(text, "constraints", profile.constraints);
        AppendTime(text, "prepare", profile.prepareConstraints);
        AppendTime(text, "velocities", profile.integrateVelocities);
        AppendTime(text, "warm start", profile.warmStart);
        AppendTime(text, "impulses", profile.solveImpulses);
        AppendTime(text, "positions", profile.integratePositions);
        AppendTime(text, "relax", profile.relaxImpulses);
        AppendTime(text, "restitution", profile.restitution);
        AppendTime(text, "store", profile.storeImpulses);
        AppendTime(text, "split", profile.splitIslands);
        AppendTime(text, "transforms", profile.transforms);
        AppendTime(text, "joint events", profile.jointEvents);
        AppendTime(text, "hit events", profile.hitEvents);
        AppendTime(text, "refit BVH", profile.refit);
        AppendTime(text, "sleep", profile.sleepIslands);
        AppendTime(text, "bullets", profile.bullets);
        AppendTime(text, "sensors", profile.sensors);

        AppendCount(text, "bodies", counters.bodyCount);
        AppendCount(text, "shapes", counters.shapeCount);
        AppendCount(text, "contacts", counters.contactCount);
        AppendCount(text, "awake contacts", counters.awakeContactCount);
        AppendCount(text, "joints", counters.jointCount);
        AppendCount(text, "islands", counters.islandCount);
        AppendCount(text, "tasks", counters.taskCount);
        AppendCount(text, "static tree", counters.staticTreeHeight);
        AppendCount(text, "movable tree", counters.treeHeight);
        AppendCount(text, "world KB", counters.byteCount / 1024);
        AppendCount(text, "stack KB", counters.stackUsed / 1024);
        AppendCount(text, "arena KB", counters.arenaCapacity / 1024);
        AppendCount(text, "sat calls", counters.satCallCount);
        AppendCount(text, "sat cache hits", counters.satCacheHitCount);
        AppendCount(text, "toi distance", counters.distanceIterations);
        AppendCount(text, "toi push back", counters.pushBackIterations);
        AppendCount(text, "toi root", counters.rootIterations);

        return text.c_str();
    }
}

static void TickPhysics(float delta_time)
{
    const uint64_t ticks = Clock::GetTicks();
    Timespan frame_time = Clock::GetDelta(s_last_ticks, ticks);
    s_last_ticks = ticks;

    if (frame_time > MaxFrameTime)
    {
        frame_time = MaxFrameTime;
    }

    s_accumulator = s_accumulator + frame_time;

    // The events are the ones of this frame's steps, which the world's sync reads
    // right after.
    s_move_events.clear();

    while (s_accumulator >= FixedTimeStep)
    {
        Physics::Step();
        s_accumulator = s_accumulator - FixedTimeStep;
    }

    SET_FLOAT_STAT(Accumulator, static_cast<float>(s_accumulator.ToMilliseconds()));
}

class PhysicsModule final : public IModule
{
public:
    std::string_view GetName() const override
    {
        return "PhysicsModule";
    }

    void Init() override
    {
        Physics::Initialize();

        s_last_ticks = Clock::GetTicks();

        // The step runs before the world's systems, so a system reads the pose
        // the step produced rather than the one it replaced.
        TickScheduler::Register(TickScheduler::Stage::Simulation, 0, "PhysicsStep", TickPhysics);
    }

    void Shutdown() override
    {
        TickScheduler::Unregister("PhysicsStep");

        Physics::Shutdown();
    }
};

IModule* GetPhysicsModule()
{
    static PhysicsModule s_physics_module;
    return &s_physics_module;
}