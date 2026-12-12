local Transform = Component("transform")

-- One actor with a transform, for the game to build on.
function Init()
    local actor = AddActor()
    local transform = AddComponent(actor, Transform)
    transform.position.y = 1
end
