# Windows / macOS 平台差异清单

Harken Search 的界面（`src/main.cpp`）两端共用，但每帧要做什么、退出时收什么尾，Windows 写在
`src/WindowsMain.cpp` 的 `WinMain`，macOS 写在 `src/platform/macos_app_host.mm`。两端都能编译通过，
不代表 Windows 新加的一步 Mac 也做了。这份清单和检查就是为了把这类差异拦在合并前。

- 清单：`docs/platform/platform-parity-ledger.json`
- 检查：`python tools/platform_parity_check.py`（`--summary` 看各类数量，`--inventory` 列出当前全部差异）
- 测试：`python -m pytest -q tests/test_platform_parity_check.py`
- CI：`Harken Search / build and test`（Windows）和 `Harken Search / macOS build and test` 两个必过检查都会跑

## 查什么

| 类别 | 意思 |
| --- | --- |
| `frame-loop-call` | `WinMain` 主循环和退出流程里的调用，在 Mac 编译的代码里找不到调用处。只有定义、写在注释或字符串里、或只在 `#ifdef _WIN32` 里调用的，都不算 Mac 接上了。 |
| `windows-only-block` | `src/` 下 `#ifdef _WIN32` / `#ifndef __APPLE__`（含 `defined(_WIN32) && …` 这类一定只在 Windows 编译的组合条件）且没有 `#else` 的代码块。 |
| `mac-stub` | Mac 正式版编译进去的空实现：CMake 里只在 Apple 分支加入（直接写或经 `set(变量 …)` 再 `${变量}` 引用）的 `*Stub.cpp` / `*_unsupported.cpp`，或两端都加入但文件内 `#ifndef _WIN32` 的空实现。 |

这是文本扫描，不是编译器：它能确定「Mac 代码里有没有这一步」，不能证明 Mac 每帧都真的执行到。

## 每一项必须判定

清单每项都写 `feature`（用户看得懂的功能名）和一个 `status`，没有「未知」：

| status | 要写 | 例子 |
| --- | --- | --- |
| `aligned` | `mac`：Mac 在哪里做了同一件事；主循环类再写 `macSymbol`（Mac 上做同一件事的调用名，检查会核对它还在） | 文件夹监视：Mac 用 FSEvents |
| `mac-not-needed` | `reason`：为什么 Mac 不需要 | Win32 消息循环、注册表、安装器、只在诊断构建里的测试工具 |
| `pending` | `card`：补齐它的任务卡号 | 封面预取 → `REQ-20261221-SHARED-FRAME-LOOP` |

## CI 变红时怎么办

报错会写出类别、位置和功能说明。三选一：

1. 在 Mac 上接上同一步（优先改共用代码，不为 Mac 另写一套）。接上后如果清单里还挂着 `pending`，检查会提示删掉那一项。
2. 确实是 Windows 专属：在清单里加一项 `mac-not-needed`，写清原因。
3. Mac 暂时做不了：建卡，在清单里加一项 `pending` 写卡号。

清单项不再对应任何代码（代码删了、代码块第一行改了）时也会报错：删掉或按新的 `key` 更新。
`windows-only-block` 的 `key` 是「文件|代码块第一行|同文件同样第一行的序号」，改了代码块第一行就要同步改 key。

首次盘点（2026-12-21，基线 `c7b79408`）：244 项，对齐 35、Mac 不需要 107、待补 102（22 张卡）。
