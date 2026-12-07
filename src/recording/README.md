# 持久接收流录制

构建目标 `novaterm_history_recording`，负责 `HistoryRecorder`、块文件存储（`HistoryChunkStore`）、SQLite 索引（`HistoryIndex`）、保留/配额策略（`HistoryRetentionPolicy`）及异步 `HistoryService`（后台线程与 GUI 线程之间采用合并的事件驱动队列唤醒，不常驻定时轮询）。依赖 `Qt::Core`、私有 `Qt::Sql`、OpenSSL Crypto 和线程库，不依赖 MCP 或 LZ4 Scrollback。

- **摘要与平台依赖**：`HistoryChunkStore` 对 ≥4096 字节的大记录载荷使用 OpenSSL EVP SHA-256 加速，小块及失败回退沿用 Qt SHA-256（摘要算法与 32 字节落盘格式一致）。Windows 静态 OpenSSL Crypto 的 `crypt32`/`ws2_32` 依赖由本库向上传递。
- **类型与组合边界**：`HistoryTypes.h` 提供记录、范围、完整性和捕获描述的值类型契约；离线读取可引用这些类型而不链接具体录制后端。本目录不负责授权、搜索、终端屏幕或 Agent 编排；录制源与离线 `HistoryReadPort` 的接线位于 [`../resources/RecordingHistoryReadAdapter.h`](../resources/RecordingHistoryReadAdapter.h)。
- **测试入口**：行为测试位于 `tests/recording/`，CTest 标签为 `recording`。
