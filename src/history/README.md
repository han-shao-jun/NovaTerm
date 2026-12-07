# 内存终端历史与 LZ4

本目录负责当前终端 Scrollback 的块编码、可选 LZ4 压缩、后台预算与冷块读取，构建目标为 `novaterm_history`。压缩默认关闭；关闭压缩仍使用同一个历史后端。

- **块编码**：`ScrollbackBlockCodec` 按精确字节数单次分配、逐字段小端序列化，不直接拷贝带 padding 的结构体内存；解码端保留完整尺寸、枚举与边界校验。
- **预算与回收**：冷块解压前同时预留行数据和 LZ4 临时缓冲额度，解压结束即归还临时额度。触及单终端预算时优先回收该终端最久未访问且无人持有的块；若进程总预算仍不足，再从共享缓存回收。读取者持有的块继续计入预算，额度不足时可沿原日志游标稍后重试。
- **无 Qt 边界**：`ChunkedScrollback`、快照、块和日志分页代码位于 `src/core/scrollback/`，与本目录共同编入纯 C++17 库 `novaterm_history`。独立无 Qt 验证入口为 `tests/history-noqt`，不链接 Qt、MCP、录制、搜索或 UI。

相关模块：
- 持久接收流录制：[`../recording/`](../recording/README.md)
- 离线历史授权、读取与搜索：[`../historysearch/`](../historysearch/README.md)
- MCP 通过 Core/Session 窄端口读取当前缓存；读取不会自动开启压缩或录制。
