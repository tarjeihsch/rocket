local ffi = require("ffi")

-- The console: a line typed into a box at the bottom left of the screen, and the history above
-- it. Enter opens the box, and Enter again runs the line. A line that starts with / is a command
-- or sets a variable, one that starts with : sets a variable, and any other is echoed. Escape
-- closes the box. Left and Right move the cursor along the line.
local FontPath = "Rocket/Fonts/DepartureMonoNerdFont-Regular.font"

-- The most lines the history keeps, and the most rows of them the box shows once wrapped.
local HistoryCapacity = 100
local VisibleLines = 20

-- The distance of the box from the bottom left corner of the screen, and its width.
local BoxMargin = 10
local BoxWidth = 800

-- The color of the text of the box, and of the lines that report an error.
local TextColor = { 1, 1, 1, 1 }
local ErrorColor = { 1, 0.1, 0.1, 1 }

-- The color of the suggestion that follows the line, which is weaker than the text.
local GhostColor = { 1, 1, 1, 0.35 }

-- The names the suggestions are taken from, which Init reads from the engine.
local CommandNames = {}
local VariableNames = {}

-- The widths the history and the line wrap at, which the box measures as it is drawn. The line's
-- leaves out the gap between the text and the suggestion. Both are 0 until the font loads.
local TextWidth = 0
local LineWidth = 0

local RepeatDelay = 0.4
local RepeatInterval = 0.03

local WheelRows = 3

-- What the console holds. A global, so that reloading the script keeps the history. Each line of
-- the history is a text and the color it is shown in. Commands are the lines run before, and the
-- index of the one shown is one past the last when the line is the one being typed, which the
-- draft keeps while an older one is shown. The cursor is the number of characters before it. The
-- scroll is the number of rows the history is shown above its newest, and unseen the number of lines
-- added since it was last drawn, whose rows the scroll grows by so the rows shown stay put.
State = State or {
	open = false,
	line = "",
	cursor = 0,
	suggestions = {},
	suggestionIndex = 0,
	suggestionsFor = nil,
	draft = "",
	commands = {},
	commandIndex = 1,
	history = {},
	repeatTime = 0,
	olderRepeatTime = 0,
	newerRepeatTime = 0,
	leftRepeatTime = 0,
	rightRepeatTime = 0,
	pageUpRepeatTime = 0,
	pageDownRepeatTime = 0,
	scroll = 0,
	unseen = 0,
	font = nil,
}

-- The fields a reload of the script adds to a State that the game already holds.
State.cursor = State.cursor or 0
State.leftRepeatTime = State.leftRepeatTime or 0
State.rightRepeatTime = State.rightRepeatTime or 0
State.suggestions = State.suggestions or {}
State.suggestionIndex = State.suggestionIndex or 0
State.pageUpRepeatTime = State.pageUpRepeatTime or 0
State.pageDownRepeatTime = State.pageDownRepeatTime or 0
State.scroll = State.scroll or 0
State.unseen = State.unseen or 0

local function AddLine(color, text)
	local history = State.history

	history[#history + 1] = { text = text, color = color }
	State.unseen = State.unseen + 1

	if #history > HistoryCapacity then
		table.remove(history, 1)
	end
end

-- Writes a line to the terminal and to the history.
local function Print(color, format, ...)
	local text = string.format(format, ...)

	ffi.C.VM_LogTerminal(text)
	AddLine(color, text)
end

-- Adds the messages sent to the console by the engine, each line of a message on its own. The
-- terminal has them already.
local function DrainLog()
	while true do
		local message = PopConsoleMessage()

		if message == nil then
			return
		end

		local first = 1

		while first <= #message do
			local newline = message:find("\n", first, true)

			AddLine(TextColor, message:sub(first, (newline or #message + 1) - 1))
			first = (newline or #message) + 1
		end
	end
end

-- Shows the text as the line, with the cursor at its end.
local function SetLine(text)
	State.line = text
	State.cursor = #text
end

-- Puts the text in the line at the cursor, and moves the cursor past it.
local function InsertText(text)
	local line = State.line
	local cursor = State.cursor

	State.line = line:sub(1, cursor) .. text .. line:sub(cursor + 1)
	State.cursor = cursor + #text
end

-- Whether the line fits on one row of the box with the prompt before it and the cursor, so the
-- line takes the width less one character.
local function LineFits(line)
	local font = SetFont(State.font or 0)
	local width = ffi.C.UI_MeasureText("> " .. line .. "_")
	SetFont(font)

	return width <= LineWidth or LineWidth == 0
end

-- Echoes the line, then runs it as a command or sets the variable it names.
local function Submit()
	local line = State.line

	if line == "" then
		State.open = false
		return
	end

	local commands = State.commands
	commands[#commands + 1] = line

	if #commands > HistoryCapacity then
		table.remove(commands, 1)
	end

	State.commandIndex = #commands + 1
	State.scroll = 0

	local first = line:sub(1, 1)

	if first == "/" then
		local command = line:sub(2)

		if command:match("^clear%s*$") then
			State.history = {}
		elseif not ffi.C.VM_RunCommand(command) then
			Print(ErrorColor, "Not a command: %s", command)
		end
	elseif first == ":" then
		local variable = line:sub(2)

		if not ffi.C.VM_SetVariable(variable) then
			Print(ErrorColor, "Not a variable: %s", variable)
		end
	else
		Print(TextColor, "> %s", line)
	end

	SetLine("")
end

-- Shows the line submitted before the one shown, keeping the draft when leaving it.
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

-- Shows the line submitted after the one shown, or the draft after the newest.
local function RecallNewer()
	local commands = State.commands

	if State.commandIndex == #commands + 1 then
		return
	end

	State.commandIndex = State.commandIndex + 1
	SetLine(State.commandIndex == #commands + 1 and State.draft or commands[State.commandIndex])
end

-- Removes the character before the cursor.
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

-- Deletes a word with Ctrl held, and a character without.
local function DeleteBackward()
	if IsModifierDown(Modifier.Ctrl, Context.UI) then
		DeleteWord()
	else
		DeleteCharacter()
	end
end

local function MoveLeft()
	State.cursor = math.max(0, State.cursor - 1)
end

local function MoveRight()
	State.cursor = math.min(#State.line, State.cursor + 1)
end

-- Moves the cursor to the start of the line with Ctrl held, and one character left without.
local function MoveLeftOrStart()
	if IsModifierDown(Modifier.Ctrl, Context.UI) then
		State.cursor = 0
	else
		MoveLeft()
	end
end

-- Moves the cursor to the end of the line with Ctrl held, and one character right without.
local function MoveRightOrEnd()
	if IsModifierDown(Modifier.Ctrl, Context.UI) then
		State.cursor = #State.line
	else
		MoveRight()
	end
end

-- The rest of every command after a /, or of every variable after a :, that starts with the text typed
-- after it, in the order they were registered. It is empty when the line starts with neither, or has a
-- space in the text.
local function BuildSuggestions(line)
	local prefix = line:sub(1, 1)
	local names = prefix == "/" and CommandNames or prefix == ":" and VariableNames or nil
	local typed = line:sub(2):lower()
	local suggestions = {}

	if names == nil or typed:find(" ", 1, true) then
		return suggestions
	end

	for _, name in ipairs(names) do
		local lowered = name:lower()

		if #lowered > #typed and lowered:sub(1, #typed) == typed then
			suggestions[#suggestions + 1] = lowered:sub(#typed + 1)
		end
	end

	return suggestions
end

-- The value of the variable the line names, as text, when the line is a : and the whole name of a
-- variable, and nil otherwise.
local function BuildValue(line)
	if GetVariableValue == nil or line:sub(1, 1) ~= ":" then
		return nil
	end

	return GetVariableValue(line:sub(2))
end

-- Rebuilds the suggestions when the text of the line has changed, and puts the index back to the first.
local function RefreshSuggestions()
	if State.line == State.suggestionsFor then
		return
	end

	State.suggestionsFor = State.line
	State.suggestions = BuildSuggestions(State.line)
	State.suggestionIndex = 0
end

-- The suggestion at the index, or empty when there is none.
local function CurrentSuggestion()
	RefreshSuggestions()

	return State.suggestions[State.suggestionIndex + 1] or ""
end

-- The text that follows the line in the weaker color: the current value of the variable the line
-- names, once the name is complete and no longer name starts with it, and the suggestion otherwise.
-- The value is read every frame, so it follows the variable. Tab takes the suggestion, never the value.
local function CurrentGhost()
	RefreshSuggestions()

	if #State.suggestions == 0 then
		local value = BuildValue(State.line)

		if value ~= nil then
			return " = " .. value
		end
	end

	return CurrentSuggestion()
end

-- Moves the index to the suggestion before or after it, wrapping around the list.
local function StepSuggestion(step)
	RefreshSuggestions()

	local count = #State.suggestions

	if count > 0 then
		State.suggestionIndex = (State.suggestionIndex + step) % count
	end
end

-- Up and Down scroll the suggestions while there are some, and recall the history otherwise.
local function SelectOlder()
	RefreshSuggestions()

	if #State.suggestions > 0 then
		StepSuggestion(-1)
	else
		RecallOlder()
	end
end

local function SelectNewer()
	RefreshSuggestions()

	if #State.suggestions > 0 then
		StepSuggestion(1)
	else
		RecallNewer()
	end
end

-- Completes the line with the suggestion on display, and puts the cursor at its end.
local function AcceptSuggestion()
	SetLine(State.line .. CurrentSuggestion())
end

-- Scrolls the history by the rows, older when positive. The rows shown clamp it as they are drawn.
local function Scroll(rows)
	State.scroll = math.max(0, State.scroll + rows)
end

local function PageOlder()
	Scroll(VisibleLines - 1)
end

local function PageNewer()
	Scroll(1 - VisibleLines)
end

-- Scrolls with the wheel, and keeps the wheel from the game on the frames it turns, so the camera
-- does not zoom with it.
local function ScrollWheel()
	if GetMouseWheelDelta == nil then
		return
	end

	local rows = GetMouseWheelDelta(Context.UI) * WheelRows

	if rows ~= 0 then
		Scroll(rows > 0 and math.ceil(rows) or math.floor(rows))
		Capture(Context.UI, Device.Mouse)
	end
end

-- Calls the action on the press of the key and again at an interval for as long as it is held,
-- after a delay. The time is the one of the key in State.
local function Repeat(key, field, delta, action)
	if IsKeyPressed(key, nil, Context.UI) then
		action()

		State[field] = 0
	end

	if GetKeyHoldTime(key, Context.UI) > RepeatDelay then
		State[field] = State[field] + delta

		while State[field] >= RepeatInterval do
			action()

			State[field] = State[field] - RepeatInterval
		end
	end
end

local function HandleInput(delta)
	-- The text is read before Enter opens the box, so the keys of the frame that opens it are
	-- not typed into it.
	if State.open then
		for character in GetTextInput(Context.UI):gmatch("[ -~]") do
			if LineFits(State.line .. character) then
				InsertText(character)
			end
		end

		Repeat(Key.Backspace, "repeatTime", delta, DeleteBackward)
		Repeat(Key.Left, "leftRepeatTime", delta, MoveLeftOrStart)
		Repeat(Key.Right, "rightRepeatTime", delta, MoveRightOrEnd)
		Repeat(Key.Up, "olderRepeatTime", delta, SelectOlder)
		Repeat(Key.Down, "newerRepeatTime", delta, SelectNewer)
		Repeat(Key.PageUp, "pageUpRepeatTime", delta, PageOlder)
		Repeat(Key.PageDown, "pageDownRepeatTime", delta, PageNewer)
		ScrollWheel()

		if IsKeyPressed(Key.Tab, nil, Context.UI) then
			AcceptSuggestion()
		end

		if IsKeyPressed(Key.Enter, nil, Context.UI) then
			Submit()
		end

		if IsKeyPressed(Key.Escape, nil, Context.UI) then
			State.open = false

			-- The game does not read the keyboard this frame, so the Escape that closes the box does
			-- not quit it.
			Capture(Context.UI, Device.Keyboard)
		end
	elseif IsKeyPressed(Key.Enter, nil, Context.UI) then
		State.open = true
		State.scroll = 0
	end
end

-- The text cut into rows no wider than the width, each as long as fits. A width of 0, which the box
-- has while its font loads, keeps the text whole.
local function WrapRows(text, width)
	local rows = {}
	local rest = text

	while width > 0 and ffi.C.UI_MeasureText(rest) > width do
		local low, high = 1, #rest

		while low < high do
			local middle = math.floor((low + high + 1) / 2)

			if ffi.C.UI_MeasureText(rest:sub(1, middle)) <= width then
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

local function EntryRows(entry, width)
	if entry.width ~= width then
		entry.rows = WrapRows(entry.text, width)
		entry.width = width
	end

	return entry.rows
end

-- The rows of the history the box shows, as many as fit and the scroll above the newest, so the
-- oldest and newest lines shown may show only some of their rows. The scroll grows by the rows of the
-- lines added since the last draw, and is clamped to the rows there are.
local function DrawHistory(width)
	local history = State.history

	if State.scroll > 0 then
		for index = math.max(1, #history - State.unseen + 1), #history do
			State.scroll = State.scroll + #EntryRows(history[index], width)
		end
	end

	State.unseen = 0

	local first = #history + 1
	local count = 0

	while first > 1 and count < VisibleLines + State.scroll do
		first = first - 1
		count = count + #EntryRows(history[first], width)
	end

	State.scroll = math.max(0, math.min(State.scroll, count - VisibleLines))

	local skip = math.max(0, count - VisibleLines - State.scroll)
	local shown = 0

	for index = first, #history do
		local entry = history[index]

		SetTextColor(unpack(entry.color))

		for row = (index == first and skip or 0) + 1, #entry.rows do
			if shown == VisibleLines then
				return
			end

			Text("%s", entry.rows[row])
			shown = shown + 1
		end
	end
end

-- The cursor is drawn as an underscore between the characters before it and after it. The
-- suggestion, or the value of a variable that is typed out, follows the end of the line in the
-- weaker color, and the rows wrap across both. The gap between the two texts of a row is kept
-- out of the width.
local function DrawLine()
	local typed = "> " .. State.line:sub(1, State.cursor) .. "_" .. State.line:sub(State.cursor + 1)
	local start = 0

	for _, row in ipairs(WrapRows(typed .. CurrentGhost(), LineWidth)) do
		local cut = math.max(0, math.min(#row, #typed - start))

		BeginRow()

		if cut > 0 then
			SetTextColor(unpack(TextColor))
			Text("%s", row:sub(1, cut))
		end

		if cut < #row then
			SetTextColor(unpack(GhostColor))
			Text("%s", row:sub(cut + 1))
		end

		EndRow()

		start = start + #row
	end
end

local layout = {
	position = Position.Absolute,
	anchor = { x = 0, y = 1 },
	pivot = { x = 0, y = 1 },
	offset = { x = BoxMargin, y = -BoxMargin },
	width = { sizing = Sizing.Fixed, value = BoxWidth },
	overflow = Overflow.Clip,
}

local function DrawBox()
	-- The padding and the gap of the box are those of the theme, which only a setter gives.
	local left, top, right, bottom = SetWindowPadding(0, 0, 0, 0)
	SetWindowPadding(left, top, right, bottom)

	local gap = SetSpacing(0)
	SetSpacing(gap)

	layout.padding = { x = left, y = top, z = right, w = bottom }
	layout.gap = gap

	-- The widgets take their font and colors from the theme as they are declared, so the box gets
	-- its own for its declaration, and the theme gets the others back.
	local font = SetFont(State.font or 0)
	local windowR, windowG, windowB, windowA = SetWindowColor(0.02, 0.02, 0.02, 0.8)
	local textR, textG, textB, textA = SetTextColor(unpack(TextColor))

	-- The text is measured in the font of the box, which is the theme's from here. Its width is 0
	-- until the font loads, so the rows are wrapped again once it has.
	TextWidth = ffi.C.UI_MeasureText("_") > 0 and BoxWidth - left - right or 0
	LineWidth = TextWidth > 0 and TextWidth - gap or 0

	BeginPanel("Console", layout)

	DrawHistory(TextWidth)
	DrawLine()

	EndPanel()

	SetFont(font)
	SetWindowColor(windowR, windowG, windowB, windowA)
	SetTextColor(textR, textG, textB, textA)
end

-- Starts loading the font of the box and keeps it loaded, and takes the messages sent to the
-- console by the engine.
function Init()
	State.font = FindAsset(FontPath)

	if State.font ~= nil then
		LoadAssetAsync(State.font)
		RetainAsset(State.font)
	end

	SetConsoleQueue(true)

	-- The engine registers its commands and variables before the scripts run, so their names are
	-- read once here.
	CommandNames = GetCommandNames()
	VariableNames = GetVariableNames()
end

function Shutdown()
	SetConsoleQueue(false)

	if State.font ~= nil then
		ReleaseAsset(State.font)
	end
end

-- Runs before the systems of the game, which is where the box captures the keys, so the game
-- does not walk while it is typed into.
function PreUpdate(delta)
	DrainLog()

	HandleInput(delta)

	if not State.open then
		return
	end

	Capture(Context.UI, Device.Keyboard)

	DrawBox()
end
