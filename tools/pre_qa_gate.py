"""PR 门禁：核对一个候选能不能送验，或能不能合入 qa/current。

  python tools/pre_qa_gate.py <PR号> <候选完整SHA>               能不能送验
  python tools/pre_qa_gate.py <PR号> <候选完整SHA> --for-merge   能不能合入

退出码：0=放行；2=还不行，逐条列出原因；1=没查成，不能当作通过。
编译与测试还在跑时可以送验，但不能合入。
"""

from __future__ import annotations

import argparse
from dataclasses import dataclass, field
from datetime import datetime, timedelta, timezone
import json
import re
import subprocess
import sys
import time


REPOSITORY = "xindong/harken-search"
BASE_REF = "qa/current"
FAST_CHECK = "Harken Search / checks"
BUILD_CHECKS = ("Harken Search / build and test", "Harken Search / macOS build and test")
REVIEW_GRACE = timedelta(minutes=15)
PASSED, RUNNING, MISSING = "SUCCESS", "RUNNING", "没跑"
CHINESE = re.compile(r"[\u4e00-\u9fff]")
# 整行都对上才算：行首只许有时间，两个 SHA 都是完整的 40 位，后面不能再有别的字。
TESTED_MERGE = re.compile(r"^(?:\d\S*Z )?HEAD is now at [0-9a-f]+ Merge ([0-9a-f]{40}) into ([0-9a-f]{40})[ \t\r]*$", re.MULTILINE)
ALLOW_ESCAPES = "--allow-escape-sequences"
ESCAPES = re.compile(r"\x1b\[[0-?]*[ -/]*[@-~]|\x1b\][^\x07\x1b\n]*(?:\x07|\x1b\\)")  # 颜色、光标和超链接
QUERY = """query($owner:String!,$name:String!,$number:Int!){repository(owner:$owner,name:$name){pullRequest(number:$number){
 number url title body state isDraft createdAt headRefOid headRefName baseRefName mergeable mergeCommit{oid}
 reviewThreads(first:100){totalCount nodes{isResolved}}
 reviews:commits(last:50){nodes{commit{checkSuites(first:20){nodes{status conclusion app{slug}}}}}}
 head:commits(last:1){nodes{commit{oid statusCheckRollup{contexts(first:100){totalCount nodes{__typename
  ... on CheckRun{databaseId name status conclusion checkSuite{workflowRun{event}}}}}}}}}}}}"""

pause = time.sleep


class QueryFailed(RuntimeError):
    """没查成。调用方必须停下，不能当作通过。"""

    def __init__(self, message: str, stderr: str = ""):
        super().__init__(message)
        self.stderr = stderr  # gh 的错误输出原文


@dataclass
class Check:
    id: int
    result: str


@dataclass
class PullRequest:
    number: int
    url: str
    title: str
    body: str
    state: str
    draft: bool
    created: datetime
    head: str
    branch: str
    base: str
    mergeable: str
    merge_commit: str | None
    threads: int
    open_threads: int
    reviewed: bool
    checks: dict[str, Check]

    def result(self, name: str) -> str:
        return self.checks[name].result if name in self.checks else MISSING


@dataclass
class Verdict:
    blocked: list[str] = field(default_factory=list)  # 要有人处理
    waiting: list[str] = field(default_factory=list)  # 过一会儿再查
    stale: list[str] = field(default_factory=list)  # 检查通过了，但没跑在最新基线上
    notes: list[str] = field(default_factory=list)  # 不拦，但要写进报告
    flaky: list[str] = field(default_factory=list)  # 同一候选失败过、复跑才通过的必检
    base: str = ""  # 合入核对时的最新基线

    @property
    def reasons(self) -> list[str]:
        return [*self.blocked, *self.waiting, *self.stale]


def run_gh(*args: str) -> str:
    try:
        result = subprocess.run(["gh", *args], capture_output=True, text=True, encoding="utf-8",
                                errors="replace", timeout=120, check=False)
    except (OSError, subprocess.TimeoutExpired) as error:
        raise QueryFailed("gh 没有跑成：" + str(error)) from error
    if result.returncode:
        raise QueryFailed(f"gh {' '.join(args[:2])} 退出码 {result.returncode}：{(result.stderr or result.stdout).strip()}", result.stderr)
    return result.stdout


def query_json(*args: str):
    raw = run_gh(*args)
    try:
        return json.loads(raw)
    except ValueError as error:
        raise QueryFailed("读不懂 GitHub 返回的 PR 数据：" + raw[:200]) from error


def latest_checks(commit: dict, head: str) -> dict[str, Check]:
    """每个必检只看最新一次。重跑会沿用旧的开始时间，所以按编号排，不按时间排。"""
    rollup = commit["statusCheckRollup"]
    if commit["oid"] != head or rollup is None:
        return {}
    contexts = rollup["contexts"]
    if contexts["totalCount"] > 100:
        raise QueryFailed("PR 的检查记录超过 100 条，没查全")
    runs = [run for run in contexts["nodes"] if run["__typename"] == "CheckRun"
            and ((run["checkSuite"] or {}).get("workflowRun") or {}).get("event") == "pull_request"]
    return {run["name"]: Check(run["databaseId"], run["conclusion"] if run["status"] == "COMPLETED" else RUNNING)
            for run in sorted(runs, key=lambda run: run["databaseId"])}


def read_pull_request(number: int) -> PullRequest:
    owner, name = REPOSITORY.split("/")
    for attempt in range(5):
        answer = query_json("api", "graphql", "-F", f"number={number}", "-f", "owner=" + owner,
                            "-f", "name=" + name, "-f", "query=" + QUERY)
        try:
            pr = answer["data"]["repository"]["pullRequest"]
            suites = [suite for node in pr["reviews"]["nodes"] for suite in node["commit"]["checkSuites"]["nodes"]]
            threads = pr["reviewThreads"]
            found = PullRequest(
                number=pr["number"], url=pr["url"], title=pr["title"], body=pr["body"], state=pr["state"], draft=pr["isDraft"],
                created=datetime.fromisoformat(pr["createdAt"].replace("Z", "+00:00")),
                head=pr["headRefOid"], branch=pr["headRefName"], base=pr["baseRefName"], mergeable=pr["mergeable"],
                merge_commit=(pr["mergeCommit"] or {}).get("oid"), threads=threads["totalCount"],
                open_threads=sum(not thread["isResolved"] for thread in threads["nodes"]),
                # 后续提交会留下一直排队的审查记录，所以只认「出过一次结果」。
                reviewed=any("greptile" in ((suite["app"] or {}).get("slug") or "") and suite["status"] == "COMPLETED"
                             and suite["conclusion"] in {"SUCCESS", "FAILURE", "NEUTRAL"} for suite in suites),
                checks=latest_checks(pr["head"]["nodes"][0]["commit"], pr["headRefOid"]),
            )
        except (KeyError, IndexError, TypeError, ValueError) as error:
            raise QueryFailed(f"读不懂 GitHub 返回的 PR 数据：缺 {error}") from error
        if found.state != "OPEN" or found.mergeable != "UNKNOWN":
            break
        pause(3)
    return found


def latest_base() -> str:
    answer = query_json("api", f"repos/{REPOSITORY}/git/ref/heads/{BASE_REF}")
    try:
        return answer["object"]["sha"]
    except (KeyError, TypeError) as error:
        raise QueryFailed("读不到最新 " + BASE_REF) from error


def job_log(job: int) -> str:
    """一次检查的日志，去掉颜色码再用。gh 2.97 起要带参数才输出带颜色码的日志；更早的版本不认识这个参数，不带就能读。"""
    request = ("api", f"repos/{REPOSITORY}/actions/jobs/{job}/logs")
    try:
        log = run_gh(*request, ALLOW_ESCAPES)
    except QueryFailed as error:
        # gh 自己不认识参数时，错误输出的第一行只有这一句。服务端报错里带着同样的字，不算，也不重读。
        if error.stderr.partition("\n")[0] != "unknown flag: " + ALLOW_ESCAPES:
            raise
        log = run_gh(*request)
    return ESCAPES.sub("", log)


def tested_base(pr: PullRequest, name: str) -> str:
    """必检实际跑在哪个基线上：以检查日志里检出的合并提交为准。Actions 的检查编号就是 job 编号。"""
    found = TESTED_MERGE.search(job_log(pr.checks[name].id))
    if not found or found.group(1) != pr.head:
        raise QueryFailed(f"{name} 的日志里没有候选 {pr.head[:8]} 的合并基线")
    return found.group(2)


def earlier_failures(pr: PullRequest) -> list[str]:
    """检查虽然跑在合并提交上，每次尝试的结果都记在候选提交上，filter=all 连复跑前的也列出来。"""
    answer = query_json("api", f"repos/{REPOSITORY}/commits/{pr.head}/check-runs?filter=all&per_page=100")
    try:
        if answer["total_count"] > 100:
            raise QueryFailed("候选的检查记录超过 100 条，没查全")
        return [f"{run['name']}（{run['html_url']}）" for run in answer["check_runs"]
                if run["name"] in (FAST_CHECK, *BUILD_CHECKS) and run["conclusion"] in {"failure", "timed_out"}]
    except (KeyError, TypeError) as error:
        raise QueryFailed("读不到候选的历次检查记录") from error


def judge(pr: PullRequest, candidate: str, for_merge: bool = False) -> Verdict:
    verdict = Verdict()
    if pr.state != "OPEN":
        verdict.blocked.append("PR 已" + {"MERGED": "合入", "CLOSED": "关闭"}.get(pr.state, pr.state))
    if pr.head != candidate:
        verdict.blocked.append("候选不是 PR 最新提交，PR 最新是 " + pr.head)
    if pr.base != BASE_REF:
        verdict.blocked.append(f"目标分支是 {pr.base}，不是 {BASE_REF}")
    if pr.mergeable == "CONFLICTING":
        verdict.blocked.append(f"和最新 {BASE_REF} 有冲突")
    elif pr.mergeable != "MERGEABLE":
        verdict.waiting.append("GitHub 还没算出有没有冲突")
    if pr.threads > 100:
        verdict.blocked.append(f"审查意见有 {pr.threads} 条，超过 100 条没查全")
    elif pr.open_threads:
        verdict.blocked.append(f"还有 {pr.open_threads} 条审查意见没解决（共 {pr.threads} 条）")
    if not pr.reviewed:
        if datetime.now(timezone.utc) - pr.created < REVIEW_GRACE:
            verdict.waiting.append("自动审查还没出结果")
        else:
            verdict.notes.append("PR 开了 15 分钟以上仍没有自动审查结果，报告里写明")
    for name in (FAST_CHECK, *BUILD_CHECKS):
        result = pr.result(name)
        if result == RUNNING and name in BUILD_CHECKS and not for_merge:
            verdict.notes.append(name + " 还在跑，合入前必须通过")
        elif result == RUNNING:
            verdict.waiting.append(name + " 还在跑")
        elif result != PASSED:
            verdict.blocked.append(f"{name} 没通过：{result}")
    if for_merge:
        if pr.draft:
            verdict.blocked.append("PR 还是草稿")
        if not CHINESE.search(pr.title) or not CHINESE.search(pr.body):
            verdict.blocked.append("PR 标题和正文要用简体中文，合并通知直接取它们")
        if not verdict.reasons:
            verdict.base = latest_base()
            for name in (FAST_CHECK, *BUILD_CHECKS):
                base = tested_base(pr, name)
                if base != verdict.base:
                    verdict.stale.append(f"{name} 跑在旧基线 {base[:8]} 上，最新是 {verdict.base[:8]}，要在最新基线上重跑")
            verdict.flaky = earlier_failures(pr)
    return verdict


class Parser(argparse.ArgumentParser):
    def error(self, message: str):
        # argparse 默认用 2 退出，会和「还不能送验」混在一起。
        self.exit(1, f"{self.format_usage()}参数不对：{message}\n")


def full_sha(text: str) -> str:
    if not re.fullmatch(r"[0-9a-f]{40}", text):
        raise argparse.ArgumentTypeError("候选要写 40 位完整 SHA")
    return text


def main(argv: list[str] | None = None) -> int:
    parser = Parser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("number", type=int, help="PR 号")
    parser.add_argument("candidate", type=full_sha, help="候选完整 SHA")
    parser.add_argument("--for-merge", action="store_true", help="按合入的要求核对")
    args = parser.parse_args(argv)
    action = "合入" if args.for_merge else "送验"
    print(f"PR #{args.number}  候选 {args.candidate}  核对时间 {datetime.now(timezone.utc):%Y-%m-%dT%H:%M:%SZ}", flush=True)
    try:
        verdict = judge(read_pull_request(args.number), args.candidate, args.for_merge)
    except QueryFailed as error:
        print(f"没查成，不能当作通过：{error}", file=sys.stderr)
        return 1
    for note in verdict.notes:
        print("提示：" + note)
    for run in verdict.flaky:
        print("提示：同一候选失败过、复跑才通过，报告里要有失败原文、复跑次数和结果：" + run)
    if verdict.reasons:
        print(f"不能{action}：\n- " + "\n- ".join(verdict.reasons))
        return 2
    print("可以" + action)
    return 0


if __name__ == "__main__":
    for stream in (sys.stdout, sys.stderr):
        stream.reconfigure(encoding="utf-8", errors="replace")
    raise SystemExit(main())
