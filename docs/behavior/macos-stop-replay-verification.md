# macOS 停止后有声重播复验

本流程验证真实 Mac 窗口和音频输出。只看到计时归零、录音含非零采样，或通过音频策略单测，都不能单独证明从文件开头有声重播。

## 构建同一候选

在 Apple Silicon 上，从无未提交源码修改的候选工作树执行，并保留提交号、构建输出和测试回执：

```sh
git rev-parse HEAD
cmake -S . -B build-mac-qa -G Ninja -DCMAKE_BUILD_TYPE=Debug -DCMAKE_OSX_ARCHITECTURES=arm64
cmake --build build-mac-qa --target HarkenSearch TestAudioStopResetPolicy TestAudioPlaybackCursor
ctest --test-dir build-mac-qa --output-on-failure -R '^(TestAudioStopResetPolicy|TestAudioPlaybackCursor|TestMacosHostLibraryWatcherContract)$'
```

交付完整的 `HarkenSearch.app`，不是单独的可执行文件。用同一个打包后重新解出的应用实测，记录 ZIP 和包内可执行文件的 SHA-256。测试用本机临时签名不等于发行签名；若签名时调整包内资源位置，要记录调整并在解包后再次检查签名。

## 同包实窗复验

1. 用独立的 `HOME`、`CFFIXED_USER_HOME`、`TMPDIR` 和测试库启动解包后的应用；不要使用真实素材库。导入一段合成 WAV：开头约 0.65 秒为 400 Hz，之后为 900 Hz，总长 20 秒。关闭淡入淡出及循环。
2. 双击测试文件首播，观察计时前进并录下应用输出。播约 6 秒后按句点停止：计时显示 `00:00:00.00`，并保持无声。
3. 保持同一文件已选中，按空格重播，再按句点停止；连续完成三轮。每轮录音应先出现 400 Hz，再过渡到 900 Hz，开头响度与首播一致，停止后归零且无自行续播。不要用双击重新载入文件代替重播。
4. 保留首播与三次重播的音频、停止前后的截图、测量数据与构建日志，并将证据绑定到本次候选和整包摘要。再解包或更换二进制后若字节不同，不能沿用旧候选的录音。

## 区域循环与既有传输操作

- 在「键盘快捷键」中确认当前预设的 Stop 为 `Period`，再回到素材列表。如需确认句点确实被应用收到，可在隔离配置中用快捷键编辑器捕获一次，然后清除该测试绑定，恢复预设。
- 先验证打开淡入淡出时的完整文件播放。在非零位置按句点，检查播放停止、计时归零，并在至少两秒内保持归零和静音。
- 选中一个短区间并打开循环。播放后先观察计时从出点回到入点，确认区域确实在循环，再在仍出声时按句点。用截图和同一窗口的应用音轨确认归零后至少两秒没有自行播放。
- 关闭循环并清除入点和出点，开始播放后用空格暂停，确认停在非零位置并静音。另用既有 Stop 命令确认停止会回到零。关掉防爆音淡入再播，检查开头可以听到 400 Hz，随后切到 900 Hz。
