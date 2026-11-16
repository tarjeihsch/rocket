#pragma once

#include <Log.h>
#include <Math/MathUtils.h>
#include <Stats.h>

#include <cstring>

// The C bridge that a host of the game library, such as the editor, starts and runs the
// engine with. It is defined in CoreModule.cpp, and called on the thread that runs the
// frames. A module is named by the name of its class.
extern "C"
{
    // Starts the module, unless it is started. Returns false when there is no such module.
    CORE_API bool Module_Register(const char* name);

    // Stops the module, unless it is stopped or there is no such module.
    CORE_API void Module_Unregister(const char* name);

    CORE_API bool Module_IsRegistered(const char* name);

    // The modules there are, registered or not, by their index. A name is valid until the
    // program ends, and an index past the last is answered with null.
    CORE_API uint32_t Module_GetCount();
    CORE_API const char* Module_GetName(uint32_t index);

    // Runs one frame of the work the modules registered.
    CORE_API void TickScheduler_Run(float delta_time);

    // Gives the modules a command line, as main does. The first argument is the program,
    // and the asset module finds the assets next to it.
    CORE_API void CommandLine_Init(int argc, const char* const* argv);
}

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

    // The stats of the engine, for the overlay of a script. A group and a stat are handles the
    // script keeps and gives back, and its values are numbers, a cycle's times in milliseconds.
    // The indices are those of the registration order, which is the order the overlay shows.
    CORE_API inline uint32_t Stats_GetGroupCount()
    {
        return static_cast<uint32_t>(Stats::GetGroups().size());
    }

    CORE_API inline void* Stats_GetGroup(uint32_t index)
    {
        return Stats::GetGroups()[index];
    }

    CORE_API inline const char* Stats_GetGroupName(void* group)
    {
        return static_cast<StatGroup*>(group)->GetDisplayName();
    }

    CORE_API inline bool Stats_IsGroupEnabled(void* group)
    {
        return static_cast<StatGroup*>(group)->IsEnabled();
    }

    CORE_API inline uint32_t Stats_GetStatCount()
    {
        return static_cast<uint32_t>(Stats::GetStats().size());
    }

    CORE_API inline void* Stats_GetStat(uint32_t index)
    {
        return Stats::GetStats()[index];
    }

    CORE_API inline const char* Stats_GetStatName(void* stat)
    {
        return static_cast<StatBase*>(stat)->GetName();
    }

    CORE_API inline void* Stats_GetStatGroup(void* stat)
    {
        return &static_cast<StatBase*>(stat)->GetGroup();
    }

    CORE_API inline uint8_t Stats_GetStatType(void* stat)
    {
        return static_cast<uint8_t>(static_cast<StatBase*>(stat)->GetType());
    }

    CORE_API inline double Stats_GetLast(void* stat)
    {
        return Stats::GetLast(*static_cast<StatBase*>(stat));
    }

    CORE_API inline double Stats_GetAverage(void* stat)
    {
        return Stats::GetAverage(*static_cast<StatBase*>(stat));
    }

    CORE_API inline double Stats_GetPeak(void* stat)
    {
        return Stats::GetPeak(*static_cast<StatBase*>(stat));
    }

    CORE_API inline uint32_t Stats_GetCalls(void* stat)
    {
        return Stats::GetCalls(*static_cast<StatBase*>(stat));
    }

    // The history of a timeline stat: its tracks, its length in milliseconds, and the spans
    // of a track, written to spans as pairs of start and end in milliseconds from the history's
    // start, at most capacity pairs. Returns the pairs written. All are 0 for another type.
    CORE_API inline uint32_t Stats_GetTimelineTrackCount(void* stat)
    {
        return Stats::GetTimelineTrackCount(*static_cast<StatBase*>(stat));
    }

    CORE_API inline double Stats_GetTimelineLength(void* stat)
    {
        return Stats::GetTimelineLength(*static_cast<StatBase*>(stat));
    }

    CORE_API inline uint32_t Stats_GetTimelineSpanCapacity()
    {
        return StatTimeline::kTimelineHistoryCapacity;
    }

    CORE_API inline uint32_t Stats_GetTimelineSpans(void* stat, uint32_t track, float* spans, uint32_t capacity)
    {
        return Stats::GetTimelineSpans(*static_cast<StatBase*>(stat), track, spans, capacity);
    }

    CORE_API inline uint32_t Stats_GetTableColumnCount(void* stat)
    {
        const StatTable* table = Stats::GetTable(*static_cast<StatBase*>(stat));

        return table != nullptr ? static_cast<uint32_t>(table->GetColumns().size()) : 0;
    }

    CORE_API inline const char* Stats_GetTableColumnName(void* stat, uint32_t column)
    {
        const StatTable* table = Stats::GetTable(*static_cast<StatBase*>(stat));

        return table != nullptr && column < table->GetColumns().size() ? table->GetColumns()[column].name : "";
    }

    CORE_API inline uint8_t Stats_GetTableColumnType(void* stat, uint32_t column)
    {
        const StatTable* table = Stats::GetTable(*static_cast<StatBase*>(stat));

        return table != nullptr && column < table->GetColumns().size() ? static_cast<uint8_t>(table->GetColumns()[column].type) : 0;
    }

    CORE_API inline uint32_t Stats_GetTableRowCount(void* stat)
    {
        const StatTable* table = Stats::GetTable(*static_cast<StatBase*>(stat));

        return table != nullptr ? table->GetRowCount() : 0;
    }

    CORE_API inline double Stats_GetTableNumber(void* stat, uint32_t row, uint32_t column)
    {
        const StatTable* table = Stats::GetTable(*static_cast<StatBase*>(stat));

        return table != nullptr ? table->GetNumber(row, column) : 0.0;
    }

    CORE_API inline const char* Stats_GetTableText(void* stat, uint32_t row, uint32_t column)
    {
        const StatTable* table = Stats::GetTable(*static_cast<StatBase*>(stat));

        return table != nullptr ? table->GetText(row, column) : "";
    }

    // The images of an image array stat: their names, the textures of their thumbnails, which
    // UI_Image takes, and the sizes of the thumbnails. A thumbnail not drawn yet, or whose
    // group is hidden, is 0. All are 0 or empty for another type.
    CORE_API inline uint32_t Stats_GetImageCount(void* stat)
    {
        const StatImageArray* images = Stats::GetImageArray(*static_cast<StatBase*>(stat));

        return images != nullptr ? static_cast<uint32_t>(images->GetImages().size()) : 0;
    }

    CORE_API inline const char* Stats_GetImageName(void* stat, uint32_t index)
    {
        const StatImageArray* images = Stats::GetImageArray(*static_cast<StatBase*>(stat));

        return images != nullptr && index < images->GetImages().size() ? images->GetImages()[index].name : "";
    }

    CORE_API inline uint64_t Stats_GetImageTexture(void* stat, uint32_t index)
    {
        const StatImageArray* images = Stats::GetImageArray(*static_cast<StatBase*>(stat));

        return images != nullptr && index < images->GetImages().size() ? images->GetThumbnail(index).texture : 0;
    }

    CORE_API inline void Stats_GetImageSize(void* stat, uint32_t index, uint32_t* width, uint32_t* height)
    {
        const StatImageArray* images = Stats::GetImageArray(*static_cast<StatBase*>(stat));
        const bool found = images != nullptr && index < images->GetImages().size();

        *width = found ? images->GetThumbnail(index).width : 0;
        *height = found ? images->GetThumbnail(index).height : 0;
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
