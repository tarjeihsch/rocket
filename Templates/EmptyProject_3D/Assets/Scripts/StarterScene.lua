local C = require("ffi").C

local Transform = Component("transform")
local MeshRenderer = Component("mesh_renderer")
local Light = Component("light")
local Camera = Component("camera")

local LightType = { Directional = 0, Point = 1, Spot = 2 }

local BoxModel = 0

local function BuildBox(name)
    local builder = C.Graphics_CreatePrimitiveBuilder()
    local model = C.Graphics_PrimitiveBuilderBuildBox(builder, name)
    C.Graphics_DestroyPrimitiveBuilder(builder)
    return model
end

-- Quaternion.FromEulerAngles(pitch, yaw, 0) of the engine: the yaw about Y after the pitch about X.
local function SetRotation(rotation, pitch, yaw)
    local cx, sx = math.cos(pitch * 0.5), math.sin(pitch * 0.5)
    local cy, sy = math.cos(yaw * 0.5), math.sin(yaw * 0.5)
    rotation.w, rotation.wi, rotation.wj, rotation.wk = cy * cx, cy * sx, sy * cx, -sx * sy
end

local function SetVector(vector, x, y, z)
    vector.x, vector.y, vector.z = x, y, z
end

local function AddTransform(actor, position, pitch, yaw, scale)
    local transform = AddComponent(actor, Transform)
    SetVector(transform.position, position[1], position[2], position[3])
    SetRotation(transform.rotation, pitch, yaw)

    if scale then
        SetVector(transform.scale, scale[1], scale[2], scale[3])
    end
end

local function SpawnBox(position, yaw, scale, material)
    local actor = AddActor()
    AddTransform(actor, position, 0, yaw, scale)

    local renderer = AddComponent(actor, MeshRenderer)
    renderer.model = BoxModel
    renderer.material = C.Asset_Find(material)
end

local function SpawnLight(position, pitch, yaw, type, color, intensity, range)
    local actor = AddActor()
    AddTransform(actor, position, pitch, yaw)

    local light = AddComponent(actor, Light)
    light.type = type
    SetVector(light.color, color[1], color[2], color[3])
    light.intensity = intensity

    if range then
        light.range = range
    end
end

local function SpawnCamera(position, pitch, yaw)
    local actor = AddActor()
    AddTransform(actor, position, pitch, yaw)
    AddComponent(actor, Camera)
end

-- A ground, a few boxes, the sun, a warm point light, and a camera.
function Init()
    BoxModel = BuildBox("Game/Box")

    SpawnBox({ 0, -0.1, 0 }, 0, { 40, 0.2, 40 }, "Game/Materials/Ground.material")
    SpawnBox({ 0, 0.5, 0 }, 0.3, { 1, 1, 1 }, "Game/Materials/Red.material")
    SpawnBox({ -2.5, 0.75, 1.5 }, -0.5, { 1.5, 1.5, 1.5 }, "Game/Materials/Teal.material")
    SpawnBox({ 2.5, 1, 2 }, 0.8, { 1, 2, 1 }, "Game/Materials/Gold.material")

    SpawnLight({ 0, 0, 0 }, 0.9, 0.6, LightType.Directional, { 1, 0.96, 0.9 }, 100000)
    SpawnLight({ 1, 1.5, -1.5 }, 0, 0, LightType.Point, { 1, 0.6, 0.3 }, 20000, 8)

    SpawnCamera({ 0, 3, -8 }, 0.3, 0)
end
