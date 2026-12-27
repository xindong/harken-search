local api = reaper
local section = "HarkenSearch.ProjectLibrary"
local invocation, options = ...
local choose_folder = invocation == true
local edit_job = invocation == "edit"
local dialog_title = choose_folder and "导出 REAPER 工程到文件夹" or "导出到 Harken"
local sidecar = ".harken-reaper"
local sample_rate = 48000
local project_tab = 40859
local close_tab = 40860
local render_now = 42230

local function slash(path)
    return (path:gsub("\\", "/"))
end

local function absolute(path)
    if package.config:sub(1, 1) == "/" then return path:sub(1, 1) == "/" end
    return path:match("^%a:/") or path:match("^//[^/]+/[^/]+")
end

local function folder(path)
    assert(api.RecursiveCreateDirectory(path, 0) >= 0, "无法创建目录：" .. path)
end

local function library_root()
    local key = choose_folder and "FolderRoot" or "LibraryRoot"
    local previous = api.GetExtState(section, key)
    if not choose_folder and previous ~= "" then return slash(previous), key end
    local label = choose_folder and "目标目录" or "Harken 已管理的目录"
    local ok, value = api.GetUserInputs(dialog_title, 1, label .. ",extrawidth=330", previous)
    if not ok then return nil end
    value = slash(value:match("^%s*(.-)%s*$"))
    assert(absolute(value), "请输入目标目录的绝对路径。")
    return value, key
end

local function write(path, data)
    local file = assert(io.open(path, "wb"))
    local ok, reason = file:write(data)
    local closed, close_reason = file:close()
    assert(ok and closed, reason or close_reason)
end

local function copy(source, destination)
    local input = assert(io.open(source, "rb"))
    local output, reason = io.open(destination, "wb")
    if not output then
        input:close()
        error(reason)
    end
    local ok, size = pcall(function()
        local count = 0
        while true do
            local bytes, read_error = input:read(1024 * 1024)
            assert(not read_error, read_error)
            if not bytes then break end
            assert(output:write(bytes))
            count = count + #bytes
        end
        return count
    end)
    input:close()
    local closed, close_reason = output:close()
    assert(ok, size)
    assert(closed, close_reason)
    assert(size > 0, "素材为空：" .. source)
end

local function each_take(project, visit)
    for item_index = 0, api.CountMediaItems(project) - 1 do
        local item = api.GetMediaItem(project, item_index)
        for take_index = 0, api.CountTakes(item) - 1 do
            local take = api.GetTake(item, take_index)
            if take then visit(take) end
        end
    end
end

local function source_file(take)
    local source = assert(api.GetMediaItemTake_Source(take), "工程内有离线素材。")
    local source_type = api.GetMediaSourceType(source, "")
    local path = slash(api.GetMediaSourceFileName(source, "") or "")
    assert(source_type ~= "RPP_PROJECT" and not path:lower():match("%.rpp$"),
        "暂不支持含嵌套子工程的工程。")
    assert(not api.GetMediaSourceParent(source), "暂不支持带分段或反向源的素材。")
    if path == "" and api.TakeIsMIDI(take) then return nil end
    assert(absolute(path) and api.file_exists(path), "素材缺失：" .. path)
    assert(path:match("%.[A-Za-z0-9]+$"), "无法识别素材格式：" .. path)
    return path
end

local function render_range(project)
    local start_at, end_at
    local _, markers, regions = api.CountProjectMarkers(project)
    for index = 0, markers + regions - 1 do
        local found, region, position, _, name = api.EnumProjectMarkers3(project, index)
        if found > 0 and not region then
            if name == "=START" and not start_at then start_at = position end
            if name == "=END" and not end_at then end_at = position end
        end
    end
    if not start_at or not end_at or end_at <= start_at then
        start_at, end_at = 0, api.GetProjectLength(project)
    end
    local frames = math.floor((end_at - start_at) * sample_rate + 0.5)
    assert(frames > 0 and frames * 8 < 4294967200, "工程试听范围无效或超出 WAV 容量。")
    return start_at, start_at + frames / sample_rate, frames
end

local function collect_tracks(project)
    local tracks, total_items = {}, 0
    for track_index = 0, api.CountTracks(project) - 1 do
        local track = api.GetTrack(project, track_index)
        local _, name = api.GetTrackName(track, "")
        local row = {track = track, id = api.GetTrackGUID(track), name = name, items = {}}
        for item_index = 0, api.CountTrackMediaItems(track) - 1 do
            local item = api.GetTrackMediaItem(track, item_index)
            local take = api.GetActiveTake(item)
            if take then
                local ok, id = api.GetSetMediaItemInfo_String(item, "GUID", "", false)
                assert(ok and id ~= "", "无法读取素材编号。")
                local location = api.GetMediaItemInfo_Value(item, "D_POSITION")
                local length = api.GetMediaItemInfo_Value(item, "D_LENGTH")
                if length > 0 then
                    row.items[#row.items + 1] = {
                        id = id, position = location, length = length,
                        offset = api.GetMediaItemTakeInfo_Value(take, "D_STARTOFFS"),
                    }
                    total_items = total_items + 1
                end
            end
        end
        if #row.items > 0 then
            row.stem = ("tracks/%03d.wav"):format(#tracks + 1)
            tracks[#tracks + 1] = row
        end
    end
    assert(#tracks > 0 and #tracks <= 512 and total_items <= 20000, "没有可试听的轨道，或轨道和素材数量超出上限。")
    return tracks
end

local function configure_render(project, start_at, end_at)
    local values = {
        RENDER_SETTINGS = 0, RENDER_BOUNDSFLAG = 0, RENDER_STARTPOS = start_at,
        RENDER_ENDPOS = end_at, RENDER_CHANNELS = 2, RENDER_SRATE = sample_rate,
        RENDER_TAILFLAG = 0, RENDER_ADDTOPROJ = 0, RENDER_NORMALIZE = 0,
    }
    for key, value in pairs(values) do api.GetSetProjectInfo(project, key, value, true) end
    assert(api.GetSetProjectInfo_String(project, "RENDER_FORMAT", "evaw", true))
    assert(api.GetSetProjectInfo_String(project, "RENDER_FORMAT2", "", true))
end

local function render(project, output, frames)
    local destination, name = output:match("^(.*)/([^/]+)%.wav$")
    assert(api.GetSetProjectInfo_String(project, "RENDER_FILE", destination, true))
    assert(api.GetSetProjectInfo_String(project, "RENDER_PATTERN", name, true))
    api.Main_OnCommandEx(render_now, 0, project)
    assert(api.file_exists(output), "渲染取消或未生成试听：" .. name)
    local source = assert(api.PCM_Source_CreateFromFile(output), "无法读取试听：" .. name)
    local read_rate = api.GetMediaSourceSampleRate(source)
    local channels = api.GetMediaSourceNumChannels(source)
    local length, is_beats = api.GetMediaSourceLength(source)
    api.PCM_Source_Destroy(source)
    assert(channels == 2 and read_rate == sample_rate and not is_beats and
        math.floor(length * sample_rate + 0.5) == frames, "试听长度或格式不一致：" .. name)
end

local function quote(value)
    return '"' .. value:gsub('[%z\001-\031\\"]', function(ch)
        if ch == "\\" or ch == '"' then return "\\" .. ch end
        return ("\\u%04x"):format(ch:byte())
    end) .. '"'
end

local function time(value)
    assert(type(value) == "number" and math.abs(value) < 1.0e8, "工程时间无效。")
    return (("%.17g"):format(value):gsub(",", "."))
end

local function manifest(file, bytes, start_at, end_at, frames, tracks)
    local layers = {}
    for _, track in ipairs(tracks) do
        local clips = {}
        for _, item in ipairs(track.items) do
            clips[#clips + 1] = ('{"id":%s,"startSeconds":%s,"lengthSeconds":%s,"sourceOffsetSeconds":%s}'):format(
                quote(item.id), time(item.position), time(item.length), time(item.offset))
        end
        layers[#layers + 1] = ('{"id":%s,"name":%s,"stem":%s,"items":[%s]}'):format(
            quote(track.id), quote(track.name), quote(track.stem), table.concat(clips, ","))
    end
    local body = ('{"schemaVersion":1,"projectFile":%s,"projectBytes":%d,"renderStartSeconds":%s,' ..
        '"renderEndSeconds":%s,"sampleRate":%d,"frames":%d,"mix":"mix.wav","tracks":[%s]}\n'):format(
        quote(file), bytes, time(start_at), time(end_at), sample_rate, frames, table.concat(layers, ","))
    assert(#body <= 4 * 1024 * 1024, "工程试听清单过大。")
    return body
end

local function same_path(first, second)
    if package.config:sub(1, 1) == "/" then return first == second end
    return slash(first or ""):lower() == slash(second or ""):lower()
end

local function item_subproject(item)
    local take = api.GetActiveTake(item)
    local source = take and api.GetMediaItemTake_Source(take)
    while source do
        local path = slash(api.GetMediaSourceFileName(source, "") or "")
        if api.GetMediaSourceType(source, "") == "RPP_PROJECT" or path:lower():match("%.rpp$") then
            path = path:gsub("%-[pP][rR][oO][xX]$", "")
            assert(absolute(path) and path:lower():match("%.rpp$") and api.file_exists(path),
                "找不到选中的子工程：" .. path)
            return path
        end
        source = api.GetMediaSourceParent(source)
    end
end

local function selected_subproject(project)
    local path
    local function consider(item)
        local candidate = item_subproject(item)
        if not candidate then return end
        assert(not path or same_path(path, candidate), "请选择一个子工程片段再导出。")
        path = candidate
    end
    local items = api.CountSelectedMediaItems(project)
    for index = 0, items - 1 do
        consider(api.GetSelectedMediaItem(project, index))
    end
    if not path and api.CountSelectedTracks(project) == 1 then
        local track = api.GetSelectedTrack(project, 0)
        for index = 0, api.CountTrackMediaItems(track) - 1 do
            consider(api.GetTrackMediaItem(track, index))
        end
    end
    return path
end

local function open_project_tab(state, key, path)
    local current = api.EnumProjects(-1, "")
    api.Main_OnCommand(project_tab, 0)
    local tab = api.EnumProjects(-1, "")
    assert(tab and tab ~= current, "无法新建隔离的工程标签。")
    state[key] = tab
    api.Main_openProject("noprompt:" .. path)
    local loaded_tab, loaded_path = api.EnumProjects(-1, "")
    assert(loaded_tab == tab and same_path(loaded_path, path), "无法打开工程：" .. path)
    return tab
end

local function find_open_project(path)
    local index = 0
    while true do
        local project, filename = api.EnumProjects(index, "")
        if not project then return nil end
        if same_path(filename, path) then return project end
        index = index + 1
    end
end

local function finish_tab(state)
    if state.reopen_source then
        api.Main_openProject("noprompt:" .. state.reopen_source)
        state.reopen_source = nil
    end
    if state.snapshot then
        api.SelectProjectInstance(state.snapshot)
        api.Main_openProject("noprompt:" .. state.rpp)
        api.Main_OnCommand(close_tab, 0)
        state.snapshot = nil
    end
    if state.opened_source then
        api.SelectProjectInstance(state.opened_source)
        if api.IsProjectDirty(state.opened_source) ~= 0 then
            api.Main_openProject("noprompt:" .. state.source_path)
        end
        api.Main_OnCommand(close_tab, 0)
        state.opened_source = nil
    end
    if state.origin then api.SelectProjectInstance(state.origin) end
end

local function finite(value)
    return type(value) == "number" and value == value and math.abs(value) < math.huge
end

local function apply_edits(project, edits)
    assert(type(edits) == "table" and #edits > 0 and #edits <= 20000, "无可应用的片段编辑。")
    local wanted, ready = {}, {}
    for _, edit in ipairs(edits) do
        assert(type(edit.id) == "string" and edit.id ~= "" and not wanted[edit.id], "片段编号重复或无效。")
        wanted[edit.id] = edit
    end
    local epsilon = 0.000001
    for index = 0, api.CountMediaItems(project) - 1 do
        local item = api.GetMediaItem(project, index)
        local found, id = api.GetSetMediaItemInfo_String(item, "GUID", "", false)
        local edit = found and wanted[id]
        if edit then
            local change = {item = item, gain = edit.gain}
            if edit.gainScale ~= nil then
                assert(change.gain == nil and finite(edit.gainScale) and edit.gainScale >= 0,
                    "片段音量无效：" .. id)
                change.gain = api.GetMediaItemInfo_Value(item, "D_VOL") * edit.gainScale
            end
            assert(change.gain == nil or (finite(change.gain) and change.gain >= 0 and change.gain <= 16),
                "片段音量无效：" .. id)
            if edit.start ~= nil or edit.length ~= nil then
                local start = api.GetMediaItemInfo_Value(item, "D_POSITION")
                local length = api.GetMediaItemInfo_Value(item, "D_LENGTH")
                assert(finite(edit.start) and finite(edit.length) and edit.length >= epsilon and
                    edit.start >= start - epsilon and edit.start + edit.length <= start + length + epsilon,
                    "裁边只能保留原片段内的一段：" .. id)
                local first = math.max(start, edit.start)
                local last = math.min(start + length, edit.start + edit.length)
                assert(last - first >= epsilon, "裁边后片段过短：" .. id)
                change.start, change.length = first, last - first
                if first > start then
                    local take = api.GetActiveTake(item)
                    assert(take and api.CountTakes(item) == 1 and not api.TakeIsMIDI(take) and
                        api.GetTakeNumStretchMarkers(take) == 0 and api.CountTakeEnvelopes(take) == 0,
                        "这个片段的起点请在 REAPER 里修改：" .. id)
                    local rate = api.GetMediaItemTakeInfo_Value(take, "D_PLAYRATE")
                    local source = api.GetMediaItemTake_Source(take)
                    assert(finite(rate) and rate > 0 and source and
                        api.GetMediaSourceType(source, "") ~= "SECTION" and
                        api.GetMediaSourceType(source, "") ~= "RPP_PROJECT",
                        "这个片段的起点请在 REAPER 里修改：" .. id)
                    change.take = take
                    change.offset = api.GetMediaItemTakeInfo_Value(take, "D_STARTOFFS") + (first - start) * rate
                end
            end
            assert(change.gain ~= nil or change.start ~= nil, "无可应用的片段编辑：" .. id)
            ready[#ready + 1] = change
            wanted[id] = nil
        end
    end
    assert(next(wanted) == nil, "片段已在源工程中变化，请重新导出。")
    for _, change in ipairs(ready) do
        if change.take then
            assert(api.SetMediaItemTakeInfo_Value(change.take, "D_STARTOFFS", change.offset))
        end
        if change.start then
            assert(api.SetMediaItemInfo_Value(change.item, "D_POSITION", change.start))
            assert(api.SetMediaItemInfo_Value(change.item, "D_LENGTH", change.length))
        end
        if change.gain ~= nil then
            assert(api.SetMediaItemInfo_Value(change.item, "D_VOL", change.gain))
        end
    end
end

local function export(state)
    local origin, source = api.EnumProjects(-1, "")
    assert(origin, "没有打开的 REAPER 工程。")
    state.origin = origin
    if edit_job then
        assert(type(options) == "table" and type(options.source) == "string" and
            type(options.root) == "string" and same_path(source, options.source), "没有打开指定的源工程。")
    end
    local child = not edit_job and selected_subproject(origin) or nil
    if child then source = child end
    assert(source and source ~= "", "请先保存当前 REAPER 工程。")
    local base = slash(source):match("([^/]+)%.[rR][pP][pP]$")
    assert(base, "当前文件不是 REAPER 工程。")
    local root, location_key
    if edit_job then root = slash(options.root) else root, location_key = library_root() end
    if not root then return end
    assert(absolute(root), "目标目录不是绝对路径。请重设目录。")
    local project = origin
    if child then
        state.source_path = child
        project = find_open_project(child) or open_project_tab(state, "opened_source", child)
        assert(project ~= origin, "子工程不能引用当前工程。")
    end
    each_take(project, source_file)
    local guid = api.genGuid():gsub("[^%w]", "")
    local library = root .. "/"
    local stage = library .. ".harken-reaper-incoming/" .. guid
    local assets = stage .. "/" .. sidecar
    local name = base .. ".rpp"
    state.rpp, state.stage = stage .. "/" .. name, stage
    folder(assets .. "/media")
    folder(assets .. "/tracks")
    api.Main_SaveProjectEx(project, state.rpp, 0)
    assert(api.file_exists(state.rpp), "无法保存工程副本。")
    local snapshot
    if edit_job then
        state.reopen_source = source
        api.Main_openProject("noprompt:" .. state.rpp)
        local current, path = api.EnumProjects(-1, "")
        assert(current and same_path(path, state.rpp), "无法打开工程副本。")
        snapshot = current
        if #options.edits > 0 then
            apply_edits(snapshot, options.edits)
        else
            assert(type(options.audition) == "table", "无可应用的片段编辑。")
        end
    else
        snapshot = open_project_tab(state, "snapshot", state.rpp)
    end
    local copied = {}
    local next_copy = 1
    each_take(snapshot, function(take)
        local path = source_file(take)
        if not path then return end
        if not copied[path] then
            local extension = path:match("(%.[A-Za-z0-9]+)$")
            local destination = ("%s/media/%05d%s"):format(assets, next_copy, extension:lower())
            copy(path, destination)
            copied[path] = destination
            next_copy = next_copy + 1
        end
        local media = assert(api.PCM_Source_CreateFromFile(copied[path]), "无法打开复制的素材：" .. path)
        assert(api.SetMediaItemTake_Source(take, media), "无法重连素材：" .. path)
    end)
    api.Main_SaveProjectEx(snapshot, state.rpp, 8)
    local file = assert(io.open(state.rpp, "rb"))
    local bytes = assert(file:seek("end"))
    file:close()
    local tracks = collect_tracks(snapshot)
    local start_at, end_at, frames
    if edit_job and (options.rangeStart ~= nil or options.rangeEnd ~= nil) then
        start_at, end_at = options.rangeStart, options.rangeEnd
        assert(finite(start_at) and finite(end_at) and end_at > start_at, "试听起止范围无效。")
        frames = math.floor((end_at - start_at) * sample_rate + 0.5)
        assert(frames > 0 and frames <= 4294967295 // 4, "试听范围超出上限。")
        end_at = start_at + frames / sample_rate
    else
        start_at, end_at, frames = render_range(snapshot)
    end
    configure_render(snapshot, start_at, end_at)
    render(snapshot, assets .. "/mix.wav", frames)
    for index = 0, api.CountTracks(snapshot) - 1 do
        api.SetMediaTrackInfo_Value(api.GetTrack(snapshot, index), "I_SOLO", 0)
    end
    for _, track in ipairs(tracks) do
        api.SetMediaTrackInfo_Value(track.track, "I_SOLO", 2)
        render(snapshot, assets .. "/" .. track.stem, frames)
        api.SetMediaTrackInfo_Value(track.track, "I_SOLO", 0)
    end
    if edit_job and options.audition then
        local audible = {}
        for _, id in ipairs(options.audition) do audible[id] = true end
        local silent = next(audible) == nil
        if silent then
            api.SetMediaTrackInfo_Value(api.GetMasterTrack(snapshot), "B_MUTE", 1)
        else
            for _, track in ipairs(tracks) do
                if audible[track.id] then
                    api.SetMediaTrackInfo_Value(track.track, "I_SOLO", 2)
                    audible[track.id] = nil
                end
            end
            assert(next(audible) == nil, "分轨试听设置已过期。")
        end
        render(snapshot, assets .. "/audition.wav", frames)
    end
    finish_tab(state)
    write(assets .. "/preview.json.pending", manifest(name, bytes, start_at, end_at, frames, tracks))
    local destination = library .. base
    local ok, reason = os.rename(stage, destination)
    if not ok then
        destination = destination .. "-" .. guid:sub(1, 8)
        ok, reason = os.rename(stage, destination)
    end
    assert(ok, "无法发布到入库目录：" .. tostring(reason))
    state.stage = destination
    local marker = destination .. "/" .. sidecar .. "/preview.json"
    assert(os.rename(marker .. ".pending", marker), "无法发布工程试听清单。")
    state.stage = nil
    if location_key then api.SetExtState(section, location_key, root, true) end
    return destination .. "/" .. name
end

local state = {}
local ok, result = pcall(export, state)
if not ok then
    pcall(finish_tab, state)
    local message = tostring(result):gsub("^.-:%d+: ", "")
    if state.stage then message = message .. "\n\n未入库：" .. state.stage end
    if edit_job then return nil, message end
    api.ShowMessageBox(message, dialog_title, 0)
end
if edit_job then return result end
