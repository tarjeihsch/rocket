#include "VM.h"

#include <algorithm>
#include <cstddef>
#include <ranges>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_set>
#include <utility>

#include <Asset.h>
#include <Assertion.h>
#include <CExec.h>
#include <Color.h>
#include <CVar.h>
#include <ECS.h>
#include <Log.h>
#include <Math/Quaternion.h>
#include <Math/Vector.h>
#include <Module.h>
#include <Stats.h>
#include <TickScheduler.h>

#include "VMGlobals.h"
#include "VMUtils.h"

DECLARE_STAT_GROUP_EXTERN(VM);

// The math types the components are made of, as the declarations below lay them out.
static_assert(std::is_same_v<Real, float>);
static_assert(sizeof(Vector2) == 8 && sizeof(Vector3) == 12 && sizeof(Vector4) == 16);
static_assert(sizeof(Quaternion) == 16 && offsetof(Quaternion, w) == 0 && offsetof(Quaternion, wi) == 4 && offsetof(Quaternion, wj) == 8 && offsetof(Quaternion, wk) == 12);
static_assert(sizeof(LinearColor) == 16 && offsetof(LinearColor, R) == 0 && offsetof(LinearColor, A) == 12);

// Declares the math types and the C bridges of VM.h and CoreModule.h to the FFI of the scripts.
static constexpr std::string_view BridgeSource = R"lua(
local ffi = require("ffi")
ffi.cdef[[
typedef struct { float x, y; } Vector2;
typedef struct { float x, y, z; } Vector3;
typedef struct { float x, y, z, w; } Vector4;
typedef struct { float w, wi, wj, wk; } Quaternion;
typedef struct { float R, G, B, A; } LinearColor;

void VM_Log(const char* message);
void VM_LogWarning(const char* message);
void VM_LogError(const char* message);
bool VM_RunCommand(const char* line);
bool VM_SetVariable(const char* line);
void VM_LogTerminal(const char* message);
uint32_t VM_GetCommandCount();
const char* VM_GetCommandName(uint32_t index);
uint32_t VM_GetVariableCount();
const char* VM_GetVariableName(uint32_t index);
bool VM_GetVariableValue(const char* name, char* buffer, uint32_t capacity);

float Math_Clamp(float value, float low, float high);
float Math_Lerp(float a, float b, float t);
float Math_Vec3Dot(const float* a, const float* b);
void Math_Vec3Cross(const float* a, const float* b, float* result);
float Math_Vec3Length(const float* v);
void Math_Vec3Normalize(const float* v, float* result);
void Math_Vec3Lerp(const float* a, const float* b, float t, float* result);
float Math_Vec3Angle(const float* a, const float* b);
void Math_QuatFromAxisAngle(const float* axis, float angle, float* result);
void Math_QuatFromEuler(const float* euler, float* result);
void Math_QuatMultiply(const float* a, const float* b, float* result);
void Math_QuatRotate(const float* q, const float* v, float* result);
void Math_QuatToMatrix(const float* q, float* result);
void Math_Perspective(float fov_y, float aspect_ratio, float near_plane, float far_plane, float* result);
void Math_Orthographic(float left, float right, float bottom, float top, float near_plane, float far_plane, float* result);

void Math_TRS(const float* location, const float* rotation, const float* scale, float* result);
void Math_TRSEuler(const float* location, const float* euler, const float* scale, float* result);

void Input_GetAxis2D(float* axis);
void Input_GetAxis2DDelta(float* axis, uint32_t context);
float Input_GetMouseWheelDelta(uint32_t context);
const char* Input_GetTextInput(uint32_t context);
uint32_t Input_GetModifiers(uint32_t context);
bool Input_IsModifierDown(uint32_t modifiers, uint32_t context);
bool Input_IsKeyDown(uint32_t key, uint32_t context);
bool Input_IsButtonDown(uint32_t button, uint32_t context);
bool Input_IsKeyPressed(uint32_t key, uint32_t context);
bool Input_IsButtonPressed(uint32_t button, uint32_t context);
bool Input_IsKeyReleased(uint32_t key, uint32_t context);
bool Input_IsButtonReleased(uint32_t button, uint32_t context);
bool Input_IsKeyDownWith(uint32_t key, uint32_t modifiers, uint32_t context);
bool Input_IsKeyPressedWith(uint32_t key, uint32_t modifiers, uint32_t context);
bool Input_IsKeyReleasedWith(uint32_t key, uint32_t modifiers, uint32_t context);
bool Input_IsKeyHeldFor(uint32_t key, float seconds, uint32_t context);
float Input_GetKeyHoldTime(uint32_t key, uint32_t context);
bool Input_IsButtonHeldFor(uint32_t button, float seconds, uint32_t context);
float Input_GetButtonHoldTime(uint32_t button, uint32_t context);
bool Input_IsGamepadConnected();
float Input_GetGamepadAxis(uint32_t axis, uint32_t context);
bool Input_IsGamepadButtonDown(uint32_t button, uint32_t context);
bool Input_IsGamepadButtonPressed(uint32_t button, uint32_t context);
bool Input_IsGamepadButtonReleased(uint32_t button, uint32_t context);
float Input_GetGamepadButtonValue(uint32_t button, uint32_t context);
void Input_Capture(uint32_t context, uint32_t device);
void Window_CloseMainWindow();

uint32_t ECS_AddActor();
void ECS_RemoveActor(uint32_t actor);
bool ECS_IsValidActor(uint32_t actor);
uint32_t ECS_GetActorCount();
bool ECS_SpawnLevel(uint64_t level);
uint32_t ECS_FindComponent(const char* name);
uint32_t ECS_GetComponentSize(uint32_t component);
bool ECS_GetField(uint32_t component, uint32_t index, const char** name, const char** type, uint32_t* offset, uint32_t* count);
void* ECS_AddComponent(uint32_t actor, uint32_t component);
void* ECS_GetComponent(uint32_t actor, uint32_t component);
bool ECS_HasComponent(uint32_t actor, uint32_t component);
bool ECS_RemoveComponent(uint32_t actor, uint32_t component);
uint32_t ECS_GetComponentCount(uint32_t component);
uint32_t ECS_GetComponentActors(uint32_t component, uint32_t* actors, uint32_t capacity);

typedef struct { uint8_t sizing; float value; } UISize;
typedef struct {
    uint8_t position;
    UISize width;
    UISize height;
    Vector2 anchor;
    Vector2 pivot;
    Vector2 offset;
    uint8_t direction;
    uint8_t justify;
    uint8_t align;
    Vector4 padding;
    float gap;
    uint8_t overflow;
} UILayout;

bool UI_BeginWindow(const char* title, bool* open);
void UI_EndWindow();
void UI_BeginRow();
void UI_EndRow();
void UI_BeginColumn();
void UI_EndColumn();
void UI_BeginPanel(const char* id, const UILayout* layout);
void UI_EndPanel();
void UI_BeginOverlay(const char* id, const UILayout* layout);
void UI_ClearActive();
void UI_BeginWorldPanel(const char* id, const float* transform, const UILayout* layout);
void UI_SetWorldView(const float* view_projection);
float UI_BeginScrollView(const char* id, float height);
void UI_EndScrollView();
float UI_GetViewportWidth();
float UI_GetViewportHeight();
float UI_MeasureText(const char* text);
float UI_GetTextHeight();
void UI_SetNextSize(const UISize* width, const UISize* height);
void UI_GetDefaultLayout(UILayout* layout);
bool UI_Button(const char* label);
bool UI_Checkbox(const char* label, bool* value);
bool UI_SliderFloat(const char* label, float* value, float min, float max);
bool UI_InputText(const char* label, char* text, uint32_t capacity);
bool UI_TreeNode(const char* label);
void UI_EndTreeNode();
void UI_Text(const char* text);
void UI_SetTextColor(const float* color, float* previous);
uint64_t UI_SetFont(uint64_t font);
float UI_SetFontSize(float value);
float UI_SetBorderRadius(float value);
float UI_SetBorderWidth(float value);
float UI_SetSpacing(float value);
float UI_SetIndent(float value);
float UI_SetItemWidth(float value);
float UI_SetScrollSpeed(float value);
void UI_SetWindowColor(const float* value, float* previous);
void UI_SetTitleColor(const float* value, float* previous);
void UI_SetBorderColor(const float* value, float* previous);
void UI_SetFrameColor(const float* value, float* previous);
void UI_SetFrameHotColor(const float* value, float* previous);
void UI_SetFrameActiveColor(const float* value, float* previous);
void UI_SetButtonColor(const float* value, float* previous);
void UI_SetButtonHotColor(const float* value, float* previous);
void UI_SetButtonActiveColor(const float* value, float* previous);
void UI_SetAccentColor(const float* value, float* previous);
void UI_SetWindowPadding(const float* value, float* previous);
void UI_SetFramePadding(const float* value, float* previous);
void UI_SetWindowPosition(const float* value, float* previous);
void UI_Image(uint64_t image, float width, float height);
bool UI_Sprite(uint64_t sheet, const char* name, float width, float height);
void UI_ProgressBar(float fraction, const char* overlay);
void UI_Timeline(const char* label, const float* spans, uint32_t count, float length);
void UI_PushID(const char* id);
void UI_PushIDInt(int32_t id);
void UI_PopID();

uint64_t Asset_Find(const char* path);
uint32_t Asset_GetState(uint64_t id);
bool Asset_Load(uint64_t id);
void Asset_LoadAsync(uint64_t id);
void Asset_Retain(uint64_t id);
void Asset_Release(uint64_t id);

typedef struct {
    float volume, pitch, fade;
    uint8_t bus;
    bool loop, spatial;
    Vector3 position;
    float min_distance, max_distance;
} PlayParams;

uint32_t Audio_Play(uint64_t clip, const PlayParams* params);
void Audio_Stop(uint32_t voice, float fade);
bool Audio_IsPlaying(uint32_t voice);
void Audio_SetVolume(uint32_t voice, float volume);
void Audio_SetPosition(uint32_t voice, const float* position);
void Audio_SetListener(const float* position, const float* rotation);
void Audio_SetBusVolume(uint32_t bus, float volume);
void Audio_GetDefaultParams(PlayParams* params);

void Log_SetConsoleQueue(bool enabled);
bool Log_PopConsoleMessage(char* message, uint32_t capacity, uint8_t* level, double* seconds);
double Log_GetElapsedSeconds();

uint32_t Stats_GetGroupCount();
void* Stats_GetGroup(uint32_t index);
const char* Stats_GetGroupName(void* group);
bool Stats_IsGroupEnabled(void* group);
uint32_t Stats_GetStatCount();
void* Stats_GetStat(uint32_t index);
const char* Stats_GetStatName(void* stat);
void* Stats_GetStatGroup(void* stat);
uint8_t Stats_GetStatType(void* stat);
double Stats_GetLast(void* stat);
double Stats_GetAverage(void* stat);
double Stats_GetPeak(void* stat);
uint32_t Stats_GetCalls(void* stat);
uint32_t Stats_GetTimelineTrackCount(void* stat);
double Stats_GetTimelineLength(void* stat);
uint32_t Stats_GetTimelineSpanCapacity();
uint32_t Stats_GetTimelineSpans(void* stat, uint32_t track, float* spans, uint32_t capacity);
uint32_t Stats_GetTableColumnCount(void* stat);
const char* Stats_GetTableColumnName(void* stat, uint32_t column);
uint8_t Stats_GetTableColumnType(void* stat, uint32_t column);
uint32_t Stats_GetTableRowCount(void* stat);
double Stats_GetTableNumber(void* stat, uint32_t row, uint32_t column);
const char* Stats_GetTableText(void* stat, uint32_t row, uint32_t column);

]]
)lua";

// The asset module: the assets of the game by path and ID, over the functions of the bridge
// declared in Asset.h. A load is not waited for, so a script starts it and reads the state of
// it each frame.
static constexpr std::string_view AssetSource = R"lua(
local ffi = require("ffi")
local C = ffi.C

AssetState = { Unloaded = 0, Loading = 1, Loaded = 2, Failed = 3, Missing = 4 }

-- The ID of the asset cooked at the path, or nil when there is none. The ID is a 64 bit number
-- the FFI holds, so it is compared with ==, and is not a key of a table.
function FindAsset(path)
    local id = C.Asset_Find(path)

    if id == 0 then
        return nil
    end

    return id
end

function GetAssetState(id)
    return C.Asset_GetState(id)
end

-- Loads the asset before returning, and returns whether it is loaded.
function LoadAsset(id)
    return C.Asset_Load(id)
end

function LoadAssetAsync(id)
    C.Asset_LoadAsync(id)
end

-- Keeps the asset loaded until it is released. What a script still retains is let go of as the
-- VM shuts down.
function RetainAsset(id)
    C.Asset_Retain(id)
end

function ReleaseAsset(id)
    C.Asset_Release(id)
end
)lua";

// The audio module: the voices that play the clips of the game, over the functions of the bridge
// declared in Audio.h. A voice is a number, and nil where C++ has an invalid handle.
static constexpr std::string_view AudioSource = R"lua(
local ffi = require("ffi")
local C = ffi.C

AudioBus = { Master = 0, Music = 1, Ambience = 2, Effects = 3 }

local params = ffi.new("PlayParams[1]")
local vector = ffi.new("float[3]")
local quaternion = ffi.new("float[4]")

-- Copies a Vector3, or a table of x, y and z, into the floats the bridge takes.
local function toVector(position)
    vector[0], vector[1], vector[2] = position.x, position.y, position.z

    return vector
end

-- Plays the clip of the ID FindAsset gives, with the members of PlayParams a table names over
-- those C++ starts from, and returns the voice, or nil when it does not play.
--
--     local music = PlaySound(FindAsset("Audio/Theme.audio"), { bus = AudioBus.Music, loop = true, fade = 2 })
--     local fire = PlaySound(FindAsset("Audio/Fire.audio"), { spatial = true, position = { x = 4, y = 0, z = 2 } })
function PlaySound(clip, fields)
    C.Audio_GetDefaultParams(params)

    for key, value in pairs(fields or {}) do
        if key == "position" then
            params[0].position = ffi.new("Vector3", value.x, value.y, value.z)
        else
            params[0][key] = value
        end
    end

    local voice = C.Audio_Play(clip, params)

    if voice == 0 then
        return nil
    end

    return voice
end

-- Fades the voice out over the seconds and ends it, or ends it at once when they are left out.
function StopSound(voice, fade)
    C.Audio_Stop(voice, fade or 0)
end

-- True until the voice ends, after the fade it was stopped with.
function IsSoundPlaying(voice)
    return C.Audio_IsPlaying(voice)
end

function SetSoundVolume(voice, volume)
    C.Audio_SetVolume(voice, volume)
end

-- Where a spatial voice is heard from, a Vector3 or a table of x, y and z.
function SetSoundPosition(voice, position)
    C.Audio_SetPosition(voice, toVector(position))
end

-- The ears the spatial voices are heard with: at the position, turned by the rotation, a
-- Quaternion or a table of w, wi, wj and wk.
function SetListener(position, rotation)
    quaternion[0], quaternion[1], quaternion[2], quaternion[3] = rotation.w, rotation.wi, rotation.wj, rotation.wk
    C.Audio_SetListener(toVector(position), quaternion)
end

function SetBusVolume(bus, volume)
    C.Audio_SetBusVolume(bus, volume)
end
)lua";

// The log of the engine: the messages sent to the console, which a console in a script takes
// from the queue of the log, over the functions declared in CoreModule.h.
static constexpr std::string_view LogSource = R"lua(
local ffi = require("ffi")
local C = ffi.C

LogLevel = { Info = 0, Warning = 1, Error = 2 }

local MessageCapacity = 2048
local message = ffi.new("char[?]", MessageCapacity)
local level = ffi.new("uint8_t[1]")
local seconds = ffi.new("double[1]")

-- Keeps the messages sent to the console, up to the most recent ones, until they are taken. Turning
-- it off or on again empties it.
function SetConsoleQueue(enabled)
    C.Log_SetConsoleQueue(enabled)
end

-- The oldest message of the queue, its Level and the seconds since the log started at which it
-- was logged, or nil when there is none.
function PopConsoleMessage()
    if not C.Log_PopConsoleMessage(message, MessageCapacity, level, seconds) then
        return nil
    end

    return ffi.string(message), level[0], seconds[0]
end

-- The seconds since the log started, on the clock of the times PopConsoleMessage gives.
function GetLogTime()
    return C.Log_GetElapsedSeconds()
end

-- The names of the commands, or of the variables, in the order they were registered.
function GetCommandNames()
    local names = {}

    for index = 0, C.VM_GetCommandCount() - 1 do
        names[#names + 1] = ffi.string(C.VM_GetCommandName(index))
    end

    return names
end

function GetVariableNames()
    local names = {}

    for index = 0, C.VM_GetVariableCount() - 1 do
        names[#names + 1] = ffi.string(C.VM_GetVariableName(index))
    end

    return names
end

-- The value of the variable with the name as text, or nil when there is no such variable.
local ValueCapacity = 256
local value = ffi.new("char[?]", ValueCapacity)

function GetVariableValue(name)
    if not C.VM_GetVariableValue(name, value, ValueCapacity) then
        return nil
    end

    return ffi.string(value)
end
)lua";

// The stats of the engine: the groups and the stats in the order they were registered, over the
// functions of the bridge declared in CoreModule.h. A group and a stat are handles, which a script
// compares with ==. A stat's values are numbers, a cycle's times are in milliseconds, and a memory
// stat's values are bytes.
static constexpr std::string_view StatsSource = R"lua(
local ffi = require("ffi")
local C = ffi.C

StatType = { Cycle = 0, Float = 1, Counter = 2, Timeline = 3, Memory = 4, Table = 5 }
StatColumnType = { Text = 0, Integer = 1, Bytes = 2, Duration = 3 }

local TimelineSpanCapacity = C.Stats_GetTimelineSpanCapacity()
local timelineBuffer = ffi.new("float[?]", TimelineSpanCapacity * 2)

function GetStatGroups()
    local groups = {}

    for index = 0, C.Stats_GetGroupCount() - 1 do
        groups[#groups + 1] = C.Stats_GetGroup(index)
    end

    return groups
end

function GetStatGroupName(group)
    return ffi.string(C.Stats_GetGroupName(group))
end

function IsStatGroupEnabled(group)
    return C.Stats_IsGroupEnabled(group)
end

function GetStats()
    local stats = {}

    for index = 0, C.Stats_GetStatCount() - 1 do
        stats[#stats + 1] = C.Stats_GetStat(index)
    end

    return stats
end

function GetStatName(stat)
    return ffi.string(C.Stats_GetStatName(stat))
end

-- The group a stat is in, as GetStatGroups gives it.
function GetStatGroup(stat)
    return C.Stats_GetStatGroup(stat)
end

-- One of StatType.
function GetStatType(stat)
    return C.Stats_GetStatType(stat)
end

-- The value of the last frame, the average over the frames and the peak.
function GetStatLast(stat)
    return C.Stats_GetLast(stat)
end

function GetStatAverage(stat)
    return C.Stats_GetAverage(stat)
end

function GetStatPeak(stat)
    return C.Stats_GetPeak(stat)
end

-- The calls of a cycle in its last frame, and 0 for the other types.
function GetStatCalls(stat)
    return C.Stats_GetCalls(stat)
end

-- The tracks of a timeline's last frame, and its length in milliseconds. 0 for the other types.
function GetStatTimelineTrackCount(stat)
    return C.Stats_GetTimelineTrackCount(stat)
end

function GetStatTimelineLength(stat)
    return C.Stats_GetTimelineLength(stat)
end

-- The spans of a track as a flat table, { start0, end0, start1, end1, ... }, in milliseconds
-- from the history's start, which is what Timeline takes. Fills spans when one is given, so a
-- caller can keep one table per track instead of making one each frame.
function GetStatTimelineSpans(stat, track, spans)
    spans = spans or {}

    local count = C.Stats_GetTimelineSpans(stat, track, timelineBuffer, TimelineSpanCapacity)

    for index = 0, count * 2 - 1 do
        spans[index + 1] = timelineBuffer[index]
    end

    for index = #spans, count * 2 + 1, -1 do
        spans[index] = nil
    end

    return spans
end

function GetStatTableColumns(stat)
    local columns = {}

    for index = 1, C.Stats_GetTableColumnCount(stat) do
        columns[index] = {
            name = ffi.string(C.Stats_GetTableColumnName(stat, index - 1)),
            type = C.Stats_GetTableColumnType(stat, index - 1),
        }
    end

    return columns
end

function GetStatTableRowCount(stat)
    return C.Stats_GetTableRowCount(stat)
end

-- The row and the column are counted from 1.
function GetStatTableCell(stat, row, column)
    if C.Stats_GetTableColumnType(stat, column - 1) == StatColumnType.Text then
        return ffi.string(C.Stats_GetTableText(stat, row - 1, column - 1))
    end

    return C.Stats_GetTableNumber(stat, row - 1, column - 1)
end

-- A cell by its row and column counted from 0, for a reader that draws many cells: a text
-- cell is the C string of the table, valid until the stats end the frame, so reading it
-- makes no Lua string.
function GetStatTableText(stat, row, column)
    return C.Stats_GetTableText(stat, row, column)
end

function GetStatTableNumber(stat, row, column)
    return C.Stats_GetTableNumber(stat, row, column)
end
)lua";

// The input module: the input of the frame, over the functions of the bridge declared in
// Platform.h. It declares that bridge to the FFI when the VM starts.
static constexpr std::string_view InputSource = R"lua(
local ffi = require("ffi")
local C = ffi.C

-- The values of an enum by name, from its names in the order of its enumerators.
local function enum(names)
    local values = {}

    for index, name in ipairs(names) do
        values[name] = index - 1
    end

    return values
end

Key = enum({
    "Unknown",
    "A", "B", "C", "D", "E", "F", "G", "H", "I", "J", "K", "L", "M", "N", "O", "P", "Q", "R", "S", "T", "U", "V", "W", "X", "Y", "Z",
    "Num0", "Num1", "Num2", "Num3", "Num4", "Num5", "Num6", "Num7", "Num8", "Num9",
    "Escape", "Enter", "Tab", "Backspace", "Space",
    "Left", "Right", "Up", "Down",
    "Insert", "Delete", "Home", "End", "PageUp", "PageDown",
    "LeftShift", "RightShift", "LeftCtrl", "RightCtrl", "LeftAlt", "RightAlt", "LeftMeta", "RightMeta",
    "F1", "F2", "F3", "F4", "F5", "F6", "F7", "F8", "F9", "F10", "F11", "F12",
    "Grave",
})

Button = enum({ "Unknown", "Left", "Middle", "Right", "X1", "X2" })

GamepadButton = enum({
    "Unknown",
    "A", "B", "X", "Y",
    "LeftShoulder", "RightShoulder",
    "Back", "Start", "Guide",
    "LeftThumb", "RightThumb",
    "DpadUp", "DpadRight", "DpadDown", "DpadLeft",
    "LeftTrigger", "RightTrigger",
    "LeftStickUp", "LeftStickDown", "LeftStickLeft", "LeftStickRight",
    "RightStickUp", "RightStickDown", "RightStickLeft", "RightStickRight",
})

GamepadAxis = enum({ "LeftX", "LeftY", "RightX", "RightY", "LeftTrigger", "RightTrigger" })

-- The modifiers are flags, which a set of them is made of with bit.bor.
Modifier = { None = 0, Ctrl = 1, Shift = 2, Alt = 4 }
Context = { Console = 0, UI = 1, Game = 2 }
Device = { Mouse = 0, Keyboard = 1, Gamepad = 2 }

local Game = Context.Game
local axis = ffi.new("float[2]")

function GetAxis2D()
    C.Input_GetAxis2D(axis)

    return axis[0], axis[1]
end

function GetAxis2DDelta(context)
    C.Input_GetAxis2DDelta(axis, context or Game)

    return axis[0], axis[1]
end

function GetMouseWheelDelta(context)
    return C.Input_GetMouseWheelDelta(context or Game)
end

function GetTextInput(context)
    return ffi.string(C.Input_GetTextInput(context or Game))
end

function GetModifiers(context)
    return C.Input_GetModifiers(context or Game)
end

function IsModifierDown(modifiers, context)
    return C.Input_IsModifierDown(modifiers, context or Game)
end

function IsKeyDown(key, modifiers, context)
    if modifiers == nil then
        return C.Input_IsKeyDown(key, context or Game)
    end

    return C.Input_IsKeyDownWith(key, modifiers, context or Game)
end

function IsKeyPressed(key, modifiers, context)
    if modifiers == nil then
        return C.Input_IsKeyPressed(key, context or Game)
    end

    return C.Input_IsKeyPressedWith(key, modifiers, context or Game)
end

function IsKeyReleased(key, modifiers, context)
    if modifiers == nil then
        return C.Input_IsKeyReleased(key, context or Game)
    end

    return C.Input_IsKeyReleasedWith(key, modifiers, context or Game)
end

function IsButtonDown(button, context)
    return C.Input_IsButtonDown(button, context or Game)
end

function IsButtonPressed(button, context)
    return C.Input_IsButtonPressed(button, context or Game)
end

function IsButtonReleased(button, context)
    return C.Input_IsButtonReleased(button, context or Game)
end

function IsKeyHeldFor(key, seconds, context)
    return C.Input_IsKeyHeldFor(key, seconds, context or Game)
end

function GetKeyHoldTime(key, context)
    return C.Input_GetKeyHoldTime(key, context or Game)
end

function IsButtonHeldFor(button, seconds, context)
    return C.Input_IsButtonHeldFor(button, seconds, context or Game)
end

function GetButtonHoldTime(button, context)
    return C.Input_GetButtonHoldTime(button, context or Game)
end

function IsGamepadConnected()
    return C.Input_IsGamepadConnected()
end

function GetGamepadAxis(axis, context)
    return C.Input_GetGamepadAxis(axis, context or Game)
end

function IsGamepadButtonDown(button, context)
    return C.Input_IsGamepadButtonDown(button, context or Game)
end

function IsGamepadButtonPressed(button, context)
    return C.Input_IsGamepadButtonPressed(button, context or Game)
end

function IsGamepadButtonReleased(button, context)
    return C.Input_IsGamepadButtonReleased(button, context or Game)
end

function GetGamepadButtonValue(button, context)
    return C.Input_GetGamepadButtonValue(button, context or Game)
end

-- Hides the device from the contexts after the context until the frame ends, so the game does not
-- read the keys a console in the UI context is typed with.
function Capture(context, device)
    C.Input_Capture(context, device)
end

function CloseMainWindow()
    C.Window_CloseMainWindow()
end

)lua";

// The ecs module: the actors and the components of the game, over the functions of the
// bridge declared in ECS.h. A component is named by its ComponentName, and its layout is
// declared to the FFI from what the engine says of the C++ type the first time a script asks for it.
static constexpr std::string_view ECSSource = R"lua(
local ffi = require("ffi")
local C = ffi.C

local Invalid = 0xFFFFFFFF

local handles = {}

-- Declares the layout of a component, and checks it against the C++ type by the size and
-- by the offset of each member.
local function declare(id, name)
    local field_name = ffi.new("const char*[1]")
    local field_type = ffi.new("const char*[1]")
    local field_offset = ffi.new("uint32_t[1]")
    local field_count = ffi.new("uint32_t[1]")

    local members = {}
    local offsets = {}
    local index = 0

    while C.ECS_GetField(id, index, field_name, field_type, field_offset, field_count) do
        local member = ffi.string(field_name[0])
        local count = field_count[0] > 0 and ("[" .. field_count[0] .. "]") or ""

        members[#members + 1] = ffi.string(field_type[0]) .. " " .. member .. count .. ";"
        offsets[member] = field_offset[0]
        index = index + 1
    end

    ffi.cdef("typedef struct { " .. table.concat(members, " ") .. " } " .. name .. ";")

    assert(ffi.sizeof(name) == C.ECS_GetComponentSize(id), name .. " is not laid out as the C++ type")

    for member, offset in pairs(offsets) do
        assert(ffi.offsetof(name, member) == offset, name .. "." .. member .. " is not laid out as the C++ type")
    end
end

-- The handle of a component, by its name.
function Component(name)
    -- A nil would reach the bridge as a null string.
    if type(name) ~= "string" then
        error("a component is named by a string, not " .. type(name), 2)
    end

    local handle = handles[name]

    if handle == nil then
        local id = C.ECS_FindComponent(name)

        if id == Invalid then
            error("no component is named '" .. name .. "'", 2)
        end

        declare(id, name)

        handle = { id = id, name = name, ctype = ffi.typeof(name .. "*") }
        handles[name] = handle
    end

    return handle
end

-- A component given by its name or its handle, as a handle.
local function resolve(component)
    if type(component) == "string" then
        return Component(component)
    end

    return component
end

-- The component at an address, or nil. The pointer of nothing is not nil in Lua, but it
-- equals it.
local function pointer(component, address)
    if address == nil then
        return nil
    end

    return ffi.cast(component.ctype, address)
end

function AddActor()
    local actor = C.ECS_AddActor()

    if actor == Invalid then
        return nil
    end

    return actor
end

function RemoveActor(actor)
    C.ECS_RemoveActor(actor)
end

function IsValidActor(actor)
    return C.ECS_IsValidActor(actor)
end

function GetActorCount()
    return C.ECS_GetActorCount()
end

-- Spawns the loaded level in place of the one the ECS holds, and returns whether it spawned.
function SpawnLevel(level)
    return C.ECS_SpawnLevel(level)
end

function AddComponent(actor, component)
    component = resolve(component)

    return pointer(component, C.ECS_AddComponent(actor, component.id))
end

function GetComponent(actor, component)
    component = resolve(component)

    return pointer(component, C.ECS_GetComponent(actor, component.id))
end

function HasComponent(actor, component)
    return C.ECS_HasComponent(actor, resolve(component).id)
end

function RemoveComponent(actor, component)
    return C.ECS_RemoveComponent(actor, resolve(component).id)
end

function GetComponentCount(component)
    return C.ECS_GetComponentCount(resolve(component).id)
end

-- Goes through the actors that have all the components, giving the actor and its
-- components in the order they were asked for. The actors are the ones that have the
-- first component when the loop starts, and each is checked as it is reached, so the
-- loop can add and remove components and actors.
function Each(...)
    local count = select("#", ...)

    if count == 0 then
        error("Each needs a component", 2)
    end

    local components = { ... }

    for position = 1, count do
        components[position] = resolve(components[position])
    end

    local id = components[1].id
    local capacity = C.ECS_GetComponentCount(id)
    local actors = ffi.new("uint32_t[?]", capacity)
    local total = C.ECS_GetComponentActors(id, actors, capacity)

    local values = {}
    local index = 0

    return function()
        while index < total do
            local actor = actors[index]
            index = index + 1

            local complete = true

            for position = 1, count do
                local component = components[position]
                local address = C.ECS_GetComponent(actor, component.id)

                if address == nil then
                    complete = false
                    break
                end

                values[position] = ffi.cast(component.ctype, address)
            end

            if complete then
                return actor, unpack(values, 1, count)
            end
        end
    end
end

)lua";

// Runs a module again, from its name and the chunk of its new version. The modules that
// required it hold its table, so the fields of the new one go into it, and the fields
// the new version dropped leave it.
static constexpr std::string_view ReloadModuleSource = R"lua(
local name, chunk = ...
local old = package.loaded[name]
local new = chunk(name)

if new == nil then
    new = package.loaded[name]
end

if type(old) == "table" and type(new) == "table" and old ~= new then
    for key in pairs(old) do
        old[key] = nil
    end

    for key, value in pairs(new) do
        old[key] = value
    end

    setmetatable(old, getmetatable(new))
    new = old
end

package.loaded[name] = new
)lua";

// The UI: the widgets of the UI, over the functions of the bridge declared in UI.h, declared
// every frame from the Update of a script. What C++ takes by pointer a script gives and gets
// back: a widget returns whether it changed and then the value. Layouts and sizes are tables
// of the members of UILayout and UISize, laid over the layout C++ starts from, so a script
// names only what it sets. The button widget is UIButton, as Button is the enum of the input.
static constexpr std::string_view UISource = R"lua(
local ffi = require("ffi")
local C = ffi.C



Position = { Relative = 0, Absolute = 1 }
Sizing = { Fit = 0, Grow = 1, Fixed = 2, Percent = 3 }
Direction = { Row = 0, Column = 1 }
Justify = { Start = 0, Center = 1, End = 2, SpaceBetween = 3 }
Align = { Start = 0, Center = 1, End = 2 }
Overflow = { Visible = 0, Clip = 1, Scroll = 2 }

-- The longest text a field holds, with the terminator.
local TextCapacity = 256

local flag = ffi.new("bool[1]")
local number = ffi.new("float[1]")
local text = ffi.new("char[?]", TextCapacity)
local layout = ffi.new("UILayout[1]")
local sizes = ffi.new("UISize[2]")
local color = ffi.new("float[4]")
local previous = ffi.new("float[4]")

-- Sets the members a table names, in the struct and in the structs it holds. A name the
-- struct does not have is an error.
local function assign(target, fields)
    for key, value in pairs(fields) do
        if type(value) == "table" then
            assign(target[key], value)
        else
            target[key] = value
        end
    end
end

-- The layout of a table, over the one C++ starts from.
local function getLayout(fields)
    C.UI_GetDefaultLayout(layout)
    assign(layout[0], fields or {})

    return layout
end

-- Returns whether the window is open, and the flag that closing it clears when given one.
function BeginWindow(title, open)
    if open == nil then
        return C.UI_BeginWindow(title, nil)
    end

    flag[0] = open

    local visible = C.UI_BeginWindow(title, flag)

    return visible, flag[0]
end

function EndWindow()
    C.UI_EndWindow()
end

function BeginRow()
    C.UI_BeginRow()
end

function EndRow()
    C.UI_EndRow()
end

function BeginColumn()
    C.UI_BeginColumn()
end

function EndColumn()
    C.UI_EndColumn()
end

function BeginPanel(id, fields)
    C.UI_BeginPanel(id, getLayout(fields))
end

function EndPanel()
    C.UI_EndPanel()
end

-- A panel drawn over every window, which takes the mouse from what is under it. Closed with EndPanel.
function BeginOverlay(id, fields)
    C.UI_BeginOverlay(id, getLayout(fields))
end

-- Ends the edit of the active widget, such as a text field.
function ClearActive()
    C.UI_ClearActive()
end

-- The transform is the 16 numbers of a Matrix4x4f, in the order they lie in memory.
function BeginWorldPanel(id, transform, fields)
    C.UI_BeginWorldPanel(id, ffi.new("float[16]", transform), getLayout(fields))
end

-- Sets the view-projection matrix that draws this frame's world panels.
function SetWorldView(view_projection)
    C.UI_SetWorldView(ffi.new("float[16]", view_projection))
end

function BeginScrollView(id, height)
    return C.UI_BeginScrollView(id, height)
end

function EndScrollView()
    C.UI_EndScrollView()
end

function SetNextSize(width, height)
    ffi.fill(sizes, ffi.sizeof(sizes))
    assign(sizes[0], width)
    assign(sizes[1], height)

    C.UI_SetNextSize(sizes, sizes + 1)
end

function UIButton(label)
    return C.UI_Button(label)
end

function Checkbox(label, value)
    flag[0] = value

    local changed = C.UI_Checkbox(label, flag)

    return changed, flag[0]
end

function SliderFloat(label, value, min, max)
    number[0] = value

    local changed = C.UI_SliderFloat(label, number, min, max)

    return changed, number[0]
end

-- A string longer than the field holds is cut to it.
function InputText(label, value)
    ffi.fill(text, TextCapacity)
    ffi.copy(text, value, math.min(#value, TextCapacity - 1))

    local changed = C.UI_InputText(label, text, TextCapacity)

    return changed, ffi.string(text)
end

-- Returns whether the node is open, in which case EndTreeNode closes it.
function TreeNode(label)
    return C.UI_TreeNode(label)
end

function EndTreeNode()
    C.UI_EndTreeNode()
end

function Text(format, ...)
    C.UI_Text(string.format(format, ...))
end

-- Sets the color of the text that comes after it, and returns the color it replaced.
function SetTextColor(r, g, b, a)
    color[0], color[1], color[2], color[3] = r, g, b, a

    C.UI_SetTextColor(color, previous)

    return previous[0], previous[1], previous[2], previous[3]
end

-- Sets the variable of the theme that the widgets declared after it take, and returns the value
-- it replaced, which sets it back. The color and the padding are four numbers each, the padding
-- as left, top, right and bottom.
local function swapVector4(set, x, y, z, w)
    color[0], color[1], color[2], color[3] = x, y, z, w
    set(color, previous)

    return previous[0], previous[1], previous[2], previous[3]
end

function SetFont(font)
    return C.UI_SetFont(font)
end

function SetFontSize(value)
    return C.UI_SetFontSize(value)
end

function SetBorderRadius(value)
    return C.UI_SetBorderRadius(value)
end

function SetBorderWidth(value)
    return C.UI_SetBorderWidth(value)
end

function SetSpacing(value)
    return C.UI_SetSpacing(value)
end

function SetIndent(value)
    return C.UI_SetIndent(value)
end

function SetItemWidth(value)
    return C.UI_SetItemWidth(value)
end

function SetScrollSpeed(value)
    return C.UI_SetScrollSpeed(value)
end

function SetWindowColor(r, g, b, a)
    return swapVector4(C.UI_SetWindowColor, r, g, b, a)
end

function SetTitleColor(r, g, b, a)
    return swapVector4(C.UI_SetTitleColor, r, g, b, a)
end

function SetBorderColor(r, g, b, a)
    return swapVector4(C.UI_SetBorderColor, r, g, b, a)
end

function SetFrameColor(r, g, b, a)
    return swapVector4(C.UI_SetFrameColor, r, g, b, a)
end

function SetFrameHotColor(r, g, b, a)
    return swapVector4(C.UI_SetFrameHotColor, r, g, b, a)
end

function SetFrameActiveColor(r, g, b, a)
    return swapVector4(C.UI_SetFrameActiveColor, r, g, b, a)
end

function SetButtonColor(r, g, b, a)
    return swapVector4(C.UI_SetButtonColor, r, g, b, a)
end

function SetButtonHotColor(r, g, b, a)
    return swapVector4(C.UI_SetButtonHotColor, r, g, b, a)
end

function SetButtonActiveColor(r, g, b, a)
    return swapVector4(C.UI_SetButtonActiveColor, r, g, b, a)
end

function SetAccentColor(r, g, b, a)
    return swapVector4(C.UI_SetAccentColor, r, g, b, a)
end

function SetWindowPadding(left, top, right, bottom)
    return swapVector4(C.UI_SetWindowPadding, left, top, right, bottom)
end

function SetFramePadding(left, top, right, bottom)
    return swapVector4(C.UI_SetFramePadding, left, top, right, bottom)
end

function SetWindowPosition(x, y)
    color[0], color[1] = x, y
    C.UI_SetWindowPosition(color, previous)

    return previous[0], previous[1]
end

function Image(image, width, height)
    C.UI_Image(image, width, height)
end

-- The sprite of the name in the sheet of the ID FindAsset gives. A size left out or 0 keeps the
-- sprite's shape, and both its size in pixels. Returns false, and draws nothing, while the sheet
-- is not loaded or has no such sprite.
function Sprite(sheet, name, width, height)
    return C.UI_Sprite(sheet, name, width or 0, height or 0)
end

function ProgressBar(fraction, overlay)
    C.UI_ProgressBar(fraction, overlay)
end

-- Grown to the most spans a track has had, so a frame does not allocate.
local timelineCapacity = 0
local timelineSpans = nil

-- A track length long that marks when each span ran. The spans are a flat table of starts and
-- ends, { start0, end0, start1, end1, ... }, in the unit of length from the start of the track,
-- in the order they ran.
function Timeline(label, spans, length)
    local count = math.floor(#spans / 2)

    if count > timelineCapacity then
        timelineCapacity = count
        timelineSpans = ffi.new("float[?]", count * 2)
    end

    for index = 0, count * 2 - 1 do
        timelineSpans[index] = spans[index + 1]
    end

    C.UI_Timeline(label, timelineSpans, count, length)
end

-- The height of the viewport, in pixels.
function GetViewportWidth()
    return C.UI_GetViewportWidth()
end

function GetViewportHeight()
    return C.UI_GetViewportHeight()
end

-- The width of the text on one line, and the height of a line, in the font and size of the
-- theme. Both are 0 while the font is not loaded.
function MeasureText(text)
    return C.UI_MeasureText(text)
end

function GetTextHeight()
    return C.UI_GetTextHeight()
end

function PushID(id)
    if type(id) == "number" then
        C.UI_PushIDInt(id)
    else
        C.UI_PushID(id)
    end
end

function PopID()
    C.UI_PopID()
end

)lua";

// The searcher of require, in place of the ones that look for files: the module Game.a.b
// is the script asset Game/Scripts/a/b.script, as its first name is the mount the script
// was cooked from. Returns the chunk of the module, or the reason there is none, as a
// searcher does.
static int SearchScripts(lua_State* state)
{
    const char* name = lua_tostring(state, 1);

    std::string path = name;
    std::ranges::replace(path, '.', '/');

    if (const size_t mount_end = path.find('/'); mount_end != std::string::npos)
    {
        path.insert(mount_end, "/Scripts");
    }

    path += ".script";

    AssetManager& asset_manager = AssetManager::Get();
    const ScriptHandle handle = asset_manager.Find<Script>(path);

    if (!handle.IsValid())
    {
        lua_pushfstring(state, "\n\tno script asset '%s'", path.c_str());
        return 1;
    }

    AssetRef<Script> script = asset_manager.Get(asset_manager.Load<Script>(handle.id));

    if (!script.IsValid())
    {
        lua_pushfstring(state, "\n\tscript asset '%s' failed to load", path.c_str());
        return 1;
    }

    // A chunk that does not compile leaves its error where the chunk would be, which
    // require reports as the reason there is no module.
    LoadScript(state, *script);

    g_vm_context.scripts.insert_or_assign(handle.id, VMScript{ std::move(script), name });
    return 1;
}

static_assert(VMNoReference == LUA_NOREF);

// The globals of a script: a table of its own, which reads those of the VM where it has
// none. What the script defines goes into the table, so its Update is not that of another.
static int CreateEnvironment(lua_State* state)
{
    lua_newtable(state);

    lua_newtable(state);
    lua_pushvalue(state, LUA_GLOBALSINDEX);
    lua_setfield(state, -2, "__index");
    lua_setmetatable(state, -2);

    return luaL_ref(state, LUA_REGISTRYINDEX);
}

// Calls the function a script defined under a name, if it defined one. It is read from the
// table of the script when called, as the one the globals of the VM have is not the script's,
// and so a version of the script that was loaded again is the one that is called. Returns
// false when the function raised an error, which is logged. A script that defined none is fine.
static bool CallScriptFunction(lua_State* state, const VMScript& script, std::string_view name, std::span<const VMValue> arguments = {})
{
    // A raw get, as the environment falls back on the globals of the VM through its metatable.
    lua_rawgeti(state, LUA_REGISTRYINDEX, script.environment);
    lua_pushlstring(state, name.data(), name.size());
    lua_rawget(state, -2);
    lua_remove(state, -2);

    if (!lua_isfunction(state, -1))
    {
        lua_pop(state, 1);
        return true;
    }

    for (const VMValue& argument : arguments)
    {
        PushValue(state, argument);
    }

    return ProtectedCall(state, static_cast<int>(arguments.size()));
}

// Runs the script in its environment. The Update it defines is read when it is called, so
// this only lets it try again if it stopped.
static bool RunInEnvironment(lua_State* state, VMScript& script)
{
    const int status = LoadScript(state, *script.asset);

    if (status == 0)
    {
        lua_rawgeti(state, LUA_REGISTRYINDEX, script.environment);
        lua_setfenv(state, -2);
    }

    script.update_failed = false;
    script.pre_update_failed = false;

    return RunChunk(state, status);
}

// Makes a module of the VM's registry visible to require.
static void PreloadModule(std::string_view name, std::string_view source)
{
    lua_State* state = g_vm_context.state;

    // The chunk is named after the module, so its errors show where it is.
    const std::string module(name);
    const std::string chunk = "=" + module;

    lua_getglobal(state, "package");
    lua_getfield(state, -1, "preload");
    luaL_loadbuffer(state, source.data(), source.size(), chunk.c_str());
    lua_setfield(state, -2, module.c_str());

    lua_pop(state, 2);
}

namespace VM
{
    void Initialize()
    {
        VMContext& context = g_vm_context;

        AssetManager::Get().RegisterAsset<Script>();

        // luaL_newstate would give the state the allocator of LuaJIT, which the heap
        // replaces, and so the panic function it installs is installed here.
        context.state = lua_newstate(VMAllocate, &context.heap);
        lua_atpanic(context.state, Panic);

        luaL_openlibs(context.state);

        // Scripts are assets, so require has the searcher of the preloaded modules and
        // the one of the assets, and none that look for files or libraries.
        lua_getglobal(context.state, "package");
        lua_getfield(context.state, -1, "loaders");

        lua_pushcfunction(context.state, SearchScripts);
        lua_rawseti(context.state, -2, 2);

        for (int index = 3; index <= 4; ++index)
        {
            lua_pushnil(context.state);
            lua_rawseti(context.state, -2, index);
        }

        lua_pop(context.state, 2);

        for (const VMPreload& module : context.modules)
        {
            PreloadModule(module.name, module.source);
        }

        RunString(BridgeSource, "=VM");
        RunString(InputSource, "=input");
        RunString(ECSSource, "=ecs");
        RunString(UISource, "=ui");
        RunString(AssetSource, "=asset");
        RunString(AudioSource, "=audio");
        RunString(LogSource, "=log");
        RunString(StatsSource, "=stats");
    }

    void Shutdown()
    {
        // The scripts shut down in the reverse of the order they were run in, so a script
        // still has what the ones run before it hold. One that fails does not stop the others.
        for (const AssetId id : std::views::reverse(g_vm_context.run_order))
        {
            CallScriptFunction(g_vm_context.state, g_vm_context.scripts.at(id), "Shutdown");
        }

        // What the scripts still hold of the assets and the log goes before the asset manager does.
        ReleaseRetainedAssets();
        Log::SetConsoleQueue(false);

        lua_close(g_vm_context.state);

        // Closing the state frees all it allocated, so what is left is a block the
        // heap lost track of.
        ensure(g_vm_context.heap.used == 0, "The VM leaked %zu bytes", g_vm_context.heap.used);

        FreeHeap(g_vm_context.heap);

        // The scripts the VM kept loaded are released here, before the asset manager
        // shuts down.
        g_vm_context = VMContext();
    }

    bool RunScript(ScriptHandle script)
    {
        AssetManager& asset_manager = AssetManager::Get();
        AssetRef<Script> asset = asset_manager.Get(asset_manager.Load<Script>(script.id));

        // A load that failed has already said why.
        if (!asset.IsValid())
        {
            return false;
        }

        lua_State* state = g_vm_context.state;
        VMScript& entry = g_vm_context.scripts.try_emplace(script.id).first->second;

        // A script that runs again keeps its globals.
        const bool created = entry.environment == VMNoReference;

        if (created)
        {
            entry.environment = CreateEnvironment(state);
            g_vm_context.run_order.push_back(script.id);

#if STATS_ENABLED
            entry.update_stat_name = "Update: " + asset->name;
            entry.update_stat = std::make_unique<StatCycle>(entry.update_stat_name.c_str(), StatGroup_VM);
#endif
        }

        entry.asset = std::move(asset);
        entry.module.clear();

        const bool ran = RunInEnvironment(state, entry);

        // The script is initialized once, as it keeps its state when it runs again. An Init
        // that fails is logged, and the script is still the one the VM ran.
        if (ran && created)
        {
            CallScriptFunction(state, entry, "Init");
        }

        g_vm_context.update_failed = false;

        return ran;
    }

    bool RunString(std::string_view source, const char* chunk_name)
    {
        lua_State* state = g_vm_context.state;

        return RunChunk(state, luaL_loadbuffer(state, source.data(), source.size(), chunk_name));
    }

    bool Call(std::string_view function, std::span<const VMValue> arguments)
    {
        lua_State* state = g_vm_context.state;

        lua_pushlstring(state, function.data(), function.size());
        lua_gettable(state, LUA_GLOBALSINDEX);

        for (const VMValue& argument : arguments)
        {
            PushValue(state, argument);
        }

        return ProtectedCall(state, static_cast<int>(arguments.size()));
    }

    size_t GetMemoryUsed()
    {
        return g_vm_context.heap.used;
    }

    size_t GetMemoryPeak()
    {
        return g_vm_context.heap.peak;
    }

    void SetMemoryLimit(size_t bytes)
    {
        g_vm_context.heap.limit = bytes;
    }

    void RegisterModule(std::string_view name, std::string_view source)
    {
        g_vm_context.modules.push_back({ name, source });

        if (g_vm_context.state != nullptr)
        {
            PreloadModule(name, source);
        }
    }
}

Task<bool> Script::OnLoaded(AssetId id, const Script& script, const BulkReader& bulk)
{
    lua_State* state = g_vm_context.state;

    if (!CheckLoaded(state, LoadScript(state, script)))
    {
        co_return false;
    }

    // The script is not run here, in the middle of the reload that is putting its new
    // version in place.
    if (g_vm_context.scripts.contains(id))
    {
        g_vm_context.reloads.insert(id);
    }

    co_return true;
}

void VM_Log(const char* message)
{
    Log::Printf(Log::Sinks::Terminal | Log::Sinks::Console, "[VM] %s\n", message);
}

void VM_LogWarning(const char* message)
{
    Log::Warning("[VM] %s\n", message);
}

void VM_LogError(const char* message)
{
    Log::Error("[VM] %s\n", message);
}

bool VM_RunCommand(const char* line)
{
    return CExec::Run(line) || CVarBase::SetFromLine(line);
}

bool VM_SetVariable(const char* line)
{
    return CVarBase::SetFromLine(line);
}

void VM_LogTerminal(const char* message)
{
    Log::Printf("%s\n", message);
}

uint32_t VM_GetCommandCount()
{
    return static_cast<uint32_t>(CExec::GetAll().size());
}

const char* VM_GetCommandName(uint32_t index)
{
    return CExec::GetAll()[index]->GetName();
}

uint32_t VM_GetVariableCount()
{
    return static_cast<uint32_t>(CVarBase::GetAll().size());
}

const char* VM_GetVariableName(uint32_t index)
{
    return CVarBase::GetAll()[index]->GetName();
}

bool VM_GetVariableValue(const char* name, char* buffer, uint32_t capacity)
{
    const CVarBase* var = CVarBase::Find(name);

    if (var == nullptr || capacity == 0)
    {
        return false;
    }

    var->GetString(buffer, capacity);

    return true;
}

// Runs a script of the VM again with the version its asset has now. When the ECS holds a level,
// the script ends it and begins it again, as the script is new, and the others are not told.
static void ReloadScript(AssetId id)
{
    VMScript& script = g_vm_context.scripts.at(id);
    lua_State* state = g_vm_context.state;

    Log::Printf("[VM] Reloading %s\n", script.asset->name.c_str());

    if (script.module.empty())
    {
        RunInEnvironment(state, script);
    }
    else
    {
        // The chunk of the module is an argument of the function that keeps its table.
        luaL_loadbuffer(state, ReloadModuleSource.data(), ReloadModuleSource.size(), "=VM");
        lua_pushstring(state, script.module.c_str());
        LoadScript(state, *script.asset);
        ProtectedCall(state, 2);
    }

    if (!ECS::CurrentLevel.empty())
    {
        const VMValue arguments[] = { std::string_view(ECS::CurrentLevel) };

        CallScriptFunction(state, script, "EndLevel", arguments);
        CallScriptFunction(state, script, "BeginLevel", arguments);
    }
}

// Runs the scripts whose assets were loaded again. The asset manager reloads them before
// this, in the same frame. The modules run first, so a script that was cooked with them
// requires the new versions.
static void TickVMReload(float delta_time)
{
    // A script that runs can load another, which can be queued as this one is run.
    const std::unordered_set<AssetId> reloads = std::exchange(g_vm_context.reloads, {});

    // A script that was loaded again may have fixed the Update that stopped.
    if (!reloads.empty())
    {
        g_vm_context.update_failed = false;
    }

    for (const bool modules : { true, false })
    {
        for (const AssetId id : reloads)
        {
            if (g_vm_context.scripts.at(id).module.empty() != modules)
            {
                ReloadScript(id);
            }
        }
    }
}

// Calls the Update of the globals of the VM, which a chunk run by RunString defines.
static void CallGlobalUpdate(float delta_time)
{
    lua_State* state = g_vm_context.state;

    if (g_vm_context.update_failed)
    {
        return;
    }

    lua_getglobal(state, "Update");

    if (!lua_isfunction(state, -1))
    {
        lua_pop(state, 1);
        return;
    }

    lua_pushnumber(state, delta_time);

    if (!ProtectedCall(state, 1))
    {
        g_vm_context.update_failed = true;
        Log::Error("[VM] Update stopped, until a script is run or loaded again\n");
    }
}

// Calls the PreUpdate of each script in the order they were run in, with the time of the frame.
// It runs in the PreSimulation stage, after the new frame of the UI and before the world's systems,
// so a script can declare widgets and capture the input before the game reads it. One that
// fails stops until its script is run or loaded again, as an Update does.
static void TickVMPreUpdate(float delta_time)
{
    lua_State* state = g_vm_context.state;

    const VMValue arguments[] = { static_cast<double>(delta_time) };

    for (const AssetId id : g_vm_context.run_order)
    {
        VMScript& script = g_vm_context.scripts.at(id);

        if (script.pre_update_failed)
        {
            continue;
        }

        if (!CallScriptFunction(state, script, "PreUpdate", arguments))
        {
            script.pre_update_failed = true;
            Log::Error("[VM] The PreUpdate of %s stopped, until it is run or loaded again\n", script.asset->name.c_str());
        }
    }
}

// Calls the Update of a script, and times it in the stat of the script.
static bool CallScriptUpdate(lua_State* state, VMScript& script, std::span<const VMValue> arguments)
{
#if STATS_ENABLED
    StatCycleScope timing(*script.update_stat);
#endif

    return CallScriptFunction(state, script, "Update", arguments);
}

// Calls the Update of the globals, and then that of each script in the order they were run
// in, with the time of the frame. Scripts need not define one, so having none is not an
// error, and one that fails does not stop the others.
static void TickVMUpdate(float delta_time)
{
    lua_State* state = g_vm_context.state;

    CallGlobalUpdate(delta_time);

    const VMValue arguments[] = { static_cast<double>(delta_time) };

    for (const AssetId id : g_vm_context.run_order)
    {
        VMScript& script = g_vm_context.scripts.at(id);

        if (script.update_failed)
        {
            continue;
        }

        if (!CallScriptUpdate(state, script, arguments))
        {
            script.update_failed = true;
            Log::Error("[VM] The Update of %s stopped, until it is run or loaded again\n", script.asset->name.c_str());
        }
    }
}

static void TickVMStats(float delta_time)
{
    RecordHeapStats(g_vm_context.heap);
}

// The bindings of the VM to the level delegates of the ECS, which are taken away as it shuts down.
static DelegateHandle s_level_loaded_handle;
static DelegateHandle s_level_unloaded_handle;

bool VM::CallScripts(std::string_view name, std::span<const VMValue> arguments)
{
    lua_State* state = g_vm_context.state;
    bool succeeded = true;

    for (const AssetId id : g_vm_context.run_order)
    {
        succeeded &= CallScriptFunction(state, g_vm_context.scripts.at(id), name, arguments);
    }

    return succeeded;
}

static void CallLevelFunction(const char* name, std::string_view level)
{
    const VMValue arguments[] = { level };
    VM::CallScripts(name, arguments);
}

// Initializes the VM, and shuts it down.
class VMModule final : public IModule
{
public:
    using IModule::IModule;

    void Init() override
    {
        VM::Initialize();

        s_level_loaded_handle = ECS::OnLevelLoaded.Add([](std::string_view level) { CallLevelFunction("BeginLevel", level); });
        s_level_unloaded_handle = ECS::OnLevelUnloaded.Add([](std::string_view level) { CallLevelFunction("EndLevel", level); });

        TickScheduler::Register(TickScheduler::Stage::PreSimulation, 14, "VMReload", TickVMReload);

        // Behind the new frame of the UI at 15, which begins the frame the scripts declare into.
        TickScheduler::Register(TickScheduler::Stage::PreSimulation, 16, "VMPreUpdate", TickVMPreUpdate);

        // After the physics step and the world's systems, which run at 0, 5 and 10, so
        // the scripts see what they did, and before the overlay of the stats at 20.
        TickScheduler::Register(TickScheduler::Stage::Simulation, 15, "VMUpdate", TickVMUpdate);
        TickScheduler::Register(TickScheduler::Stage::PostSimulation, 0, "VMStats", TickVMStats);
    }

    void Shutdown() override
    {
        TickScheduler::Unregister("VMStats");
        TickScheduler::Unregister("VMUpdate");
        TickScheduler::Unregister("VMPreUpdate");
        TickScheduler::Unregister("VMReload");

        ECS::OnLevelUnloaded.Remove(s_level_unloaded_handle);
        ECS::OnLevelLoaded.Remove(s_level_loaded_handle);

        VM::Shutdown();
    }
};

DECLARE_MODULE(VMModule);
