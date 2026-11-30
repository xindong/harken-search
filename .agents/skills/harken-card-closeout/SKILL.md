---
name: harken-card-closeout
description: 用户在本卡会话输入 /harken-card-closeout、说「走收尾流程」或确认「这版通过」时使用。这条命令本身就是当前卡、当前 QA 轮次候选的人工验收通过，也是整条收尾授权：合入 qa/current、删本地与远端分支、结卡 done、归档 Cuevi 卡片，并补一张 Mac 跟进卡。一轮走完，不回头再要确认。只在本仓库任务里生效；不用于开发自验、委托 AI 验收或正式发布。
extends: cuevi-acceptance-closeout
base: 9349cfe6
---

> **默认回落到 QV 规则。** 本页只写 Harken 特有细节。手动启动本阶段时先读 `GET /v1/workflow-rules/one-in-one-out`（或插件 `cuevi_workflow_rule`）；这里没写的步骤一律按 QV 规则正文执行，冲突时规则赢，本页只能更严、不能放松。 操作手法按插件技能 `cuevi-acceptance-closeout`。

# Harken Search 卡片收尾

本页属于 Harken Search 仓库，只在本仓库的任务里生效。它补充 Cuevi 收尾技能里的「项目专属」部分——分支、路径、命令、保留期只对 Harken Search 有效，不得套用到其他项目。收尾门槛、校验与归档入口一律以 Cuevi 当前规则和收尾校验为准，本页不替代。

顺序沿用 2026-11-24 22:01 确认的清理先于 `done`，并以当前 Cuevi 校验为准。收尾不授权正式发布。

## 0. 这条命令就是通过

用户输入本技能（或说「走收尾流程」「这版通过」）＝ 当前卡、当前 QA 轮次候选的人工验收通过 + 收尾全链路授权，包含原样提交已验收补丁、推任务分支、开并合入 PR、清理、`done`、归档、开 Mac 卡。

- 不再问「是否通过」「要不要继续」「请再看新包」；卡或 QA 轮次没有通过记录时，直接用这句消息登记人工验收，不索要第二句确认。
- 卡号、目录、分支、候选自行定位：会话标题「工程名｜卡号｜描述」→ 卡目录 → 分支 → 卡上当前 QA 轮次候选或 PR 头。会话里完全推不出卡号时才问一句卡号，其余缺项自己补。
- 登记人工验收时用真实消息：`method=human`，`confirmationQuote` 保留命令或原话，`confirmationRef` 指向该消息，`packageSha256` 小写十六进制；候选、SHA、`confirmedAt`、证据附件逐字段与送达用户的那个包一致。用户是委托 AI 代验时按 Cuevi 的 AI 验评分册走，本技能不替用户通过。

## 1. 一轮走完的顺序

1. 定位并对齐：读卡 revision、时间线、活跃会话、PR，确认候选和本轮 QA 轮次；每次写卡前重读 revision。
2. 登记人工验收；只把已验收补丁原样提交到本卡分支，不夹带改动。
3. 合入 `qa/current`（PR、必检、审查线程 resolve、普通 merge）。
4. 合并后 `git fetch` 回读，本机主仓 `qa/current` 用 `--ff-only` 快进。
5. 最终集成版本复测；修复改了已验收行为就重新送 QA。
6. 清理：卡目录、本地分支、远端分支三条都要有实查「不存在」回读（见 §3）。
7. 收尾校验 → 只用校验返回的正式完成入口 → 回读可信完成事件与 `done`。
8. 归档（当前 revision + 幂等键）→ 回读 `archived=true` → 看板无结果实拍。
9. 补 Mac 卡 → 按固定格式汇报。

顺序固定：清理先于 `done`，`done` 之后才归档，归档后不再写卡。

## 2. 合入 qa/current

1. 把最新 `origin/qa/current` 合进本卡分支，保留验收候选为祖先。`git merge-tree --write-tree origin/qa/current <候选>` 可不切目录预判冲突。
2. 界面或布局改动：开 PR 前对照 CI 精确执行额外步骤（工作区样式边界、筛选器证据）。逐个 `cmake --build --target <受影响测试目标>`，因为 CI 不构建 `EXCLUDE_FROM_ALL` 的行为测试目标。
3. 向 `qa/current` 开 PR，不直推、不 force。两项必检（Harken Search / checks、Harken Search / build and test）通过；审查线程（含 Greptile）逐条回复并 resolve，未 resolve 时 PR 一直是 BLOCKED。用保留祖先的普通 merge；不用 `--delete-branch` 抢在复测和清理回读之前删分支。
4. 合入后 `git fetch`，回读远端与本机 `qa/current` 都包含候选和合并提交；再把本机主仓的 `qa/current` 快进到远端（`--ff-only`）。相邻卡可能在这期间再次快进 QA：记录本卡的 PR 合并 SHA 与验收源码 SHA，以两者都是祖先为准，不回退别人的卡。

## 3. 清理：删目录、删本地分支、删远端分支

先复测最终集成版；修复改变已验收行为时重送 QA。再确认工作树归属、未提交文件、未推送提交、占用与清理授权。先保存证据：验收材料、截图、报告、日志放到 `D:/Harken-QA/<卡号>-<用途>/`（保留 7 天），确认不在卡目录里；把属于本卡的忽略生成目录（`build_debug/`、`build_qa/`、`tools/__pycache__/` 等）移出，不手写递归删除。

三条都是本技能的交付物，缺一条不算收尾：卡目录、本地功能分支、远端功能分支。`done` 或归档都不替代删除回读，删除回读也不替代归档。

- **卡目录在 `E:/tmp/harken-<卡号>/`（P18 为 `D:/tmp/...`）：** 在卡目录外运行固定工具，先 `--dry-run` 看 HEAD，再 `--execute --expected-head <完整 HEAD>`：
  `py tools/remove_card_directory.py --workspace-root <卡目录的直属父目录> --card-name harken-<卡号> --card-prefix harken- --main-repository <本机主仓> --repository xindong/harken-search --feature-branch <分支> --dry-run`
  工具会移除 worktree、删本地和远端功能分支并 prune。`--card-prefix` 只去掉 `harken-`，剩下的必须与当前 Cuevi 卡号和功能分支身份逐字对应（包括现有 `BUG-`、`REQ-`、`TASK-` 等卡号）；`--repository` 用 owner/repo，集成分支不带 `origin/`。不用 `rm -rf`，不用 `git branch -D`；`-d` 删不掉说明没合干净，停下查。
- **会话自带的 `.cindy-worktrees/<名>/`：** 不在会话内删自己所在的目录。安全退出该目录后，从主仓或有权限的独立会话处理；通过 Cindy 的正式会话回收入口处理其管理的目录（会话归档与 Cuevi 卡片归档是两件事），本地分支在主仓侧用 `git branch -d`。回收未授权、不可用或仍被占用时，保留路径并停在 `done` 前，不强删、不手改 `.git/worktrees`。
- 回读：目录、worktree 登记、本地与远端分支确实不存在；已被合法清理过的用实查「不存在」证明，不重复删。
- 预检拒绝（脏工作树、未推送、仍被占用）时先解决再重跑：该原样提交的提交、该推的推、证据移出目录；不为通过预检删别人的改动，也不改工具参数或 `-D` 绕开。

## 4. 结卡与归档（Cuevi 不拦路）

按 Cuevi 收尾技能及其收尾校验执行；入口名以当前部署为准。人工验收卡在 `awaiting_qa` 时：附件 → 正式人工验收记录 → 合入、审查、最终复测、清理并回读 → 收尾校验 → 仅在校验返回该动作时提交完成（带 `acceptance` 与 `qaMerge`，两处 `acceptedCandidateSha` 一致，`verifiedAt` 晚于 `confirmedAt`）→ 回读可信完成事件及 `done` → 重新采集证据与 revision、校验归档 → 用新 revision 加幂等键提交归档 → 回读 `archived=true`。

- 不要先试 `awaiting_merge`（`awaiting_qa` 到它会 422）；不提前调用会直接写 `done` 的 AI 验收报告入口；不能把委托 AI 实测当作人工确认。
- Cuevi 自动刷新 PR 状态会推进 revision：先看时间线，同一候选且无新限制时，按当前 revision 刷新回执，不重做 Git 合并。归档前确认 PR 状态已回填 `merged`。
- 历史手改 `done` 或最新完成事件不可信时，不能补附件直接归档，也不能借旧入口、拖卡、取消或隐藏绕开；仅可使用已部署的正式恢复入口，缺失则保留真实状态并报告。
- 归档后回报必须带归档截图：在本卡所属项目的正常看板关闭「显示已归档」、清掉其他筛选，搜完整卡号，等结果稳定后实拍同一画面，项目名、完整卡号和无匹配结果清楚可见。文字回执或图片路径不算交付。

**Cuevi 不拦路。** 阶段门、revision 推进、422、收尾校验不通过、时间线缺事件、归档要新 revision，都不是取消收尾、跳过删分支或停在中间的理由。处理方式只有一条：按官方入口补齐缺的前置（证据、revision、幂等键、PR `merged` 回填、`acceptance`/`qaMerge` 字段），重新采集后立刻再调一次，同一轮做完。自己留下的占用或 stale 会话先用正式 `session end` 收掉再推进；别人的活跃会话不动。

仍然禁止：编造布尔值、时间戳、候选、证据或回执；直接改 stage / lifecycle / placement、拖卡、隐藏、取消来冒充满意完成；用旧入口或旁路绕过校验。校验卡住时整轮只做一件事——把真实缺项补齐，然后重试；不是把卡放下、也不是把对话交回给用户问要不要继续。

## 4b. 送验前先传证据（硬门槛）

推到 `awaiting_qa` 之前，必须把本次验收要用的证据**上传成卡内附件**，不是写在卡面上：

- 用 `POST /v1/work-items/<卡号>/attachments`，`role=evidence`，`mediaKind` 按文件类型（html 用 `file`，截图用 `image`，视频用 `video`，exe/zip 用 `file`）
- 至少一份 HTML 报告或截图；报告里引用的图片也要一起传，否则报告里是破图
- 传完回读：`GET /v1/attachments/<id>/content` 必须返回 200，且 `.html` 的 `content-type` 是 `text/html`
- 卡面只写附件名和结论，**不要只写 `D:/Harken-QA/...` 这种本机路径**——手机和其他电脑打不开
- 没传证据的卡不许推 `awaiting_qa`；确实只有纯后台数据的卡，把可重复命令、输出和退出码贴进卡面，再说明为何无附件

2026-11-28 的教训：11 张待验收卡里有 6 张没有任何证据附件，全部停在“卡面写了结论、文件在别人电脑上”的状态。

## 5. 补一张 Mac 卡

结卡前先看本次改动要不要 Mac 跟着做。动了用户看得见的功能或行为（界面、交互、搜索、播放、导入导出、设置项）就要开一张 Mac 对应卡。

**Mac 卡要落在 Cuevi 的 mac 版本工作区，也就是独立的 `Harken Search macOS` 项目（`project-5f21fc53-1ef4-48f5-9a09-ed34f72d9fbf`，看板 `board-702be56d-e9fb-4628-a755-27c582134568`），不是 Harken Search 项目。** Mac 是独立开发线，那边没有绑本仓库。

建卡落点很容易搞错：在本仓库会话里直接建卡，项目会默认成 Harken Search。要放到 mac 工作区，就得按那个 projectId 建，或在 mac 工作区里建；建完回读卡片的归属，发现落到 Harken Search 就停下，别顺手当完成。

- 标题写清来源：`[Mac] <本卡功能>`；正文写来源卡号、这次改了哪些行为、验收要看什么、参考的本卡候选 SHA。
- 纯 Windows 侧的（安装器、文件关联、Windows 凭据、系统集成、只在本机复现的性能问题）不开卡，在本卡备注里写一句「Mac 无需跟进」及原因。
- 只开卡：不替它开工、不建目录、不往本卡分支里塞东西；Mac 卡走它自己的流程。
- 卡号回写本卡的备注和汇报，否则下一轮没人知道 Mac 侧还欠什么。

## 汇报（固定）

```text
完成卡片：卡号＋标题；已完成／未完成
完成功能：实际实现并验证的功能
Cuevi 阶段：done / archived（revision）；归档看板截图：已附／缺（原因）
清理：本地目录（已删／保留及原因）；本地分支（已删／保留）；远端分支（已删／保留）；QA 材料位置与到期日（7 天）
Mac 跟进：新开的 Mac 卡号，或「Mac 无需跟进」＋原因
```

「Git 状态干净」不等于「已清理」，清理状态必须单独写；`archived=true` 不等于分支已删，两者分别回读。

## 停止条件（保留现场，写清卡点）

只有真实缺口才停：另一人或另一台电脑正在同卡上工作、工作树有他人或不明改动、必检或审查线程有无法解决的冲突、部署里没有该正式入口或服务不可用。

不因为「用户还没再确认」「Cuevi 回执不符合预期」「校验返回失败」停下——这些按 §0 和 §4 补齐后继续。不 force、不改保护规则、不替用户通过、不编回执。

## 不做

不合 `main`，不发布、补发或撤回；不清理别的卡或他人目录；不为「收尾」改验收结论。

## 本仓库特殊设置

这一节才是 Harken 与通用规则不同的地方；除此之外不要另写流程。

- 合入目标、必检项、保留期、清理口径见本文各节
