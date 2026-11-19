local ffi = require("ffi")
local C = ffi.C
local format = string.format
local FontPath = "Rocket/Fonts/Silkscreen-Regular.font"
local RowHeight = 17
local FitHeight = { sizing = Sizing.Fit, value = 0 }

local TextSize = ffi.new("UISize[2]")
TextSize[1].sizing = Sizing.Fixed
TextSize[1].value = RowHeight
local TextHeight = TextSize + 1
local Widths = {
    { sizing = Sizing.Fixed, value = 280 },
    { sizing = Sizing.Fixed, value = 80 },
    { sizing = Sizing.Fixed, value = 80 },
    { sizing = Sizing.Fixed, value = 80 },
    { sizing = Sizing.Fixed, value = 64 },
}
local PanelLayout = {
    position = Position.Absolute,
    anchor = { x = 0, y = 0 },
    pivot = { x = 0, y = 0 },
    offset = { x = 8, y = 8 },
    padding = { x = 4, y = 4, z = 4, w = 4 },
}
local PanelBottom = 0.75
-- The timelines have their own panel, in the room below the other stats.
local TimelinePanelLayout = {
    position = Position.Absolute,
    anchor = { x = 0, y = 1 },
    pivot = { x = 0, y = 1 },
    offset = { x = 8, y = -8 },
    padding = PanelLayout.padding,
}
local Label = { 0.8 ^ 2.2, 0.8 ^ 2.2, 0.8 ^ 2.2, 1 }
local Colors = {
    Label,
    { 0.1 ^ 2.2, 1, 0.2 ^ 2.2, 1 },
    { 0.1 ^ 2.2, 0.4 ^ 2.2, 1, 1 },
    { 1, 0, 1, 1 },
    Label,
}
local Units = { "B", "KiB", "MiB", "GiB", "TiB" }
local function FormatBytes(bytes)
    local unit = 1
    while math.abs(bytes) >= 1024 and unit < #Units do
        bytes = bytes / 1024
        unit = unit + 1
    end
    if unit == 1 then
        return format("%.0f B", bytes)
    end
    return format("%.2f %s", bytes, Units[unit])
end
local Formats = {
    [StatType.Cycle] = { "%.3f ms", "%.3f ms", "%.3f ms", hasCalls = true },
    [StatType.Float] = { "%.3f", "%.3f", "%.3f" },
    [StatType.Counter] = { "%d", "%.1f", "%d" },
    [StatType.Memory] = { FormatBytes, FormatBytes, FormatBytes },
}
local function FormatValue(formatter, value)
    if type(formatter) == "function" then
        return formatter(value)
    end
    return format(formatter, value)
end

local ColumnGap = 16
local SpacerSize = ffi.new("UISize[2]")
SpacerSize[0].sizing = Sizing.Fixed
SpacerSize[1].sizing = Sizing.Fixed
local SpacerHeight = SpacerSize + 1
local TableFormats = {
    [StatColumnType.Integer] = "%d",
    [StatColumnType.Bytes] = FormatBytes,
    [StatColumnType.Duration] = "%.2f ms",
}

-- The images of an image array, each under its name, flow to the right and wrap at the
-- viewport's edge.
local ImageGap = 8
local ImageLabelSize = ffi.new("UISize[2]")
ImageLabelSize[0].sizing = Sizing.Fixed
ImageLabelSize[1].sizing = Sizing.Fixed
ImageLabelSize[1].value = RowHeight
local ImageLabelHeight = ImageLabelSize + 1
local GapSize = ffi.new("UISize[2]")
GapSize[0].sizing = Sizing.Fixed
GapSize[0].value = ImageGap
GapSize[1].sizing = Sizing.Fixed
local GapHeight = GapSize + 1

-- The tracks of a timeline: the frame across the table, less room for its label.
local TrackSize = ffi.new("UISize[2]")
TrackSize[0].sizing = Sizing.Fixed
TrackSize[0].value = 500
TrackSize[1].sizing = Sizing.Fixed
TrackSize[1].value = RowHeight - 5
local TrackHeight = TrackSize + 1
local TrackFrame = { 0.08 ^ 2.2, 0.08 ^ 2.2, 0.08 ^ 2.2, 1 }
local TrackSpan = Colors[2]

-- As many spans as a track keeps, so one buffer holds any track and the spans go
-- to the UI without a Lua table.
local SpanCapacity = C.Stats_GetTimelineSpanCapacity()
local SpanBuffer = ffi.new("float[?]", SpanCapacity * 2)

State = State or {}

function Init()
    State.font = FindAsset(FontPath)
    if State.font ~= nil then
        LoadAssetAsync(State.font)
        RetainAsset(State.font)
    end
end

function Shutdown()
    if State.font ~= nil then
        ReleaseAsset(State.font)
        State.font = nil
    end
end

-- Metadata is immutable for a registered stat. Compare handles by registry index,
-- rather than using FFI pointer objects as Lua table keys. Replaced registrations
-- and removed entries are refreshed without retaining their old handles.
local Metadata = {}
local GroupMetadata = {}
local Rows = {}
local RowCount = 0
local Timelines = {}
local TimelineCount = 0
local Tables = {}
local TableCount = 0
local ImageArrays = {}
local ImageArrayCount = 0
local Headers = { "", "last", "avg", "peak", "calls" }

-- Track 0 is the thread that runs the Main lane, and track N + 1 is worker N.
local TrackLabels = {}

local function getTrackLabel(track)
    local label = TrackLabels[track]
    if label == nil then
        label = track == 0 and "Main" or format("Worker %d", track - 1)
        TrackLabels[track] = label
    end
    return label
end

local function buildTableColumns(stat)
    local columns = GetStatTableColumns(stat)
    for index, column in ipairs(columns) do
        column.index = index - 1
        column.formatter = TableFormats[column.type]
        column.size = ffi.new("UISize[2]")
        column.size[0].sizing = Sizing.Fixed
        column.size[1].sizing = Sizing.Fixed
        column.size[1].value = RowHeight
    end
    return columns
end

-- The indices of the groups that are on, in the order they were turned on. The overlay
-- shows the last, and the one before it when that is turned off.
local OnOrder = {}

local function getShownGroup(groups)
    for position = #OnOrder, 1, -1 do
        local index = OnOrder[position]
        if index > #groups or not IsStatGroupEnabled(groups[index]) then
            table.remove(OnOrder, position)
        end
    end
    for index, group in ipairs(groups) do
        if IsStatGroupEnabled(group) then
            local listed = false
            for _, on in ipairs(OnOrder) do
                if on == index then
                    listed = true
                    break
                end
            end
            if not listed then
                OnOrder[#OnOrder + 1] = index
            end
        end
    end
    return OnOrder[#OnOrder]
end

-- Gathers the stats of the shown group, by its index.
local function prepareRows(groups, stats, shown)
    for index, stat in ipairs(stats) do
        local entry = Metadata[index]
        if entry == nil or entry.stat ~= stat then
            local statType = GetStatType(stat)
            Metadata[index] = {
                stat = stat,
                name = GetStatName(stat),
                group = GetStatGroup(stat),
                isTimeline = statType == StatType.Timeline,
                isTable = statType == StatType.Table,
                isImageArray = statType == StatType.ImageArray,
                formats = Formats[statType],
            }
        end
    end
    for index = #Metadata, #stats + 1, -1 do
        Metadata[index] = nil
    end

    local count = 0
    local tables = 0
    local imageArrays = 0
    local timelines = 0
    for index, group in ipairs(groups) do
        local header = GroupMetadata[index]
        if header == nil or header.group ~= group then
            header = { group = group, name = GetStatGroupName(group) }
            GroupMetadata[index] = header
        end
        if index == shown then
            count = count + 1
            Rows[count] = header
            for _, entry in ipairs(Metadata) do
                if entry.group == group and entry.isTable then
                    tables = tables + 1
                    Tables[tables] = entry
                    if entry.columns == nil then
                        entry.columns = buildTableColumns(entry.stat)
                    end
                elseif entry.group == group and entry.isImageArray then
                    imageArrays = imageArrays + 1
                    ImageArrays[imageArrays] = entry
                    entry.images = entry.images or {}
                elseif entry.group == group and entry.isTimeline then
                    timelines = timelines + 1
                    Timelines[timelines] = entry
                elseif entry.group == group and entry.formats ~= nil then
                    count = count + 1
                    Rows[count] = entry
                end
            end
        end
    end
    for index = #GroupMetadata, #groups + 1, -1 do
        GroupMetadata[index] = nil
    end
    for index = RowCount, count + 1, -1 do
        Rows[index] = nil
    end
    RowCount = count
    for index = TableCount, tables + 1, -1 do
        Tables[index] = nil
    end
    TableCount = tables
    for index = ImageArrayCount, imageArrays + 1, -1 do
        ImageArrays[index] = nil
    end
    ImageArrayCount = imageArrays
    for index = TimelineCount, timelines + 1, -1 do
        Timelines[index] = nil
    end
    TimelineCount = timelines
end

local function drawColumn(column, first, last)
    SetNextSize(Widths[column], FitHeight)
    BeginColumn()
    SetTextColor(unpack(Colors[column]))
    for index = first, last do
        local entry = Rows[index]
        C.UI_SetNextSize(TextSize, TextHeight)
        if column == 1 then
            C.UI_Text(entry.name)
        elseif entry.stat == nil then
            C.UI_Text(Headers[column])
        elseif column == 2 then
            C.UI_Text(FormatValue(entry.formats[1], GetStatLast(entry.stat)))
        elseif column == 3 then
            C.UI_Text(FormatValue(entry.formats[2], GetStatAverage(entry.stat)))
        elseif column == 4 then
            C.UI_Text(FormatValue(entry.formats[3], GetStatPeak(entry.stat)))
        elseif entry.formats.hasCalls then
            C.UI_Text(format("%d", GetStatCalls(entry.stat)))
        else
            C.UI_Text("")
        end
    end
    EndColumn()
end

-- Scrolls past the room given. Returns the height it took.
local function drawGroups(room)
    local height = math.min(RowCount * RowHeight, math.max(0, room))
    BeginScrollView("Groups", height)
    BeginRow()
    for column = 1, #Widths do
        drawColumn(column, 1, RowCount)
    end
    EndRow()
    EndScrollView()
    return height
end

local function getCellText(stat, column, row)
    local formatter = column.formatter
    if formatter == nil then
        return GetStatTableText(stat, row, column.index)
    end
    return FormatValue(formatter, GetStatTableNumber(stat, row, column.index))
end

-- A text column measures every row, which makes no string. A number column keeps the
-- widest of the rows it has shown, as formatting every row would undo drawing only those.
local function measureTable(entry, rows)
    local stat = entry.stat
    for _, column in ipairs(entry.columns) do
        local width = C.UI_MeasureText(column.name)
        if column.formatter == nil then
            for row = 0, rows - 1 do
                width = math.max(width, C.UI_MeasureText(GetStatTableText(stat, row, column.index)))
            end
        else
            width = math.max(width, column.numberWidth or 0)
        end
        column.size[0].value = width + ColumnGap
    end
end

local function drawSpacer(height)
    if height > 0 then
        SpacerSize[0].value = 0
        SpacerSize[1].value = height
        C.UI_SetNextSize(SpacerSize, SpacerHeight)
        BeginColumn()
        EndColumn()
    end
end

local function drawTableRow(entry, row)
    local stat = entry.stat
    BeginRow()
    for _, column in ipairs(entry.columns) do
        local text = getCellText(stat, column, row)
        if column.formatter ~= nil then
            local width = C.UI_MeasureText(text)
            if width > (column.numberWidth or 0) then
                column.numberWidth = width
            end
        end
        C.UI_SetNextSize(column.size, column.size + 1)
        C.UI_Text(text)
    end
    EndRow()
end

-- Returns the height it took.
local function drawTable(entry, height)
    local columns = entry.columns
    local rows = GetStatTableRowCount(entry.stat)
    measureTable(entry, rows)

    C.UI_SetNextSize(TextSize, TextHeight)
    C.UI_Text("")
    C.UI_SetNextSize(TextSize, TextHeight)
    C.UI_Text(format("%s  %d", entry.name, rows))
    BeginRow()
    for _, column in ipairs(columns) do
        C.UI_SetNextSize(column.size, column.size + 1)
        C.UI_Text(column.name)
    end
    EndRow()

    local viewHeight = math.min(rows * RowHeight, height)
    local scroll = BeginScrollView(entry.name, viewHeight)
    local first = math.min(math.floor(scroll / RowHeight), rows)
    local last = math.min(first + math.ceil(viewHeight / RowHeight) + 1, rows)
    drawSpacer(first * RowHeight)
    for row = first, last - 1 do
        drawTableRow(entry, row)
    end
    drawSpacer((rows - last) * RowHeight)
    EndScrollView()
    return 3 * RowHeight + viewHeight
end

-- The tables share the room given. Returns the height they took.
local function drawTables(room)
    local height = math.max(RowHeight, math.floor((room - TableCount * 3 * RowHeight) / TableCount / RowHeight) * RowHeight)
    local used = 0
    for index = 1, TableCount do
        PushID(index)
        used = used + drawTable(Tables[index], height)
        PopID()
    end
    return used
end

-- The height the image arrays take at a scale, apart into their text rows and the rows of
-- their images at full size. A row ends where the next image would pass the width given,
-- and an image not drawn yet is left out.
local function measureImageArrays(scale, maxWidth)
    local labels = 0
    local images = 0
    for index = 1, ImageArrayCount do
        labels = labels + 2 * RowHeight

        local x = 0
        local rowHeight = 0
        for _, image in ipairs(ImageArrays[index].images) do
            if image.width > 0 then
                local width = image.width * scale
                if x > 0 and x + ImageGap + width > maxWidth then
                    labels = labels + RowHeight
                    images = images + rowHeight
                    x = 0
                    rowHeight = 0
                end
                x = x > 0 and x + ImageGap + width or width
                rowHeight = math.max(rowHeight, image.height)
            end
        end
        if x > 0 then
            labels = labels + RowHeight
            images = images + rowHeight
        end
    end
    return labels, images
end

local function drawImageArray(entry, scale, maxWidth)
    C.UI_SetNextSize(TextSize, TextHeight)
    C.UI_Text("")
    C.UI_SetNextSize(TextSize, TextHeight)
    C.UI_Text(entry.name)

    local x = 0
    for _, image in ipairs(entry.images) do
        if image.width > 0 then
            local width = math.max(1, math.floor(image.width * scale))
            local height = math.max(1, math.floor(image.height * scale))

            if x > 0 and x + ImageGap + width > maxWidth then
                EndRow()
                x = 0
            end
            if x == 0 then
                BeginRow()
            else
                C.UI_SetNextSize(GapSize, GapHeight)
                BeginColumn()
                EndColumn()
            end

            BeginColumn()
            ImageLabelSize[0].value = width
            C.UI_SetNextSize(ImageLabelSize, ImageLabelHeight)
            C.UI_Text(image.name)
            C.UI_Image(image.texture, width, height)
            EndColumn()

            x = x > 0 and x + ImageGap + width or width
        end
    end
    if x > 0 then
        EndRow()
    end
end

-- The images flow to the right across the viewport, at their own size, and all shrink
-- together when their rows do not fit in the room given.
local function drawImageArrays(room)
    local maxWidth = GetViewportWidth() - 2 * PanelLayout.offset.x - PanelLayout.padding.x - PanelLayout.padding.z
    for index = 1, ImageArrayCount do
        local entry = ImageArrays[index]
        GetStatImages(entry.stat, entry.images)
    end

    local labels, images = measureImageArrays(1, maxWidth)
    local scale = images > 0 and math.min(1, math.max(0, room - labels) / images) or 1

    for index = 1, ImageArrayCount do
        PushID(index)
        drawImageArray(ImageArrays[index], scale, maxWidth)
        PopID()
    end
end

-- A header per timeline with the length of its frame, then a track per thread
-- that recorded. The IDs are pushed per timeline, as every one names its tracks
-- the same.
local function drawTimelines()
    local frameR, frameG, frameB, frameA = SetFrameColor(unpack(TrackFrame))
    local accentR, accentG, accentB, accentA = SetAccentColor(unpack(TrackSpan))
    SetTextColor(unpack(Label))

    for index = 1, TimelineCount do
        local entry = Timelines[index]
        local stat = entry.stat
        local length = GetStatTimelineLength(stat)

        if index > 1 then
            C.UI_SetNextSize(TextSize, TextHeight)
            C.UI_Text("")
        end
        C.UI_SetNextSize(TextSize, TextHeight)
        C.UI_Text(format("%s  %.1f s", entry.name, length / 1000))

        PushID(index)
        local tracks = GetStatTimelineTrackCount(stat)
        for track = 0, tracks - 1 do
            local count = C.Stats_GetTimelineSpans(stat, track, SpanBuffer, SpanCapacity)
            C.UI_SetNextSize(TrackSize, TrackHeight)
            C.UI_Timeline(getTrackLabel(track), SpanBuffer, count, length)
        end
        PopID()
    end

    SetAccentColor(accentR, accentG, accentB, accentA)
    SetFrameColor(frameR, frameG, frameB, frameA)
end

function Update()
    local groups = GetStatGroups()
    local shown = getShownGroup(groups)
    if shown == nil then
        return
    end
    prepareRows(groups, GetStats(), shown)

    local font = SetFont(State.font or 0)
    local fontSize = SetFontSize(12)
    local radius = SetBorderRadius(0)
    local spacing = SetSpacing(0)
    local textR, textG, textB, textA = SetTextColor(unpack(Label))
    local windowR, windowG, windowB, windowA = SetWindowColor(0.035 ^ 2.2, 0.035 ^ 2.2, 0.035 ^ 2.2, 1)

    -- Each part takes from the room the ones before it left.
    local room = GetViewportHeight() * PanelBottom - PanelLayout.offset.y - PanelLayout.padding.y - PanelLayout.padding.w

    BeginPanel("StatsOverlay", PanelLayout)
    room = room - drawGroups(room)
    if TableCount > 0 then
        room = room - drawTables(room)
    end
    if ImageArrayCount > 0 then
        drawImageArrays(room)
    end
    EndPanel()

    if TimelineCount > 0 then
        BeginPanel("StatsTimelines", TimelinePanelLayout)
        drawTimelines()
        EndPanel()
    end

    SetWindowColor(windowR, windowG, windowB, windowA)
    SetTextColor(textR, textG, textB, textA)
    SetSpacing(spacing)
    SetBorderRadius(radius)
    SetFontSize(fontSize)
    SetFont(font)
end
