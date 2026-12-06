-- Flies every camera while the right mouse button is held: the mouse looks around, WASD moves,
-- Q and E go down and up, and Shift goes faster.
local Transform = Component("transform")
local Camera = Component("camera")

local Speed = 5
local FastMultiplier = 4
local Sensitivity = 0.003
local MaxPitch = 1.55

local function GetAxis(positive, negative)
    return (IsKeyDown(positive) and 1 or 0) - (IsKeyDown(negative) and 1 or 0)
end

-- The rotation is the yaw about Y after the pitch about X, as Quaternion.FromEulerAngles makes it.
local function GetAngles(rotation)
    local w, x, y, z = rotation.w, rotation.wi, rotation.wj, rotation.wk
    local forward_x = 2 * (x * z + w * y)
    local forward_y = 2 * (y * z - w * x)
    local forward_z = 1 - 2 * (x * x + y * y)
    return -math.asin(math.max(-1, math.min(1, forward_y))), math.atan2(forward_x, forward_z)
end

local function SetAngles(rotation, pitch, yaw)
    local cx, sx = math.cos(pitch * 0.5), math.sin(pitch * 0.5)
    local cy, sy = math.cos(yaw * 0.5), math.sin(yaw * 0.5)
    rotation.w, rotation.wi, rotation.wj, rotation.wk = cy * cx, cy * sx, sy * cx, -sx * sy
end

function Update(delta_time)
    if not IsButtonDown(Button.Right) then
        return
    end

    local look_x, look_y = GetAxis2DDelta()
    local step = Speed * (IsKeyDown(Key.LeftShift) and FastMultiplier or 1) * delta_time
    local forward = GetAxis(Key.W, Key.S) * step
    local right = GetAxis(Key.D, Key.A) * step
    local up = GetAxis(Key.E, Key.Q) * step

    for _, transform in Each(Transform, Camera) do
        local pitch, yaw = GetAngles(transform.rotation)
        pitch = math.max(-MaxPitch, math.min(MaxPitch, pitch + look_y * Sensitivity))
        yaw = yaw + look_x * Sensitivity
        SetAngles(transform.rotation, pitch, yaw)

        local cp, sp = math.cos(pitch), math.sin(pitch)
        local cy, sy = math.cos(yaw), math.sin(yaw)

        local position = transform.position
        position.x = position.x + forward * cp * sy + right * cy
        position.y = position.y - forward * sp + up
        position.z = position.z + forward * cp * cy - right * sy
    end
end
