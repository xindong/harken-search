# 全自动交付：从卡到基线

Windows 线与 Mac 线共用同一套自动交付要求。一消一的执行者按这份文件自主推进，不靠人催。
旧规矩「不提交、不推送、不自行合并」已作废：它会让卡停在待合入却没有任何 PR。

## 1. 候选交付

旧规矩「不提交、不推送、不自行合并」已作废：它会让卡停在待合入却没有任何 PR。
分两个闸口，各自缺一不许过：

### 送验前（开发中 → 待验收）

1. **commit**：改动提交到本卡分支，提交信息写清卡号和实际改动。
2. **push**：把本卡分支推到 origin。不直推 `qa/current`，不对共享分支用 force。

候选 SHA = 本卡分支最新提交。必须先在送验前定住，因为验收回执 `pre-merge-acceptance` 要 `candidateSha`，`complete-verified` 又要求它等于 `qaMerge.acceptedCandidateSha`；没 commit 就没有可核对的候选身份，后面全对不上。

### 合并前（待验收/待合入 → 合并）

3. **open PR**：向 `qa/current` 开 PR。标题带卡号，正文写清卡号、改动范围、验证方式和证据位置；必过检查通过后按保留祖先的普通 merge 合入。没有 PR 就不合并。
4. **回填候选身份**：把 PR 号与链接通过 `POST /v1/work-items/<卡号>/pull-request` 上报，把候选 SHA 写进 `POST /v1/progress` 的 `commitsOrArtifacts`；两处写完都回读确认。只改计划文字会漏掉正式的 PR 关联。

PR 不必在送验时就开；但合入那一刻必须已存在且检查通过。缺 PR、缺 SHA、旧回执失效都算没做完，不推阶段、不登记验收、不报告完成。

## 2. 证据

- 证据必须在本机实际产出，并且能回读（命令行输出、日志文件、截图、附件回执）。不能只用「应该没问题」代替。
- 先写清判定口径（输入、命令、期望输出、通过条件），再报数字和结论。
- 拿不到证据或根本没跑，就写「未验证」。不猜，也不把计划当结果。

## 3. 收尾链路

候选合入与结卡按固定顺序，每一步都回读：

1. 把证据附件传到本卡，回读附件 id。
2. `POST /pre-merge-acceptance`，`method=ai`（可自动判定）或 `method=human`（人工验收）。
3. 合并 PR 到 `qa/current`，用保留祖先的普通 merge。
4. **合并后复测**：在合并后的 `qa/current` 上重新构建并跑本卡相关的定向测试。候选单独通过不代表与最新基线合并后仍通过；用实际结果填 `qaMerge.verificationUri` 与 `verifiedAt`。
5. `POST /complete-verified`：`evidenceUri=cuevi:attachment:<id>`，`candidateSha` 必须等于 `qaMerge.acceptedCandidateSha`，`verifiedAt >= confirmedAt`。
6. `POST /archive`。
7. 回读卡片，确认 `done + archived`。

缺 PR、缺 SHA、旧回执失效都要查清并补齐，不能用 CI 绿或移动卡列冒充正式验收。

## 4. Windows 的唯一例外：界面/前端可见变化走人工 QA

纯后台、数据、性能、构建类改动由 AI 验收即可，不需要人验。凡用户能看见的界面或前端变化，必须走人工 QA：

- 交付同一候选：可打开包 + SHA-256、自包含单文件 HTML 验收报告、真机截图或 GIF；多步流程、连续拖动滚动、需要判断时长或听感的用 ≥15 fps 录屏。
- 报告里写明「只看哪几项」，让用户在几分钟内能确认。
- 用户确认后，用 `method=human` 记 pre-merge-acceptance，必带 `confirmationRef`（用户消息引用）与 `confirmationQuote`（用户原话）。不用 Goal 授权冒充人验通过。

## 5. 保留的红线

- 不伪造回执、不跳门槛。
- 不对共享分支 force push、不改保护规则。
- 不发版、不改别人的卡、不动他人的调度频率。
