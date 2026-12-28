# Harken Search · 执行单元规则（Mac 线 / Windows 线）

这份文件是给**在本仓库目录里运行的自动化/会话**看的。开工前先读它；它和 Cuevi 服务端的一消一规则同时生效，冲突时以服务端规则为准、以本文件为补充。

Mac、Windows 每端同一时间一个工作会话；Windows 由另一个独立 AI 会话验收。

## 一、铁律：每张卡必须交出「可合并的候选」

只自验、不提交的卡合不了，等于没做完。任何一张卡在推 `awaiting_qa` / `awaiting_merge` 之前，必须四件齐全：

1. `git add -A && git commit`（在卡的独立工作树里）
2. `git push -u origin mac/<卡号>`
3. `gh pr create --base qa/current --head mac/<卡号> --title "<卡号>: <标题>" --body "<改了什么 / 怎么验的 / 证据路径>"`
4. 把 PR 号和 `git rev-parse HEAD`（候选 SHA）写回卡上：`POST /v1/progress` 的 `commitsOrArtifacts`，并 `POST /v1/work-items/{卡号}/pull-request` 上报

**四件缺一，不许推阶段。** 推上去也只会卡在待合入。

推 `awaiting_qa` 前再过门禁，两端同一条命令（macOS 上 `python` 写成 `python3`）：`python tools/pre_qa_gate.py <PR号> <候选完整SHA>`。退出码 0 才送验；2 是还不行，1 是没查成，都不能送。

## 二、证据

- 证据必须本机产出、可回读：命令、退出码、计数、截图/日志的绝对路径。
- 报数字先写口径（哪些目标、什么编译参数、跑的是全量还是定向）。
- 拿不到证据就写「未验证」和缺什么，不许用「已完成」「基本可用」代替。

## 三、收尾（验收通过后由验收线执行）

两端用同一条命令走完，停下后补齐缺项再运行同一条：`python tools/card_closeout.py <卡号> --session <占卡会话编号> --retest "<复测命令>"`。用法见 `docs/agent-methods/automated-delivery.md` 第 3 节，下面是它依次做的事和服务端要求。

合入 `qa/current`（开 PR 等必检）→ 最终复测 → 清理工作树与分支 → `complete-verified` → `archive`，回读到 `done + archived` 才算完成。

`complete-verified` 的字段要求（缺一个都会 422）：
`acceptance{method,result,packagePath,packageSha256,candidateSha,evidenceUri,confirmedAt}` +
`qaMerge{localQaSha,remoteQaSha,acceptedCandidateSha,verificationUri,verifiedAt}`；
`acceptedCandidateSha` 必须等于 `candidateSha`，`verifiedAt` 不早于 `confirmedAt`。

## 四、禁止

- 伪造验收、放宽验收口径、跳过失败用例
- `git push --force`、直接改别人分支、直接改 `qa/current`
- 发版（要单独授权）
- 抢别人占着的卡（`activeSessions` 非空就让位）
- 报错只写「失败」「阻塞」而不写原文：任何失败都要把 HTTP 状态码与错误原文写回卡上

## 五、环境备忘

- 共享看板 `http://172.27.82.141:4319`；本目录 `.cuevi` 绑定的是 Windows 项目，**这是预期的**：Mac 线一律用显式 ID 写入 Mac 项目 `project-5f21fc53-1ef4-48f5-9a09-ed34f72d9fbf`，不要改绑定。
- 构建口径：arm64 Debug、Ninja、`-DCMAKE_OSX_ARCHITECTURES=arm64`；先增量，不要每轮全量重编。

## 六、权威来源与全自动（钟子裕 2026-12-03 指令）

**所有 Mac 流程以 Cuevi 的 Mac 工作区蓝图为准**，本文件只补充执行细节：

- 项目 `project-5f21fc53-1ef4-48f5-9a09-ed34f72d9fbf`（Harken Search macOS）
- 看板 `board-702be56d-e9fb-4628-a755-27c582134568`
- 里程碑 `milestone-e6f23801-9400-4405-b154-8544bdb3c1a1`

**Mac 侧全自动，不需要人插手**：Windows 已验证过的功能才流转到 Mac，Mac 不需要人重新判断。

- 遇到卡点自己解：改调度提示词、拆卡、补接口参数、修脚本，都是执行单元的活。
- 只有物理类才找人：开机、解锁屏幕、拔插设备、重新登录账号。
- 验收、合并、归档都在授权范围内，发版需单独授权。

### 收尾的完整链路（少一步都会卡住）

```
验收实测 → 传证据附件（role=evidence）
  → POST /v1/work-items/{id}/pre-merge-acceptance（method=ai, result=passed,
      candidateSha, packagePath, packageSha256, evidenceAttachmentId,
      confirmedAt, actorKind=ai, actorLabel, sessionId, expectedRevision, idempotencyKey）
  → 合并 PR（gh pr merge <PR> --merge；macOS 没有 flock，不要用它）
  → POST /v1/work-items/{id}/complete-verified
      acceptance.evidenceUri 必须是 cuevi:attachment:<同一 attachmentId>
      acceptance.candidateSha 必须等于 qaMerge.acceptedCandidateSha
      verifiedAt >= confirmedAt
  → POST /v1/work-items/{id}/archive
  → 回读到 done + archived 才算完成
```

## 七、Windows 线（A 机 / P18）

Windows 线与 Mac 线同样是全自动，但闸口按 Windows 实际分两步；完整要求以 `docs/agent-methods/automated-delivery.md` 为准，本机入口 `AGENTS.md`（不提交）只补充机器路径。

- **送验前（开发中 → 待验收）**：commit 到本卡分支 + push 到 origin + 开 PR 到 `qa/current` + 过门禁（第一节），候选 SHA 此刻固定。验收回执要 `candidateSha`，`complete-verified` 要求它等于 `qaMerge.acceptedCandidateSha`，缺一不许送验。
- **合并前**：必须有已通过必过检查的 PR 开到 `qa/current`；PR 号用 `POST /v1/work-items/{卡号}/pull-request` 上报，候选 SHA 进 `POST /v1/progress` 的 `commitsOrArtifacts`，写完回读。
- **收尾链路**：传证据附件 → `pre-merge-acceptance` → 合并 → 合并后复测（填 `verificationUri` / `verifiedAt`）→ `complete-verified` → `archive` → 回读 `done + archived`。
- **Windows 验收**：界面/前端变化也由独立 AI 会话实机验收，开发会话不验自己的卡；发版前钟子裕再过一遍。`docs/agent-methods/` 里“界面改动走人工 QA”的旧说法不再适用于 Windows。
- 旧规矩「不提交、不推送、不自行合并」作废。红线不变：不伪造回执、不 force 推共享分支、不发版。
