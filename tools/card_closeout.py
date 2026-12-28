"""一条命令收尾：从正式验收通过做到卡片完成并归档，Windows 和 macOS 通用。

  python tools/card_closeout.py <卡号> --session <占卡会话编号> --retest "<复测命令>"

依次核对验收回执、合入 qa/current、合并后复测、清理本卡工作树和分支、结卡、归档。
每次运行都重新读取看板、GitHub 和 Git 的实际状态，做完的步骤不重做；停下后补齐缺项，再运行同一条命令。
加 --check 只核对下一步能不能做：不改卡、PR、分支、工作树文件和收尾记录；会照常 git fetch。

退出码：0=已完成并归档（--check 时表示下一步可以做）；2=缺一项或还要等；1=没查成或命令、接口报错。
"""

from __future__ import annotations

import argparse
import contextlib
from datetime import datetime, timezone
import http.client
import json
import os
from pathlib import Path
import platform
import subprocess
import sys
import urllib.error
import urllib.request
import uuid

sys.path.insert(0, str(Path(__file__).resolve().parent))

import pre_qa_gate as gate  # noqa: E402
import remove_card_directory as cleanup  # noqa: E402


CHECKS = (gate.FAST_CHECK, *gate.BUILD_CHECKS)
BASE_BRANCH = "refs/heads/" + gate.BASE_REF
BASE_TRACKING = "refs/remotes/origin/" + gate.BASE_REF
LABEL = "收尾脚本（" + {"Darwin": "macOS"}.get(platform.system(), platform.system()) + "）"
RETEST_NAME = "合并后复测-"
HEARTBEAT_SECONDS = 120
MANUAL_CHECKLIST = "docs/behavior/manual-acceptance-checklist.md"


class Stop(Exception):
    """缺一项，或还要等。停在这里，不往后走。"""

    def __init__(self, missing: str, next_step: str, record: bool = True):
        super().__init__(missing)
        self.next_step = next_step
        self.record = record


class Preview(Exception):
    """--check 走到了第一个要写入的地方。"""


class Failed(RuntimeError):
    """没查成，或命令、接口报错。原文留在消息里。"""

    def __init__(self, message: str, code: str | None = None):
        super().__init__(message)
        self.code = code


def now() -> str:
    return datetime.now(timezone.utc).isoformat(timespec="milliseconds").replace("+00:00", "Z")


def seconds_between(start: str, end: str) -> float:
    first, last = (datetime.fromisoformat(value.replace("Z", "+00:00")) for value in (start, end))
    return (last - first).total_seconds()


def say(message: str) -> None:
    print(f"[{now()}] {message}", flush=True)


def git(repo: Path, *args: str) -> str:
    try:
        result = subprocess.run(["git", "-C", str(repo), *args], capture_output=True, text=True, encoding="utf-8",
                                errors="replace", timeout=900, check=False, env={**os.environ, "GIT_TERMINAL_PROMPT": "0"})
    except (OSError, subprocess.TimeoutExpired) as error:
        raise Failed(f"git {' '.join(args)} 没有跑成：{error}") from error
    if result.returncode:
        raise Failed(f"git {' '.join(args)} 退出码 {result.returncode}：{(result.stderr or result.stdout).strip()}")
    return result.stdout.rstrip("\n")


def contains(repo: Path, newer: str, older: str) -> bool:
    return cleanup.git(repo, "merge-base", "--is-ancestor", older, newer).returncode == 0


def filled(folder: Path) -> bool:
    return folder.is_dir() and any(folder.iterdir())


def require_saved(folder: Path) -> None:
    """没提交的内容要先有人处理。嵌在里面的别的工作树不算（Mac 的卡目录就建在主仓里）。"""
    status = git(folder, "status", "--porcelain=v1", "-z", "--untracked-files=all")
    left = [entry for entry in status.split("\0") if entry and entry[3:] not in cleanup.ALLOWED_RUNTIME_FILES
            and not (folder / entry[3:] / ".git").exists()]
    if left:
        raise Stop(f"{folder} 里还有没提交的内容：" + "、".join(left[:10]),
                   "先确认是谁的、要不要留，处理好再运行同一条命令；脚本不会删它们")


class Service:
    """看板的官方接口。能不能推进由服务端校验，这里不绕过。"""

    def __init__(self, base: str):
        self.base = base.rstrip("/")
        # 看板在本机或局域网，不走系统代理。
        self.opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))

    def call(self, method: str, path: str, body: bytes | None = None, content_type: str = "application/json") -> bytes:
        request = urllib.request.Request(self.base + path, data=body, method=method, headers={"content-type": content_type})
        try:
            with self.opener.open(request, timeout=120) as response:
                return response.read()
        except urllib.error.HTTPError as error:
            text = error.read().decode("utf-8", "replace")
            try:
                code = json.loads(text)["error"]["code"]
            except (ValueError, KeyError, TypeError):
                code = None
            raise Failed(f"{method} {path} 返回 HTTP {error.code}：{text}", code) from error
        except (OSError, http.client.HTTPException) as error:
            raise Failed(f"{method} {path} 没连上：{error}") from error

    def read(self, path: str) -> dict:
        try:
            return json.loads(self.call("GET", path))
        except ValueError as error:
            raise Failed(f"GET {path} 返回的不是 JSON") from error

    def post(self, path: str, body: dict) -> None:
        self.call("POST", path, json.dumps(body, ensure_ascii=False).encode("utf-8"))

    def upload(self, path: str, fields: dict[str, str], filename: str, content: bytes) -> str:
        boundary = "closeout-" + uuid.uuid4().hex
        head = "".join(f'--{boundary}\r\nContent-Disposition: form-data; name="{name}"\r\n\r\n{value}\r\n' for name, value in fields.items())
        head += (f'--{boundary}\r\nContent-Disposition: form-data; name="file"; filename="{filename}"\r\n'
                 "Content-Type: text/plain; charset=utf-8\r\n\r\n")
        body = head.encode("utf-8") + content + f"\r\n--{boundary}--\r\n".encode("ascii")
        return json.loads(self.call("POST", path, body, "multipart/form-data; boundary=" + boundary))["attachment"]["id"]


def main_repository(given: str | None) -> Path:
    start = Path(given) if given else Path(__file__).resolve().parents[1]
    main = Path(git(start, "worktree", "list", "--porcelain").splitlines()[0][len("worktree "):]).resolve()
    if not (main / ".git").is_dir():
        raise Stop(f"{main} 不是主仓", "加 --main-repository <主仓目录>")
    cleanup.assert_origin(main, gate.REPOSITORY)
    return main


def bound_service(main: Path) -> str:
    try:
        return json.loads((main / ".cuevi" / "project.json").read_text(encoding="utf-8"))["server_url"]
    except (OSError, ValueError, KeyError) as error:
        raise Stop(f"主仓没有绑定看板地址：{error}", "加 --service <看板地址>") from error


class Closeout:
    def __init__(self, args: argparse.Namespace):
        self.args = args
        self.id = args.card
        self.path = "/v1/work-items/" + self.id
        self.started_in = Path.cwd().resolve()
        self.main = main_repository(args.main_repository)
        self.service = Service(args.service or bound_service(self.main))
        self.sessions: list[dict] = []
        self.session: str | None = None
        self.receipt: dict = {}
        self.branch = ""
        self.directories: list[Path] = []
        self.directory: Path | None = None  # 其中的工作树，复测默认在这里跑
        # 只记这台机器上的事实：自己登记的会话、要求过的重跑、各步起止时间。进度以看板、GitHub 和 Git 为准。
        self.folder = self.main / ".git" / "card-closeout" / self.id
        try:
            self.state = json.loads((self.folder / "state.json").read_text(encoding="utf-8"))
        except FileNotFoundError:
            self.state = {}

    # ---- 共用 ----

    def remember(self, **values) -> None:
        self.state.update(values)
        self.folder.mkdir(parents=True, exist_ok=True)
        draft = self.folder / "state.tmp"
        draft.write_text(json.dumps(self.state, ensure_ascii=False, indent=2), encoding="utf-8")
        draft.replace(self.folder / "state.json")

    @contextlib.contextmanager
    def step(self, name: str):
        started = now()
        yield
        steps = self.state.get("steps", {})
        if name not in steps and not self.args.check:  # 续跑时略过的步骤，保留真正做完那次的时间
            self.remember(steps={**steps, name: {"开始": started, "结束": now()}})
        say(name + "：完成")

    def announce(self, action: str) -> None:
        if self.args.check:
            raise Preview(action)
        say(action)

    def before(self, action: str) -> None:
        """每个写入动作之前都过这里：--check 到此为止，正式运行先确认验收没变，再占住卡。"""
        if not self.args.check:
            card = self.card()
            if card["preMergeAcceptance"] != self.receipt or card["acceptanceState"] != "current":
                raise Stop(f"验收在收尾途中变了：阶段 {card['stage']}，状态 {card['acceptanceState']}。没有做：{action}",
                           "按当前候选重新验收，再运行同一条命令")
            self.hold()
        self.announce(action)

    def card(self) -> dict:
        return self.service.read(self.path)["workItem"]

    def with_revision(self, send):
        """看板会自己刷新 PR 状态并推进 revision，撞上时重读一次再写；别的报错原样抛出。"""
        for last in (False, True):
            revision = self.card()["revision"]
            try:
                return send(revision)
            except Failed as error:
                if last or error.code != "revision_conflict":
                    raise

    def write(self, action: str, **body) -> None:
        self.with_revision(lambda revision: self.service.post(f"{self.path}/{action}", {
            **body, "expectedRevision": revision, "idempotencyKey": f"closeout:{self.id}:{action}:{revision}"}))

    def record(self, text: str) -> None:
        """缺项和报错写回卡片；同一句话只写一次，别人占着的卡不写。"""
        if self.args.check or self.state.get("note") == text:
            return
        try:
            if self.others():
                return
            self.write("context-notes", text=text, authorKind="ai", authorLabel=LABEL)
            self.remember(note=text)
        except Failed as error:
            say(f"这条原因没能写回卡片：{error}")

    def latest_base(self, repo: Path) -> str:
        git(repo, "fetch", "--no-tags", "origin", f"+{BASE_BRANCH}:{BASE_TRACKING}")
        return git(repo, "rev-parse", BASE_TRACKING)

    # ---- 1. 占用和验收回执 ----

    def others(self) -> list[dict]:
        """别人占着这张卡的会话。心跳过期（stale）的看板不再显示，但仍占着卡，所以按会话记录判断。"""
        self.sessions = self.service.read(self.path + "/timeline?limit=1")["sessions"]
        mine = (self.args.session, self.state.get("sessionId"))
        return [item for item in self.sessions if item["status"] != "ended" and item["id"] not in mine]

    def take(self) -> None:
        for item in self.others():
            raise Stop(f"卡正被「{item['actorLabel']}」占用，会话编号 {item['id']}，状态 {item['status']}，最后心跳 {item['lastHeartbeatAt']}",
                       "是你自己的会话就加 --session <会话编号>；不是就让位，过期的也先找它的主人确认", record=False)
        self.session = next((item["id"] for item in self.sessions if item["status"] != "ended"), None)

    def hold(self) -> None:
        """自己的会话续一次心跳，过期的也会恢复；没人占就登记一个。"""
        if self.session:
            path = "/v1/sessions/" + self.session
            revision = self.service.read(path)["session"]["revision"]
            self.service.post(path + "/heartbeat", {
                "expectedRevision": revision, "idempotencyKey": f"closeout:{self.session}:heartbeat:{revision}"})
            return
        session = "closeout-" + uuid.uuid4().hex
        self.remember(sessionId=session)  # 先记下编号：登记成功但没收到回答时，下次认得出是自己
        self.with_revision(lambda revision: self.service.post("/v1/sessions", {
            "id": session, "workItemId": self.id, "actorKind": "ai", "actorLabel": LABEL,
            "isolationMode": "worktree" if self.directory else "branch", "branchName": self.branch,
            **({"workspacePath": str(self.directory)} if self.directory else {}),
            "expectedRevision": revision, "idempotencyKey": "start-" + session}))
        self.session = session

    def check_acceptance(self, card: dict) -> dict:
        receipt = card["preMergeAcceptance"]
        if not receipt:
            raise Stop(f"缺正式验收回执：卡在 {card['stage']}，还没有验收通过的记录", "先由独立验收登记通过")
        if receipt["result"] != "passed" or card["acceptanceState"] != "current":
            raise Stop(f"验收回执不能用：阶段 {card['stage']}，结果 {receipt['result']}，状态 {card['acceptanceState']}", "按当前候选重新验收")
        if receipt.get("qaRevision") is None:
            raise Stop("验收回执是旧格式，再写卡就会失效", "按当前流程重新登记验收")
        if not card["pullRequest"]:
            raise Stop("缺 PR：卡上没有登记 PR", "先把 PR 登记到卡上")
        if not self.service.call("GET", f"/v1/attachments/{receipt['evidenceAttachmentId']}/content"):
            raise Stop("验收证据附件是空的", "重新上传证据并验收")
        say(f"验收回执有效：{receipt['method']}，候选 {receipt['candidateSha']}，证据 {receipt['evidenceAttachmentId']} 可读")
        if self.state.get("candidateSha") != receipt["candidateSha"] and not self.args.check:  # 换了候选就重新计时
            self.state = {"sessionId": self.state.get("sessionId")}
            self.remember(candidateSha=receipt["candidateSha"], startedAt=now())
        self.receipt = receipt
        return receipt

    # ---- 2. 合入 ----

    def worktrees(self) -> list[Path]:
        """登记在主仓、停在本卡分支上的工作树，不含主仓自己。"""
        return [Path(record["worktree"]).resolve() for record in cleanup.worktree_records(self.main)[1:]
                if record.get("branch") == "refs/heads/" + self.branch]

    def card_directories(self) -> list[Path]:
        """本卡分支在这台机器上的目录，工作树排在前面。看不到、换了分支都不等于已清理：在这台机器上见过、后来没了的才算。"""
        found = dict.fromkeys(self.worktrees())
        seen = {*self.state.get("seen", []), *map(os.path.normcase, found)}
        for path in dict.fromkeys(item["workspacePath"] for item in self.sessions if item["branchName"] == self.branch and item["workspacePath"]):
            exists = Path(path).exists()
            if exists and self.still_ours(Path(path).resolve()):
                found[Path(path).resolve()] = None
                seen.add(os.path.normcase(path))
            elif not exists and os.path.normcase(path) in seen and Path(path).parent.is_dir():
                say(f"卡目录 {path} 已经不在这台机器上")
            else:
                problem, step = (("换了分支，可能给别的任务用了", "还是本卡的就切回本卡分支；确认归别的任务了") if exists else
                                 ("在这台机器上看不到", "到建它的机器上清理；核对过确实不在了"))
                if not self.args.cleaned_elsewhere:
                    raise Stop(f"登记过的卡目录 {path} {problem}，不能当作已清理", step + '，再加 --cleaned-elsewhere "<怎么核对的>"')
                say(f"卡目录 {path} {problem}，按说明当作已清理：{self.args.cleaned_elsewhere}")
        if not self.args.check:
            self.remember(seen=sorted(seen))
        return [folder for folder in found if folder != self.main]

    def still_ours(self, folder: Path) -> bool:
        """没有 .git 的是上次没删完的卡目录，清理时另外说明。"""
        return folder == self.main or not (folder / ".git").exists() or git(folder, "branch", "--show-current") == self.branch

    def merge(self, card: dict, receipt: dict) -> tuple[gate.PullRequest, str]:
        number, candidate = card["pullRequest"]["number"], receipt["candidateSha"]
        pr = gate.read_pull_request(number)
        self.branch = pr.branch
        self.directories = self.card_directories()
        self.directory = next(iter(self.directories), None)
        if pr.state == "CLOSED" and self.state.get("rerun", {}).get("reopened") is False:
            self.reopen(number)
            pr = gate.read_pull_request(number)
        if pr.state != "MERGED":
            self.require_mergeable(card, pr, candidate)
            self.before(f"合入 PR #{number}")
            gate.run_gh("pr", "merge", str(number), "-R", gate.REPOSITORY, "--merge", "--match-head-commit", candidate,
                        "--subject", f"合并 PR #{number}：{pr.title}")
            pr = gate.read_pull_request(number)
            if pr.state != "MERGED":
                raise Stop(f"PR #{number} 还没显示已合入（{pr.state}）", "稍后再运行同一条命令", record=False)
        failed = [name for name in CHECKS if pr.result(name) != gate.PASSED]
        if pr.head != candidate or pr.base != gate.BASE_REF or failed:
            raise Stop(f"PR #{number} 已合入，但和验收的候选对不上：PR 头 {pr.head}，目标 {pr.base}，没通过的必检 {'、'.join(failed) or '无'}",
                       "先查清合入的是什么，再决定怎么补")
        base = self.latest_base(self.main)
        missing = [sha or "合并提交" for sha in (candidate, pr.merge_commit) if not sha or not contains(self.main, base, sha)]
        if missing:
            raise Stop(f"远端 {gate.BASE_REF}（{base}）里还没有 {'、'.join(missing)}", "稍后再运行同一条命令", record=False)
        shown = self.card()["pullRequest"]
        if (shown["state"], shown["ciStatus"], shown["headSha"]) != ("merged", "passed", candidate):
            self.before("把 PR 已合入写回卡片")
            self.write("pull-request", pullRequest={
                "number": number, "url": pr.url, "state": "merged", "headSha": candidate, "ciStatus": "passed",
                "failedChecks": [], "reportedAt": now(), "reportedBy": LABEL})
        return pr, base

    def require_mergeable(self, card: dict, pr: gate.PullRequest, candidate: str) -> None:
        verdict = gate.judge(pr, candidate, for_merge=True)
        for note in verdict.notes:
            say("提示：" + note)
        if verdict.blocked:
            raise Stop("还不能合入：" + "；".join(verdict.reasons), "处理后再运行同一条命令；改了代码就是新候选，要重新验收")
        for folder in filter(filled, self.directories):
            self.require_nothing_left(folder)
        if card["category"] == "bug":
            files = gate.run_gh("api", f"repos/{gate.REPOSITORY}/pulls/{pr.number}/files?per_page=100", "--paginate",
                                "--jq", '.[]|select(.status!="removed")|.filename').splitlines()
            if not any(name.startswith(("tests/", "scripts/tests/")) or name == MANUAL_CHECKLIST for name in files):
                raise Stop("Bug 卡的改动里没有新增或加强的测试，手动清单也没有新步骤", "退回本卡补上")
        if verdict.waiting:
            raise Stop("还不能合入：" + "；".join(verdict.waiting), "等结果出来再运行同一条命令", record=False)
        if verdict.flaky and not self.args.flaky_explained:
            raise Stop("同一候选有必检失败过、复跑才通过：" + "、".join(verdict.flaky),
                       '核对报告已写明失败原文、复跑次数和结果，再加 --flaky-explained "<写在报告哪里>"')
        if verdict.stale:
            self.rerun_checks(pr, verdict)

    def rerun_checks(self, pr: gate.PullRequest, verdict: gate.Verdict) -> None:
        """「重新运行」会沿用旧的合并提交；关闭再打开 PR 才会按最新基线重新检查，候选不变。"""
        newest = max(check.id for check in pr.checks.values())
        asked = self.state.get("rerun", {})
        if asked.get("base") == verdict.base and asked["reopened"]:
            if newest > asked["after"]:
                raise Stop("重跑过的检查仍不在最新基线上：" + "；".join(verdict.stale), "到 PR 页面核对检查实际检出的提交")
            raise Stop("已经要求检查在最新基线上重跑，新的一轮还没开始", "稍后再运行同一条命令", record=False)
        self.before(f"检查跑在旧基线上，关闭再打开 PR #{pr.number}，让它们在最新基线 {verdict.base} 上重跑")
        self.remember(rerun={"base": verdict.base, "after": newest, "reopened": False})  # 中途断掉，下次先把 PR 打开
        gate.run_gh("pr", "close", str(pr.number), "-R", gate.REPOSITORY)
        self.reopen(pr.number)
        raise Stop(f"检查正在最新基线 {verdict.base} 上重跑", "跑完再运行同一条命令", record=False)

    def reopen(self, number: int) -> None:
        self.announce(f"重新打开 PR #{number}")
        gate.run_gh("pr", "reopen", str(number), "-R", gate.REPOSITORY)
        self.remember(rerun={**self.state["rerun"], "reopened": True})

    # ---- 3. 合并后复测 ----

    def retest(self, pr: gate.PullRequest, base: str) -> dict:
        proof = self.passed_retest(pr, base)
        if proof:
            say(f"合并后复测已有通过记录：{proof['attachmentId']}，{gate.BASE_REF} {proof['qaSha']}")
            return proof
        if not self.args.retest:
            raise Stop("缺合并后复测：没有给复测命令", '加 --retest "<复测命令>"，可以写多次')
        folder = Path(self.args.retest_dir).resolve() if self.args.retest_dir else self.directory
        if folder is None or not (folder / ".git").exists():
            raise Stop("缺复测目录：这台机器上没有本卡的工作树", "加 --retest-dir <干净的检出目录>")
        require_saved(folder)
        self.before(f"在 {folder} 复测合入后的 {gate.BASE_REF}")
        base = self.latest_base(folder)
        local = self.follow_in_main(base)
        if not contains(folder, base, "HEAD"):
            raise Stop(f"复测目录 {folder} 有 {gate.BASE_REF} 之外的提交，不是合入后的版本", "换一个干净的检出目录：--retest-dir <目录>")
        git(folder, "merge", "--ff-only", base)
        log = self.folder / f"retest-{base[:12]}.log"
        with log.open("wb") as output:
            def line(text: str) -> None:
                output.write((text + "\n").encode("utf-8"))
                output.flush()

            line(f"{self.id} 合并后复测，{platform.platform()}，开始 {now()}")
            line(f"PR #{pr.number}：候选 {pr.head}，合并提交 {pr.merge_commit}，上级 {git(folder, 'show', '-s', '--format=%P', str(pr.merge_commit))}")
            line(f"复测目录 {folder}，HEAD、远端 {gate.BASE_REF} 和主仓 {gate.BASE_REF} 都是 {base}")
            if self.args.flaky_explained:
                line("偶发失败的说明：" + self.args.flaky_explained)
            if self.args.cleaned_elsewhere:
                line("别的机器上的卡目录：" + self.args.cleaned_elsewhere)
            for command in self.args.retest:
                line("\n$ " + command)
                started = now()
                code = self.run_command(command, folder, output)
                line(f"退出码 {code}，用时 {seconds_between(started, now()):.0f} 秒")
                if code:
                    tail = "\n".join(log.read_bytes().decode("utf-8", "replace").splitlines()[-15:])
                    raise Stop(f"合并后复测没通过：{command} 退出码 {code}\n{tail}", f"完整日志在 {log}；查清后再运行同一条命令")
            proof = {"result": "passed", "qaSha": base, "localQaSha": local, "mergeCommit": pr.merge_commit, "candidateSha": pr.head, "verifiedAt": now()}
            line("\n" + json.dumps(proof))
        content = log.read_bytes()
        attachment = self.with_revision(lambda revision: self.service.upload(self.path + "/attachments", {
            "role": "evidence", "mediaKind": "file", "displayName": f"{RETEST_NAME}{base[:12]}.log", "sessionId": str(self.session),
            "expectedRevision": str(revision), "idempotencyKey": "retest-" + uuid.uuid4().hex}, log.name, content))
        if self.service.call("GET", f"/v1/attachments/{attachment}/content") != content:
            raise Failed(f"复测日志 {attachment} 读回来和本地不一致")
        return {**proof, "attachmentId": attachment}

    def follow_in_main(self, base: str) -> str:
        """主仓的 qa/current 快进到远端，读回实际提交。会碰到没提交的改动时 Git 自己拒绝，不覆盖。"""
        records = cleanup.worktree_records(self.main)
        holder = next((record["worktree"] for record in records if record.get("branch") == BASE_BRANCH), None)
        local = cleanup.branch_sha(self.main, gate.BASE_REF)
        try:
            if holder:
                git(Path(holder), "merge", "--ff-only", base)
            elif not local or contains(self.main, base, local):
                git(self.main, "update-ref", BASE_BRANCH, base)
        except Failed as error:
            raise Stop(f"主仓的 {gate.BASE_REF} 在 {local}，没能快进到远端 {base}：{error}",
                       "先处理挡住快进的内容，再运行同一条命令；脚本不会动它们") from error
        local = cleanup.branch_sha(self.main, gate.BASE_REF)
        if local != base:
            raise Stop(f"主仓的 {gate.BASE_REF} 在 {local}，比刚读到的远端 {base} 多出提交",
                       "再运行一次同一条命令；还是这样，就是主仓里有没推送的提交，先查清是谁的")
        return local

    def run_command(self, command: str, folder: Path, output) -> int:
        process = subprocess.Popen(command, shell=True, cwd=folder, stdin=subprocess.DEVNULL, stdout=output, stderr=subprocess.STDOUT)
        while True:
            try:
                return process.wait(HEARTBEAT_SECONDS)
            except subprocess.TimeoutExpired:
                with contextlib.suppress(Failed):
                    self.hold()

    def passed_retest(self, pr: gate.PullRequest, base: str) -> dict | None:
        """卡上已有的通过记录：同一候选、同一合并提交，测的版本仍在 qa/current 里。"""
        for item in reversed(self.service.read(self.path + "/attachments")["items"]):
            if item.get("deletedAt") or not item["displayName"].startswith(RETEST_NAME):
                continue
            text = self.service.call("GET", f"/v1/attachments/{item['id']}/content").decode("utf-8", "replace")
            try:
                proof = json.loads(text.rstrip().rsplit("\n", 1)[-1])
                same = (proof["result"], proof["candidateSha"], proof["mergeCommit"]) == ("passed", pr.head, pr.merge_commit)
            except (ValueError, KeyError, TypeError):
                continue
            if same and contains(self.main, proof["qaSha"], proof["mergeCommit"]) and contains(self.main, base, proof["qaSha"]):
                return {**proof, "attachmentId": item["id"]}
        return None

    # ---- 4. 清理 ----

    def clean(self) -> None:
        cleanup.assert_feature_branch_name(self.branch, gate.BASE_REF, "card-" + self.id, "card-")
        self.directories = self.card_directories()  # 复测要跑一阵，挪动和删除之前重新核对目录归谁
        for folder in self.directories:
            if filled(folder):
                self.remove_directory(folder)
            elif folder.is_dir():  # 上次删除时有程序占着，只剩空目录
                self.before(f"删掉空的卡目录 {folder}")
                folder.rmdir()
        for folder in self.worktrees():
            self.before(f"注销已经不在的工作树 {folder}")
            git(self.main, "worktree", "remove", str(folder))
        remote, local = cleanup.prove_feature_branches(self.main, self.main, self.branch, gate.BASE_REF)
        if remote or local:
            self.before("删除已合入的分支 " + self.branch)
            cleanup.delete_feature_branches(self.main, self.main, self.branch, remote, local)
        left = [str(folder) for folder in self.directories if folder.exists()]
        left += ["工作树登记"] if self.worktrees() else []
        left += ["本地分支"] if cleanup.branch_sha(self.main, self.branch) else []
        left += ["远端分支"] if cleanup.remote_branch_sha(self.main, self.branch) else []
        if left:
            raise Stop("清理后还在：" + "、".join(left), "查清是谁在用，再运行同一条命令")

    def require_nothing_left(self, folder: Path) -> None:
        """卡目录里没有会丢的东西。合入前先看一次，缺项早点说；删除前再看一次。"""
        if not (folder / ".git").exists():
            raise Stop(f"{folder} 不是 Git 工作目录，里面还有：" + "、".join(sorted(item.name for item in folder.iterdir())[:10]),
                       "先看清是什么：要留的搬走，上次没删完的就关掉占用它的程序再删；然后运行同一条命令")
        require_saved(folder)
        cleanup.assert_no_card_stash(folder, self.id)

    def remove_directory(self, folder: Path) -> None:
        """要拦的都在挪动文件之前拦下，清理工具删除前还会再核对一遍。"""
        self.require_nothing_left(folder)
        base = self.latest_base(folder)
        if not contains(folder, base, "HEAD"):
            commits = git(folder, "log", "-5", "--format=%h %s", base + "..HEAD").splitlines()
            raise Stop(f"{folder} 里还有没合入 {gate.BASE_REF} 的提交：" + "、".join(commits), "先确认是谁的、要不要留，处理好再运行同一条命令；脚本不会删它们")
        prefix = folder.name[:-len(self.id)]
        if not prefix or not folder.name.endswith(self.id):
            raise Stop(f"工作树还在：{folder}。它不是按「前缀＋卡号」建的卡目录，脚本不删",
                       "由建它的工具回收后再运行同一条命令；Cindy 任务自带的工作树，归档那个任务时 Cindy 会删")
        if self.started_in == folder or folder in self.started_in.parents:
            raise Stop("当前就在要删除的卡目录里", f"先切到 {self.main}，再运行同一条命令", record=False)
        self.before(f"移除卡目录 {folder} 和分支 {self.branch}")
        self.move_generated(folder)
        cleanup.main(["--workspace-root", str(folder.parent), "--card-name", folder.name, "--card-prefix", prefix,
                      "--main-repository", str(self.main), "--repository", gate.REPOSITORY, "--integration-ref", gate.BASE_REF,
                      "--feature-branch", self.branch, "--execute", "--expected-head", git(folder, "rev-parse", "HEAD")])

    def move_generated(self, folder: Path) -> None:
        """构建产物等被 Git 忽略的文件先挪到旁边，不删除。"""
        status = git(folder, "status", "--porcelain=v1", "-z", "--untracked-files=all", "--ignored=matching")
        kept = folder.with_name(folder.name + "-ignored-backup")
        for name in (entry[3:] for entry in status.split("\0") if entry.startswith("!! ")):
            target = kept / name
            if target.exists():
                target = kept / uuid.uuid4().hex / name
            target.parent.mkdir(parents=True, exist_ok=True)
            try:
                (folder / name).rename(target)
            except OSError as error:
                raise Stop(f"{folder / name} 挪不走：{error}", "关掉正在用它的程序，再运行同一条命令") from error
            self.remember(movedTo=str(kept))

    # ---- 5. 结卡和归档 ----

    def complete(self, receipt: dict, proof: dict) -> None:
        self.before("结卡")
        self.write("complete-verified", sessionId=self.session, acceptance={
            **{key: receipt[key] for key in ("method", "result", "packagePath", "packageSha256", "candidateSha", "confirmedAt")},
            "evidenceUri": "cuevi:attachment:" + receipt["evidenceAttachmentId"],
        }, qaMerge={
            "localQaSha": proof["localQaSha"], "remoteQaSha": proof["qaSha"], "acceptedCandidateSha": receipt["candidateSha"],
            "verificationUri": "cuevi:attachment:" + proof["attachmentId"], "verifiedAt": proof["verifiedAt"],
        })

    def run(self) -> None:
        say(f"{self.id}：看板 {self.service.base}，主仓 {self.main}")
        card = self.card()
        archived_earlier = card["archived"]
        if card["stage"] != "done" and not card["archived"]:
            self.take()
            receipt = self.check_acceptance(card)
            with self.step("合入"):
                pr, base = self.merge(card, receipt)
            with self.step("复测"):
                proof = self.retest(pr, base)
            with self.step("清理"):
                self.clean()
            with self.step("结卡"):
                self.complete(receipt, proof)
            card = self.card()
        if card["stage"] == "done" and not card["archived"]:
            with self.step("归档"):
                self.announce("归档")
                self.write("archive")
            card = self.card()
        if card["stage"] != "done" or not card["archived"]:
            raise Stop(f"读回的阶段是 {card['stage']}，已归档 {card['archived']}，不是完成并归档", "查看卡片时间线")
        self.summarize(card, archived_earlier)

    def summarize(self, card: dict, archived_earlier: bool) -> None:
        say(f"{self.id} 已完成并归档，revision {card['revision']}")
        if "startedAt" not in self.state:
            return
        if "finishedAt" not in self.state and not archived_earlier:  # 卡早就归档了就只读：现在的时刻不是结束时间
            self.remember(finishedAt=now())
        start, end = self.state["startedAt"], self.state.get("finishedAt")
        if end:
            print(f"开始 {start}，结束 {end}，共 {seconds_between(start, end):.0f} 秒")
        else:
            print(f"开始 {start}，结束时间没有记下；看板上的归档时间是 {card['archivedAt']}")
        for name, step in self.state.get("steps", {}).items():
            print(f"  {name}：{step['开始']} 到 {step['结束']}，{seconds_between(step['开始'], step['结束']):.0f} 秒")
        if "movedTo" in self.state:
            print(f"构建产物挪到了 {self.state['movedTo']}，保留 7 天后可删")
        print("还要补：看板里关掉「显示已归档」，搜完整卡号，把没有结果的画面截图附到收尾回复里")


def main(argv: list[str] | None = None) -> int:
    parser = gate.Parser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("card", help="完整卡号")
    parser.add_argument("--session", metavar="编号", help="当前占着这张卡的会话编号；卡没人占时不用给，脚本会自己登记")
    parser.add_argument("--retest", action="append", default=[], metavar="命令", help="合并后复测命令，可以写多次，按顺序跑")
    parser.add_argument("--retest-dir", metavar="目录", help="在哪个检出目录复测，默认用本卡工作树")
    parser.add_argument("--flaky-explained", metavar="位置", help="偶发失败写在报告哪里")
    parser.add_argument("--cleaned-elsewhere", metavar="说明", help="登记过的卡目录在别的机器上清理过，或者归别的任务了：写怎么核对的")
    parser.add_argument("--service", metavar="地址", help="看板地址，默认读主仓绑定")
    parser.add_argument("--main-repository", metavar="目录", help="主仓目录，默认由脚本所在仓库推出")
    parser.add_argument("--check", action="store_true", help="只核对下一步：不改卡、PR、分支、工作树文件和收尾记录；会照常 git fetch")
    args = parser.parse_args(argv)
    if not cleanup.CARD_NAME.fullmatch(args.card):
        parser.error("卡号只能用字母、数字、点、横线和下划线")

    closeout = None
    try:
        closeout = Closeout(args)
        closeout.run()
        return 0
    except Preview as action:
        print(f"核对通过，正式运行会从这里开始：{action}")
        return 0
    except Stop as stop:
        text, status, record = f"收尾停下：{stop}\n下一步：{stop.next_step}", 2, stop.record
    except cleanup.CleanupRefused as refusal:
        text, status, record = f"收尾停下：清理核对没过：{refusal}\n下一步：处理后再运行同一条命令", 2, True
    except (Failed, gate.QueryFailed, OSError) as error:
        text, status, record = f"没查成或执行报错，收尾停下：{error}\n下一步：恢复后再运行同一条命令，已做完的步骤不会重做", 1, True
    print(text, flush=True)
    if closeout and record:
        closeout.record(text)
    return status


if __name__ == "__main__":
    for stream in (sys.stdout, sys.stderr):
        stream.reconfigure(encoding="utf-8", errors="replace")
    raise SystemExit(main())
