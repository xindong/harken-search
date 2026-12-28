# 界面缩放裁剪检查

在图形桌面上用单独构建的 Harken Search 打开结果列表、底部状态栏和设置页。脚本顺序启动 30 个隔离实例，另用一个实例创建空库。每个测试库只含脚本生成的三份静音 WAV。检查器读取应用真实绘制时的坐标，按问题保存同帧图片和自包含 HTML。

**范围**　检查结果表头、首个文件名、完整首行，以及设置导航中每个页面的默认状态。设置记录包括导航文字、已标识控件、字段标题、下拉框当前值和普通操作按钮。不展开折叠组、不遍历每个下拉选项或二级弹窗，也不评价美观。其他页面等本轮修前和修后对照完成再接入。

## macOS

在已解锁的桌面上，从仓库根目录执行。使用与产品相同的依赖。Python 3.9 以上即可，缩略图使用系统自带的 `sips`。每次指定一个尚不存在的输出目录。

```sh
cmake -S . -B build/clip-mac -G Ninja -DCMAKE_BUILD_TYPE=Debug -DCMAKE_OSX_ARCHITECTURES=arm64 -DHARKEN_UI_CLIP_CHECK=ON
cmake --build build/clip-mac --target HarkenSearch --parallel 8
python3 -B tools/ui_clip_check/run.py --build build/clip-mac --output ../clip-evidence/mac-before
```

每组单独设置 HOME、CFFIXED_USER_HOME 和临时目录。脚本会自动开窗和退出，不要手动拖动窗口、面板或修改配置。默认客户区为 1180×760，最小客户区为 Cocoa 的 880×560。Retina 截图使用实际背板像素，几何比较仍在 ImGui 的坐标系内完成。

## Windows

使用 Visual Studio 2022 x64 的标准产品构建环境、Python 3.13、pywin32 和 Pillow。在支持 OpenGL 的已登录桌面从仓库根目录运行。隔离根目录必须是专用的绝对路径，无现存 `profile`，不得使用符号链接或目录联接。示例会分配全新路径。

```powershell
python -m pip install pywin32 pillow
$root = Join-Path (Split-Path -Parent (Get-Location).Path) ("clip-test-" + [guid]::NewGuid().ToString("N"))
cmake -S . -B build/clip-win -G "Visual Studio 17 2022" -A x64 -DHARKEN_UI_CLIP_CHECK=ON -DARIS_PREVIEW_ISOLATION=ON -DARIS_PORTABLE_PREVIEW=OFF "-DARIS_PREVIEW_ISOLATION_ROOT:PATH=$root"
cmake --build build/clip-win --config Debug --target HarkenSearch --parallel 4
python -B tools/ui_clip_check/run.py --build build/clip-win --output "$root/before"
$LASTEXITCODE
```

脚本重用仓库的私有桌面启动器，无需切换用户桌面。每次正常退出后只将带本轮标记的测试配置移到相应组合目录。中途异常会保留现场，下一次请使用新根目录重新配置。Windows 默认使用原生初始外框 1600×900，报告列出实际客户区。Win32 没有应用专属最小跟踪尺寸，窄窗测试统一以 Mac 最小客户区 880×560 为目标。记录实际 DPI 和客户区，不能把 Mac 耗时填作 Windows 耗时。

## 读结果

- 不指定单组时，自动覆盖 100%、125%、150%、175%、200%，每档默认和最小两种窗口，中英日各一组。无论是否已有告警，都会跑完矩阵。采集异常会停止，保留已生成的原始记录。
- 退出码 **0** 表示所测组合检查通过，**1** 表示发现越界、首行不完整、登记缺失或几何缺失，**2** 表示启动、截图、配置或文件读取异常。单组、回放和故意制造的反例不能代替两端完整实跑。
- `report.html` 可离线打开，按组合展开查看页面、控件、越界方向、尺寸及内嵌缩略图。完整图片和测量值位于 `<组合>/frames/*.png`、`<组合>/frames/frames.json`。初始帧负责判定，纵向滚动后的补图仅用于展示。每组结果在 `checks.json`，实际进程退出码和时长在 `process.json`。
- `report.json` 的 `incompleteFirstRow`、`statusWithIssues` 和 `settingsWithIssues` 分列整行问题、状态栏和设置告警。三者可能重叠。首行单项通过不会清除设置告警。测时记录系统、提交、构建类型、程序哈希、运行命令、退出码、`seconds` 和 `includingReportSeconds`。前者从检查开始计到最后一组判定，包含初始化、启动、等待、截图和退出，后者加上 HTML 生成，不含编译。回放时间不计作实机耗时。
- 请留存测试生成的证据，在共享前检查本地路径。请勿打包隔离账户配置或将输出提交到仓库。开发构建开关默认关闭，普通程序缺少采集标记时脚本拒绝执行。

## 反例与复验

下列示例用 macOS 路径。Windows 改用 `python`、`build/clip-win` 和同一隔离根目录下的新输出路径。

```sh
python3 -B -m pytest -q tests/test_ui_clip_check.py
python3 -B tools/ui_clip_check/run.py --build build/clip-mac --output ../clip-evidence/control --case 100-default-en
python3 -B tools/ui_clip_check/run.py --build build/clip-mac --output ../clip-evidence/long --negative long-label
python3 -B tools/ui_clip_check/run.py --replay --output ../clip-evidence/control --negative unregistered
python3 -B tools/ui_clip_check/run.py --replay --output ../clip-evidence/mac-before
```

`long-label` 只在本次测试构建的设置窗口中给完成按钮注入超长英文。按钮会按现有规则扩宽，应报 `done` 越过弹窗。单测另检查文字比控件多 1 个单位也会失败。`unregistered` 用真实采集的导航，在内存中临时撤下一项登记，应报 `settings.1 / unregistered-page`。回放输出为 `replay-*.json` 和 `replay-*.html`，保留原始报告。

首次对照基线为 `37a4fe2a`，只加入检查器。BUG-20261228-MAC-RESULT-ROW-AT-200 独立修复后，在包含修复的隔离工作树用同版检查器、同一构建选项和新输出目录重复完整命令，对照所有组合的 `row.available`、`row.needed`、`row.fits`。先核实 200% 三种语言默认窗口，再检查 175%、最小窗口等所有组合。保留两次结果，不通过修改登记表、布局或检查阈值让修前检查变绿。

## 判定依据与登记

1. 首行取表体、表格、面板和主视口的实际交集，扣掉表头、滚动条及不可见部分。首行起点和完整行高必须落在可见区域，空库、没有表体或未读到第一行都不通过。此项不允许例外。
2. 使用控件矩形、文本实际原点、所用字体和换行宽度、父窗口可见区域。普通按钮取绘制时的文字墨迹范围。字段另存向上取整的布局框，检查用未取整的字形宽度。控件和文字边界仅容许半个逻辑单位的像素对齐误差，整行检查不使用此容差。
3. `registry.json` 按页面、控件或滚动区、方向和理由逐条登记。纵滚只放行实际能滚到的纵向范围，横滚同理。省略只对明确走省略绘制的指定文字生效，不豁免控件本身、垂直截断或整页。禁止通配符、重复登记和空理由。
4. 设置页从实际导航枚举，与登记表双向比较。新增导航页漏登、已登记页消失、重复截图或实际语言、缩放、尺寸不符均不能通过。新增页面须先有真实测量和反例，然后登记。运行公共检查只执行判定逻辑的回归测试，不能作为桌面矩阵的替代。


## 底部状态栏

每个组合先保持原始停靠布局采集结果列表。波形停靠时计数会进入播放工具栏，所以接着在隔离实例里收起波形，单独拍摄常态底部状态栏，再恢复波形并采集设置页。此项只检查三条记录、无扫描任务的资料库状态。播放工具栏、进度与提示消息不在此项范围。

- 按 `registry.json` 的 `statusControls` 核对资料库标签、总数、单位、显示标签和显示数五段原文。每段必须恰好出现一次。旧采集缺少状态页会报缺页，需重新实测。
- 用各段实际字体、字号和绘制起点从字体图集测量非透明墨迹。可见区取主视口、状态栏窗口、内部裁剪区与绘制指令裁剪区的交集。墨迹越过任一边即失败，Retina 上半点就可能损失一像素。没有滚动、取整或省略豁免。原表格与设置页的判据不变。
- `report.json` 中 `cases[].status` 包含同帧图名、帧号、各段墨迹范围 `ink`、实际可见区 `limit` 和左上右下越界量 `overflow`。坐标为 ImGui 逻辑单位。按帧原始 `pixels` 与 `viewport` 换算截图像素。组合的 `dpi`、`uiScale` 和 `effectiveScale` 分别为界面感知的系统倍率、应用倍率和两者乘积，与截图背板倍率分开记录。
- 可先用 `--case 200-default-zh` 定位，查看 `status-ink-clipped` 及同帧 PNG。再去掉 `--case` 跑完整矩阵。修前与修后用同一个检查器提交、各自产品提交与单独输出目录，保留两个二进制哈希。
