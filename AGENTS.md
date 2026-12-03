# Harken Search · 执行单元规则（Mac 线）

这份文件是给**在本仓库目录里运行的自动化/会话**看的。开工前先读它；它和 Cuevi 服务端的一消一规则同时生效，冲突时以服务端规则为准、以本文件为补充。

## 一、铁律：每张卡必须交出「可合并的候选」

只自验、不提交的卡合不了，等于没做完。任何一张卡在推 `awaiting_qa` / `awaiting_merge` 之前，必须四件齐全：

1. `git add -A && git commit`（在卡的独立工作树里）
2. `git push -u origin mac/<卡号>`
3. `gh pr create --base qa/current --head mac/<卡号> --title "<卡号>: <标题>" --body "<改了什么 / 怎么验的 / 证据路径>"`
4. 把 PR 号和 `git rev-parse HEAD`（候选 SHA）写回卡上：`POST /v1/progress` 的 `commitsOrArtifacts`，并 `POST /v1/work-items/{卡号}/pull-request` 上报

**四件缺一，不许推阶段。** 推上去也只会卡在待合入。

## 二、证据

- 证据必须本机产出、可回读：命令、退出码、计数、截图/日志的绝对路径。
- 报数字先写口径（哪些目标、什么编译参数、跑的是全量还是定向）。
- 拿不到证据就写「未验证」和缺什么，不许用「已完成」「基本可用」代替。

## 三、收尾（验收通过后由验收线执行）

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
