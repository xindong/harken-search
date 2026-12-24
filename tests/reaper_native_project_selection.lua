local api = reaper
local root = assert(os.getenv("HARKEN_REAPER_NATIVE_TEST")):gsub("\\", "/")
local mode = assert(os.getenv("HARKEN_REAPER_NATIVE_MODE"))
local action = assert(os.getenv("HARKEN_REAPER_EXPORT_ACTION"))
local log = assert(io.open(root .. "/" .. mode .. ".log", "wb"))

local function record(message)
    log:write(message .. "\n")
    log:flush()
end

local function read(path)
    local file = assert(io.open(path, "rb"))
    local bytes = assert(file:read("a"))
    file:close()
    return bytes
end

local function tab_count()
    local count = 0
    while api.EnumProjects(count, "") do count = count + 1 end
    return count
end

local function run()
    assert(api.GetResourcePath():gsub("\\", "/"):lower() == (root .. "/portable"):lower())
    local child = root .. "/source/机械冲击.rpp"
    local library = root .. "/selection-" .. mode
    local parent_path = library .. "/parent.rpp"
    api.RecursiveCreateDirectory(library, 0)
    local original_child = read(child)
    local parent = assert(api.EnumProjects(-1, ""))
    api.Main_SaveProjectEx(parent, parent_path, 8)
    api.Main_openProject("noprompt:" .. parent_path)
    parent = assert(api.EnumProjects(-1, ""))
    local _, opened_path = api.EnumProjects(-1, "")
    assert(opened_path:gsub("\\", "/"):lower() == parent_path:lower())
    local tabs_before = tab_count()
    api.InsertTrackAtIndex(0, true)
    local track = assert(api.GetTrack(parent, 0))
    api.SetOnlyTrackSelected(track)
    assert(api.InsertMedia(child, 0) ~= 0, "native subproject insertion failed")
    local item = assert(api.GetTrackMediaItem(track, 0))
    local take = assert(api.GetActiveTake(item))
    local source = assert(api.GetMediaItemTake_Source(take))
    assert(api.GetMediaSourceType(source, "") == "RPP_PROJECT")
    local reference = api.GetMediaSourceFileName(source, ""):gsub("\\", "/")
    assert(reference:lower():find(library:lower() .. "/", 1, true) == 1)
    local original_reference = read(reference)
    record("source_path=" .. reference)
    local base = assert(reference:match("([^/]+)%.rpp$"))
    local previous_audio_selection
    if mode:find("with-audio", 1, true) then
        api.InsertTrackAtIndex(1, true)
        local other_track = assert(api.GetTrack(parent, 1))
        api.SetOnlyTrackSelected(other_track)
        local media = root .. "/source/.harken-reaper/media/source-01.wav"
        assert(api.InsertMedia(media, 0) ~= 0)
        previous_audio_selection = assert(api.GetTrackMediaItem(other_track, 0))
        api.SetOnlyTrackSelected(track)
    end
    api.Main_SaveProjectEx(parent, parent_path, 8)
    local original_parent = read(parent_path)
    local select_item = not mode:find("track", 1, true)
    api.SelectAllMediaItems(parent, false)
    api.SetMediaItemSelected(item, select_item)
    if previous_audio_selection then api.SetMediaItemSelected(previous_audio_selection, true) end
    api.GetSetMediaTrackInfo_String(track, "P_NAME", "unsaved parent track", true)
    local choose_folder = mode:find("folder", 1, true) ~= nil
    local first_run = mode:find("first-run", 1, true) ~= nil
    local remembered = choose_folder and library .. "/other-library" or library
    local section = "HarkenSearch.ProjectLibrary"
    local previous_folder = library .. "/previous-folder"
    if first_run then
        api.DeleteExtState(section, "LibraryRoot", true)
    else
        api.SetExtState(section, "LibraryRoot", remembered, false)
    end
    if choose_folder then api.SetExtState(section, "FolderRoot", previous_folder, false) end
    local calls = {}
    local prompts = 0
    local accept, response = true, library
    local action_api = setmetatable({
        ShowMessageBox = function(message) calls[#calls + 1] = message end,
        GetUserInputs = function(title, fields, label, value)
            prompts = prompts + 1
            assert(fields == 1)
            if choose_folder then
                assert(title == "导出 REAPER 工程到文件夹" and label:match("^目标目录,"))
                assert(value == previous_folder)
            else
                assert(title == "导出到 Harken" and label:match("^Harken 已管理的目录,"))
                assert(value == "")
            end
            return accept, response
        end,
    }, {__index = api})
    local env = setmetatable({reaper = action_api}, {__index = _G})
    env.loadfile = function(path, access) return loadfile(path, access or "t", env) end
    local published = library .. "/" .. base .. "/" .. base .. ".rpp"
    if first_run or choose_folder then
        accept = false
        assert(loadfile(action, "t", env))()
        assert(#calls == 0 and prompts == 1 and not api.file_exists(published))
        assert(api.GetExtState(section, "LibraryRoot") == (first_run and "" or remembered))
        if choose_folder then assert(api.GetExtState(section, "FolderRoot") == previous_folder) end
        accept, response = true, "relative/folder"
        assert(loadfile(action, "t", env))()
        assert(#calls == 1 and calls[1]:find("绝对路径", 1, true) and not api.file_exists(published))
        assert(api.GetExtState(section, "LibraryRoot") == (first_run and "" or remembered))
        if choose_folder then assert(api.GetExtState(section, "FolderRoot") == previous_folder) end
        calls, prompts, response = {}, 0, library
        record("cancel_and_invalid_path_do_not_publish_or_change_destination=true")
    end
    assert(loadfile(action, "t", env))()
    assert(#calls == 0, table.concat(calls, " | "))
    assert(prompts == ((choose_folder or first_run) and 1 or 0))
    assert(api.GetExtState(section, "LibraryRoot") == remembered)
    if choose_folder then
        assert(api.GetExtState(section, "FolderRoot") == library)
        record("local_destination_is_separate=true")
    end
    local manifest = read(library .. "/" .. base .. "/.harken-reaper/preview.json")
    assert(api.file_exists(published), "selected child was not exported")
    assert(manifest:find('"name":"冲击"', 1, true) and manifest:find('"name":"尾音"', 1, true))
    assert(not manifest:find("unsaved parent track", 1, true))
    if first_run then
        local first_project = read(published)
        assert(loadfile(action, "t", env))()
        assert(#calls == 0 and prompts == 1, table.concat(calls, " | "))
        assert(read(published) == first_project and
               read(library .. "/" .. base .. "/.harken-reaper/preview.json") == manifest)
        local copies, index = 0, 0
        while true do
            local name = api.EnumerateSubdirectories(library, index)
            if not name then break end
            if name:sub(1, #base + 1) == base .. "-" and
               api.file_exists(library .. "/" .. name .. "/" .. base .. ".rpp") then
                copies = copies + 1
            end
            index = index + 1
        end
        assert(copies == 1, "expected one new copy after repeating the one-click export")
        record("remembered_destination_reused_without_prompt_and_did_not_overwrite=true")
    end
    assert(api.EnumProjects(-1, "") == parent and tab_count() == tabs_before)
    local _, track_name = api.GetTrackName(track, "")
    assert(track_name == "unsaved parent track")
    assert(api.IsMediaItemSelected(item) == select_item)
    if previous_audio_selection then assert(api.IsMediaItemSelected(previous_audio_selection)) end
    assert(original_child == read(child) and original_reference == read(reference))
    assert(original_parent == read(parent_path))
    record("exported_child=true")
    record("source_files_and_parent_state_preserved=true")
    api.Main_openProject("noprompt:" .. parent_path)
end

local ok, reason = xpcall(run, debug.traceback)
record(ok and "result=pass" or ("error=" .. tostring(reason)))
log:close()
api.Main_OnCommand(40004, 0)
