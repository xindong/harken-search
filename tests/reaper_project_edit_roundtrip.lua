local api = reaper
local root = assert(os.getenv("HARKEN_REAPER_NATIVE_TEST")):gsub("\\", "/")
local mode = assert(os.getenv("HARKEN_REAPER_NATIVE_MODE"))
local action = assert(os.getenv("HARKEN_REAPER_EXPORT_ACTION"))
local log = assert(io.open(root .. "/" .. mode .. ".log", "wb"))

local function line(message)
    log:write(message .. "\n")
    log:flush()
end

local function read(path)
    local file = assert(io.open(path, "rb"))
    local content = assert(file:read("a"))
    file:close()
    return content
end

local function guid(item)
    local ok, id = api.GetSetMediaItemInfo_String(item, "GUID", "", false)
    assert(ok and id ~= "")
    return id
end

local function near(value, expected, field)
    assert(math.abs(value - expected) < 0.00001, field .. " expected " .. expected .. ", got " .. value)
end

local function export_edit(options)
    local env = setmetatable({reaper = setmetatable({
        GetExtState = function() error("edit job unexpectedly used the interactive action") end,
        GetUserInputs = function() error("edit job unexpectedly prompted for a folder") end,
        ShowMessageBox = function(message) error(message) end,
    }, {__index = api})}, {__index = _G})
    return assert(loadfile(action, "t", env))("edit", options)
end

local function run()
    assert(api.GetResourcePath():gsub("\\", "/"):lower() == (root .. "/portable"):lower())
    local fixture = root .. "/source/机械冲击.rpp"
    local library = root .. "/edits-" .. mode
    local before = read(fixture)
    api.Main_openProject("noprompt:" .. fixture)
    local source, filename = api.EnumProjects(-1, "")
    assert(filename:gsub("\\", "/"):lower() == fixture:lower())
    local item = assert(api.GetMediaItem(source, 0))
    local item_id = guid(item)
    local take = assert(api.GetActiveTake(item))
    local start = api.GetMediaItemInfo_Value(item, "D_POSITION")
    local length = api.GetMediaItemInfo_Value(item, "D_LENGTH")
    local offset = api.GetMediaItemTakeInfo_Value(take, "D_STARTOFFS")
    local rate = api.GetMediaItemTakeInfo_Value(take, "D_PLAYRATE")
    local volume = api.GetMediaItemInfo_Value(item, "D_VOL")
    local unchanged = assert(api.GetMediaItem(source, 1))
    local unchanged_id = guid(unchanged)
    local unchanged_position = api.GetMediaItemInfo_Value(unchanged, "D_POSITION")
    local planned = {id = item_id, start = start + 0.125, length = length - 0.25, gain = volume * 0.5}
    local edits = {planned, {id = "{FFFFFFFF-FFFF-FFFF-FFFF-FFFFFFFFFFFF}", gain = 0.9}}
    local failure = export_edit({source = fixture, root = library, edits = edits})
    assert(not failure)
    assert(read(fixture) == before, "rejected edit changed the original")
    local revised, error_message = export_edit({source = fixture, root = library, edits = {planned}})
    assert(revised, error_message or "native edit export didn't return a revised project")
    assert(revised ~= fixture and read(fixture) == before, "source changed on successful edit")
    assert(api.file_exists(revised:match("^(.*)/[^/]+$") .. "/.harken-reaper/mix.wav"), "missing rendered mix")
    api.Main_openProject("noprompt:" .. revised)
    local output = api.EnumProjects(-1, "")
    local target = assert(api.GetMediaItem(output, 0))
    local target_take = assert(api.GetActiveTake(target))
    assert(guid(target) == item_id and guid(api.GetMediaItem(output, 1)) == unchanged_id)
    near(api.GetMediaItemInfo_Value(target, "D_POSITION"), planned.start, "head trim")
    near(api.GetMediaItemInfo_Value(target, "D_LENGTH"), planned.length, "tail trim")
    near(api.GetMediaItemTakeInfo_Value(target_take, "D_STARTOFFS"), offset + 0.125 * rate, "source offset")
    near(api.GetMediaItemInfo_Value(target, "D_VOL"), planned.gain, "item gain")
    near(api.GetMediaItemInfo_Value(api.GetMediaItem(output, 1), "D_POSITION"), unchanged_position, "other item")
    line("native_file=" .. revised)
    line("result=pass")
end

local ok, reason = xpcall(run, debug.traceback)
if not ok then
    line("error=" .. tostring(reason))
end
log:close()
api.Main_OnCommand(40004, 0)
