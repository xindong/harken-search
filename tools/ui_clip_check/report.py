"""Generate a standalone, phone-readable development report with captured frames."""
from __future__ import annotations

from base64 import b64encode
from collections import Counter, defaultdict
from html import escape
from pathlib import Path
import subprocess
import sys
import tempfile


def picture(path):
    # Keep original PNGs unmodified beside the measured geometry. The HTML only
    # embeds downscaled copies, once per failing view. No network or JS needed.
    with tempfile.TemporaryDirectory() as tmp:
        preview = Path(tmp) / "frame.jpg"
        if sys.platform == "darwin":
            subprocess.run(["sips", "-Z", "1040", "-s", "format", "jpeg", "-s", "formatOptions",
                            "78", str(path), "--out", str(preview)], check=True, stdout=subprocess.DEVNULL)
        else:
            try:
                from PIL import Image
            except ImportError:
                return "data:image/png;base64," + b64encode(path.read_bytes()).decode("ascii")
            with Image.open(path) as image:
                image.thumbnail((1040, 1040))
                image.convert("RGB").save(preview, quality=78)
        return "data:image/jpeg;base64," + b64encode(preview.read_bytes()).decode("ascii")


STYLE = """
*{box-sizing:border-box}body{margin:0;background:#f3f6fa;color:#182334;font:16px/1.55 system-ui,sans-serif}
main{max-width:1050px;margin:auto;padding:22px}h1{font-size:clamp(23px,4vw,34px);margin:7px 0}
h2{font-size:21px;margin:26px 0 10px}h3{font-size:17px}p{margin:6px 0}small,code{overflow-wrap:anywhere}
small{color:#536273}code{font-size:13px}header,details,.box{border:1px solid #dbe3ed;background:white;
padding:16px;border-radius:12px;margin-bottom:10px}summary{cursor:pointer}img{width:100%;height:auto;
border-radius:8px;display:block;margin:10px 0}figure{margin:16px 0 26px}ol{padding-left:20px}
.bad{color:#ad3420}.good{color:#156546}b{font-weight:650}
.grid{display:grid;grid-template-columns:repeat(3,minmax(0,1fr));gap:9px;margin:14px 0}
.grid div{border-radius:9px;padding:11px;background:#eff3fa}.grid b{display:block;font-size:24px}
a{color:#185694}summary span{display:inline-block;margin-right:7px}
@media(max-width:600px){main{padding:10px}header,details,.box{padding:12px}
.grid div{padding:7px;font-size:13px}.grid b{font-size:20px}figure{margin:8px 0 18px}}
"""


def describe(f):
    kind = f["kind"]
    if kind == "status-ink-clipped":
        return "状态栏墨迹越过可见边界，" + "、".join(
            f"{name} {d:g}" for name, d in zip("左上右下", f["overflow"]) if d > 0)
    if kind == "no-full-row":
        return f"表体可用 {f['available']:g}，完整首行需要 {f['needed']:g}，首行未完整显示"
    if kind in ("control-outside-window", "text-outside-control"):
        box = f.get("box", f.get("text"))
        limit = f["limit"]
        delta = [limit[0] - box[0], limit[1] - box[1], box[2] - limit[2], box[3] - limit[3]]
        sides = "、".join(f"{name} {d:.1f}" for name, d in zip("左上右下", delta) if d > .5)
        return ("控件越过可见边界" if "window" in kind else "文字超出控件") + "，" + sides
    return {"unregistered-page": "未登记的新页面", "missing-page": "登记页未打开",
            "missing-geometry": "未采到有效位置"}.get(kind, kind)


def render(out, report, rules, name):
    session, cases = report["session"], report["cases"]
    count = len(cases)
    issues = [f for case in cases for f in case["failures"]]
    no_rows = sum(any(f["kind"] == "no-full-row" for f in c["failures"]) for c in cases)
    bad_settings = sum(any(f["page"].startswith("settings.") for f in c["failures"]) for c in cases)
    by_page = Counter(f["page"] for f in issues)
    mode = ("负控 · " + report["negative"] if report["negative"]
            else "留存数据复算" if report["replay"] else "实机测量")
    pages = rules["pages"]
    platform = {"darwin": "macOS", "win32": "Windows"}.get(session["platform"], session["platform"])
    sections = [f"""<!doctype html><html lang="zh-CN"><meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1"><title>界面裁剪检查 · {platform}</title>
<style>{STYLE}</style><main><header><small>HARKEN SEARCH　/　{platform}　/　{escape(mode)}</small>
<h1>结果列表、底部状态栏和设置页裁剪检查</h1>
<p>共 {count} 组，{sum(not c['failures'] for c in cases)} 组无告警，{len(issues)} 条告警。检查用时 {report['seconds']:.2f} 秒。</p>
<div class="grid"><div>首行放不下<b>{no_rows} / {count}</b></div>
<div>设置页告警<b>{bad_settings} / {count}</b></div>
<div>状态栏告警<b>{len(report['statusWithIssues'])} / {count}</b></div></div>
<p>先测原始结果列表，再收起波形测独立状态栏，恢复波形后检查设置导航页。收起组、二级弹窗和其他产品页面未覆盖。开发检查结果不代表独立验收。</p>
<small>代码 HEAD　<code>{escape(session['commit'])}</code><br>测试程序 SHA-256　<code>{escape(session['binary'])}</code></small>
</header><div class="box"><b>如何读图</b><p>每组使用独立三文件测试库。坐标为 ImGui 逻辑单位，表体扣除表头和滚动条。按首屏判定，越界控件可自动滚到所在位置补图。每个组合、页面、控件按错误类型列出，补图不重复计数。</p>
<small>例外仅限登记的滚动轴或带省略号的文字。首行检查不豁免。所有图片已内嵌，图下标明原始 PNG 相对路径。</small></div>"""]
    sections.append("<h2>按页面统计</h2><div class=box>" +
                    "　".join(escape(pages.get(k, k)) + f" {n}" for k, n in by_page.most_common()) +
                    ("没有告警" if not issues else "") + "</div><h2>按组合查看</h2>")
    for i, case in enumerate(cases):
        errors = case["failures"]
        lang = {"zh": "中文", "en": "英语", "ja": "日语"}[case["language"]]
        window = "最小" if case["window"] == "min" else "默认"
        w, h = case["size"]
        summary = f"{case['scale']}%　{window} {w:g}×{h:g}　{lang}"
        row = case["row"]
        sections.append(f"""<details {'open' if i == 0 else ''}><summary><span><b>{summary}</b></span>
<span class="{'bad' if errors else 'good'}">{len(errors)} 条告警</span><small>{case['seconds']:.2f} 秒</small></summary>
<p>表体可用高度 {row.get('available', '未知')}，行高 {row.get('needed', '未知')}。共 {len(case['pages'])} 个页面，{case['controls']} 个控件记录。</p>""")
        shots = defaultdict(list)
        for issue in errors:
            shots[issue["image"]].append(issue)
        status = case["status"]
        verdict = "完整" if status["fits"] else "未通过"
        sections.append(f'<p>状态栏{verdict}，测得 {len(status["runs"])} 段文字。'
                        f'系统倍率 {case["dpi"]:g}，合计倍率 {case["effectiveScale"]:g}。</p>')
        if status["fits"]:
            path = out / case["case"] / "frames" / status["image"]
            sections.append(f'<figure><img loading="lazy" alt="{summary} 状态栏" src="{picture(path)}">'
                            f'<figcaption><small>{escape(path.relative_to(out).as_posix())} · '
                            f'第 {status["frame"]} 帧</small></figcaption></figure>')
        for image, group in shots.items():
            path = out / case["case"] / "frames" / image
            title = escape(pages.get(group[0]["page"], group[0]["page"]))
            sections.append(f"<figure><h3>{title}</h3><ol>")
            for f in group:
                caption = f.get("label") or ""
                if caption:
                    caption = " · " + escape(caption)
                sections.append(f"<li><code>{escape(f['control'])}</code>{caption}，{escape(describe(f))}</li>")
            sections.append(f"""</ol><img loading="lazy" alt="{summary} {title}" src="{picture(path)}">
<figcaption><small>{escape(path.relative_to(out).as_posix())} · 第 {group[0]['frame']} 帧</small></figcaption></figure>""")
        sections.append("</details>")
    sections.append("</main></html>")
    (out / (name + ".html")).write_text("".join(sections), encoding="utf-8")
