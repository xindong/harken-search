local source = debug.getinfo(1, "S").source
local scripts = assert(source:match("^@(.*[/\\])"), "无法定位 Harken 导出脚本。")
assert(loadfile(scripts .. "Harken_ExportProject.lua"))(true)
