# Harken 插件开发

插件是一个 Windows DLL，只通过 [`include/harken_plugin.h`](include/harken_plugin.h) 跟 Harken 说话。头文件是纯 C，用 C 或 C++ 都能写。画面由 Harken 代画，所以主题、字体、缩放和语言会自动跟随；Harken 以后怎么改内部代码，编好的插件都不用重编。

## 从零到能用

需要 Visual Studio 2022（含「使用 C++ 的桌面开发」）、CMake 3.16 以上、Python 3.10 以上。

```powershell
python sdk/tools/new_plugin.py yourname.my-plugin --name "My Plugin"
cmake -S plugins/my-plugin -B build/my-plugin -DHARKEN_SDK="<这个 sdk 文件夹的绝对路径>"
cmake --build build/my-plugin --config Release
```

最后一步会直接生成 `YournameMyPlugin-0.1.0-win-x64.harkenplugin`。把它拖进开发版 Harken，或者在「设置 → 插件」里点「从文件安装…」。改完代码重新编译、再装一次就行，版本号不用动，也不用重启。

正式版 Harken 只接受公司签名的插件。自己编的包在开发版里能装，会显示「未签名」。

## 文件

| 文件 | 内容 |
| --- | --- |
| `plugin.json` | 标识、名称、版本、会用到什么、面板大小、设置项 |
| `CMakeLists.txt` | 编译；编完自动打包 |
| `src/` | 代码。只包含 `harken_plugin.h`、标准库和 Windows 自己的头文件 |
| `locale/zh.json`、`en.json`、`ja.json` | 界面文字，三份的键要一样 |
| `NOTICE` | 用了谁的代码、什么许可 |
| `assets/` | 图标等，用到才建 |

### plugin.json

| 字段 | 说明 |
| --- | --- |
| `id` | `作者.名称`，只用小写字母、数字和 `-`。上架后不能改 |
| `name` | 一个字符串，或者 `{"zh": …, "en": …, "ja": …}`；`ja` 不写就用英文 |
| `version` | `主.次.修`。修问题加第三位，加功能加第二位，旧设置不兼容加第一位 |
| `api` | 用到的接口版本，现在是 `1.0` |
| `minHarken` | 最低 Harken 版本 |
| `uses` | 会用到什么，安装前会给用户看：`system-audio`、`microphone`、`export`、`library`、`player`、`network`、`programs` |
| `panel` | `dock`（left、right、top、bottom）、`width`、`height`、`minWidth`、`minHeight`，按 100% 缩放写 |
| `settings` | 设置里的每一行，`type` 见下表；显示在「设置 → 插件」里这个插件的卡片上 |

| 设置类型 | 显示成 |
| --- | --- |
| `choice` | 下拉，选项写在 `options` |
| `dynamic` | 下拉，选项由插件的 `setting_option` 现场给，例如声卡列表 |
| `number` | 减号、可以直接输入的数字、加号；写 `min`、`max`、`step`、`unit`。`options` 里可以放一项，显示成旁边的按钮，选了它就不用数字，例如「连续录制」 |
| `folder` | 文件夹；`default` 写 `export`（导出目录，不写就是它）或 `library`（当前素材库旁边）。第一个 `export` 就是用户选的导出目录 |
| `info` | 一行只读文字，由 `setting_text` 给 |

## 能向 Harken 要什么

用 `get_capability` 按名字取，拿不到时返回空。名字里的数字是版本：行为要变就出新编号，旧编号继续能用。

| 能力 | 用来 | 要在 `uses` 里写 |
| --- | --- | --- |
| `harken.look/1` | 主题颜色、当前语言、自己的文案 | |
| `harken.canvas/1` | 画矩形、线、圆、文字（可自动换行）、图片、按钮、可点区域 | |
| `harken.input/1` | 指针、滚轮、修饰键、Esc | |
| `harken.menu/1` | 右键菜单、确认框 | |
| `harken.settings/1` | 读写自己的设置，打开自己的设置 | |
| `harken.files/1` | 自己的数据目录；导出目录和保存对话框 | 后两项要 `export` |
| `harken.drag/1` | 左键把文件拖到别的程序，Harken 照用户的设置收起；右键在 Harken 里面拖到主波形、素材列表、播放列表 | 拖文件要 `export` |
| `harken.spectrogram/1` | 跟主波形一样的声谱，可在任意线程用 | |
| `harken.library/1` | 当前素材库、加入文件、播放列表 | `library` |
| `harken.player/1` | 放进主波形、当前文件、输出设备 | `player` |

没有你要的能力？先在 Harken 里补，以后所有插件都能用。不要绕过接口去读 Harken 的内部数据。

完整的例子看 [Harken Loopback](../plugins/loopback/README.md)：录音线程、声谱、拖放、未保存时询问都用到了。

## 几条一定要知道的

- 除了头文件里写明「any thread」的，所有调用都只能在 Harken 调你的那个线程里做。慢的事放自己的线程，在 `tick` 里收结果。
- `destroy` 返回前，自己的线程都要结束。
- 画面板时给的区域已经离边框 12px，内容直接贴着区域画，不要再加外边距。
- 用户关掉面板时会调 `panel_closed`，该停的在这里停。切到同一格的别的标签不算关。
- 有没保存的东西，在 `stop` 里用 `confirm` 问用户，等回答时返回 `HK_STOP_WAIT`。没问过用户就拒绝停止不算数；不说话拖着超过 10 秒会被直接停掉。
- 绘制时崩溃只停这个插件。自己的线程崩溃会让 Harken 一起退出，下次启动不再加载它。

## 检查

```powershell
python sdk/tools/check_plugin.py plugins/my-plugin --package <插件包> --runner <HarkenPluginCheck.exe>
```

每条标准给出 `PASS`、`FAIL` 或 `LOOK`（要人看）。`HarkenPluginCheck` 用 Harken 真正的加载代码把插件跑起来量耗时、看残留、看文字有没有被截断，在本仓库里用 `cmake --build <构建目录> --target HarkenPluginCheck` 编出来。

| 编号 | 标准 |
| --- | --- |
| U1 | 只用 Harken 给的控件，不自己开窗口 |
| U2 | 三种语言齐全 |
| U3 | 100%、150%、200% 缩放和最小尺寸下，文字都不被截断 |
| B1 | 用户点了才干活 |
| B2 | 关掉就完全停下，没保存先问 |
| B3 | 只写自己的数据目录和用户选的导出目录 |
| B4 | 录音、联网、启动程序、读写素材都写进 `uses` |
| B5 | 出错时一句原因、一个下一步 |
| B6 | 卸载后用户的文件还在 |
| P1 | 加载不超过 100 毫秒，每帧不超过 2 毫秒，隐藏时几乎不花时间 |
| P2 | 反复启停 50 次没有残留 |
| P3 | 慢的事在后台做，能取消 |
| S1 | 不包含 Harken 源码和 ImGui |
| S2 | 只有一个 DLL，运行库编进去，只依赖 Windows 自带的库 |
| S3 | 文件名只用英文、数字和 `-_.`，最多 64 个文件 |
| S4 | 别人的代码写进 `NOTICE`，许可允许分发 |

新插件收不收，看三条：大多数人用不到、边界清楚、源码能看。需要大量读写 Harken 内部状态的功能应该直接做进 Harken。
