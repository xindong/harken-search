# macOS 用户数据目录对照

后续目录布局采用产品名 `HarkenSearch`（无空格），与 Windows 的产品目录一致。macOS 当前版本沿用 `ArisAudio`。下表记录当前行为与后续实现目标，目录切换和旧数据迁移由实现任务交付。

| Windows 当前路径 | macOS 当前路径 | macOS 目标路径 | 用途 |
| --- | --- | --- | --- |
| `%LOCALAPPDATA%\HarkenSearch\settings.ini` | `~/Library/Application Support/ArisAudio/settings.ini` | `~/Library/Application Support/HarkenSearch/settings/settings.ini` | 应用偏好。macOS 的 `imgui.ini` 随设置目录存放。 |
| `%LOCALAPPDATA%\HarkenSearch\Database\` | 布局初始化预建 `~/Library/Application Support/ArisAudio/Database/`。新建库界面的初始目录来自 `GetDefaultDbDirUtf8()`，当前为 `.`。`GetDefaultDbPathUtf8()` 另返回相对路径 `Auro/main.db`。 | `~/Library/Application Support/HarkenSearch/database/` | 应用管理的默认素材库及其 SQLite 附属文件。用户选择的库继续使用原路径。 |
| 常规启动成功挂库时配置 `<当前数据库文件所在目录>\Cache\`。文件播放器直接播放开场时跳过挂库，后续实际挂库时配置库旁缓存。普通切库未重设此路径。 | 布局初始化预建 `~/Library/Application Support/ArisAudio/Database/Cache/`。普通重开或切库后，可写库启用封面键写回，只读库停用写回。两种情况均未配置库旁的文件系统缓存路径。文件播放器快速挂载的入口仅在 Windows 启用。 | `~/Library/Application Support/HarkenSearch/cache/`，其中每个库使用各自的缓存空间 | 可再生成的封面缓存。按库区分可避免切库时串用封面。 |

目录切换时需保留已有设置、默认库和已登记的库路径。旧 `ArisAudio` 数据应保留到迁移成功可验证。实现需处理目标已存在及迁移中断的情况，避免覆盖或重复导入。用户自行选择的库保持原位，旧封面缓存可以重新生成。

## 预览隔离

表中的目标路径用于正式运行。预览使用 `PreviewIsolationRootUtf8()` 返回的隔离根，在根内分别使用 `settings/`、`database/`、`cache/`。预览入口需在创建或写入前校验目标路径。根缺失或目标越界时中止该操作。预览启动器还需把 `HOME` 和 `TMPDIR` 指向隔离环境。

当前 macOS 的 `PreviewIsolationAllowsDataPathUtf8()` 在隔离启用时要求根和目标为绝对路径，拒绝缺失的根和文件系统根。实测允许根内三个目标子目录，拒绝普通越界路径和可解析的越界符号链接。现行守卫对悬空符号链接的校验仍有缺口。实现目标布局时需确保路径解析失败也会中止写入。当前 `ResolveRoots()` 仍从 `HOME` 解析 Application Support，所以单独开启路径守卫不会重定向设置或默认库。

## 实现位置

- Windows 目录由 [`harken_user_data_layout.cpp`](../../src/platform/harken_user_data_layout.cpp) 解析，封面缓存由 [`WindowsMain.cpp`](../../src/WindowsMain.cpp) 随库设置。
- macOS 目录解析和预览守卫在 [`harken_user_data_layout_macos.cpp`](../../src/platform/harken_user_data_layout_macos.cpp)。[`macos_app_host.mm`](../../src/platform/macos_app_host.mm) 拼接设置文件路径，[`Utils.cpp`](../../src/Utils.cpp) 提供默认库路径，[`main.cpp`](../../src/main.cpp) 实现新建库与挂载流程。
