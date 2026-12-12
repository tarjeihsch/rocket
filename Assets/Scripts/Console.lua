local ffi = require("ffi")

-- The console: a panel that drops down from the top of the screen over the whole width, with the
-- history above the line typed into. The key under Escape opens and closes it, and Escape closes
-- it too. A line that starts with / is a command or sets a variable, one that starts with : sets a
-- variable, and any other is echoed. The names that match a / or : line are listed under it.
local FontPath = "Rocket/Fonts/DepartureMonoNerdFont-Regular.font"

local Version = 2

local HistoryCapacity = 500
local SuggestionRows = 12

local Padding = { x = 10, y = 6 }
local RowGap = 2
local SlideTime = 0.12
local PopupWidth = 0.5

local Background = { 0.02, 0.02, 0.02, 0.88 }
local InputBackground = { 0, 0, 0, 0.5 }
local SeparatorColor = { 1, 1, 1, 0.18 }
local PopupBackground = { 0.05, 0.05, 0.05, 0.94 }
local SelectedBackground = { 0.18, 0.29, 0.11, 1 }
local ErrorBackground = { 0.89, 0.29, 0.29, 0.14 }
local Transparent = { 0, 0, 0, 0 }

local TextColor = { 0.87, 0.87, 0.87, 1 }
local TimeColor = { 0.44, 0.44, 0.44, 1 }
local WarningColor = { 0.94, 0.75, 0.25, 1 }
local ErrorColor = { 1, 0.35, 0.35, 1 }
local PromptColor = { 0.5, 0.83, 0.35, 1 }
local CommandColor = { 0.37, 0.78, 0.94, 1 }
local ValueColor = { 0.96, 0.75, 0.82, 1 }
local GhostColor = { 1, 1, 1, 0.35 }
local MatchColor = { 0.55, 0.76, 0.29, 1 }
local MoreColor = { 0.55, 0.55, 0.55, 1 }

-- The colors of the [Name] that starts a message, picked by the name.
local TagColors = {
	{ 0.36, 0.79, 0.65, 1 },
	{ 0.69, 0.66, 0.93, 1 },
	{ 0.94, 0.60, 0.48, 1 },
	{ 0.52, 0.72, 0.92, 1 },
	{ 0.93, 0.58, 0.69, 1 },
	{ 0.85, 0.78, 0.60, 1 },
	{ 0.60, 0.88, 0.80, 1 },
	{ 0.65, 0.65, 1.00, 1 },
}

local LevelColors = {
	[LogLevel.Info] = TextColor,
	[LogLevel.Warning] = WarningColor,
	[LogLevel.Error] = ErrorColor,
}

local RepeatDelay = 0.4
local RepeatInterval = 0.03
local WheelRows = 3

local CommandNames = {}
local VariableNames = {}

-- The widths the history and the line wrap at, and the rows of history that fit, which the box
-- measures as it is drawn. The widths are 0 until the font loads.
local TextWidth = 0
local LineWidth = 0
local VisibleLines = 20

-- A global, so that reloading the script keeps the history.
if State == nil or State.version ~= Version then
	State = {
		version = Version,
		open = false,
		slide = 0,
		line = "",
		cursor = 0,
		draft = "",
		commands = {},
		commandIndex = 1,
		history = {},
		repeats = {},
		scroll = 0,
		unseen = 0,
		suggestions = {},
		suggestionsFor = nil,
		selected = 0,
		popupFirst = 1,
		dismissed = false,
		font = State and State.font or nil,
	}
end

local function TagColor(name)
	local hash = 5381

	for index = 1, #name do
		hash = (hash * 33 + name:byte(index)) % 4294967296
	end

	return TagColors[hash % #TagColors + 1]
end

local function AddEntry(time, spans, background)
	local history = State.history

	history[#history + 1] = { time = time, spans = spans, background = background }
	State.unseen = State.unseen + 1

	if #history > HistoryCapacity then
		table.remove(history, 1)
	end
end

local function PrintError(format, ...)
	local text = string.format(format, ...)

	ffi.C.VM_LogTerminal(text)
	AddEntry(GetLogTime(), { { text = text, color = ErrorColor } }, ErrorBackground)
end

-- The spans of a line of the log: its [Name] in the color of the name, and the rest in the color
-- of its level.
local function MessageSpans(text, level)
	local color = LevelColors[level] or TextColor
	local tag = text:match("^%[[^%]]+%]")

	if tag == nil then
		return { { text = text, color = color } }
	end

	return {
		{ text = tag, color = TagColor(tag:sub(2, -2)) },
		{ text = text:sub(#tag + 1), color = color },
	}
end

-- The spans of a line as it was submitted: the prompt, the name of the command or variable, and
-- what follows it.
local function EchoSpans(line)
	local spans = { { text = "> ", color = PromptColor } }
	local first = line:sub(1, 1)

	if first ~= "/" and first ~= ":" then
		spans[2] = { text = line, color = TextColor }
		return spans
	end

	local name, rest = line:match("^(%S+)(.*)$")

	spans[2] = { text = name, color = CommandColor }
	spans[3] = { text = rest, color = first == ":" and ValueColor or TextColor }

	return spans
end

local function DrainLog()
	while true do
		local message, level, time = PopConsoleMessage()

		if message == nil then
			return
		end

		local background = level == LogLevel.Error and ErrorBackground or nil
		local first = 1

		while first <= #message do
			local newline = message:find("\n", first, true)
			local text = message:sub(first, (newline or #message + 1) - 1)

			AddEntry(time, MessageSpans(text, level), background)
			first = (newline or #message) + 1
		end
	end
end

local function SetLine(text)
	State.line = text
	State.cursor = #text
end

local function InsertText(text)
	local line = State.line
	local cursor = State.cursor

	State.line = line:sub(1, cursor) .. text .. line:sub(cursor + 1)
	State.cursor = cursor + #text
end

-- Whether the line fits on one row with the prompt before it and the cursor.
local function LineFits(line)
	local font = SetFont(State.font or 0)
	local width = MeasureText("> " .. line .. "_")
	SetFont(font)

	return width <= LineWidth or LineWidth == 0
end

local function Submit()
	local line = State.line

	if line == "" then
		return
	end

	local commands = State.commands
	commands[#commands + 1] = line

	if #commands > HistoryCapacity then
		table.remove(commands, 1)
	end

	State.commandIndex = #commands + 1
	State.scroll = 0

	ffi.C.VM_LogTerminal("> " .. line)
	AddEntry(GetLogTime(), EchoSpans(line))

	local first = line:sub(1, 1)

	if first == "/" then
		local command = line:sub(2)

		if command:match("^clear%s*$") then
			State.history = {}
		elseif not ffi.C.VM_RunCommand(command) then
			PrintError("Not a command: %s", command)
		end
	elseif first == ":" then
		local variable = line:sub(2)

		if not ffi.C.VM_SetVariable(variable) then
			PrintError("Not a variable: %s", variable)
		end
	end

	SetLine("")
end

local function RecallOlder()
	local commands = State.commands

	if State.commandIndex == 1 then
		return
	end

	if State.commandIndex == #commands + 1 then
		State.draft = State.line
	end

	State.commandIndex = State.commandIndex - 1
	SetLine(commands[State.commandIndex])
end

local function RecallNewer()
	local commands = State.commands

	if State.commandIndex == #commands + 1 then
		return
	end

	State.commandIndex = State.commandIndex + 1
	SetLine(State.commandIndex == #commands + 1 and State.draft or commands[State.commandIndex])
end

local function DeleteCharacter()
	local line = State.line
	local cursor = State.cursor

	if cursor == 0 then
		return
	end

	State.line = line:sub(1, cursor - 1) .. line:sub(cursor + 1)
	State.cursor = cursor - 1
end

-- Removes the run of letters or of digits before the cursor, or the one character before it when
-- the character is neither.
local function DeleteWord()
	local before = State.line:sub(1, State.cursor)
	local run = before:match("[A-Za-z]+$") or before:match("[0-9]+$")

	if run == nil then
		DeleteCharacter()
	else
		State.line = before:sub(1, -#run - 1) .. State.line:sub(State.cursor + 1)
		State.cursor = State.cursor - #run
	end
end

local function DeleteBackward()
	if IsModifierDown(Modifier.Ctrl, Context.Console) then
		DeleteWord()
	else
		DeleteCharacter()
	end
end

local function MoveLeftOrStart()
	if IsModifierDown(Modifier.Ctrl, Context.Console) then
		State.cursor = 0
	else
		State.cursor = math.max(0, State.cursor - 1)
	end
end

-- The names of the commands after a /, or of the variables after a :, that hold the text typed
-- after it: those that start with it first, then those that hold it elsewhere, each in the order
-- they were registered. A name that is the whole text is left out. Each suggestion is a name and
-- where the text starts in it.
local function BuildSuggestions(line)
	local prefix = line:sub(1, 1)
	local names = prefix == "/" and CommandNames or prefix == ":" and VariableNames or nil
	local typed = line:sub(2):lower()
	local starts = {}
	local holds = {}

	if names == nil or typed:find(" ", 1, true) then
		return starts
	end

	for _, name in ipairs(names) do
		local lowered = name:lower()
		local start = lowered:find(typed, 1, true)

		if lowered ~= typed and start == 1 then
			starts[#starts + 1] = { name = name, start = 1 }
		elseif start ~= nil and start > 1 then
			holds[#holds + 1] = { name = name, start = start }
		end
	end

	for _, suggestion in ipairs(holds) do
		starts[#starts + 1] = suggestion
	end

	return starts
end

local function RefreshSuggestions()
	if State.line == State.suggestionsFor then
		return
	end

	State.suggestionsFor = State.line
	State.suggestions = BuildSuggestions(State.line)
	State.selected = 0
	State.popupFirst = 1
	State.dismissed = false
end

local function PopupShown()
	RefreshSuggestions()

	return #State.suggestions > 0 and not State.dismissed
end

-- The suggestion the ghost and Tab take: the selected one, or else the first.
local function CurrentSuggestion()
	if not PopupShown() then
		return nil
	end

	return State.suggestions[State.selected > 0 and State.selected or 1]
end

-- The rest of the suggestion when it starts with the text typed, or the value of the variable the
-- line names in full.
local function CurrentGhost()
	local suggestion = CurrentSuggestion()

	if suggestion ~= nil then
		return suggestion.start == 1 and suggestion.name:sub(#State.line) or ""
	end

	if #State.suggestions == 0 and State.line:sub(1, 1) == ":" then
		local value = GetVariableValue(State.line:sub(2))

		if value ~= nil then
			return " = " .. value
		end
	end

	return ""
end

local function AcceptSuggestion()
	local suggestion = CurrentSuggestion()

	if suggestion ~= nil then
		SetLine(State.line:sub(1, 1) .. suggestion.name)
	end
end

local function StepSuggestion(step)
	local count = #State.suggestions
	local selected = State.selected

	if selected == 0 then
		selected = step > 0 and 1 or count
	else
		selected = (selected - 1 + step) % count + 1
	end

	State.selected = selected

	if selected < State.popupFirst then
		State.popupFirst = selected
	elseif selected >= State.popupFirst + SuggestionRows then
		State.popupFirst = selected - SuggestionRows + 1
	end
end

local function SelectOlder()
	if PopupShown() then
		StepSuggestion(-1)
	else
		RecallOlder()
	end
end

local function SelectNewer()
	if PopupShown() then
		StepSuggestion(1)
	else
		RecallNewer()
	end
end

local function MoveRightOrEnd()
	if State.cursor == #State.line and PopupShown() then
		AcceptSuggestion()
	elseif IsModifierDown(Modifier.Ctrl, Context.Console) then
		State.cursor = #State.line
	else
		State.cursor = math.min(#State.line, State.cursor + 1)
	end
end

-- Enter takes a selected suggestion into the line, and runs the line otherwise.
local function Confirm()
	if PopupShown() and State.selected > 0 then
		AcceptSuggestion()
	else
		Submit()
	end
end

local function Scroll(rows)
	State.scroll = math.max(0, State.scroll + rows)
end

local function PageOlder()
	Scroll(VisibleLines - 1)
end

local function PageNewer()
	Scroll(1 - VisibleLines)
end

local function ConsoleHeight()
	return GetViewportHeight() * (tonumber(GetVariableValue("console_height")) or 0.4)
end

-- Scrolls with the wheel over the box, and keeps the wheel from the game while it does.
local function ScrollWheel()
	local _, y = GetAxis2D()

	if y >= ConsoleHeight() then
		return
	end

	local rows = GetMouseWheelDelta(Context.Console) * WheelRows

	if rows ~= 0 then
		Scroll(rows > 0 and math.ceil(rows) or math.floor(rows))
		Capture(Context.Console, Device.Mouse)
	end
end

-- Calls the action on the press of the key and again at an interval for as long as it is held,
-- after a delay.
local function Repeat(key, delta, action)
	local repeats = State.repeats

	if IsKeyPressed(key, nil, Context.Console) then
		action()

		repeats[key] = 0
	end

	if GetKeyHoldTime(key, Context.Console) > RepeatDelay then
		repeats[key] = (repeats[key] or 0) + delta

		while repeats[key] >= RepeatInterval do
			action()

			repeats[key] = repeats[key] - RepeatInterval
		end
	end
end

local function Open()
	State.open = true
	State.scroll = 0

	ClearActive()
end

local function HandleInput(delta)
	if IsKeyPressed(Key.Grave, nil, Context.Console) then
		if State.open then
			State.open = false
		else
			Open()
		end

		return
	end

	if not State.open then
		return
	end

	-- The key under Escape types a character too, which is not part of the line.
	if not IsKeyDown(Key.Grave, nil, Context.Console) then
		for character in GetTextInput(Context.Console):gmatch("[ -~]") do
			if LineFits(State.line .. character) then
				InsertText(character)
			end
		end
	end

	Repeat(Key.Backspace, delta, DeleteBackward)
	Repeat(Key.Left, delta, MoveLeftOrStart)
	Repeat(Key.Right, delta, MoveRightOrEnd)
	Repeat(Key.Up, delta, SelectOlder)
	Repeat(Key.Down, delta, SelectNewer)
	Repeat(Key.PageUp, delta, PageOlder)
	Repeat(Key.PageDown, delta, PageNewer)
	ScrollWheel()

	if IsKeyPressed(Key.Tab, nil, Context.Console) then
		AcceptSuggestion()
	end

	if IsKeyPressed(Key.Enter, nil, Context.Console) then
		Confirm()
	end

	if IsKeyPressed(Key.Escape, nil, Context.Console) then
		if PopupShown() then
			State.dismissed = true
		else
			State.open = false
		end
	end
end

-- The text cut into rows no wider than the width, each as long as fits. A width of 0, which the box
-- has while its font loads, keeps the text whole.
local function WrapRows(text, width)
	local rows = {}
	local rest = text

	while width > 0 and MeasureText(rest) > width do
		local low, high = 1, #rest

		while low < high do
			local middle = math.floor((low + high + 1) / 2)

			if MeasureText(rest:sub(1, middle)) <= width then
				low = middle
			else
				high = middle - 1
			end
		end

		rows[#rows + 1] = rest:sub(1, low)
		rest = rest:sub(low + 1)
	end

	rows[#rows + 1] = rest

	return rows
end

-- The spans wrapped into rows, each row the pieces of the spans it holds.
local function WrapSpans(spans, width)
	local texts = {}

	for index, span in ipairs(spans) do
		texts[index] = span.text
	end

	local result = {}
	local spanIndex = 1
	local offset = 0

	for _, row in ipairs(WrapRows(table.concat(texts), width)) do
		local pieces = {}
		local remaining = #row

		while remaining > 0 do
			local span = spans[spanIndex]
			local available = #span.text - offset

			if available == 0 then
				spanIndex = spanIndex + 1
				offset = 0
			else
				local take = math.min(available, remaining)

				pieces[#pieces + 1] = { text = span.text:sub(offset + 1, offset + take), color = span.color }
				offset = offset + take
				remaining = remaining - take
			end
		end

		result[#result + 1] = pieces
	end

	return result
end

local function FormatTime(seconds)
	local milliseconds = math.floor(seconds * 1000)
	local hours = math.floor(milliseconds / 3600000)
	local minutes = math.floor(milliseconds / 60000) % 60
	local rest = milliseconds % 60000

	if hours > 0 then
		return string.format("%d:%02d:%02d.%03d", hours, minutes, math.floor(rest / 1000), rest % 1000)
	end

	return string.format("%02d:%02d.%03d", minutes, math.floor(rest / 1000), rest % 1000)
end

-- The rows of an entry, with its time before the first and the rows after it lined up under the
-- text.
local function EntryRows(entry, width, stamped)
	if entry.width == width and entry.stamped == stamped then
		return entry.rows
	end

	local stamp = stamped and FormatTime(entry.time) .. "  " or ""
	local stampWidth = width > 0 and MeasureText(stamp) or 0
	local rows = WrapSpans(entry.spans, width > 0 and math.max(1, width - stampWidth) or 0)

	if stamped then
		for index, row in ipairs(rows) do
			local text = index == 1 and stamp or string.rep(" ", #stamp)

			table.insert(row, 1, { text = text, color = TimeColor })
		end
	end

	entry.rows = rows
	entry.width = width
	entry.stamped = stamped

	return rows
end

local function DrawPieces(pieces)
	for _, piece in ipairs(pieces) do
		if piece.text ~= "" then
			SetTextColor(unpack(piece.color))
			Text("%s", piece.text)
		end
	end
end

local rowLayout = {
	direction = Direction.Row,
	width = { sizing = Sizing.Grow, value = 1 },
}

-- A row of pieces, on a background of the color when there is one.
local function DrawRow(id, pieces, background)
	if background == nil then
		BeginRow()
		DrawPieces(pieces)
		EndRow()
		return
	end

	SetWindowColor(unpack(background))
	BeginPanel(id, rowLayout)
	DrawPieces(pieces)
	EndPanel()
end

-- The rows of the history that fit, and the scroll above the newest. The scroll grows by the rows
-- of the lines added since the last draw, so the rows shown stay put, and is clamped to the rows
-- there are.
local function DrawHistory(width)
	local history = State.history
	local stamped = GetVariableValue("console_timestamps") ~= "false"

	if State.scroll > 0 then
		for index = math.max(1, #history - State.unseen + 1), #history do
			State.scroll = State.scroll + #EntryRows(history[index], width, stamped)
		end
	end

	State.unseen = 0

	local first = #history + 1
	local count = 0

	while first > 1 and count < VisibleLines + State.scroll do
		first = first - 1
		count = count + #EntryRows(history[first], width, stamped)
	end

	State.scroll = math.max(0, math.min(State.scroll, count - VisibleLines))

	local skip = math.max(0, count - VisibleLines - State.scroll)
	local shown = 0

	for index = first, #history do
		local entry = history[index]
		local rows = EntryRows(entry, width, stamped)

		for row = (index == first and skip or 0) + 1, #rows do
			if shown == VisibleLines then
				return
			end

			shown = shown + 1
			DrawRow("Row" .. shown, rows[row], entry.background)
		end
	end
end

-- The spans of the line with the cursor in it: the / or : in the color of what it names, the rest
-- in the color of the text, and the ghost after it.
local function LineSpans()
	local line = State.line
	local cursor = State.cursor
	local first = line:sub(1, 1)
	local spans = { { text = "> ", color = PromptColor } }

	local function add(text, color)
		spans[#spans + 1] = { text = text, color = color }
	end

	local typed = line:sub(1, cursor) .. "_" .. line:sub(cursor + 1)
	local kind = first == "/" and CommandColor or first == ":" and ValueColor or nil

	if kind == nil then
		add(typed, TextColor)
	elseif cursor == 0 then
		add("_", TextColor)
		add(first, kind)
		add(line:sub(2), TextColor)
	else
		add(first, kind)
		add(typed:sub(2), TextColor)
	end

	add(CurrentGhost(), GhostColor)

	return spans
end

local function DrawLine()
	for _, pieces in ipairs(WrapSpans(LineSpans(), LineWidth)) do
		BeginRow()
		DrawPieces(pieces)
		EndRow()
	end
end

-- The name of a suggestion with the text typed in the color of a match.
local function SuggestionPieces(suggestion, length)
	local name = suggestion.name
	local start = suggestion.start

	return {
		{ text = name:sub(1, start - 1), color = TextColor },
		{ text = name:sub(start, start + length - 1), color = MatchColor },
		{ text = name:sub(start + length), color = TextColor },
	}
end

local function DrawSuggestions(top)
	local suggestions = State.suggestions
	local length = #State.line - 1
	local last = math.min(#suggestions, State.popupFirst + SuggestionRows - 1)

	SetWindowColor(unpack(PopupBackground))
	BeginOverlay("ConsoleSuggestions", {
		position = Position.Absolute,
		offset = { x = 0, y = top },
		width = { sizing = Sizing.Percent, value = PopupWidth },
		padding = { x = 0, y = Padding.y, z = 0, w = Padding.y },
		overflow = Overflow.Clip,
	})

	for index = State.popupFirst, last do
		local suggestion = suggestions[index]

		SetWindowColor(unpack(index == State.selected and SelectedBackground or Transparent))
		BeginPanel("Suggestion" .. index, {
			direction = Direction.Row,
			justify = Justify.SpaceBetween,
			width = { sizing = Sizing.Grow, value = 1 },
			padding = { x = Padding.x, y = 0, z = Padding.x, w = 0 },
		})

		BeginRow()
		DrawPieces(SuggestionPieces(suggestion, length))
		EndRow()

		local value = State.line:sub(1, 1) == ":" and GetVariableValue(suggestion.name) or nil

		if value ~= nil then
			SetTextColor(unpack(ValueColor))
			Text("%s", value)
		end

		EndPanel()
	end

	local hidden = #suggestions - last + State.popupFirst - 1

	if hidden > 0 then
		SetWindowColor(unpack(Transparent))
		BeginPanel("More", { padding = { x = Padding.x, y = 0, z = Padding.x, w = 0 } })
		SetTextColor(unpack(MoreColor))
		Text("%d more", hidden)
		EndPanel()
	end

	EndPanel()
end

local function Ease(t)
	return t * t * (3 - 2 * t)
end

local function DrawBox()
	local height = math.floor(ConsoleHeight())

	-- The widgets take their font, colors and spacing from the theme as they are declared, so the
	-- box sets its own and gives the theme back the others.
	local font = SetFont(State.font or 0)
	local spacing = SetSpacing(0)
	local windowR, windowG, windowB, windowA = SetWindowColor(unpack(Background))
	local textR, textG, textB, textA = SetTextColor(unpack(TextColor))

	local loaded = MeasureText("_") > 0
	local textHeight = GetTextHeight()

	TextWidth = loaded and GetViewportWidth() - 2 * Padding.x or 0
	LineWidth = TextWidth

	BeginOverlay("Console", {
		position = Position.Absolute,
		offset = { x = 0, y = -(1 - Ease(State.slide)) * height },
		width = { sizing = Sizing.Percent, value = 1 },
		height = { sizing = Sizing.Fixed, value = height },
		overflow = Overflow.Clip,
	})

	local lineRows = #WrapSpans(LineSpans(), LineWidth)
	local inputHeight = lineRows * textHeight + (lineRows - 1) * RowGap + 2 * Padding.y
	local historyHeight = height - inputHeight - 1 - 2 * Padding.y

	VisibleLines = textHeight > 0 and math.max(1, math.floor((historyHeight + RowGap) / (textHeight + RowGap))) or 20

	SetWindowColor(unpack(Transparent))
	BeginPanel("History", {
		width = { sizing = Sizing.Grow, value = 1 },
		height = { sizing = Sizing.Grow, value = 1 },
		justify = Justify.End,
		padding = { x = Padding.x, y = Padding.y, z = Padding.x, w = Padding.y },
		gap = RowGap,
		overflow = Overflow.Clip,
	})
	DrawHistory(TextWidth)
	EndPanel()

	SetWindowColor(unpack(SeparatorColor))
	BeginPanel("Separator", {
		width = { sizing = Sizing.Grow, value = 1 },
		height = { sizing = Sizing.Fixed, value = 1 },
	})
	EndPanel()

	SetWindowColor(unpack(InputBackground))
	BeginPanel("Input", {
		width = { sizing = Sizing.Grow, value = 1 },
		padding = { x = Padding.x, y = Padding.y, z = Padding.x, w = Padding.y },
		gap = RowGap,
	})
	DrawLine()
	EndPanel()

	EndPanel()

	if State.open and State.slide >= 1 and PopupShown() then
		DrawSuggestions(height)
	end

	SetFont(font)
	SetSpacing(spacing)
	SetWindowColor(windowR, windowG, windowB, windowA)
	SetTextColor(textR, textG, textB, textA)
end

local function Slide(delta)
	local step = SlideTime > 0 and delta / SlideTime or 1

	if State.open then
		State.slide = math.min(1, State.slide + step)
	else
		State.slide = math.max(0, State.slide - step)
	end
end

function Init()
	State.font = FindAsset(FontPath)

	if State.font ~= nil then
		LoadAssetAsync(State.font)
		RetainAsset(State.font)
	end

	SetConsoleQueue(true)

	-- The engine registers its commands and variables before the scripts run.
	CommandNames = GetCommandNames()
	VariableNames = GetVariableNames()
end

function Shutdown()
	SetConsoleQueue(false)

	if State.font ~= nil then
		ReleaseAsset(State.font)
	end
end

-- Runs before the systems of the game and the widgets of the UI, which is where the console takes
-- the keyboard from them while it is open.
function PreUpdate(delta)
	DrainLog()

	local wasOpen = State.open

	HandleInput(delta)

	if State.open or wasOpen then
		Capture(Context.Console, Device.Keyboard)
	end

	Slide(delta)

	if State.slide > 0 then
		DrawBox()
	end
end
