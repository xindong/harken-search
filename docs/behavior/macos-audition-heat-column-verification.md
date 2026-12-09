# macOS 试听热度列复验

此流程验证素材库结果表中的「试听热度」是不是普通列。只确认列名出现，不足以证明它能调宽、换位或保留布局。

## 构建并标记候选

在 Apple Silicon 上，从无未提交源码改动的候选工作树执行：

```sh
git rev-parse HEAD
cmake -S . -B build-mac-qa -G Ninja -DCMAKE_BUILD_TYPE=Debug -DCMAKE_OSX_ARCHITECTURES=arm64
cmake --build build-mac-qa --target HarkenSearch TestAuditionHeat TestCoreWorkspaceStyle
ctest --test-dir build-mac-qa --output-on-failure -R '^(TestAuditionHeat|TestAuditionHeatContract|TestCoreWorkspaceStyle)$'
```

保留候选提交号、构建及测试输出、完整应用 ZIP 的 SHA-256，以及解包后应用可执行文件的 SHA-256。用解包后的同一个应用做下面的操作；不同版本的截图不可混用。

## 同包实窗复验

1. 在隔离用户目录和独立 SQLite 测试库中准备六条合成 WAV，试听次数分别为 9、10、50、100、200、1000。打开测试库，在结果表右侧找到「试听热度」。9 次应留空，其余依次显示灰、蓝、青、紫、橙色点；深浅主题都检查。
2. 拖列头到「封面」左侧，再拖列头边界改变宽度。记录调整前后的顺序和宽度。缩窄窗口并横向滚动，确认热度列随表格滚动，不固定在右边。
3. 正常关窗后，用同一应用和用户目录重开。确认列序和宽度未变，测试 WAV 的摘要和库内试听次数也未变。
4. 用另一份隔离配置载入只有 24 列的旧布局（显示封面）。为一列设置易于辨认的宽度；启动后应追加第 25 列并保留先前宽度。正常退出再启动，确认不会再次迁移或覆盖已保存的布局。

保留同一个候选的关键截图和交互记录，另记拖动的落点和默认窗口是否需要横滚。布局可用性的取舍与本次功能自验分开记录。
