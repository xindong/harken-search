# 声学分析存储维护

Harken Search 仍能读取旧的未压缩声学分析。新写入的详细帧只在压缩后更小时使用压缩格式；摘要、语义向量和分段向量不变。新格式不改帧率和数值，不需要重新分析素材。

## 迁移旧库的副本

构建维护工具：

```text
cmake --build build --config Release --target HarkenSimilarityMaintenance
```

关闭 Harken Search，确保源库和附属数据库不再写入。建议用完整的隔离副本作输入。传入该库的 `main.db`，以及一个尚不存在的输出目录：

```powershell
.\build\Release\HarkenSimilarityMaintenance.exe "E:\library-copy\main.db" "E:\library-compressed"
```

- 工具只读打开源库，压缩、回收空间和完整性检查都在新副本上完成。存在的 `blobs.db`、`waveforms.db` 随同复制，不改它们的内容。源素材不移动、不删除。
- 迁移后的 `main.db` 通过检查后才出现在输出目录。失败或中断时保留源库，未完成的 `main.pending.db` 不要作为库打开；重新执行时指定另一个新目录。
- 输出所在磁盘须预留完整库副本和 SQLite 重建需要的临时空间。工具会打印迁移行数及主库前后字节数。
- 先用支持新格式的 Harken Search 验证副本，再决定是否切换。降回旧版时使用原库；旧版不能读取压缩的详细帧。

## WAL 回收

正常数据库写入连接在 WAL 可复用时以 128 MiB 为保留目标；这不是活跃写入的大小上限。既有回收入口在读写占用时返回未完成，不等待释放读锁，也不会为此触发整库重建。64 KiB 页大小和文本索引不变。
