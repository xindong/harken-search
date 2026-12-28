---
name: harken-1to1
description: Harken Search 一消一的仓库层补充：本项目参数（Windows/Mac 两条线、看板绑定、构建与测试）、比 QV 规则更严的本地要求、踩过的坑。不复制 QV 规则正文；执行以当轮 Service 规则和各机提示词为准。
extends: cuevi-one-in-one-out
base: 13fb21d1
---

# Harken Search 一消一（仓库层补充）

本页只写**这个仓库的落地细节**。QV 的流程规则不在这里复制，运行时从 Service 读。

## 1. 基础规则（读接口，不抄正文）

- 每轮取当轮一消一规则：`GET /v1/workflow-rules/one-in-one-out`，或插件 `cuevi_workflow_rule`（它不回退插件缓存）。
- 操作手法按插件技能 `cuevi-one-in-one-out`；本页只补 Harken 差异。
- 本页与规则冲突时**规则赢**；本页只能在规则之上加更严的、这个仓库专属的要求。
- 验收收尾走 `harken-card-closeout`；正式发布走 `harken-release`；建卡走 `harken-record`。

## 2. 本项目参数

- 仓库 `xindong/harken-search`，基线一律 `origin/qa/current`；不在主检出改产品文件。
- **项目/看板绑定读本机 `.cuevi/project.json`**：Windows 机和 Mac 机绑定的是不同 Cuevi 项目，不要写死 project_id，也不要跨线领卡。
- Windows 线：卡目录 `<本机临时目录>/harken-<卡号>`；多台机并行开卡前 fresh 回读 `activeSessions`，撞 `409` 就换下一张，不抢不接管。
- Mac 线（同一个 Git 仓库）：卡目录 `<本机工作区>/harken-mac-<卡号>`，分支 `mac/<卡号>`，**只领卡号以 `MAC-` 开头的卡**。
- 证据目录：`<证据根>/<卡号>/`（日志、截图、GIF/录屏、报告、session 回执），临时材料 7 天。

构建与测试：

```powershell
# Windows
cmake -S . -B build_debug -G "Visual Studio 17 2022" -A x64
cmake --build build_debug --config Debug --target HarkenSearch -- /m
ctest --test-dir build_debug -C Debug --output-on-failure
```

```bash
# macOS（arm64 Debug）
cmake -S . -B build_debug_arm64 -DCMAKE_BUILD_TYPE=Debug
cmake --build build_debug_arm64 --target HarkenSearch -j
ctest --test-dir build_debug_arm64 --output-on-failure
```

- 行为测试目标多是 `EXCLUDE_FROM_ALL`，整套构建不会带上：先 `--target Test<名字>`，再 `-R <名字>`。
- 改界面、布局、听感时这一步不能省。

## 3. 本项目比通用规则更严的地方

以下是 Harken 自己的验收口径，在 QV 规则之上再加严，不放松任何一条：

- **送验前（开发中 → 待验收）**：commit 到本卡分支 → push 本卡分支到 origin → 开 PR 到 `qa/current` → 过门禁 `python tools/pre_qa_gate.py <PR号> <候选完整SHA>`（退出码 0 才送验）。四件缺一不许送验；候选 SHA 要在此刻固定，验收回执的 `candidateSha` 靠它。旧规矩「不提交、不推送、不自行合并」已作废。
- **合并前**：必须有已通过必过检查的 PR 开到 `qa/current`，并把 PR 号与候选 SHA 回填卡片。
- **证据**：本机产出且可回读；先写口径（输入、命令、期望输出、通过条件）再报数字；拿不到写「未验证」。
- **收尾链路**：正式验收登记好以后用一条命令走完，用法见 `docs/agent-methods/automated-delivery.md` 第 3 节。完整顺序是：传证据附件回读 id → `POST /pre-merge-acceptance`（ai 或 human）→ 合并 → 合并后复测（填 `verificationUri`/`verifiedAt`）→ `POST /complete-verified`（`evidenceUri=cuevi:attachment:<id>`，`candidateSha=acceptedCandidateSha`，`verifiedAt>=confirmedAt`）→ `POST /archive` → 回读 `done + archived`。
- **回填**：PR 号用 `POST /v1/work-items/<卡号>/pull-request` 上报，候选 SHA 进 `POST /v1/progress` 的 `commitsOrArtifacts`，写完回读。
- **Windows 唯一例外**：用户能看见的界面/前端变化走人工 QA（同一候选包 + SHA-256、自包含 HTML 报告、真机截图或 ≥15fps 录屏，写清只看哪几项）；用户确认后 `method=human` 必须带 `confirmationRef` 与 `confirmationQuote`。纯后台、数据、性能类改动不需要人验。

- 视觉或听感卡：明暗两套配色都要实际可读；关键检查点另附 3 倍放大截图。
- 简单检查点默认用 GIF 展示（3–8 秒、约 15 fps、自动循环、≤15 MB）；多步流程、连续拖动滚动、需要判断时长或听感的，用原分辨率、**至少 15 fps** 的 MP4，听感必须保留实机声音。
- 送验证据四样：自包含单文件 HTML 报告、实机截图、候选包 + SHA-256、动图或录屏。少一样就只报进展，不送验。
- 需要同机复验的动作（双击本地脚本、打开本地测试库）只能作为补充，必须另附任何设备都能看的录屏或自包含截图，并注明「仅同机复验适用」。

## 4. 踩坑记录

- **占卡命令**必须单行、无反引号、无 `&` 调用、无嵌套引号，可执行文件绝对路径写在句首；包一层 `powershell -Command` 会被策略层判成无法解析而拒绝。
- 构建/测试输出先重定向到 `<证据根>/<卡号>/<用途>-<时间>.log`，再只取失败行与末尾汇总；不要整段读进上下文，同一基线不重复全量构建。
- 两台机（或三条线）并行时，`activeSessions` 是唯一权威占用来源；心跳旧的卡不等于可以接管。

## 5. 本机实际值（示例，不是规则）

换机器按实际改，不要把这里当规则引用：

- Windows A 机：临时目录 `E:/tmp/harken-<卡号>`，证据根 `D:/Harken-QA`
- Windows P18：临时目录 `D:/tmp/harken-<卡号>`，证据根 `D:/Harken-QA`
- Mac（MacBook Pro）：工作区 `/Users/search/Projects`，卡目录 `harken-mac-<卡号>`，证据根 `/Users/search/Harken-QA`

## 本仓库特殊设置

这一节才是 Harken 与通用规则不同的地方；除此之外不要另写流程。

- Windows/Mac 两条线的卡目录、构建命令、并行规则见本文第 2–4 节
