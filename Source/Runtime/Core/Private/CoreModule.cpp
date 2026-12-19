#include <CoreModule.h>

#include <cstring>

#include <CommandLine.h>
#include <Jobs/JobSystem.h>
#include <Log.h>
#include <Math/MathUtils.h>
#include <Module.h>
#include <Stats.h>
#include <TickScheduler.h>

// Read once a frame and not where they change: those counts change outside any lock, so
// the last thread to record one could leave an old value showing for as long as nothing
// else happens.
DECLARE_STAT_GROUP_EXTERN(Jobs);
DECLARE_FLOAT_STAT(Pending, "Pending", Jobs);
DECLARE_FLOAT_STAT(LiveTasks, "Live Tasks", Jobs);

static void TickMainThread(float delta_time)
{
    // Runs the main lane's jobs queued before the tick, and no more than that, so a job
    // that queues another for the main thread runs it in a later tick.
    JobSystem& jobs = JobSystem::Get();

    SET_FLOAT_STAT(Pending, static_cast<float>(jobs.GetPendingCount()));
    SET_FLOAT_STAT(LiveTasks, static_cast<float>(jobs.GetTaskCount()));

    uint32_t budget = jobs.GetPendingCount();

    while (budget > 0 && jobs.RunOne(JobLane::Main))
    {
        --budget;
    }
}

// The job system that runs the engine's asynchronous work, and the tick that runs the
// jobs of its main lane. Registered before any module that schedules work.
class CoreModule final : public IModule
{
public:
    using IModule::IModule;

    void Init() override
    {
        JobSystem::Get().Init();

        // The jobs handed back to the main thread run after the OS queue is pumped and
        // before anything reads the frame, so a load that finishes sees the same frame
        // as the rest.
        TickScheduler::Register(TickScheduler::Stage::PreSimulation, 10, "Coroutines", TickMainThread);
    }

    void Shutdown() override
    {
        TickScheduler::Unregister("Coroutines");

        JobSystem::Get().Shutdown();
    }
};

DECLARE_MODULE(CoreModule);

// The module of the name, or nullptr, as a host names one that may not be there.
static IModule* FindModule(const char* name)
{
    for (IModule* module : Module::GetAll())
    {
        if (module->GetName() == name)
        {
            return module;
        }
    }

    return nullptr;
}

// The C bridge of the host, declared in CoreModule.h.
extern "C"
{
CORE_API bool Module_Register(const char* name)
{
    IModule* module = FindModule(name);

    if (module != nullptr && !Module::IsRegistered(module))
    {
        Module::Register(module);
    }

    return module != nullptr;
}

CORE_API void Module_Unregister(const char* name)
{
    if (IModule* module = FindModule(name))
    {
        Module::Unregister(module);
    }
}

CORE_API bool Module_IsRegistered(const char* name)
{
    return Module::IsRegistered(name);
}

CORE_API uint32_t Module_GetCount()
{
    return static_cast<uint32_t>(Module::GetAll().size());
}

// The names are the string literals DECLARE_MODULE makes of the class names.
CORE_API const char* Module_GetName(uint32_t index)
{
    return index < Module::GetAll().size() ? Module::GetAll()[index]->GetName().data() : nullptr;
}

CORE_API void TickScheduler_Run(float delta_time)
{
    TickScheduler::Run(delta_time);
}

CORE_API void CommandLine_Init(int argc, const char* const* argv)
{
    CommandLine::Init(argc, argv);
}

CORE_API float Math_Clamp(float value, float low, float high)
{
    return Math::Clamp(value, low, high);
}

CORE_API float Math_Lerp(float a, float b, float t)
{
    return Math::Lerp(a, b, t);
}

CORE_API float Math_Vec3Dot(const float* a, const float* b)
{
    return Math::DotProduct(Vector3f(a[0], a[1], a[2]), Vector3f(b[0], b[1], b[2]));
}

CORE_API void Math_Vec3Cross(const float* a, const float* b, float* result)
{
    const Vector3f cross = Math::CrossProduct(Vector3f(a[0], a[1], a[2]), Vector3f(b[0], b[1], b[2]));

    result[0] = cross.x;
    result[1] = cross.y;
    result[2] = cross.z;
}

CORE_API float Math_Vec3Length(const float* v)
{
    return Vector3f(v[0], v[1], v[2]).Length();
}

CORE_API void Math_Vec3Normalize(const float* v, float* result)
{
    const Vector3f normal = Vector3f(v[0], v[1], v[2]).Normalize();

    result[0] = normal.x;
    result[1] = normal.y;
    result[2] = normal.z;
}

CORE_API void Math_Vec3Lerp(const float* a, const float* b, float t, float* result)
{
    const Vector3f lerped = Math::Lerp(Vector3f(a[0], a[1], a[2]), Vector3f(b[0], b[1], b[2]), t);

    result[0] = lerped.x;
    result[1] = lerped.y;
    result[2] = lerped.z;
}

CORE_API float Math_Vec3Angle(const float* a, const float* b)
{
    return Math::AngleBetween(Vector3f(a[0], a[1], a[2]), Vector3f(b[0], b[1], b[2]));
}

CORE_API void Math_QuatFromAxisAngle(const float* axis, float angle, float* result)
{
    const Math::Quaternion<float> q = Math::Quaternion<float>::FromAxisAngle(Vector3f(axis[0], axis[1], axis[2]), angle);

    result[0] = q.w;
    result[1] = q.wi;
    result[2] = q.wj;
    result[3] = q.wk;
}

CORE_API void Math_QuatFromEuler(const float* euler, float* result)
{
    const Math::Quaternion<float> q = Math::Quaternion<float>::FromEulerAngles(Vector3f(euler[0], euler[1], euler[2]));

    result[0] = q.w;
    result[1] = q.wi;
    result[2] = q.wj;
    result[3] = q.wk;
}

CORE_API void Math_QuatMultiply(const float* a, const float* b, float* result)
{
    const Math::Quaternion<float> product = Math::Quaternion<float>(a[0], a[1], a[2], a[3]) * Math::Quaternion<float>(b[0], b[1], b[2], b[3]);

    result[0] = product.w;
    result[1] = product.wi;
    result[2] = product.wj;
    result[3] = product.wk;
}

CORE_API void Math_QuatRotate(const float* q, const float* v, float* result)
{
    const Vector3f rotated = Math::Quaternion<float>(q[0], q[1], q[2], q[3]).Rotate(Vector3f(v[0], v[1], v[2]));

    result[0] = rotated.x;
    result[1] = rotated.y;
    result[2] = rotated.z;
}

CORE_API void Math_QuatToMatrix(const float* q, float* result)
{
    const Math::Matrix<float, 4, 4> matrix = Math::Quaternion<float>(q[0], q[1], q[2], q[3]).ToMatrix();

    std::memcpy(result, matrix.Data, sizeof(float) * 16);
}

CORE_API void Math_Perspective(float fov_y, float aspect_ratio, float near_plane, float far_plane, float* result)
{
    const Math::Matrix<float, 4, 4> matrix = Math::Perspective(fov_y, aspect_ratio, near_plane, far_plane);

    std::memcpy(result, matrix.Data, sizeof(float) * 16);
}

CORE_API void Math_Orthographic(float left, float right, float bottom, float top, float near_plane, float far_plane, float* result)
{
    const Math::Matrix<float, 4, 4> matrix = Math::Orthographic(left, right, bottom, top, near_plane, far_plane);

    std::memcpy(result, matrix.Data, sizeof(float) * 16);
}

CORE_API void Math_TRS(const float* location, const float* rotation, const float* scale, float* result)
{
    const Math::Matrix<float, 4, 4> matrix = Math::TRS(
        Vector3f(location[0], location[1], location[2]),
        Math::Quaternion<float>(rotation[0], rotation[1], rotation[2], rotation[3]),
        Vector3f(scale[0], scale[1], scale[2]));

    std::memcpy(result, matrix.Data, sizeof(float) * 16);
}

CORE_API void Math_TRSEuler(const float* location, const float* euler, const float* scale, float* result)
{
    const Math::Matrix<float, 4, 4> matrix = Math::TRSEuler(
        Vector3f(location[0], location[1], location[2]),
        Vector3f(euler[0], euler[1], euler[2]),
        Vector3f(scale[0], scale[1], scale[2]));

    std::memcpy(result, matrix.Data, sizeof(float) * 16);
}

CORE_API void Log_SetConsoleQueue(bool enabled)
{
    Log::SetConsoleQueue(enabled);
}

CORE_API bool Log_PopConsoleMessage(char* message, uint32_t capacity, uint8_t* level, double* seconds)
{
    Log::Level popped = Log::Level::Info;
    double popped_seconds = 0.0;
    const bool found = Log::PopConsoleMessage(popped, message, capacity, popped_seconds);

    if (found)
    {
        *level = static_cast<uint8_t>(popped);
        *seconds = popped_seconds;
    }

    return found;
}

CORE_API double Log_GetElapsedSeconds()
{
    return Log::GetElapsedSeconds();
}

CORE_API uint32_t Stats_GetGroupCount()
{
    return static_cast<uint32_t>(Stats::GetGroups().size());
}

CORE_API void* Stats_GetGroup(uint32_t index)
{
    return Stats::GetGroups()[index];
}

CORE_API const char* Stats_GetGroupName(void* group)
{
    return static_cast<StatGroup*>(group)->GetDisplayName();
}

CORE_API bool Stats_IsGroupEnabled(void* group)
{
    return static_cast<StatGroup*>(group)->IsEnabled();
}

CORE_API uint32_t Stats_GetStatCount()
{
    return static_cast<uint32_t>(Stats::GetStats().size());
}

CORE_API void* Stats_GetStat(uint32_t index)
{
    return Stats::GetStats()[index];
}

CORE_API const char* Stats_GetStatName(void* stat)
{
    return static_cast<StatBase*>(stat)->GetName();
}

CORE_API void* Stats_GetStatGroup(void* stat)
{
    return &static_cast<StatBase*>(stat)->GetGroup();
}

CORE_API uint8_t Stats_GetStatType(void* stat)
{
    return static_cast<uint8_t>(static_cast<StatBase*>(stat)->GetType());
}

CORE_API double Stats_GetLast(void* stat)
{
    return Stats::GetLast(*static_cast<StatBase*>(stat));
}

CORE_API double Stats_GetAverage(void* stat)
{
    return Stats::GetAverage(*static_cast<StatBase*>(stat));
}

CORE_API double Stats_GetPeak(void* stat)
{
    return Stats::GetPeak(*static_cast<StatBase*>(stat));
}

CORE_API uint32_t Stats_GetCalls(void* stat)
{
    return Stats::GetCalls(*static_cast<StatBase*>(stat));
}

CORE_API uint32_t Stats_GetTimelineTrackCount(void* stat)
{
    return Stats::GetTimelineTrackCount(*static_cast<StatBase*>(stat));
}

CORE_API double Stats_GetTimelineLength(void* stat)
{
    return Stats::GetTimelineLength(*static_cast<StatBase*>(stat));
}

CORE_API uint32_t Stats_GetTimelineSpanCapacity()
{
    return StatTimeline::kTimelineHistoryCapacity;
}

CORE_API uint32_t Stats_GetTimelineSpans(void* stat, uint32_t track, float* spans, uint32_t capacity)
{
    return Stats::GetTimelineSpans(*static_cast<StatBase*>(stat), track, spans, capacity);
}

CORE_API uint32_t Stats_GetTableColumnCount(void* stat)
{
    const StatTable* table = Stats::GetTable(*static_cast<StatBase*>(stat));

    return table != nullptr ? static_cast<uint32_t>(table->GetColumns().size()) : 0;
}

CORE_API const char* Stats_GetTableColumnName(void* stat, uint32_t column)
{
    const StatTable* table = Stats::GetTable(*static_cast<StatBase*>(stat));

    return table != nullptr && column < table->GetColumns().size() ? table->GetColumns()[column].name : "";
}

CORE_API uint8_t Stats_GetTableColumnType(void* stat, uint32_t column)
{
    const StatTable* table = Stats::GetTable(*static_cast<StatBase*>(stat));

    return table != nullptr && column < table->GetColumns().size() ? static_cast<uint8_t>(table->GetColumns()[column].type) : 0;
}

CORE_API uint32_t Stats_GetTableRowCount(void* stat)
{
    const StatTable* table = Stats::GetTable(*static_cast<StatBase*>(stat));

    return table != nullptr ? table->GetRowCount() : 0;
}

CORE_API double Stats_GetTableNumber(void* stat, uint32_t row, uint32_t column)
{
    const StatTable* table = Stats::GetTable(*static_cast<StatBase*>(stat));

    return table != nullptr ? table->GetNumber(row, column) : 0.0;
}

CORE_API const char* Stats_GetTableText(void* stat, uint32_t row, uint32_t column)
{
    const StatTable* table = Stats::GetTable(*static_cast<StatBase*>(stat));

    return table != nullptr ? table->GetText(row, column) : "";
}
}
