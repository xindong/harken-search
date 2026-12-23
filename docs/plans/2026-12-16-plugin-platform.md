# Harken 插件：底座与首个插件 Loopback

计划日期：2026-12-16，2026-12-17 开工。范围：先做 Windows；Mac 等 Windows 正式发布后另开卡。状态：2026-12-17 用户确认计划和预览，开工。

**制作流程：** 每个插件都走同一套 9 步，规则只在 Cuevi 蓝图「插件制作」（`harken-plugin`）维护，本文不复制。本文只写这一轮怎么把底座和 Loopback 做出来。

**要做到：** 小功能窗做成插件。需要的人从官网或设置里装，不需要的人看不到它。装、用、更新、停用、卸载都不用重启。第一个插件是 Harken Loopback。之后其他开发者写自己的插件，经过同一套检查和公司签名后，所有人都能装。

**这一轮不做：** Mac 和 Linux、付费插件、评分评论、未签名插件在正式版里运行、插件互相调用、把现有的批量编辑／标签浏览器等窗口搬成插件。

**为什么值得做：** 现在给主程序加一个小窗口，光 `src/main.cpp` 就要改 26 处（以 Loopback 内置版的改动统计）。底座做好后，再加插件时主程序改 0 处。

## 1. 用户会经历什么

这张表同时是验收清单。每条都用同一个候选包实跑，留截图或录屏。

| 编号 | 用户做什么 | 看到什么才算过 |
| --- | --- | --- |
| U1 | 打开官网「插件」页，点「下载」 | 拿到 `HarkenLoopback-<版本>-win-x64.harkenplugin`；页面写明版本、系统、需要的 Harken 版本 |
| U2 | 设置 → 插件 → 点「安装」 | 不重启；按钮变「打开」；「视图」菜单多一项 Harken Loopback，设置左栏不增加 |
| U3 | 双击下载的文件，或拖进 Harken 窗口，或点「从文件安装…」 | 三种入口都到同一个确认框，写明名称、版本、发布者、会用到什么；装完结果与 U2 相同。双击会先出现 Windows 的管理员确认，跟平时打开 Harken 一样 |
| U4 | 打开面板，录制、框选、拖走 | 选区里任意高度左拖进 REAPER，Harken 照主波形的设置收起；右拖进主波形、素材库、播放列表，没有选区时是整段；四个去向都成功 |
| U5 | 点面板齿轮 | 打开「插件」页，Loopback 的设置已在它的卡片里展开；录制模式、来源、显示互不覆盖，旧设置不丢 |
| U6 | 关掉开关 | 面板、菜单项、设置一起消失；有没保存的录音先问；再打开时回到原来的停靠位置 |
| U7 | 点「更新到 x.y.z」 | 不重启换成新版，设置和位置不变；正在录制时先确认 |
| U8 | 点「卸载」 | 插件立即从列表移出；插件文件在下次启动时删除（旧 DLL 运行中不卸载，见第 2 节）；导出的 WAV 和设置保留；重装后设置还在 |
| U9 | Harken 自己升级 | 升级照常成功；已装插件继续可用，不需要重装 |
| U10 | Harken 版本太低 | 不加载，写「需要 Harken x.y.z」，给「更新 Harken」 |
| U11 | 安装包下载不全或被改过 | 不安装，写「文件不完整或被改动过」；原来装好的版本不受影响。已装好的文件后来损坏，则停用并给「重新安装」 |
| U12 | 断网 | 已装的照用；可安装列表写「无法连接」，给「重试」 |
| U13 | 插件崩过一次 | 下次启动不再加载它，写「上次运行出错，已停用」，给「重新启用」；其他功能正常 |
| U14 | 某个版本被撤回 | 停用该版本，写「此版本已撤回」，有新版就给更新按钮 |
| U15 | 完全不装插件 | 只多一个「插件」设置页；启动到首帧的耗时和空闲内存与改动前同机对照，各跑 5 次，中位数差不超过两组自身波动 |
| D1 | 开发者复制模板并编译 | 得到能在开发版 Harken 里加载的包，卡片标「未签名」；正式版拒绝同一个包 |
| D2 | 开发者提交 | 自动检查给出通过或具体哪条不过；通过并签名后出现在所有人的列表里 |

界面基准：所有插件共用设置里的「插件」一页，一个插件一张卡片，沿用 DAW 集成页的样子；它自己的设置、作者和卸载在卡片里展开。官网沿用「主题」页的网格和详情。界面只放名称、版本、状态、按钮和出错原因，不加功能介绍。全流程预览随卡片附件保存。

## 2. 定下来的做法

**插件是一个 DLL，跑在 Harken 进程里，只通过纯 C 接口说话。** 接口照音频插件标准 CLAP 的思路：宿主给一张函数表，插件按名字查能力，结构体带长度，只增不改。这样主程序可以随便重构、换 ImGui 版本，旧插件不用重编。

**插件不碰 ImGui，也不碰主程序源码。** 画面由主程序代画，主题、字体、缩放、语言自动跟随。检查脚本禁止 `plugins/` 包含 `src/` 或 `imgui` 头文件。

**只加载公司签名的插件。** `resources/HarkenSearch.manifest` 要求管理员权限，插件进来就有同样的权限，所以正式版没有「允许未签名」开关。安装时和每次加载时都验：先验 `files.json` 的 Ed25519 签名，再核对每个文件的 SHA-256；校验期间占住文件句柄，防止中途被换。DLL 另做公司代码签名。

**装在 `%ProgramData%/HarkenSearchPlugins/<id>/<版本>-<内容指纹>/`，不放安装目录，也不跟更新器共用 `HarkenSearch` 文件夹。** 更新器会逐个检查安装目录里的文件：有一个文件名带中文、`~` 或保留名，或者总数超过 4096，Harken 自己的更新就整个被拒绝（`ExistingInventory`、`normalizeRelativeInstallPath`）。放到外面两边互不影响。目录只许管理员写，复用更新器收紧目录权限的现成做法；主程序已有管理员权限，安装时不再弹系统确认。卸载 Harken 时由安装器清掉。没有公司钥匙的构建（开发版、试用版）用 `HarkenSearchPlugins-dev/`，不会混进正式版。

**安装是先备好再切换。** 解压到同一目录下的 `.staging/`，全部校验通过才整目录改名成正式版本。中途断电只留下临时目录，下次启动清掉。

**更新不用重启。** 新版本装在新目录，先让旧实例停下并销毁，再加载新的。旧 DLL 留在内存里不卸载（避免后台线程还在收尾时崩溃），旧目录下次启动时删除。

**崩溃的处理有边界。** 界面线程里调用插件时接住异常，当场停用，主程序继续。插件自己的后台线程崩溃时，Harken 会跟着退出；现有崩溃处理已经能认出是哪个模块，补写一个标记，下次启动停用它。要做到完全不受影响需要独立进程，停靠、拖放和绘制都要跨进程重做，这一轮不做。

**插件包不在主仓发 GitHub Release。** `tools/release_update.py` 发布主程序时会核对主仓的 `releases/latest`，插件发布会把这个指针顶掉。包和目录只放公司下载域名下的 `plugins/`。

**兼容规则**

- 插件写明用的接口版本和最低 Harken 版本；主程序按这两项决定能不能装，不靠猜。
- 能力名带版本号，例如 `harken.canvas/1`。要改行为就新增 `/2`，`/1` 保留到目录里没有插件再用它为止。
- 每次主程序构建都要加载一遍目录里所有已上架的旧包，加载失败就不许合入。

## 3. 接口 v1

入口只有一个函数。完整头文件是底座卡的第一个产出。

```c
typedef struct HkHost HkHost;
typedef struct HkPlugin HkPlugin;
typedef struct { uint32_t size; float x, y, w, h, scale; uint64_t frame; } HkPanelFrame;

typedef struct {
    uint32_t size, api_major, api_minor;
    const HkHost *host;
    const void *(*get_capability)(const HkHost *, const char *id); /* "harken.canvas/1" */
    void (*log)(const HkHost *, int level, const char *utf8);       /* 任意线程 */
} HkHostApi;

typedef struct {
    uint32_t size;
    HkPlugin *(*create)(const HkHostApi *);
    void (*destroy)(HkPlugin *);
    void (*draw_panel)(HkPlugin *, const HkPanelFrame *);
    void (*tick)(HkPlugin *);                 /* 每帧一次，面板隐藏时也调用 */
    int  (*stop)(HkPlugin *, int reason);     /* 0 已停；1 还有没保存的内容，由插件询问 */
    void (*setting_changed)(HkPlugin *, const char *key, const char *value);
    void (*dropped)(HkPlugin *, int target, int64_t target_id);
} HkPluginApi;

const HkPluginApi *harken_plugin_entry(uint32_t host_major, uint32_t host_minor);
```

除写明「任意线程」的函数外，都只在界面线程调用。第一版只开 Loopback 真正用到的 10 组能力：

| 能力 | 提供什么 | 替换 Loopback 内置版里的什么 |
| --- | --- | --- |
| `canvas/1` | 批量矩形、线、圆、文字、图标按钮、图片、裁剪、悬停提示 | 8 种 `ImDrawList` 调用、录制和齿轮按钮、声谱贴图 |
| `input/1` | 指针、按键、滚轮、Shift、Esc、起拖距离 | `ImGui::Is*`、`GetIO` |
| `menu/1` | 右键菜单、子菜单、确认框 | 选区菜单、未保存确认 |
| `settings/1` | 读写自己的设置、打开自己的设置、动态选项 | `AppSettings` 的 4 个字段和 7 行设置 |
| `drag/1` | 左键拖出文件，收起 Harken 的时机跟主波形一样；右键在 Harken 里面拖；跟手小卡、落点提示 | `StartPreparedWaveformDrag`、`AudioDragCard` |
| `library/1` | 当前库、导入文件、列出播放列表、加入播放列表 | `addExplicitLibraryFile`、`addManyToPlaylist` 等 |
| `player/1` | 载入主波形（可不自动播）、当前文件、输出设备名、波形纵向倍数 | `loadFileAsync` 等 |
| `spectrogram/1` | 按主波形同一套频率映射和颜色出声谱列，任意线程 | `SpectrogramColumnRenderer` |
| `files/1` | 插件数据目录、默认导出目录、保存和选目录对话框 | `LoopbackExportFolder`、文件对话框 |
| `look/1` | 语义颜色、语言、缩放 | `ImGuiCol_*`、28 条界面文案 |

**插件包** 是 ZIP，内含 `plugin.json`、一个 DLL、`locale/{zh,en,ja}.json`、`LICENSE`、`NOTICE`、`files.json`、`files.json.sig`。打包时检查：文件名只用英文、数字和 `-_.`，最多 64 个文件，DLL 静态链接运行库、只依赖系统自带 DLL。

```json
{
  "schema": 1, "id": "harken.loopback", "version": "1.0.0",
  "name": { "zh": "Harken Loopback", "en": "Harken Loopback" },
  "author": "HarkenDeveloper-zhongziyu",
  "api": "1.0", "minHarken": "1.0.49",
  "platforms": { "win-x64": "win-x64/HarkenLoopback.dll" },
  "uses": ["system-audio", "export", "library", "playlist", "player"],
  "panel": { "dock": "bottom", "height": 188, "minWidth": 240, "minHeight": 130 }
}
```

**上架目录** 是 `plugins/catalog-win-x64.json` 加 `.sig`，列出每个插件的各个版本、下载地址、大小、SHA-256、中英文更新内容和是否撤回。沿用现有更新签名的钥匙，`product` 写 `harken-plugins`，与主程序更新清单互不通用。主程序记住见过的最新发布时间，不接受更旧的目录。应用和官网读同一份目录，上架一次两边都更新。

面板标识用 `mod-plugin-<id>`：停靠布局只认 `mod-` 开头，标签组存档用 `; @ : ,` 做分隔，标识里不能出现这四个字符。

## 4. 文件

| 位置 | 内容 |
| --- | --- |
| `sdk/include/harken_plugin.h` | 唯一的公开接口 |
| `sdk/template/`、`sdk/tools/{new,pack,check}_plugin.py`、`sdk/README.md` | 模板、三个制作工具、使用说明 |
| `src/plugins/PluginManifest.*` | 读和校验 `plugin.json`、`files.json` |
| `src/plugins/PluginPackage.*` | 解包，核对签名与每个文件的哈希，复用 `src/ed25519` |
| `src/plugins/PluginStore.*` | 安装、卸载、版本目录、断电恢复 |
| `src/plugins/PluginCatalog.*` | 目录解析，判断可装、可更新、已撤回 |
| `src/plugins/PluginHost.*`、`PluginHostApi.cpp` | 加载、启停、异常停用、10 组能力 |
| `src/PluginWorkspace.inl` | 主程序这一侧：停靠登记表、安装确认框、拖放落点、插件要用的素材库和播放 |
| `src/platform/plugin_module*` | Windows 加载 DLL：只用完整路径，依赖只从 System32 找 |
| `src/SettingsPluginsPage.inl` | 设置里的「插件」页 |
| `plugins/loopback/` | Loopback 源码、文案、图标、清单 |
| `tests/plugins/` | 单元测试，以及一个按设置演各种毛病的测试插件 |
| `tools/plugin_check/` | `HarkenPluginCheck`：用真正的加载代码跑插件并量数，给检查脚本用 |
| `tools/qa_plugins*.py` | 在独立桌面的真实窗口里走完安装到卸载，以及各种出错情况 |

要改的现有文件：`src/main.cpp`（上面说的 26 处改为读登记表）、`src/WindowsMain.cpp`（打开插件包、崩溃标记）、`src/DockTabGroups.h`、`src/DockHitTest.h`、`src/SettingsCatalog.h`、`src/SettingsDialog.inl`、`src/SettingsDialogState.h`、`src/AppState.h`、`src/update/UpdateCheckHttpsTransport.cpp` 和 `src/platform/update_http_transport.cpp`（下载白名单加插件目录）、`installer/HarkenSearch_Setup.iss`（卸载时清插件目录）、`locale/harken.ui.strings.json`、`CMakeLists.txt`、`tools/public_repo_manifest.py`（登记 `sdk`、`plugins` 两个新目录）、`.github/workflows/public-checks.yml`。

## 5. 分五张卡做

每张卡从最新 `origin/qa/current` 新建独立工作树和分支。用户一共验收两次：A、B 合成一个包验一次，C、D 合起来验一次完整流程。

### A. 插件底座

目标：能装、能停、能卸，坏插件伤不到主程序。用模板里的小样例验证，不依赖 Loopback。

- [ ] 写 `harken_plugin.h`，分别用 C 和 C++17 编译通过；写样例插件和 5 个坏样本：接口太旧、接口太新、绘制时崩溃、拒绝停止、文件被改一个字节。
- [ ] 写三个制作工具：`new_plugin.py` 从模板生成、`pack_plugin.py` 打包签名、`check_plugin.py` 按标准编号检查。样例插件用它们做出来，Loopback 是第一个完整走 9 步的插件。
- [ ] `plugin.json` 没写的能力，插件向主程序要时拿到空值（标准 B4）。
- [ ] 先写失败测试，再做清单、信任、安装目录三个模块。覆盖：缺字段、路径带 `..`、签名不对、哈希不对、解压到一半、同版本重装、降级、正在使用时更新、目录不可写。
- [ ] 做加载与启停。每个坏样本都只影响自己；绘制崩溃后主程序还能继续搜索和播放。
- [ ] 把 `main.cpp` 的固定列表改成读登记表。现有 11 个停靠窗口的停靠、浮动、拖动、重启恢复与改动前一致；插件不在时布局自动收起空位，装回后回到原位置。
- [ ] 做「插件」设置页和文件安装确认框，中英日文案齐全，100% 与 150% 缩放不截字。
- [ ] 关联 `.harkenplugin`：Harken 没开、已开、已最小化三种情况双击都到确认框。命令行和已开实例两条入口现在都把收到的文件当音频播放，要先分流。

通过：`ctest -R "^Plugin"` 全过；原有 `DockLayoutTree`、`DockHitTest`、`PreferenceDraft`、`SettingsFileAtomicSave` 通过；U3、U6、U8、U10、U11、U13、U15 用样例插件走通。

### B. Loopback 变成第一个插件

前置：给 Loopback 内置版（REQ-20261216-HARKEN-LOOPBACK-WIN）的当前代码做一份只读快照，记下哈希和对应试用包，作为对照基准；不改那张卡的文件和分支。内置版不合进主程序，避免用户先看到内置、升级后又消失。

- [ ] 采集、历史、导出三部分约 875 行搬到 `plugins/loopback/`，逻辑不改，原 `TestLoopback` 不改断言直接通过。它们依赖的音频文件读写、文字编码、miniaudio 三份小工具源码列入检查白名单，编进插件；E 阶段移到 `sdk/support/`，主程序和插件共用一份。
- [ ] 面板约 1,000 行改用 10 组能力。过程中发现缺能力就回 A 补接口，不允许绕过。
- [ ] 主波形、声谱共用的改动（拖出手势、小卡落点、声谱渲染）留在主程序，由能力接口提供。
- [ ] 首次加载时把试用版已有的 4 项设置带过来。
- [ ] 与基准包对照：同一段合成输入导出的 WAV 逐字节一致；同一串操作读回的录制、选区、缩放、显示模式一致；面板可见录制时平均帧耗时不高于基准包的 105%。
- [ ] 补齐内置版还没验证的四项：真实拖进 REAPER 音轨、录制中拔掉设备、磁盘空间不足、带声音的完整操作录屏。

通过：U3 到 U6、U8 用插件包走通。交付一个能打开正式素材库的试用包、插件包、SHA-256、单文件报告和测法。**用户第一次验收。**

### C. 签名、上架、应用内更新

- [ ] 发布工具增加插件的准备、演练、上架、撤回四个动作，复用现有签名、上传和回执；先传包，最后才换目录。
- [ ] 应用读取目录，支持一键安装、更新、重试、撤回。检查频率跟主程序更新一致，不弹窗，不自动装。
- [ ] 合入检查加上「加载所有已上架旧包」。
- [ ] 用测试钥匙和本地镜像演练：1.0.0 安装、更新到 1.0.1、撤回 1.0.1、回到 1.0.0；中途断网和断电各一次。
- [ ] 装着插件升级 Harken：用 `tools/prepare_local_update_demo.py` 在本机演练一次完整升级和一次失败回退，插件前后都能用。

通过：U2、U7、U9、U12、U14 走通；演练期间线上文件零改动。需要人：公司签名要内网或 VPN 登录。

### D. 官网「插件」页

在官网仓库自己的工作区和看板做，不混进本仓库。

- [ ] 复用主题页的网格、搜索和详情；中英文各一页，导航加「插件」。
- [ ] 下载按钮运行时读取签名目录，取不到就写「暂不可用」，不写死版本。
- [ ] 配图用 Loopback 正式候选的实拍图。安装指南三步：下载、双击、安装。
- [ ] 手机、平板、桌面三种宽度检查；下载文件的哈希与目录一致。

通过：U1 走通。**用户第二次验收：从官网预览页下载开始，把安装、使用、更新、卸载完整走一遍。** 同意后才发布。

### E. 给其他开发者用的工具包

- [ ] 外部仓库也能用：只拿 `sdk/` 就能生成、编译、检查、打包，照 `sdk/README.md` 走一遍，不看主程序源码。
- [ ] 提供一份可复用的 GitHub 工作流，其他仓库提交时跑同一个检查命令。
- [ ] 补「当前选中的素材」能力 `selection/1`，用它做第二个插件「导出清单」（处理类），完整走一遍 9 步，证明接口不是只为 Loopback 定做的。
- [ ] 写清上架条件：大多数人用不到、边界清楚、源码可审。需要读写大量主程序状态的功能留在主程序里。

通过：D1、D2 走通。之后 Loopback 以外的插件可以放在开发者自己的仓库。

Windows 正式发布后，在 Mac 项目开跟进卡：插件底座和 Loopback 的 Mac 采集分开做，`platforms` 加 `mac-arm64`，接口不变。

## 6. 顺序

A → B → C → E，后一张挂对前一张的依赖，自动派工不会提前拿走。D 在 C 定下目录格式后再到官网看板建卡。A、B 都不等别的卡：B 用快照做基准。

| 卡 | AI 动手时间 | 等什么 |
| --- | --- | --- |
| A 插件底座和制作工具 | 约 3.5 小时 | 无 |
| B Loopback 插件 | 约 2.5 小时 | 做完后用户第一次验收 |
| C 签名、上架、更新 | 约 2 小时 | 公司签名登录 |
| D 官网插件页 | 约 1.5 小时 | 用户第二次验收 |
| E 开发者工具包和第二个插件 | 约 2 小时 | 无 |

依据：Loopback 内置版 2026-12-16 用 3.6 小时出了 3 个可试用包；同机编译 `main.cpp` 58 秒、链接 5 秒；合入必检最近 14 次成功记录每次 6 到 14 分钟。时间不含等人和排队。

和别的卡的冲突：REQ-20261215-REAPER-PROJECT-LIBRARY 也在改 `main.cpp`、`WindowsMain.cpp`、`CMakeLists.txt` 和文案文件。A 的逻辑尽量放新文件，`main.cpp` 只改列表；合入前基于最新 `qa/current` 重新跑停靠和设置测试。

## 7. 风险和对策

| 风险 | 对策 | 什么时候知道 |
| --- | --- | --- |
| 接口为 Loopback 量身定做，别人用不上 | E 用第二个无关插件验证，之前不承诺对外稳定 | E |
| 绘制隔了一层变慢 | 矩形批量提交；超过基准包 105% 就先优化再送验 | B |
| 杀毒软件拦 DLL | 用签过名的真实包在干净 Windows 上装一次 | C |
| 停靠改动影响现有 11 个窗口 | 改列表前先固定现有行为的测试 | A |
| 插件拖累 Harken 自己的更新 | 插件不放安装目录；装着插件演练升级和回退 | C |
| 功能都变插件，反而更碎 | 只收大多数人用不到、边界清楚的功能 | 长期 |

## 8. 上线和撤回

发布要用户对这一版单独说「发布」。带插件页的 Harken 版本号暂按 1.0.49 写，以发布时实际未占用的号为准。

1. 上传插件包，先不进目录。
2. 发布带插件页的 Harken，安装包、更新公告、说明书一起交付；说明书加「安装插件」和「Loopback」两节。
3. 发布插件目录。
4. 官网「插件」页上线。
5. 在没装过的电脑上按 U1 到 U8 从头走一遍，回读版本、哈希和签名者。

公开发布前还差一件公司流程：隐私政策补一句「Loopback 只在按下录制后录电脑播放的声音，只存本机，不上传」，由法务确认。没确认前不影响开发和试用。

撤回：把目录里该版本标成已撤回并重新签名，应用下次检查时停用它，官网同步下架。已上传的包不删除、不覆盖。底座本身有问题时，按主程序的正常流程发新版本。
