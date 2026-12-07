# NovaTerm 分阶段开发路线图

## 1. 依赖关系

```mermaid
flowchart LR
    P0[P0 基线] --> P1[P1 自有模型]
    P1 --> P2[P2 异步解析]
    P2 --> P3[P3 增量渲染]
    P3 --> P4[P4 Chunked Scrollback]
    P4 --> P5[P5 Glyph/GPU]
    P4 --> P6[P6 Session/Transport]
    P5 --> P7[P7 系统资源查询]
    P6 --> P7
    P4 --> P8[P8 AI MCP 接口]
    P6 --> P8
    P9[P9 文件传输协议] --> P6
```

阶段编号表示默认落地顺序，任何阶段不得绕过前一阶段确立的数据所有权：
- **P8** 依赖 P4/P6 的有界文本与 Session 边界，复用已连接终端的 `SessionTerminalController`/`InteractiveStreamFramer`/`SessionInputArbiter` 与原 SFTP/串口传输 owner。
- **P9** 的纯 C++17 协议库（`src/filetransfer/`）独立于 Qt 与 Transport，已通过 `src/session/transfer/` 的 Qt 门面接入串口 Session、侧边传输面板与手动传输对话框。

## 2. 状态与重点

| 阶段 | 状态 | 开发重点 | 关键退出条件 |
| --- | --- | --- | --- |
| P0 | 已完成（2026-07-29） | 测试、独立 Core、性能基线 | 基准可重复、Core 独立构建 |
| P1 | 退出标准已达成；剩两个不阻塞边角项（活动屏幕不参与搜索、`dim`/`protectedCell`） | Cell/ScreenBuffer/VTAdapter | Renderer 无 `VTerm*` |
| P2 | 功能与 20 MiB/s 性能目标完成（2026-08-01） | Worker、队列、背压、生命周期 | UI 不解析、无死锁/丢数据 |
| P3 | 实现与 Vulkan/OpenGL 实机 60 FPS 跑分完成；待高刷新率、资源恢复与人工视觉验收 | 调度、脏行、局部上传 | 单 Cell 不全屏扫描，60 FPS 实测 |
| P4 | 原 P4 已完成；LZ4 可选增量已接入（默认关闭），性能/长稳验收未完成 | Chunk、快照、reflow、搜索 | 百万行内存受控，搜索不阻塞 |
| P5 | 实施完成；Linux Vulkan/OpenGL、Windows D3D11/D3D12 与 30 分钟长稳验收完成；macOS Metal、多屏 DPR 与 120/144 Hz 待补 | 多页 Atlas、fallback、instancing | CJK/Emoji/DPI 正确且上传增量化 |
| P6 | 进行中：四种 Transport 与「1 View 拥有 1 Session」已落地；剩少量自包含项 | Session（View-owned）、SSH/Serial/Telnet | 每 View 一会话、完整生命周期 |
| P7 | 已实现为内置功能；远端性能量化验收待补 | SSH 远端资源监控面板、系统信息窗口 | 复用单连接、快慢通道隔离、不反压 Parser |
| P8 | 20 工具与统一授权已落地，Windows/Linux 安全本地读写已实现；macOS 文件后端、托管提权适配器及 B4 真机/客户端/性能验收未完成 | 复用既有终端/文件 owner，外部 Agent 编排 | 软件回归与 B4 真机/客户端/性能分别验收，见 [实施顺序](stages/P8_AI_MCP_Interface/01_Phases_and_Acceptance.md) |
| P9 | 协议库、串口 Session 接线、侧边传输面板与完整传输窗口已落地；Linux/Windows 软件测试已通过，macOS 与真实 UART 验收待补 | 独立协议库、Session 输入分流/输出独占、异步文件门面与 UI | 三协议双向互通、单通路接线及跨平台/真实 UART 验收 |

- **P8（AI MCP 接口）**：仅暴露用户已连接的会话及已有录制（旧诊断/命令/脚本工具与保存目标工具均已退役）。统一 Bearer 令牌下，新就绪连接默认开启读取、文件传输、完整输入、托管提权选择与清空五项权限，用户可逐项撤销；另提供默认关闭的会话“宽松权限”。托管提权适配器当前不可用，不向 MCP 开放密码读取。详见 [总体架构](stages/P8_AI_MCP_Interface/00_Overall_Architecture.md)、[现行契约](stages/P8_AI_MCP_Interface/02_Current_MCP_Contract.md) 与 [软件收口账本](stages/P8_AI_MCP_Interface/08_Software_Closeout.md)。
- **P9（文件传输协议）**：范围、协议变体与串口接线见 [P9 阶段文档](stages/P9_File_Transfer_Protocols.md)。

## 3. 跨阶段质量门

每阶段必须运行 Parser、Unicode、resize/alternate screen、输入、Scrollback、生命周期、Renderer 和压力测试。影响性能路径时必须给出 Release 前后对比；影响线程或生命周期时必须覆盖高负载关闭和重复创建销毁。

## 4. 统一完成定义

“完成”同时要求：设计边界落地、代码构建、自动化测试通过、文档更新、无未解释数据损失。性能目标未达成时可标记“功能完成”，但必须保留公开指标和后续优化项，不得写成全面验收完成。
