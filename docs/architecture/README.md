# NovaTerm 架构文档索引

本目录收录 NovaTerm（`0.2.x`）的架构配套文档。统一架构总览位于 [`docs/ARCHITECTURE.md`](../ARCHITECTURE.md)；本目录中的配置、渲染、路线图和阶段文档用于补充各模块细节与边界。

## 阅读顺序

1. [总体架构](../ARCHITECTURE.md)：系统边界、数据流、线程、所有权和目录映射。
2. [配置、Profile 与主题](Configuration_Profile_Theme.md)：配置分层、终端配色方案、凭据存储与 Profile 目标设计。
3. [渲染架构](Rendering_Architecture.md)：Snapshot、调度、命令缓存、QRhi 与 Glyph 系统。
4. [阶段路线图](Development_Roadmap.md)：P0～P9 的依赖关系、当前状态与质量门。
5. `stages/`：各阶段实施与现状说明（含 [Windows Terminal 渲染架构](Windows_Terminal_Rendering_Architecture.md) 对照参考）。
6. P8 AI MCP 专项：[文档导航](stages/P8_AI_MCP_Interface/README.md)、[总体架构](stages/P8_AI_MCP_Interface/00_Overall_Architecture.md)、[现行契约](stages/P8_AI_MCP_Interface/02_Current_MCP_Contract.md)（20 工具、统一令牌与五项默认会话权限 + 可选宽松权限）、[缺口与证据](stages/P8_AI_MCP_Interface/03_Gaps_and_Evidence.md)、[B4 测试工作台](stages/P8_AI_MCP_Interface/B4_Test_Report.html)、[验收档案](stages/P8_AI_MCP_Interface/records/README.md)。
7. 专项计划与平台调查：
   - [LZ4 历史压缩实施计划](LZ4_Scrollback_Implementation_Plan_2026-10-17.md)（P4 可选增量，默认关闭，独立无 Qt 模块边界见 `src/history/README.md`）
   - [ConPTY 句柄泄漏排查](ConPTY_Handle_Investigation_2026-10-19.md)（Windows 系统 ConPTY 句柄平台缺陷独立对照证据）

## 阶段文档

| 阶段 | 状态 | 文档 |
| --- | --- | --- |
| P0 基线与构建拆分 | 已完成（2026-07-29） | [P0](stages/P0_Baseline_and_Build.md) |
| P1 ScreenBuffer 与 VTAdapter | 退出标准已达成；剩余两个不阻塞边角项（活动屏幕不参与搜索、`dim`/`protectedCell` 无 vendored libvterm screen 来源） | [P1](stages/P1_ScreenBuffer_and_VTAdapter.md) |
| P2 异步 Parser 与背压 | 功能与 20 MiB/s 性能目标完成（2026-08-01） | [P2](stages/P2_Async_Parser_and_Backpressure.md) |
| P3 增量渲染 | 实现与 Vulkan/OpenGL 实机 60 FPS 跑分完成；待高刷新率、资源恢复与人工视觉验收 | [P3](stages/P3_Incremental_Rendering.md) |
| P4 Chunked Scrollback 与搜索 | 原 P4 已完成；LZ4 可选增量已接入（默认关闭），性能/长稳验收未完成 | [P4](stages/P4_Chunked_Scrollback_and_Search.md) |
| P5 Glyph 与 GPU 管线 | 实施完成；Linux Vulkan/OpenGL、Windows D3D11/D3D12 与 30 分钟长稳验收完成；macOS Metal、多屏 DPR 与 120/144 Hz 验收待补 | [P5](stages/P5_Glyph_and_GPU_Pipeline.md) |
| P6 Session 与 Transport | 进行中：四种 Transport 与「1 View 拥有 1 Session」已落地；剩 keyboard-interactive、`close(CloseMode)`、`exited`→UI、`ProfileStore` 持久化与通用 contract tests | [P6](stages/P6_Session_and_Transport.md) |
| P7 系统资源查询 | 已实现为内置功能（常驻监控面板与系统信息窗口）；远端性能量化验收待补 | [P7](stages/P7_System_Resource_Monitor.md) |
| P8 AI MCP 接口 | 20 工具与统一授权已落地，Windows/Linux 安全本地读写后端已实现；macOS 文件后端、托管提权适配器及 B4 真机/客户端/性能验收未完成 | [MCP 契约](stages/P8_AI_MCP_Interface/02_Current_MCP_Contract.md) |
| P9 文件传输协议 | 纯 C++ 协议库、串口 Session 接线、侧边传输面板与完整传输窗口已落地；Linux/Windows 软件测试已通过，macOS 与真实 UART 验收待补 | [P9](stages/P9_File_Transfer_Protocols.md) |

## 文档权威性

- `docs/ARCHITECTURE.md` 与当前源码为判断依据；发生冲突时以现行源码为准。
- 各阶段状态以 `stages/P*.md` 自身状态为准；上方阶段表为同步摘要。
- 状态只有在代码、自动化测试与相应验收完成后才能标为“已完成”，未验证平台或真机边界须单独标明。

## 统一术语

| 术语 | 含义 |
| --- | --- |
| Cell | NovaTerm 自有终端单元，不是 `VTermScreenCell` |
| ScreenBuffer | Parser 可写的活动屏幕模型 |
| TerminalSnapshot | 发布给消费者的稳定只读视图 |
| DirtyRegion | Cell 坐标系中的脏区域 |
| Session | 一条连接及其 Parser、模型和生命周期的组合 |
| Profile | 创建 Session 的持久化模板，不是运行中 Session |
| Terminal Scheme | ANSI、前景、背景、光标、选择颜色集合 |
| UI Theme | 应用窗口和控件外观，不控制终端 ANSI 语义 |
| MiB/s | 以 1 MiB = 1,048,576 bytes 计算的吞吐量 |
| CoreTypes | `src/core/CoreTypes.h`：核心层不依赖 Qt 的基础类型（`isize`/`u8`/`u32`/`u64`/`ByteView`） |
| 门面层 / coreqt | 承载 Qt 依赖的层（当前仍留在 `TerminalCore`/`SearchEngine`/`ReflowEngine`，独立目录 `src/coreqt/` 尚未创建） |
