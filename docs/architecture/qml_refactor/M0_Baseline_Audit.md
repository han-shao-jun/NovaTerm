# NTQ-001 基线审计报告（M0）

> 任务 ID：`NTQ-001` | 负责人：Antigravity | 审核：Codex（待审核） | 状态：`REVIEW`
> 约束：本任务仅做只读审计与文档归档，**未修改任何生产代码、未创建分支或提交**。

---

## 1. Git 基线与工作区状态

| 项目 | 实测值 |
| --- | --- |
| 分支 | `master` |
| 当前 HEAD | `030122d36d8ea72de67e5cce4a5758409485be03` |
| 计划书文首基线提交 | `030122d36d8ea72de67e5cce4a5758409485be03` |
| 基线至 HEAD 差异提交 | 无（`git log --oneline 030122d36d8ea72de67e5cce4a5758409485be03..HEAD` 为空） |
| `git status --short`（开工前） | 仅 1 个未跟踪文件：`?? "NovaTerm UI 架构与开发实施方案.md"` |
| `git diff --stat`（开工前） | 空（无已修改跟踪文件） |
| 项目版本（根 `CMakeLists.txt`） | `NovaTerm VERSION 0.2.233` |

---

## 2. 本机环境与工具链核定

| 项目 | 实测结果 |
| --- | --- |
| OS / 内核 | `Linux rocket 6.8.0-149-generic #149-Ubuntu SMP PREEMPT_DYNAMIC x86_64` |
| 编译器 | `g++ (Ubuntu 13.3.0-6ubuntu2~24.04.1) 13.3.0` |
| CMake / Ninja | `cmake 3.28.3` / `ninja 1.11.1` |
| Qt SDK | `Qt 6.8.3` 位于 `/home/super/Qt/6.8.3/gcc_64` |
| 既有构建目录 | `build/Release`（`CMAKE_GENERATOR=Ninja`、`CMAKE_BUILD_TYPE=Release`、`CMAKE_PREFIX_PATH=/home/super/Qt/6.8.3/gcc_64`、`BUILD_TESTING=ON`、`NOVATERM_BUILD_BENCHMARKS=ON`、`NOVATERM_RUN_GPU_ACCEPTANCE_TESTS=OFF`） |
| Qt Quick / QML 模块可用性 | 已核实安装：`Qt6Qml`、`Qt6Quick`、`Qt6QuickControls2`、`Qt6QuickDialogs2`、`Qt6QuickLayouts`、`Qt6QuickTemplates2`、`Qt6QuickTest`、`Qt6ShaderTools`、`Qt6Gui`、`Qt6HttpServer` |
| Qt QML 工具可用性 | `/home/super/Qt/6.8.3/gcc_64/bin/` 下已存在 `qmllint`、`qmlformat`、`qmltestrunner`、`qmlprofiler`、`qmlscene`、`qmltc`、`qsb`、`lupdate`（注意 `/usr/bin/qmllint` 亦存在，后续构建/脚本须显式指向 Qt 6.8.3 SDK 的 `qmllint`） |
| GPU / 显示环境 | `NVIDIA Corporation AD104 [GeForce RTX 4070 Ti]`，`DISPLAY=:0`，`WAYLAND_DISPLAY=<unset>` |
| Agent 开发/测试工具 | 已安装于 `/home/super/.nvm/versions/node/v24.17.0/bin/`：`agent-desktop`、`agent-workspace-linux`、`computer-use-linux`（尚未执行 PoC 绑定验证，留待 NTQ-304/305） |
| `third_party/` 现状 | `ElaWidgetTools`、`libvterm-0.3.3`、`libssh-0.12.2`、`libtelnet`、`lz4-1.10.0`、`openssl-3.5.7`、`clink.1.9.27.83514e`、`conpty-1.25.261109001`；**尚未引入 `HuskarUI`**（由 NTQ-003 锁定并引入） |

### 构建系统关键风险点（根 `CMakeLists.txt`）

1. **GLOB 双入口风险**：根 `CMakeLists.txt:353` 使用 `file(GLOB_RECURSE SOURCES CONFIGURE_DEPENDS "src/*.cpp" "src/*.h")`，再通过 `list(FILTER SOURCES EXCLUDE REGEX ...)` 排除子库目录。
   - **约束**：NTQ-003 新增并行 QML 目标（以及后续 `src/renderer/scenegraph/`、`src/renderer/engine/`、`src/ui/controllers/`、`src/ui/terminal/TerminalItem.*`、`src/ui/qml/`）时，**必须**在旧 `NovaTerm` 目标的 `EXCLUDE REGEX` 中明确过滤新 QML 入口与新目录（或拆分为显式文件列表目标），防止双 `main()` 或 Widgets/Quick 目标互相污染。
2. **严格编译告警**：GCC 启用 `-Wall -Wextra -Wpedantic -Werror`，MSVC 启用 `/Wall /WX`。新增 `third_party/HuskarUI` 须在全局 `add_compile_options` 之前接入（与 `ElaWidgetTools`/`libvterm`/`libssh` 相同位置），并将其导出头目录标为 `SYSTEM`。
3. **Qt 私有头文件依赖**：
   - `src/renderer/TerminalRenderer.h:18`：`#include <rhi/qshader.h>`
   - `src/renderer/TerminalRenderer.cpp:29-30`：`#include <rhi/qshader.h>`、`#include <rhi/qrhi.h>`
   - `src/renderer/gpu/RendererCapabilities.cpp:10`：`#include <rhi/qrhi.h>`
   - `tests/CMakeLists.txt` 中多个目标直接硬编码 `"${CMAKE_PREFIX_PATH}/include/QtGui/${Qt6_VERSION}/QtGui"`；迁移到 QML/SG 后应优先使用 `Qt6::GuiPrivate`（并核实 `Qt6::QuickPrivate` 是否需要）。

---

## 3. 架构现状、所有权与阶段文档核对

已核对 `docs/ARCHITECTURE.md` 及 P5 / P6 / P8 / P9 阶段文档与真实源码：

- **确认不恢复退役接口**：全仓 `src/` 中不存在 `SessionManager` 类（仅注释提及已移除），不存在已退役的保存目标 MCP 四工具或旧 `SessionCommandFacade`/旧 stdio MCP 服务。
- **核心数据通路（不可破坏）**：
  `ITransport::readyRead` → `SessionInputPump`（64 KiB 分片 / 8 MiB 有界暂存）→ `TerminalCore::writeInput`（8 MiB `BoundedByteQueue`，6/4 MiB 高低水位）→ Parser Worker（`VTAdapter` / `libvterm`）→ 不可变快照 + `damage` → `RenderScheduler` → 渲染宿主。
- **核心模块去 Qt 化现状**：`novaterm_history`、`novaterm_filetransfer` 为纯 C++17 无 Qt 静态库；`novaterm_core` 内部算法已去 Qt，但 `TerminalCore` / `SearchEngine` 仍为 `QObject`，暂不擅自恢复暂停的正则匹配器重构。
- **MCP 边界现状**：`src/mcp/` 下全部库（`novaterm_mcp_contracts`、`novaterm_mcp_application`、`novaterm_mcp_file_io`、`novaterm_mcp_protocol`、`novaterm_mcp_http`、`novaterm_session_automation`、`novaterm_mcp_runtime`）**均不依赖 `Qt6::Widgets` 或 `ElaWidgetTools`**。唯一与 UI 交互的运行期状态桥接为 `src/mcp/FileTransfers.cpp:63` 读取 `ssh->property("novatermHostKeyDecisionPending").toBool()`，以及 `src/ui/models/` 提供的 `SessionPermissionModel` / `SettingsController`。

### Session 与 UI 所有权图（当前基线 → 目标重构）

```mermaid
flowchart TD
    subgraph Current[当前 Widgets 基线]
        MW[MainWindow ElaWindow] --> TP[TerminalPage]
        MW --> SP[SessionPanel]
        MW --> SFTP[SshPanelStack SftpPanel / SerialTransferPanel]
        MW --> MON[SshPanelStack SystemMonitorPanel]
        TP -->|"owns 1:N"| TV[TerminalView QWidget]
        TV -->|"owns 1:1 (_ownsSession)"| TS[TerminalSession]
        TV -->|"owns"| TR[TerminalRenderer QRhiWidget]
        TS -->|"owns / borrows"| TC[TerminalCore]
        TS -->|"adopts"| IT[ITransport]
        TS -->|"owns"| PUMP[SessionInputPump]
        TS -->|"owns"| ARB[SessionInputArbiter]
        TS -->|"owns on demand"| SFT[SerialFileTransferController]
        SD[SessionDirectory non-owning] -.->|"QPointer + epoch"| TS
        MCP[Mcp::Service] --> SD
    end
```

重构后所有权映射：
- `TerminalView`（QWidget）拆分为 C++ `TerminalPaneController`（**稳定 pane 生命周期，1:1 拥有 `TerminalSession`**）+ QML `TerminalPane` + `TerminalItem`（QQuickItem）+ `TerminalRenderNode`（QSGRenderNode，渲染线程拥有 GPU 资源）。
- `WorkspaceController` 替代 `TerminalPage` 的标签集合管理，**不成为新的全局 `SessionManager`**；QML delegate 销毁/隐藏绝不销毁 `TerminalPaneController` 或关闭 `TerminalSession`。
- `SessionDirectory` 继续保持非 owning（`QPointer<TerminalSession>` + `epoch` + `generation`）。

---

## 4. QWidget / ElaWidgetTools / QRhiWidget 依赖审计

### 4.1 `src/ui/` 之外的 QWidget / Ela / QRhiWidget 依赖（必须解耦项）

| 文件 | 依赖类型 | 用途与迁移方案 | 负责任务 |
| --- | --- | --- | --- |
| `src/main.cpp` | `QApplication`、`QRhiWidget`、`MainWindow`、`Application` | 启动引导、Windows DWM Cloak、Linux 图形探针、RHI 后端配置；迁移为 `QGuiApplication` + `QQmlApplicationEngine` + `QQuickWindow::setGraphicsApi()` | NTQ-003 / NTQ-301 |
| `src/renderer/RhiBackend.h` | 无条件包含 `<QRhiWidget>` | 将环境变量规范化提取到拟新增的 `RhiBackendCommon.h`（仅 Qt Core），旧头仅保留 Widgets 映射，拟新增 `QuickRhiBackend.h` 单独映射到 `QSGRendererInterface::GraphicsApi`。两端只共享公共头。验证新映射可在无 Widgets 头路径下编译，旧目标无需 Quick | NTQ-003 / NTQ-101 |
| `src/renderer/TerminalRenderer.h/.cpp` | `QRhiWidget` 基类、`QLabel* _preeditLabel`、`QPointer<QWidget> _renderHostWindow`、`QApplication::clipboard()`、`QApplication::startDragDistance()` | 拆出无 Widget 的 CPU `FramePlan` / 命令构建与 SG `TerminalRenderNode`；剪贴板与拖拽阈值改用 `QGuiApplication::clipboard()` 与 `QGuiApplication::styleHints()->startDragDistance()`；IME 预编辑改由 QML 覆盖层承载 | NTQ-101 / NTQ-201 / NTQ-204 |
| `src/transport/serialport_info.h/.cpp` | `SerialPortInfo : public QWidget` | **隐蔽依赖**：仅在 Windows 上借用隐藏 `QWidget` 的 HWND 接收 `WM_DEVICECHANGE` 热插拔消息（Linux 走 `udev` + `QSocketNotifier`）；移出 Widgets 前需改为 `QObject` + `QAbstractNativeEventFilter`（或 Windows 隐藏 `QWindow`） | NTQ-302 核对需求，NTQ-501 解耦 |

### 4.2 `src/ui/` 内部依赖分类

- **无 QWidget / Ela 依赖、可直接复用的现有 Model / Controller**：
  - `src/ui/models/SessionPermissionModel.h/.cpp`（纯 `QString`/`QVector` + MCP contracts）
  - `src/ui/models/SettingsController.h/.cpp`（纯 `QPointer` + MCP/Session 接口）
  - `src/ui/models/HistoryCaptureModel.h/.cpp`（纯 `QAbstractTableModel` + `recording/HistoryService.h`）
- **依赖 ElaWidgetTools / QWidget、需逐页迁移的现有 UI**：
  - 窗口与工作台：`src/ui/app/{Application,MainWindow}.*`、`src/ui/pages/TerminalPage.*`、`src/ui/widgets/{TerminalTabWidget,TabActionWidget,DraggableDockWidget,VerticalTabWidget}.*`
  - 终端视图：`src/ui/terminal/TerminalView.*`
  - 会话与连接：`src/ui/pages/SessionPage.*`、`src/ui/widgets/{SessionPanel,SshHostKeyDialog}.*`
  - 业务面板与弹窗：`src/ui/widgets/{SftpPanel,SshPanelStack,SystemMonitorPanel,SystemInformationDialog,SerialTransferPanel,SerialFileTransferDialog,SerialTransferForm.h,HistoryRecordingPanel,McpSettingsDialog,MessagePrompts,DialogThemeHelper.h,TerminalSchemeSettings}.*`
  - 设置与关于：`src/ui/pages/{SettingsPage,AboutPage}.*`

### 4.3 `tests/` 中链接 `Qt6::Widgets` / `ElaWidgetTools` 的目标（过渡期保留，NTQ-501 逐项核对等价覆盖）

- 链接 `ElaWidgetTools` + `Qt6::Widgets`：`novaterm_mcp_tests`、`novaterm_ui_dialog_layout_tests`、`novaterm_sftp_panel_tests`、`novaterm_session_panel_tests`、`novaterm_serial_file_transfer_ui_tests`、（Windows）`novaterm_terminal_session_tests`。
- 仅链接 `Qt6::Widgets`（多为 `TerminalRenderer` 或历史测试依赖）：`novaterm_renderer_tests`、`novaterm_mcp_access_interaction_tests`、`novaterm_mcp_text_wait_tests`、`novaterm_mcp_terminal_tasks_tests`、`novaterm_mcp_file_transfers_tests`、`novaterm_mcp_serial_file_transfers_tests`，以及全部 GPU/GUI benchmark 目标（`novaterm_renderer_p5_gpu_benchmark`、`novaterm_renderer_p3_gpu_benchmark`、`novaterm_history_gui_benchmark`、`novaterm_residue_repro`、Windows `novaterm_renderer_large_input_benchmark`、`novaterm_conpty_residue_repro`）。

---

## 5. 功能迁移与验收对照表（复核计划书 §2.1）

| 现有源码入口 | 现有回归测试 | 迁移任务 | 必须保持的行为与验收要点 |
| --- | --- | --- | --- |
| `src/renderer/TerminalLinkDetector.h`、`src/renderer/TerminalRenderer.cpp` | `novaterm_renderer_tests`（`tests/renderer/RendererP3Tests.cpp`） | NTQ-201、NTQ-204 | 屏幕与历史保留 OSC 8 目标及自动折行网址；Ctrl 悬停手形+下划线、Ctrl 单击打开、右键打开/复制、Shift 优先选区；滚动后命中范围同步更新 |
| `src/session/transfer/SerialFileTransferController.*`、`src/ui/widgets/SerialTransferPanel.*`、`SerialFileTransferDialog.*` | `novaterm_serial_file_transfer_tests`、`novaterm_serial_file_transfer_ui_tests` | NTQ-402 | 面板与弹窗的 ZMODEM 发送均默认关闭「在设备上执行 rz」；仅显式勾选并开始后、取得串口控制权再发一次 `rz\r`；未勾选/取消/接收/其他协议绝不注入 |
| `src/ui/widgets/SessionPanel.*`、`src/mcp/McpAccess.*`、`src/ui/models/SessionPermissionModel.*` | `novaterm_session_panel_tests`、`novaterm_mcp_tests`、`novaterm_mcp_authorization_tests` | NTQ-302、NTQ-404 | 宽松权限默认关闭，仅对应历史条目连接就绪后恢复；同地址不同条目不串用；取消勾选或撤销读取/执行任一权限后清除偏好、重连不恢复；异步提交复核当前授权 |
| `src/session/RuntimeConfigCodec.h`、`src/transport/SshTransport.*` | `novaterm_session_panel_tests`（`tests/ui/SessionPanelTests.cpp` 保活字段），`novaterm_ssh_transport_check`（`tests/transport/SshTransportFailureCheck.cpp`） | NTQ-205、NTQ-303 | 旧 SSH 记录缺保活字段沿用新会话默认值，显式 `0` 禁用，非零自定义值往返保留；致命套接字错误在对应会话可见，重连不残留旧错误 |
| `src/ui/terminal/TerminalView.cpp:638-666`、`src/transport/SshTransport.cpp:231,466-479`、`src/mcp/FileTransfers.cpp:63` | `novaterm_mcp_file_transfers_tests`（文件绑定）、`novaterm_ui_dialog_layout_tests`（弹窗），待补 pending 与跨代隔离用例 | NTQ-203、NTQ-405A、NTQ-205、NTQ-404 | 同一 transport 重连和更换 transport 均隔离旧决定；等待确认期间保持 `novatermHostKeyDecisionPending=true` 禁止建立 MCP 文件传输绑定；拒绝/关闭/超时/无 UI 显式调 `rejectHostKey()`，旧响应不得清除新请求标记或唤醒新握手 |

---

## 6. 现有测试与性能基准清单（`build/Release` 实测 `ctest -N`）

`ctest --test-dir build/Release -N` 共登记 **51** 个测试目标（均为 Linux Release 配置实测列表）：

| 分类 | 测试目标名（`ctest -R` 精确名称） |
| --- | --- |
| Core / Scrollback | `novaterm_core_tests`、`novaterm_terminal_ops_tests`、`novaterm_scrollback_tests`、`novaterm_scrollback_tailfrom_scale` |
| Renderer | `novaterm_renderer_tests`、`novaterm_renderer_tab_switch`、`novaterm_renderer_p5_tests` |
| Session / Transport | `novaterm_session_tests`、`novaterm_pty_tests`、`novaterm_ssh_transport_check`、`novaterm_telnet_transport_tests` |
| History / Recording / Search / Evidence / Resources | `novaterm_history_contracts_tests`、`novaterm_history_no_qt_link_check`、`novaterm_history_recorder_tests`、`novaterm_history_store_tests`、`novaterm_history_service_tests`、`novaterm_history_recording_ui_tests`、`novaterm_history_authorization_tests`、`novaterm_history_search_tests`、`novaterm_evidence_tests`、`novaterm_resource_sharing_tests` |
| File Transfer / Serial (P9) | `novaterm_filetransfer_checksum_tests`、`novaterm_filetransfer_support_tests`、`novaterm_xmodem_tests`、`novaterm_ymodem_tests`、`novaterm_zmodem_tests`、`novaterm_filetransfer_no_qt_link_check`、`novaterm_serial_file_transfer_tests`、`novaterm_serial_file_transfer_ui_tests` |
| MCP / Capabilities / SFTP Safety (P8) | `novaterm_capabilities_tests`、`novaterm_mcp_local_file_io_tests`、`novaterm_mcp_serial_file_source_tests`、`novaterm_mcp_clear_operations_tests`、`novaterm_mcp_contracts_tests`、`novaterm_mcp_authorization_tests`、`novaterm_mcp_read_use_cases_tests`、`novaterm_mcp_observation_state_tests`、`novaterm_mcp_wire_tests`、`novaterm_mcp_http_tests`、`novaterm_mcp_endpoint_tests`、`novaterm_mcp_tests`、`novaterm_mcp_access_interaction_tests`、`novaterm_upload_confirmations_tests`、`novaterm_mcp_text_wait_tests`、`novaterm_mcp_terminal_tasks_tests`、`novaterm_mcp_file_transfers_tests`、`novaterm_mcp_serial_file_transfers_tests`、`novaterm_sftp_session_safety_tests` |
| Legacy Widgets UI | `novaterm_ui_dialog_layout_tests`、`novaterm_sftp_panel_tests`、`novaterm_session_panel_tests` |

现有可构建 Benchmark 目标（供 NTQ-002 基线采集）：
- `novaterm_renderer_p5_gpu_benchmark`（`tests/benchmarks/renderer/RendererP5GpuBenchmark.cpp`）
- `novaterm_renderer_p3_gpu_benchmark`（`tests/benchmarks/renderer/RendererP3GpuBenchmark.cpp`）
- `novaterm_renderer_p3_benchmark`（`tests/benchmarks/renderer/RendererP3Benchmark.cpp`）
- `novaterm_history_gui_benchmark`（`tests/benchmarks/history/lz4/HistoryGuiScrollBenchmark.cpp`）
- `novaterm_core_benchmark`、`novaterm_scrollback_benchmark`

可复现基线命令（当前环境已核实）：
```bash
cmake --build build/Release --target NovaTerm -j 16
ctest --test-dir build/Release -N
ctest --test-dir build/Release -R 'novaterm_(core|terminal_ops|renderer|session).*tests' --output-on-failure
```

---

## 7. 后续任务实际文件白名单（按真实仓库核定）

> 说明：证据产物建议存放于本地未跟踪目录 `build-qml/evidence/` 或 `.evidence/`（不纳入 Git 提交），避免污染仓库历史；具体是否保留于 `.gitignore` 在 NTQ-003 核定。

以下路径按执行卡限定到对应任务。新增文件名为拟定值。涉及新增源码、QML、着色器或测试的任务可同步修改根 `CMakeLists.txt` 和 `tests/CMakeLists.txt` 中对应目标的注册项。下表涉及接口冻结或核验的任务可更新 [Interface_Contracts.md](Interface_Contracts.md) §2 对应行和关联小节。共用文件按目标或小节合并，保留其他任务的变更。

| 任务 | 核定写入白名单（只改列明范围） | 只读禁区 |
| --- | --- | --- |
| NTQ-002 | `build/Release`、本地证据目录（不改生产源码） | `src/`、`CMakeLists.txt` |
| NTQ-003 | `CMakeLists.txt`、`third_party/HuskarUI/`（新增）、`src/ui/qml/`（新增最小工程）、`src/renderer/{RhiBackend,RhiBackendCommon,QuickRhiBackend}.h`（按 §4.1 隔离依赖）、`build-qml/`（本地产物）、`docs/architecture/qml_refactor/` | `src/core/`、`src/session/`、`src/transport/`、`src/mcp/` |
| NTQ-004 | `third_party/HuskarUI/`（仅必要局部补丁并留记录）、`src/ui/qml/`（最小验证工程）、`tests/qml/`、`docs/architecture/qml_refactor/` | 业务核心与旧 UI |
| NTQ-101 | `src/ui/terminal/TerminalItem.{h,cpp}`（新增）、`src/renderer/scenegraph/TerminalRenderNode.{h,cpp}`（新增）、`src/ui/qml/`（最小 fixture）、`src/renderer/engine/TerminalFramePlan.h`（新增）、`tests/scenegraph/`、`CMakeLists.txt`、`docs/architecture/qml_refactor/Interface_Contracts.md` | `src/core/`、`src/session/`、`src/transport/`、`src/mcp/` |
| NTQ-102 | `src/renderer/scenegraph/`、`src/renderer/engine/`（新增）、`src/renderer/{font,glyph,gpu,shaders}/`、`tests/scenegraph/` | `src/core/`、`src/session/`、`src/mcp/` |
| NTQ-103 | `src/ui/terminal/TerminalItem.*`、`src/renderer/scenegraph/TerminalRenderNode.*`、`tests/scenegraph/`、`src/ui/qml/` 的对应 fixture | `src/core/`、`src/session/`、`src/mcp/` |
| NTQ-104 | `tests/{qml,scenegraph,visual}/`、`tests/CMakeLists.txt` | 生产缺陷由对应实现任务修复 |
| NTQ-201 | `src/renderer/TerminalRenderer.{h,cpp}`、`src/renderer/engine/`、`src/renderer/scenegraph/`、`tests/renderer/` | `src/session/`、`src/transport/`、`src/mcp/` |
| NTQ-202 | `src/renderer/{engine,scenegraph}/`、`src/renderer/RenderScheduler.*`、`src/ui/terminal/TerminalItem.*`、`tests/{renderer,scenegraph}/` | `src/core/`（除非经审核） |
| NTQ-203 | `src/ui/controllers/TerminalPaneController.{h,cpp}`（新增）、`src/ui/terminal/TerminalView.*`（迁移接线）、`tests/session/` | `src/session/`（仅批准适配） |
| NTQ-204 | `src/ui/terminal/TerminalItem.*`、`src/ui/controllers/TerminalPaneController.*`、`src/ui/qml/workspace/TerminalPane.qml`、`tests/qml/`、`tests/core/TerminalOpsTests.cpp` | `src/core/terminal/VTAdapter.*` |
| NTQ-405A | `src/ui/controllers/PromptService.{h,cpp}`（新增）、`src/ui/controllers/TerminalPaneController.*`、`src/ui/qml/dialogs/HostKeyConfirmation.qml`、`tests/session/`、`tests/mcp/FileTransfersTests.cpp`（如增用例） | `src/transport/SshTransport.*`（默认只读） |
| NTQ-205 | `src/ui/controllers/`、`src/ui/terminal/`、`tests/session/`、`tests/transport/` | `src/transport/` 核心默认只读 |
| NTQ-301 | `src/main.cpp` 或独立 QML 入口、`src/ui/app/`、`src/ui/qml/{AppShell.qml,theme/}`、启动 fixture | 业务核心 |
| NTQ-302 | `src/ui/controllers/WorkspaceController.*`、`src/ui/models/` 会话列表模型、`src/ui/qml/{workspace,dialogs,components}/`、`tests/{qml,session}/` | 会话与 MCP 契约 |
| NTQ-303 | `src/ui/qml/{pages,dialogs,theme}/`、`src/ui/models/` 设置和配置模型、`src/service/` 必要的配置适配、`tests/qml/` | 配置格式 |
| NTQ-304 | `scripts/dev/`、`tests/{qml,visual}/`、`src/ui/qml/` 预览入口和 objectName | 发布入口 |
| NTQ-305 | `tests/{qml,visual}/`、预览 fixture 与选定单页 QML | 业务核心 |
| NTQ-401 | `src/ui/qml/panels/`、`src/ui/{controllers,models}/` 的 SFTP 与监控适配、对应文件传输测试 | SFTP 服务 |
| NTQ-402 | `src/ui/qml/{panels,dialogs}/` 串口界面、`src/ui/controllers/` 串口控制器、串口与文件传输测试 | `src/filetransfer/` |
| NTQ-403 | HistoryPane、`src/ui/models/` 历史与录制模型、历史和搜索测试 | 存储格式 |
| NTQ-404 | MCP 权限及设置 QML、`src/ui/models/SessionPermissionModel.*`、`src/ui/controllers/` 请求适配、MCP 与能力测试 | MCP 契约 |
| NTQ-405 | `src/ui/controllers/` 确认服务、`src/ui/widgets/MessagePrompts.*`、`src/ui/qml/dialogs/`、对应安全测试 | 授权规则 |
| NTQ-501 | 旧 UI 与 Ela 入口、`third_party/ElaWidgetTools/`、`resources/`、对应测试构建、`src/transport/serialport_info.*` 去 Widgets 适配、`src/renderer/RhiBackend.h` 旧映射清理 | 仍有消费者的实现、用户配置与历史 |
| NTQ-502 | `tests/`、`scripts/dev/`、本地证据目录 | 测试执行者不改生产代码 |
| NTQ-503 | 现有打包安装脚本、CMake install、`resources/`、许可证材料 | 不执行远端发布 |
| NTQ-504 | `src/renderer/{engine,scenegraph,font,glyph,gpu}/`、`src/renderer/RenderScheduler.*`、相关基准及测试 | 其他模块 |
| NTQ-505 | `AGENTS.md`、`README.md`、`docs/architecture/`、许可证和最终证据索引 | 生产代码 |

---

## 8. 风险与未解决项

1. **HuskarUI 尚未锁定 commit 与后端兼容性**：上游示例默认强制 OpenGL；需在 NTQ-003/004 实测 Linux OpenGL/Vulkan（本机 RTX 4070 Ti）并记录 Windows D3D11 / macOS Metal 的 `NOT_RUN` 边界。
2. **CMake `GLOB_RECURSE` 冲突**：NTQ-003 必须先隔离旧 `NovaTerm` 与新 QML 目标，避免双 `main()` 编译冲突。
3. **`SerialPortInfo` 继承 `QWidget`**：Windows 串口热插拔依赖隐藏 `QWidget` 的 `nativeEvent`；在 NTQ-501 移除 `Qt6::Widgets` 前必须重构为无 Widget 实现。
4. **着色器坐标与预乘 Alpha 改造**：现行 `src/renderer/shaders/terminal_texture.vert` 假设整目标 NDC 映射（`physical.xy / viewport.xy`），`terminal_texture.frag` 输出非预乘 RGBA；接入 `QSGRenderNode` 时须改为 item 局部坐标 + SG 组合矩阵（`matrix()` + `projectionMatrix()`）并核对 premultiplied alpha 与 `inheritedOpacity()`。
5. **跨平台设备覆盖限制**：当前环境为 Linux x64 + RTX 4070 Ti（X11 `DISPLAY=:0`），无 Windows/macOS 实机；非 Linux 后端与打包项将按规则标注 `NOT_RUN`。

---

## 9. NTQ-001 统一交付卡

```yaml
task_id: NTQ-001
status: REVIEW
owner: Antigravity
base_head: 030122d36d8ea72de67e5cce4a5758409485be03
worktree: /home/super/Documents/qt_app/NovaTerm
dependencies: []
allowed_files:
  - docs/architecture/qml_refactor/M0_Baseline_Audit.md
  - docs/architecture/qml_refactor/Interface_Contracts.md
changed_files:
  - docs/architecture/qml_refactor/M0_Baseline_Audit.md
  - docs/architecture/qml_refactor/Interface_Contracts.md
commands:
  - command: git rev-parse HEAD && git log --oneline 030122d36d8ea72de67e5cce4a5758409485be03..HEAD && git status --short
    exit_code: 0
    evidence: recorded in Section 1
  - command: ctest --test-dir build/Release -N
    exit_code: 0
    evidence: 51 tests enumerated in Section 6
  - command: /home/super/Qt/6.8.3/gcc_64/bin/qmake6 -v
    exit_code: 0
    evidence: Qt 6.8.3 verified in Section 2
tests: NOT_RUN (NTQ-001 is read-only audit; no production code modified)
visual_evidence: NOT_RUN (audit task)
performance: NOT_RUN (scheduled for NTQ-002)
risks_and_blockers:
  - CMakeLists.txt uses file(GLOB_RECURSE SOURCES ...) and requires explicit exclusion before adding parallel QML target in NTQ-003.
  - src/transport/serialport_info.h inherits QWidget for Windows WM_DEVICECHANGE; must decouple before NTQ-501 removes Qt6::Widgets.
  - Only Linux x64 (RTX 4070 Ti, X11) available locally; Windows D3D11 and macOS Metal checks will be NOT_RUN unless cross-platform hosts are provided.
review: pending Codex review
next_task: NTQ-002 (Codex/dsh hermes baseline capture) and NTQ-003 (Antigravity Qt/HuskarUI toolchain pin) after Codex approves NTQ-001
```
