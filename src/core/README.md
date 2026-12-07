# Terminal Core Layer

终端核心模块，负责 VT 协议解析、屏幕缓冲、历史回滚、重排与异步搜索；核心数据结构与算法不依赖 Qt GUI。

## 模块划分

- **`CoreTypes.h` / `ThreadNaming.*`** — 无 Qt 基础类型（`isize`/`u8`/`u32`/`u64`/`ByteView`）与跨平台 OS 线程命名
- **`terminal/`** — `VTAdapter`（隔离 libvterm）、`ScreenBuffer`、`BoundedByteQueue`、`KeyMapper`、`TerminalCore`（Parser 工作线程与线程安全门面）
- **`scrollback/`** — `ChunkedScrollback`、`ScrollbackChunk`、`ScrollbackSnapshot`、`LineLayout`（异步重排）、`TerminalLog`（B1 稳定日志分页）
- **`search/`** — `SearchEngine`（异步字面/正则搜索，代际取消）

> **边界说明**：纯 C++ 历史存储与压缩后端位于 [`../history/`](../history/README.md)（独立无 Qt 目标 `novaterm_history`）；`TerminalCore`、`SearchEngine`、`ReflowEngine` 目前仍保留 `QObject` 门面，因此 `novaterm_core` 仍链接 `Qt::Core` / `Qt::Gui`。
