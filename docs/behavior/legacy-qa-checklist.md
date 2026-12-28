# 旧验收脚本与发版前真机清单

本次逐项复核 129 个入口。5 个接入自动检查，119 个列入发版前真机清单，5 个过期入口保留备查。一个文件只计一次，多模式脚本按已接入的离线入口归类。

## 自动检查

在安装了 `requirements-ci.txt` 的 Git 检出目录执行 `python tools/run_public_checks.py`。已有的 PR 检查和本地门禁都调用这个入口。只复验本批可在 Windows 或 macOS 运行下面的命令。

```sh
python -m pytest -q -s tests/test_legacy_qa.py tests/test_qa_cover_wall_stability.py tests/test_info_family_theme_audit.py tests/test_transport_theme_audit.py
```

首批优先守住反复改动的目录树，以及最容易让错误证据变成“通过”的判定路径。浏览器检查读取当前源码。另四项在独立临时目录重放合成输入，验证判定器会拒绝错误颜色、错帧、闪烁或缺字。它们不能证明本版画面已经正确。测试不启动应用，也不批量导入旧脚本。

每次调用打印脚本、实际和预期退出码、墙钟秒数。正例应为 0，负例应为 1，EQ 回执错帧应为 2。结果内容或退出码不符、超时、漏登、重复、自动名单漂移都会使检查失败。新脚本先在表中明确登记，不能凭文件名或改文档获得执行权。

接入新项前，使用同机、相同依赖和同一份输入连续跑三轮，逐脚本保留输出、退出码和耗时。分别对原版和修改版完整入口计时，记录每轮及中位数。若总增量超过 180 秒，将慢项移至夜间检查并说明原因。完整检查还包括既有的系统工具依赖，见仓库 README。

### 已接入的 5 个入口

| 脚本 | 分类 | 范围和核对方法 |
| --- | --- | --- |
| `tools/qa_folder_browser_contract.py` | 自动 | 直接核对当前源码和行为文档中的目录搜索、范围保持、树节点与定位刷新约束，无窗口依赖。 |
| `tools/qa_eq_band_mode.py` | 自动 | 用受控颜色记录检查 EQ 频带与轨道对比、直通与陷波差异，拒绝同色和过期帧。只测判定器。 |
| `tools/qa_eq_state_separation.py` | 自动 | 用三组状态记录核对 EQ 标签和模式的字色、启用与旁通底色，拒绝状态合并和帧号不符。只测判定器。 |
| `tools/qa_cover_wall_stability.py` | 自动 | 仅跑 --audit-only，24 帧静止网格应通过，改动一帧应失败并改写主报告。实拍另需帧缓冲采集支持。 |
| `tools/qa_info_family_themes.py` | 自动 | 仅跑 --audit-only，重放受控图块，检查信息和相似音效的字色判定，拒绝无字背景。真机采集另测。 |

## 发版前真机清单

逐行记录版本、机器、结果、证据和未测原因。下面的驱动大多需要带测试接口的 Windows 隔离包、匹配的配置根和私有桌面。先核对进程、路径和测试库归属，固定路径不匹配时停下。不要对正式库、真实客户端配置或日常桌面运行。没有独立入口的辅助模块随调用方验证，不直接执行。Mac 对应行为用原生窗口复核，缺宿主或设备时标记未测。

离线项目另需核对实际画面。用播放栏驱动采集深海军蓝 EQ 直通、陷波及旁通帧，再用上表两项 EQ 检查复核。用支持连续帧的隔离包采集静止封面墙，并在信息和相似音效窗口采集五主题图块。用各自的审计入口复核并留存原始帧。目录浏览器还需手动检查展开、定位和试听。

### 窗口、弹窗和提示

| 脚本 | 分类 | 范围和核对方法 |
| --- | --- | --- |
| `tools/qa_about_window.py` | 真机 | 打开关于窗口及法律说明，核对实际窗口内容和关闭行为。需要运行中的隔离应用。 |
| `tools/qa_ai_panel_distill.py` | 真机 | 在有测试音频的库打开 AI 语音面板，核对显示与关窗。依赖真实扫描和载入后的面板。 |
| `tools/qa_alert_dialogs.py` | 真机 | 在隔离窗口逐个打开代表性警告框，检查五种主题的正文、按钮和关闭。需实绘弹窗。 |
| `tools/qa_analysis_report_resize.py` | 真机 | 拖动分析报告窗口调整尺寸，核对布局和指针释放。依赖窗口坐标与实际帧。 |
| `tools/qa_destructive_maintenance_confirm.py` | 真机 | 检查破坏性维护入口及确认和取消，只能对可丢弃的库操作并核对数据。 |
| `tools/qa_diagnostic_support_export.py` | 真机 | 从诊断页导出支持包，核对内容和写入受拒提示。需原生保存操作和隔离权限故障。 |
| `tools/qa_emoji_glyph_probe.py` | 真机 | 使用文件名含 emoji 的隔离样本，检查实际字形和回退字体。需系统字体及截图。 |
| `tools/qa_empty_state_themes.py` | 真机 | 打开已建好的空库，逐主题核对空状态提示和像素。需隔离可执行包及渲染结果。 |
| `tools/qa_floating_shell_corners.py` | 真机 | 只读检查指定进程的原生浮窗圆角。依赖真实 Windows 窗口句柄。 |
| `tools/qa_shared_buttons.py` | 真机 | 在五种主题下打开各模块普通按钮，核对文字、状态和底色。需要隔离包实际绘制。 |
| `tools/qa_ui_stall_trace.py` | 真机 | 在测试程序注入受控卡顿，导出诊断并核对帧内外阶段耗时。依赖真实消息循环和计时。 |
| `tools/qa_unified_close_x.py` | 真机 | 打开各类功能窗，逐主题检查关闭图标和关闭行为。需多个真实窗口及命中回执。 |
| `tools/qa_update_notice_panel.py` | 真机 | 打开更新说明面板并操作其中控件，核对实际布局和状态。需真实窗口，不执行发布。 |

### 目录树、筛选和结果表

| 脚本 | 分类 | 范围和核对方法 |
| --- | --- | --- |
| `tools/qa_audition_heat_column.py` | 真机 | 用带试听计数的隔离库，拖动、缩放、隐藏并重开试听热度列，核对热度和顺序。需真实表格。 |
| `tools/qa_browser_filter_white.py` | 真机 | 打开浏览器和资料库的文件夹筛选框，逐主题检查白底和文字。需固定隔离根和原生截图。 |
| `tools/qa_browser_tree_style.py` | 真机 | 在目录树按指针步骤展开、选择和筛选，核对树行状态与实绘样式。需原生帧。 |
| `tools/qa_filter_independence.py` | 真机 | 依次组合文件夹、封面和元数据筛选，验证互不误清除。需要真实结果页和库记录。 |
| `tools/qa_folder_keyword_search.py` | 真机 | 在有嵌套目录的库同时选文件夹和输入关键词，核对命中集合。依赖原生搜索回执。 |
| `tools/qa_folder_shortcuts.py` | 真机 | 新建并操作文件夹快捷入口，核对真实视图与跳转。需固定隔离配置。 |
| `tools/qa_heat_flicker_tooltip.py` | 真机 | 悬停热度列查看提示，连续观察列表布局不抖动。依赖实际绘制帧和鼠标命中。 |
| `tools/qa_list_number_font.py` | 真机 | 修改列表字号，核对结果行数字和表头实际跟随。需要字体渲染和可见列。 |
| `tools/qa_pilot_nested_roots.py` | 真机 | 准备相互嵌套的根目录，执行试点扫描，核对目录及重复收录情况。需隔离文件树与扫描窗口。 |
| `tools/qa_related_paths_visibility.py` | 真机 | 切换文件夹与视图，检查关联路径区域显隐。依赖当前目录和真实浏览器窗口。 |
| `tools/qa_result_name_wrap.py` | 真机 | 在结果列表查看长文件名换行和裁剪，核对实际行高。需测试文件及字体绘制。 |
| `tools/qa_results_home_restore.py` | 真机 | 改动结果页停靠后执行返回和重置布局，核对主页位置。依赖实际面板状态。 |
| `tools/qa_results_tab_drag.py` | 真机 | 拖动标签排序和拖出空白标签栏，检查独立窗口与顺序。需原生指针和停靠几何。 |

### 停靠、拖动和信息面板

| 脚本 | 分类 | 范围和核对方法 |
| --- | --- | --- |
| `tools/qa_dock_drop_alignment.py` | 真机 | 拖动停靠面板，比对高亮位置与松手后落点。依赖屏幕坐标和窗口实际布局。 |
| `tools/qa_dock_grip_modal.py` | 真机 | 在分隔条附近打开设置模态框，确认底层拖柄不抢输入。需要真实命中测试。 |
| `tools/qa_dock_mixed_splitters.py` | 真机 | 用混合 T 形布局分别拖缝，检查邻近面板边界。需要指定停靠布局和实际拖动。 |
| `tools/qa_dock_parallel_splitters.py` | 真机 | 逐条拖动三条平行分隔线，确认只调整目标区域。依赖专用原生窗口。 |
| `tools/qa_dock_snap.py` | 真机 | 用带信息面板的库操作吸附手势，核对停靠状态。画面取证分支还需要本地帧缓冲扩展。 |
| `tools/qa_info_bounds.py` | 真机 | 打开停靠的信息面板，核对内容边界及截图。需实际面板布局和坐标回执。 |
| `tools/qa_info_edit.py` | 真机 | 供信息页驱动调用的行内编辑套件，无独立入口。随信息页核对输入和保存后的值。 |
| `tools/qa_info_pages.py` | 真机 | 打开信息页并切换子页，验证编辑、保存和布局。需运行中窗口及有记录的隔离库。 |
| `tools/qa_info_similar_action.py` | 真机 | 操作信息页的相似音效快捷入口和显隐菜单，重启检查状态。依赖本地帧缓冲扩展。 |
| `tools/qa_portrait_dock_size.py` | 真机 | 在竖向停靠布局调整尺寸，核对封面实际大小。需窗口布局，帧缓冲模式还需对应扩展。 |

### 建库、切库、扫描和重新定位

| 脚本 | 分类 | 范围和核对方法 |
| --- | --- | --- |
| `tools/qa_full_scan_completion.py` | 真机 | 从真实扫描窗口跑全量扫描和暂停保留，核对完成状态及退出清理。需要隔离包和文件集。 |
| `tools/qa_library_switch_loading.py` | 真机 | 切换资料库并触发打开失败，核对加载背景和恢复。需多个真实隔离库及窗口。 |
| `tools/qa_readonly_index_cleanup.py` | 真机 | 用只读网络测试库清理失效索引，确认源文件不变。需可控的网络映射和写权限。 |
| `tools/qa_relink_progress.py` | 真机 | 运行批量重新定位，核对阶段、目录和计数持续更新。需失效路径样本、目标目录及时间序列。 |
| `tools/qa_required_library_setup.py` | 真机 | 全新配置首次启动，检查无库引导、退出或建库和重启。依赖隔离应用的原生启动流程。 |
| `tools/qa_scan_completion_sample.py` | 真机 | 在预备好的固定配置中采集扫描完成画面，对照处理数与提示。需真实扫描回执。 |
| `tools/qa_scan_dbwrite_classify.py` | 真机 | 在可丢弃测试库用触发器制造写库失败，检查错误分类和截图。退出码 0 只说明取证完成，仍要核对分类。 |
| `tools/qa_scan_dialog_outcomes.py` | 真机 | 真实扫描后分别暂停保留、撤销及扫描空目录，核对结果提示与相似分析交接。需要专用扫描库。 |
| `tools/qa_scan_dialog_simple.py` | 真机 | 用准备好的隔离扫描库打开扫描对话框，核对操作状态和渲染帧。依赖固定目录及桌面。 |
| `tools/qa_scan_empty_file_ingest.py` | 真机 | 扫描空音频文件，核对未入库且有失败报告。需运行中的扫描器和测试文件。 |
| `tools/qa_scan_failure_details.py` | 真机 | 制造混合成功和失败，再模拟明细丢失，逐次打开返回并核对失败详情。依赖原生结果弹窗。 |
| `tools/qa_scan_failure_history.py` | 真机 | 执行多次失败扫描，查看本地历史、调整窗口并导出，核对报告归属。需隔离磁盘记录。 |
| `tools/qa_scan_speed.py` | 真机 | 在固定数据量和机器上反复全扫或快扫，核对耗时及完成记录。受磁盘和系统负载影响。 |
| `tools/qa_scan_unicode_entries.py` | 真机 | 扫描含当前系统代码页以外字符的路径，检查入库、失败诊断与导出。需真实 Windows 文件系统。 |
| `tools/qa_setup_button_scale.py` | 真机 | 多档缩放打开首次建库弹窗，检查按钮实高、换行和遮挡。依赖原生界面和截图。 |

### 元数据、检索和分类

| 脚本 | 分类 | 范围和核对方法 |
| --- | --- | --- |
| `tools/qa_batch_metadata_rule_edit.py` | 真机 | 从隔离库批量编辑元数据规则并回读结果。要实际操作选择、输入和扫描界面。 |
| `tools/qa_mp3_metadata_search.py` | 真机 | 对带 ID3 标签的 MP3 入库、检索并重新读取，核对标题等字段。需可运行的扫描程序和样本。 |
| `tools/qa_sidebar_metadata_picker.py` | 真机 | 用隔离库打开侧栏元数据选择器，验证键盘、删除和撤销后的选择及焦点。需要真实输入。 |
| `tools/qa_sidebar_metadata_picker_floating.py` | 真机 | 让侧栏选择器处于浮动窗口，核对不同场景的命中与显示。依赖原生多窗口。 |
| `tools/qa_ucs_reliability.py` | 真机 | 在隔离库副本模拟中断和重建 UCS 子分类索引，对照扫描与过滤结果。依赖真实进程和可丢弃数据库。 |
| `tools/qa_ucs_subcategory_facets.py` | 真机 | 在真实侧栏切换 UCS 子分类组合，核对筛选项和命中集。需要准备好的分类资料库。 |
| `tools/qa_vorbis_metadata_closeout.py` | 真机 | 改写测试 FLAC 和 OGG 标签后重新读取，检查修正结果与原始样本保护。需要媒体工具和隔离库。 |
| `tools/qa_vorbis_metadata_search.py` | 真机 | 导入带 Vorbis 注释的 FLAC 和 OGG 样本，检查字段检索及重开。需编解码环境和真实扫描。 |

### 外部集成、声音与插件

| 脚本 | 分类 | 范围和核对方法 |
| --- | --- | --- |
| `tools/qa_daw_integration_cards.py` | 真机 | 在隔离包打开 DAW 设置卡片，核对显示和交互。宿主可用性与实际发送另需相应软件。 |
| `tools/qa_external_ai_one_click.py` | 真机 | 用隔离的客户端配置从外部 AI 页一键连接，检查实际落盘和提示。需测试客户端环境。 |
| `tools/qa_external_ai_settings.py` | 真机 | 从设置页修改外部 AI 授权，核对保存的授权文档。需独立资料库和配置目录。 |
| `tools/qa_external_ai_two_disk.py` | 真机 | 在双盘环境用原生选择器分别授权目录并一键连接，验证盘符和路径归属。单盘无法替代。 |
| `tools/qa_fresh_result_driver.py` | 真机 | 供插件和设置驱动复用的响应读取器，无独立入口。随调用者验证旧回执移走后只读本轮响应。 |
| `tools/qa_game_sfx_playlist_write.py` | 真机 | 在隔离授权库确认写入游戏音效歌单，核对歌单及条目。依赖原生确认流程和写入桥。 |
| `tools/qa_loopback.py` | 真机 | 在隔离包用真实音频设备运行 Loopback，检查回录。没有设备不能确定声音链路。 |
| `tools/qa_plugins.py` | 真机 | 在隔离包安装、运行、停用、启用和卸载测试插件，核对重启状态。需要插件包及宿主进程。 |
| `tools/qa_plugins_trouble.py` | 真机 | 以故障插件验证隔离，再向各目标拖入音频，检查落点及正常插件可用性。需测试插件和实际窗口。 |
| `tools/qa_probe_write_bridge.py` | 真机 | 启动已授权测试库，直接向本机写入管道发请求，区分拒绝和无响应。需运行中的服务端。 |
| `tools/qa_stop_resume_closeout.py` | 真机 | 播放测试音，停止后重播，验证归零、无残音和实际重新播放。需要真实音频输出。 |
| `tools/qa_transport_effect_visibility.py` | 真机 | 加载音频并切换播放效果区显隐，核对设置与播放栏同步。需要实际音频和窗口。 |
| `tools/qa_transport_themes.py` | 真机 | 从原生包采集五主题播放栏真实颜色记录，检查可读性和裁剪。离线对比算法测试不替代采集。 |

### 设置、输入和持久化

| 脚本 | 分类 | 范围和核对方法 |
| --- | --- | --- |
| `tools/qa_default_font_sizes.py` | 真机 | 新建隔离配置，核对默认字号、修改后保存和重启读回。需字体和实际窗口。 |
| `tools/qa_owned_theme_dialog.py` | 真机 | 原生文件对话框辅助模块，无独立入口。随头像或主题选择验证只操作所属隔离进程的对话框。 |
| `tools/qa_settings_appearance_preview.py` | 真机 | 在设置页预览未保存的字号、行高和颜色并撤销，对照实绘帧与磁盘配置。需要原生字体。 |
| `tools/qa_settings_avatar_crop.py` | 真机 | 通过系统选择器换头像，拖动裁剪、调缩放并分别取消和保存。需要实际选图窗口。 |
| `tools/qa_settings_avatar_failures.py` | 真机 | 注入头像读取和设置保存失败，核对提示及旧头像保留。需隔离配置和真实文件操作。 |
| `tools/qa_settings_avatar_visible.py` | 真机 | 保存头像后立即检查显示，关闭重开设置并重启核对像素。需要实际贴图刷新。 |
| `tools/qa_settings_custom_colors.py` | 真机 | 在真实选色器中逐项修改五种自定义颜色，核对预览和保存值。依赖原生渲染。 |
| `tools/qa_settings_day_theme.py` | 真机 | 选择白天主题，核对控件、实际像素和重启读回。依赖真实设置窗口。 |
| `tools/qa_settings_export_suffix_zh.py` | 真机 | 切换中英文并切换导出后缀开关，核对简体中文标签和状态。需本地化文本实绘。 |
| `tools/qa_settings_file_extension.py` | 真机 | 切换显示扩展名选项，在真实结果页核对文件名和后缀变化。需有样本的隔离资料库。 |
| `tools/qa_settings_full_theme.py` | 真机 | 在完整主题页分别预览和导入，核对保存的配色及窗口边界。依赖真实选择器和窗口尺寸。 |
| `tools/qa_settings_language.py` | 真机 | 从设置切换中、英、日三语，核对控件文本与保存。需真实语言资源和界面。 |
| `tools/qa_settings_list_font.py` | 真机 | 修改列表字体，核对实际文件名绘制、行高及重启持久化。需要系统字体和音频列表。 |
| `tools/qa_settings_navigation_selection.py` | 真机 | 设置改版驱动的导航辅助模块，无独立入口。随改版检查选中底色、文字命中区与键盘导航。 |
| `tools/qa_settings_night_editor.py` | 真机 | 操作夜间主题编辑器和预设，核对预览与持久化。需要真实设置页及配色文件。 |
| `tools/qa_settings_night_theme.py` | 真机 | 从日夜切换页选夜间主题，核对夜间配色和重启结果。依赖真实控件与帧。 |
| `tools/qa_settings_performance_defaults.py` | 真机 | 分别用新配置和已有模式进入性能页，核对默认值及旧选择保留。需实际启动两个配置。 |
| `tools/qa_settings_realtime_search.py` | 真机 | 切换即时搜索与回车搜索，输入同一关键词，核对触发时点和结果数。需要有数据的真实搜索页。 |
| `tools/qa_settings_redesign.py` | 真机 | 逐项检查新版设置的导航、行高和保存后的参数。需隔离窗口和初始值，导航检查由辅助模块提供。 |
| `tools/qa_settings_row_height.py` | 真机 | 修改行高和字体下限，核对实绘行间距与控件对齐。需要实际文字测量。 |
| `tools/qa_settings_search_hint.py` | 真机 | 使搜索框获取及失去焦点，对照提示文字与捕获像素。需真实输入状态。 |
| `tools/qa_settings_similar_clear.py` | 真机 | 在设置中清除相似分析记录，核对确认和清除后的计数。仅能操作可丢弃的索引库。 |
| `tools/qa_settings_system_font.py` | 真机 | 逐个切换系统字体，核对实际字体绑定、标签和重启。依赖目标机安装的字体。 |
| `tools/qa_settings_thesaurus_contrast.py` | 真机 | 实际编辑和取消词库内容，检查字形与背景对比。需渲染后的文字像素。 |
| `tools/qa_settings_transport_card_scrollbar.py` | 真机 | 滚动播放效果分组到滚动条附近，检查分组卡片不遮挡滚动条。需原生命中和连续帧。 |
| `tools/qa_settings_value_align.py` | 真机 | 进入外观页比较数值居中与主题行对齐，核对像素。依赖实际字体和窗口。 |
| `tools/qa_settings_wave_mode.py` | 真机 | 改默认波形模式，核对波形和频谱真实显示及旧配置兼容。需加载音频和图形上下文。 |
| `tools/qa_value_align_isolation_start.py` | 真机 | 在无环境覆盖下启动固定隔离包，核对配置仍落在隔离根并从托盘退出。需要实际进程身份。 |

### 自定义主题和菜单

| 脚本 | 分类 | 范围和核对方法 |
| --- | --- | --- |
| `tools/qa_day_palette_editor.py` | 真机 | 在白天配色编辑器预览、取消、保存和重开，核对实际像素及夜间配置未被改写。需要可运行的设置页。 |
| `tools/qa_navy_chrome.py` | 真机 | 打开深海军蓝工具栏及扫描对话框，检查实际底色与控件。依赖窗口截图。 |
| `tools/qa_theme_color_relations.py` | 真机 | 在五种主题及高级编辑器切换配色，核对关联颜色。需原生绘制和测试库。 |
| `tools/qa_theme_custom_capture.py` | 真机 | 加载指定自定义主题文件并采集当前界面，检查沿用现有配色。需隔离配置和截图。 |
| `tools/qa_theme_schedule.py` | 真机 | 在日夜主题页切换时段，核对实际生效的配色。依赖运行中的窗口及调度状态。 |
| `tools/qa_theme_schedule_imported.py` | 真机 | 将外部主题导入日夜选择器，核对列表、切换和读回。需要文件选择器和有效主题文件。 |
| `tools/qa_theme_schedule_stock_parity.py` | 真机 | 比较定时使用内置主题和直接选择同主题的渲染结果。需真实窗口和多时段回执。 |
| `tools/qa_theme_scrolled_capture.py` | 真机 | 用足够多结果的库滚动列表，核对滚动条与背景。需实际滚动和画面。 |
| `tools/qa_top_menu_font.py` | 真机 | 在多档系统字号下分别打开顶部菜单和右键菜单，核对字号及边界。预检包路径不能替代实绘。 |

### 相似音效、索引和模型

| 脚本 | 分类 | 范围和核对方法 |
| --- | --- | --- |
| `tools/qa_similar_controls.py` | 真机 | 在相似音效窗口检查按钮、文字和控件对比。依赖真实面板与截图。 |
| `tools/qa_similar_deep.py` | 真机 | 用明确清单的测试音频运行相似索引、搜索和取消，核对得分。即便仅查库也会启动原生包。 |
| `tools/qa_similar_index.py` | 真机 | 专用相似面板目录中生成样本、发索引命令和采集画面。固定目录及进程通信不适合并行 CI。 |
| `tools/qa_similarity_drag.py` | 真机 | 从相似结果实际拖出文件并验证系统拖放入口。依赖 Windows OLE 和指定隔离包回执。 |
| `tools/qa_similarity_pending.py` | 真机 | 准备全部失败的待处理样本，点击相似分析按钮并核对状态。依赖真实窗口与失败记录。 |
| `tools/qa_similarity_remaining.py` | 真机 | 准备有残缺字段的索引，核对待补条数与实际补算。需要受控库和相似面板。 |
| `tools/qa_similarity_resume.py` | 真机 | 中断相似计算、重新扫描文件夹并续算，核对最终状态及退出。模块加载即解析参数，需专用会话和样本。 |
| `tools/qa_similarity_scan_handoff.py` | 真机 | 扫描完成后观察相似分析接管，核对提示与队列结果。需真实扫描和目标包回执。 |
| `tools/qa_similarity_single_action.py` | 真机 | 以未变、更改和失败三类音频触发一次相似操作，核对差异处理。依赖文件时间与索引。 |
| `tools/qa_yamnet_scan.py` | 真机 | 在具备 YAMNet 运行时和模型的 Windows 隔离包跑扫描、限量及续跑，核对数据库与进程状态。 |

## 过期入口

下列入口依赖旧环境或固定历史结论。保留原文件，不纳入当前版本的通过数。恢复使用前先替换过期依赖并重做稳定性与耗时验证。

### 保留备查的 5 个入口

| 脚本 | 分类 | 范围和核对方法 |
| --- | --- | --- |
| `scripts/qa_probe_cover_browse_surface.py` | 过期 | 旧封面浏览探针依赖仓库已不带的 gui_smoke 和 qa_driver，无法建立浏览窗口会话。 |
| `scripts/qa_probe_cover_replacement_integration.py` | 过期 | 旧封面替换集成探针需要缺失的 harness_core、qa_driver 和旧浏览探针，无法构造替换前后的状态。 |
| `scripts/qa_probe_cover_replacement_retirement.py` | 过期 | 旧封面替换退役探针需要已缺失的 run_local_harness 和旧重建回执。不能把历史库当成当前构建的证据。 |
| `scripts/qa_probe_cover_wall_perf.py` | 过期 | 封面墙性能探针依赖已缺失的 real_machine_smoke 和 screenshot 模块，旧帧尖峰判定无法重放。 |
| `tools/qa_audition_heat_column_report.py` | 过期 | 固定读取旧试听热度卡的截图、帧路径和预填结论，只能重排那次报告。新包应重跑热度列操作。 |
