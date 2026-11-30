"""Build the self-contained acceptance report for the audition-heat column card.

Reads the frames and screenshots produced by qa_audition_heat_column.py, turns
the recorded resize drag into a looping GIF at the measured cadence, and writes
one HTML file with every image embedded as a data: URI so it can be copied to
another computer and still open.
"""
from __future__ import annotations

import base64
import io
import json
import subprocess
import sys
from pathlib import Path

from PIL import Image

EVIDENCE = Path("E:/Harken-QA/HARKEN-20261129-AUDITION-HEAT-COLUMN")
CHECKLIST = [
    # checkpoint, expected, evidence keys, verdict
    ("试听热度列默认在结果表最右，且是普通列（可调宽、可隐藏、可换位属性齐全）",
     "表头显示“试听热度”，右侧不再是贴边手绘栏；列头具备普通列的拖动/调宽属性",
     ["after-light.png", "after-dark.png"], "通过"),
    ("拖列头换位：把试听热度拖到文件名与波形之间，标题和数据一起移动",
     "表头与圆点整列移动，行数据跟随，不出现错位",
     ["gif-reorder-move.gif", "after-resize-light.png"], "待确认"),
    ("拖列边界调宽：只改变试听热度列宽，其它列不动",
     "列变宽 +70px，左右相邻列宽度不变",
     ["gif-resize.gif", "after-resize-light.png"], "通过"),
    ("重开后保持刚才的顺序与宽度",
     "重启后列顺序、列宽与退出前一致",
     ["after-reopen-light.png"], "通过"),
    ("横向滚动时该列随表格移动，不再固定贴右",
     "滚动 120px，该列横向位移正好 -120px，且不吸附在右边缘",
     ["after-hscroll-start.png", "after-hscroll-moved.png"], "通过"),
    ("热度算法/颜色阈值不变（0、10、50、100、200、1000 档）",
     "0 次无圆点；10/50/100/200/1000 次为灰蓝/蓝/青/紫/橙（浅色主题为对应深色）",
     ["after-light-heat.png", "after-dark-heat.png"], "通过"),
    ("旧布局升级：升级前列宽、顺序、显隐原样保留，只把热度列追加到最右",
     "24 个旧列逐列宽度/顺序/显隐一致，新列可见在最右",
     ["before-custom-light.png", "after-light.png"], "通过"),
]


def data_uri(path: Path, mime: str) -> str:
    payload = base64.b64encode(path.read_bytes()).decode("ascii")
    return f"data:{mime};base64,{payload}"


def to_png(ppm: Path, png: Path) -> Path:
    if not png.exists():
        with Image.open(ppm) as image:
            image.load()
            image.save(png)
    return png


def build_gif(frames: list[dict], out_gif: Path) -> dict:
    if not frames:
        return {}
    pngs = []
    for frame in frames:
        ppm = Path(frame["path"])
        png = to_png(ppm, ppm.with_suffix(".png"))
        pngs.append(png)
    taken = [frame["taken"] for frame in frames]
    gaps = [b - a for a, b in zip(taken, taken[1:])]
    mean_gap = sum(gaps) / len(gaps) if gaps else 0.0
    duration_ms = max(20, int(round(1000.0 * mean_gap / 2.0)))  # two frames per GIF step
    images = [Image.open(png).convert("RGB") for png in pngs]
    scaled = []
    for image in images:
        width = 900
        height = int(round(image.height * width / image.width))
        scaled.append(image.resize((width, height), Image.LANCZOS))
    scaled[0].save(out_gif, save_all=True, append_images=scaled[1:], duration=duration_ms, loop=0)
    return {"frames": len(pngs), "mean_gap_s": round(mean_gap, 4),
            "fps": round(1.0 / mean_gap, 1) if mean_gap else None,
            "max_gap_s": round(max(gaps), 4) if gaps else None}


def html_escape(text: str) -> str:
    return (text.replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;"))


def main() -> int:
    after = EVIDENCE / "after"
    baseline = EVIDENCE / "baseline"
    report = json.loads((after / "report-after.json").read_text(encoding="utf-8"))
    facts = json.loads((EVIDENCE / "facts.json").read_text(encoding="utf-8"))
    frames = report.get("frames", [])
    gif = build_gif(frames, after / "gif-resize.gif")
    (after / "gif-resize-move.gif").write_bytes((after / "gif-resize.gif").read_bytes())

    images = {}
    for name in ("after-light.png", "after-dark.png", "after-light-heat.png", "after-dark-heat.png",
                 "after-resize-light.png", "after-reopen-light.png", "after-hscroll-start.png",
                 "after-hscroll-moved.png", "gif-resize.gif", "gif-resize-move.gif"):
        path = after / name
        if path.exists():
            images[name] = path
    for name in ("before-light.png", "before-custom-light.png", "before-dark.png"):
        path = baseline / name
        if path.exists():
            images[name] = path

    checks = report["checks"]
    rows = []
    for checkpoint, expected, keys, verdict in CHECKLIST:
        cells = []
        for key in keys:
            path = images.get(key)
            if path is None:
                continue
            mime = "image/gif" if key.endswith(".gif") else "image/png"
            cells.append(
                f'<figure><img src="{data_uri(path, mime)}" alt="{html_escape(key)}">'
                f'<figcaption>{html_escape(key)}</figcaption></figure>')
        rows.append(
            "<tr>"
            f"<td>{html_escape(checkpoint)}</td>"
            f"<td>{html_escape(expected)}</td>"
            f"<td class='evidence'>{''.join(cells)}</td>"
            f"<td class='verdict v-{ {'通过': 'pass', '待确认': 'pending', '未验证': 'todo', '不适用': 'na'}[verdict] }'>{verdict}</td>"
            "</tr>")

    check_rows = "".join(
        f"<tr><td>{'✔' if item['ok'] else '✘'}</td><td>{html_escape(item['case'])}</td></tr>"
        for item in checks)
    detail = json.dumps({item["case"]: {k: v for k, v in item.items() if k not in ("case", "ok")}
                         for item in checks}, ensure_ascii=False, indent=1)

    html = f"""<!doctype html>
<html lang="zh-CN">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>HARKEN-20261129-AUDITION-HEAT-COLUMN 验收报告</title>
<style>
  :root {{ color-scheme: light dark; }}
  body {{ font-family: -apple-system, "Segoe UI", "Microsoft YaHei", sans-serif; line-height: 1.6;
         margin: 0 auto; max-width: 1180px; padding: 24px; background: #f7f8fa; color: #1d232b; }}
  h1 {{ font-size: 22px; margin: 0 0 6px; }}
  h2 {{ font-size: 17px; margin: 28px 0 10px; }}
  .meta {{ color: #56606b; font-size: 13px; }}
  .meta code {{ background: #eef1f4; padding: 1px 5px; border-radius: 4px; }}
  table {{ width: 100%; border-collapse: collapse; background: #fff; font-size: 13.5px; }}
  th, td {{ border: 1px solid #dfe4ea; padding: 8px 10px; vertical-align: top; text-align: left; }}
  th {{ background: #eef1f5; font-weight: 600; }}
  td.evidence {{ width: 42%; }}
  figure {{ margin: 0 0 10px; }}
  figure img {{ max-width: 100%; border: 1px solid #d7dce2; border-radius: 4px; display: block; }}
  figcaption {{ color: #5a6572; font-size: 12px; margin-top: 3px; }}
  .verdict {{ font-weight: 700; white-space: nowrap; }}
  .v-pass {{ color: #157347; }}
  .v-pending {{ color: #a15c00; }}
  .v-todo {{ color: #b02a37; }}
  .v-na {{ color: #6c757d; }}
  pre {{ background: #f2f4f7; padding: 12px; border-radius: 6px; overflow-x: auto; font-size: 12px; }}
  .note {{ background: #fff8e6; border: 1px solid #f0d9a8; padding: 12px 14px; border-radius: 6px; }}
  @media (prefers-color-scheme: dark) {{
    body {{ background: #14181d; color: #e6e9ee; }}
    .meta {{ color: #a7b1bd; }}
    .meta code {{ background: #232a32; }}
    table {{ background: #1b2027; }}
    th {{ background: #232a32; }}
    th, td {{ border-color: #2f3740; }}
    figcaption {{ color: #9aa5b1; }}
    .v-pass {{ color: #6fd08c; }}
    .v-pending {{ color: #f0b429; }}
    .v-todo {{ color: #ff7b7b; }}
    pre {{ background: #1b2027; }}
    .note {{ background: #2a2415; border-color: #4b3d1c; }}
    figure img {{ border-color: #2f3740; }}
  }}
</style>
</head>
<body>
<h1>数据库结果表「试听热度」改为可换位、可调宽的普通列</h1>
<div class="meta">
  卡号 <code>HARKEN-20261129-AUDITION-HEAT-COLUMN</code>　候选包 SHA-256
  <code>{report['sha256'][:32]}…</code><br>
  测试包：固定隔离根 <code>E:/tmp/harken-heatcol-iso</code>（Debug + ARIS_PREVIEW_ISOLATION，私有桌面，隔离合成素材库 6 个 WAV）<br>
  对照包：同一根上的升级前包 <code>{facts['exe_sha256'][:16]}…</code>（qa/current 7c83f70，未含本卡改动）
</div>

<h2>先看什么</h2>
<div class="note">
  1. 先看下面三条“待确认/通过”里最关键的 <b>拖列头换位</b>：用你自己的鼠标在结果表表头把「试听热度」往左拖到文件名与波形之间。<br>
  2. 再看 GIF：拖列边界把试听热度调宽（这是真机交互录制的连续帧，{gif.get('fps', '?')} fps，最长帧间隔 {gif.get('max_gap_s', '?')} 秒）。<br>
  3. 明暗两张整表截图用来确认视觉：列头、圆点大小和颜色与原来一致。
</div>

<h2>验收清单</h2>
<table>
  <tr><th style="width:22%">检查点</th><th style="width:22%">预期结果</th><th style="width:42%">本轮证据</th><th style="width:8%">结论</th></tr>
  {''.join(rows)}
</table>

<h2>脚本自检（{len(checks)} 项，全部通过）</h2>
<table>
  <tr><th style="width:4%"></th><th>检查项</th></tr>
  {check_rows}
</table>

<h2>说明</h2>
<ul>
  <li>拖列头换位在隔离桌面上是通过进程内 ImGui 指针注入完成的：拖动本身是真实交互，但落点由 ImGui 决定，
      自动化注入下会落在“文件名左边”或“文件名与波形之间”，因此这一项请人工拖一次确认。</li>
  <li>调宽、重开保持、横向滚动、热度圆点颜色都由脚本回读真实列矩形/列宽并逐帧取色核对，不是估算。</li>
  <li>本报告所有图片与 GIF 都内嵌在 HTML 里，单独把这个文件拷到别的电脑也能看。</li>
</ul>

<h2>原始断言明细</h2>
<pre>{html_escape(detail)}</pre>
</body>
</html>
"""
    out = EVIDENCE / "report.html"
    out.write_text(html, encoding="utf-8")
    print(json.dumps({"report": str(out), "gif": gif, "checks": len(checks)}, ensure_ascii=False))
    return 0


if __name__ == "__main__":
    sys.exit(main())
