#pragma once

#include <cstdint>

#include <CoreTypes.h>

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
    CORE_API float Math_Clamp(float value, float low, float high);
    CORE_API float Math_Lerp(float a, float b, float t);
    CORE_API float Math_Vec3Dot(const float* a, const float* b);
    CORE_API void Math_Vec3Cross(const float* a, const float* b, float* result);
    CORE_API float Math_Vec3Length(const float* v);
    CORE_API void Math_Vec3Normalize(const float* v, float* result);
    CORE_API void Math_Vec3Lerp(const float* a, const float* b, float t, float* result);
    CORE_API float Math_Vec3Angle(const float* a, const float* b);
    CORE_API void Math_QuatFromAxisAngle(const float* axis, float angle, float* result);
    CORE_API void Math_QuatFromEuler(const float* euler, float* result);
    CORE_API void Math_QuatMultiply(const float* a, const float* b, float* result);
    CORE_API void Math_QuatRotate(const float* q, const float* v, float* result);
    CORE_API void Math_QuatToMatrix(const float* q, float* result);
    CORE_API void Math_Perspective(float fov_y, float aspect_ratio, float near_plane, float far_plane, float* result);
    CORE_API void Math_Orthographic(float left, float right, float bottom, float top, float near_plane, float far_plane, float* result);
    CORE_API void Math_TRS(const float* location, const float* rotation, const float* scale, float* result);
    CORE_API void Math_TRSEuler(const float* location, const float* euler, const float* scale, float* result);

    // The queue of the log for a console in a script. While it is on, the messages sent to
    // the console are kept, and Log_PopConsoleMessage takes the oldest out into the buffer,
    // cut to its capacity, with 0 an info, 1 a warning and 2 an error written to level, and
    // the seconds since the log started at which it was logged written to seconds. Returns
    // false when there is none.
    CORE_API void Log_SetConsoleQueue(bool enabled);
    CORE_API bool Log_PopConsoleMessage(char* message, uint32_t capacity, uint8_t* level, double* seconds);
    CORE_API double Log_GetElapsedSeconds();

    // The stats of the engine, for the overlay of a script. A group and a stat are handles the
    // script keeps and gives back, and its values are numbers, a cycle's times in milliseconds.
    // The indices are those of the registration order, which is the order the overlay shows.
    CORE_API uint32_t Stats_GetGroupCount();
    CORE_API void* Stats_GetGroup(uint32_t index);
    CORE_API const char* Stats_GetGroupName(void* group);
    CORE_API bool Stats_IsGroupEnabled(void* group);
    CORE_API uint32_t Stats_GetStatCount();
    CORE_API void* Stats_GetStat(uint32_t index);
    CORE_API const char* Stats_GetStatName(void* stat);
    CORE_API void* Stats_GetStatGroup(void* stat);
    CORE_API uint8_t Stats_GetStatType(void* stat);
    CORE_API double Stats_GetLast(void* stat);
    CORE_API double Stats_GetAverage(void* stat);
    CORE_API double Stats_GetPeak(void* stat);
    CORE_API uint32_t Stats_GetCalls(void* stat);

    // The history of a timeline stat: its tracks, its length in milliseconds, and the spans
    // of a track, written to spans as pairs of start and end in milliseconds from the history's
    // start, at most capacity pairs. Returns the pairs written. All are 0 for another type.
    CORE_API uint32_t Stats_GetTimelineTrackCount(void* stat);
    CORE_API double Stats_GetTimelineLength(void* stat);
    CORE_API uint32_t Stats_GetTimelineSpanCapacity();
    CORE_API uint32_t Stats_GetTimelineSpans(void* stat, uint32_t track, float* spans, uint32_t capacity);

    CORE_API uint32_t Stats_GetTableColumnCount(void* stat);
    CORE_API const char* Stats_GetTableColumnName(void* stat, uint32_t column);
    CORE_API uint8_t Stats_GetTableColumnType(void* stat, uint32_t column);
    CORE_API uint32_t Stats_GetTableRowCount(void* stat);
    CORE_API double Stats_GetTableNumber(void* stat, uint32_t row, uint32_t column);
    CORE_API const char* Stats_GetTableText(void* stat, uint32_t row, uint32_t column);
}
