# Harken Studio 文档站前端规范（从官网源码扒出）

来源仓库：`E:/XDGit/xindong/harken-website/HarkenStudio/frontend`（只读，可看不可改）。Harken Search 手册页照抄这些**数值和结构**，不抄它的文案、品牌标志和产品内容。

核对日期：2026-11-26。官网源码改动后重读下列文件再更新本页。

## 要读的文件

| 文件 | 提供什么 |
| --- | --- |
| `src/variants/violet-pop/DocsPage.vue` | 三栏栅格、sticky、正文排版、代码块、断点 |
| `src/docs/theme.css` | 文档页语义色变量（`--docs-*`） |
| `src/variants/violet-pop/pop.css` | 底层色板（`--vp-cream` 等） |
| `src/docs/sidebar.css` | 左栏搜索框、目录树行高与状态 |
| `src/docs/DocumentOutline.vue` | 右栏「本页目录」、滚动高亮、窄屏浮层 |
| `src/docs/DocsSidebar.vue` | 左栏组成顺序：版本选择 → 搜索 → 目录 |
| `tools/docs/reader.css` | 面包屑、图注、上下篇、提示条 |

## 色板（文档页是浅色，与深色官网分开）

```css
--bg:      #f4f2ec;                 /* cream */
--surface: #fcfaf3;                 /* card */
--text:    #14142b;                 /* ink */
--muted:   color-mix(in srgb, #14142b 68%, #f4f2ec);
--line:    color-mix(in srgb, #14142b 18%, transparent);
--accent:  #4650db;                 /* blurple-deep，链接、当前项、焦点环 */
--hover:   color-mix(in srgb, #c7d7f2 36%, transparent);
--active:  color-mix(in srgb, #c7d7f2 60%, #f4f2ec);
```

强调色只用于链接、当前项、焦点环、引用条；正文和标题一律用 `--text`。`color-scheme: light`，不再跟系统深色切换。

## 版面

- 页容器左右各 40px；三栏 `grid`：`250px` 目录、`clamp(28px,4vw,56px)` 间隔、`minmax(0,1fr)` 正文，**≥1200px** 才加第四列 `clamp(190px,16vw,240px)` 本页目录。
- 正文容器内边距：上 `clamp(28px,4vw,52px)`，下 `clamp(56px,7vw,96px)`。
- 左栏与右栏 sticky，`max-height: 100dvh` 内部滚动；分栏线是 1px `--line`。
- 断点：**≤1199px** 右栏收起（改为顶部可展开「本页目录」）；**≤860px** 变单栏，左栏成为横向块，页容器降到左右 20px；≤640px 双列内容塌成单列。
- 阴影只在浮层上：`0 12px 36px` ink 16%。

## 排版

| 元素 | 值 |
| --- | --- |
| 正文 | 15px / 1.75 |
| h1 | 26px / 700 / 1.35，下内边距 10px + 1px 分隔线 |
| h2 | 21px，h3 17px，h4 15px；700，行高 1.35 |
| 标题外边距 | `1.6em 0 .6em`，第一个标题 `margin-top:0` |
| 段落 | `0 0 1em` |
| 列表 | 左内边距 24px，`li` 下边距 .3em |
| 引用 | 左边 3px 强调色，`6px 16px`，文字用 muted |
| 分隔线 | 上下 28px |
| 表格 | 14px，单元格 `8px 12px`，1px 边框，表头 `--surface` 上色；三列表格最小宽 640px |
| 行内代码 | mono 0.9em，`0.15em 0.4em`，圆角 4px，底色 `--hover` |
| 代码块 | 圆角 10px，内边距 16px，1px 边框，`--surface` 底；复制按钮 44px 见方 |
| 链接 | 强调色，无下划线，hover 才加下划线 |
| 面包屑 | 12px，间距 8px，muted，下外边距 18px |
| 图注 | 12px，muted，上外边距 8px |

## 组件尺寸

- 左栏搜索框：整宽，12px 字，圆角 6px，内边距 `8px 10px 8px 30px`（30px 留给左侧放大镜）。
- 目录行：最小高 38px，圆角 7px，标签 13px / 600；当前项 `--active` 底色 + 强调色文字；hover 只换底不换字色。
- 右栏目录：标题 12px / 600 加 `letter-spacing:.04em`；条目 13px / 1.55，左内边距 `13px + 层级×12px`，当前项强调色 + 600。
- 焦点环：`2px solid 强调色`，`outline-offset:3px`（目录树内用 -2px）。
- 窄屏浮层：目录按钮 34px 高、6px 圆角、1px 边框；面板宽 `min(288px, 100vw - 40px)`。

## 照抄与不照抄

- 抄：栅格与断点、字号/行高、语义色关系、行高与命中尺寸、sticky 行为、正文排版。
- 不抄：Harken Studio 的品牌标志、导航项、版本下拉（用户 2026-11-26 明确手册不显示版本号）、示例文案、它与产品命令相关的内容。
- 离线单文件不引外部字体：官网用 Space Grotesk，手册退到 `"Segoe UI", "Microsoft YaHei UI", "PingFang SC", system-ui`，其余数值保持一致。
