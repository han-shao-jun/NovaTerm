# NovaTerm UI 架构与开发实施方案

**方案 v2.1 · 项目基线 0.2.233 · M0 基线审计待复审（NTQ-001 REVIEW）**

本地分支 `master`，迁移基线 `030122d36d8ea72de67e5cce4a5758409485be03`。现状以当前检出版本的 [源码](src/)、[构建配置](CMakeLists.txt) 和 [统一架构](docs/ARCHITECTURE.md) 为准。切换提交后按 §2.1 复核差异。

**接手入口**　先读 [AGENTS.md](AGENTS.md)、[M0 基线审计](docs/architecture/qml_refactor/M0_Baseline_Audit.md) 和 [接口契约](docs/architecture/qml_refactor/Interface_Contracts.md)。按 §7.1、§8 和 §10.1 核对当前任务状态、写入范围与验收条件。未实现的目标、路径、接口和命令均须在对应阶段核验。

# 1. 项目目标与技术冻结

NovaTerm 是面向日常终端操作、远程管理和嵌入式调试的跨平台终端模拟器与 SSH 客户端。当前产品目标是让用户在一个多标签工作台中完成连接、交互、文件传输、监控和历史查询。现有 `NovaTerm` 可执行目标使用 Qt Widgets、ElaWidgetTools 和基于 QRhiWidget 的终端渲染器。

**本次重构的交付目标**是在保留现有用户工作流程和数据兼容性的前提下，将工作台迁至 Qt Quick/QML + HuskarUI，将终端绘制接入 QQuickItem + QSGRenderNode。以下能力须逐项提供迁移前后的等价证据。

| 用户任务 | 验收重点 |
| --- | --- |
| 本地 Shell、SSH、Telnet、串口 | 创建、切换、断开、重连和关闭标签，保留会话配置、错误反馈、快捷键和焦点行为 |
| 终端交互 | 保持 ANSI/VT、Unicode、中文输入法、选区、复制粘贴、链接、搜索高亮、滚动回看以及独立配色与字体设置 |
| 远程管理 | 保持 SSH 主机密钥确认、SFTP 浏览与文件操作、上传下载、权限修改和系统监控 |
| 嵌入式调试 | 保持串口热插拔和 XMODEM、YMODEM、ZMODEM 收发、进度、取消及传输期间的输入独占 |
| 历史与自动化 | 保持可选 LZ4 内存历史、手动录制、离线查询，以及外部 Agent 对已连接会话的 MCP 授权、观察、执行和传输行为 |

**范围边界**　保留 C++ 会话、协议、解析和渲染算法。新增分屏、内置 AI 聊天、开发流程编排和补齐 macOS MCP 本地文件后端均不列入本次 UI 等价迁移。跨平台结果按实际验证范围记录。

## 1.1 迁移技术决策

| 项目 | 决策 |
| - | - |
| UI 框架 | 已确定 Qt Quick/QML |
| UI 组件 | 已确定 HuskarUI（Ant Design），替换 ElaWidgetTools |
| 终端渲染 | 已确定 QSGRenderNode，直接参与 Scene Graph |
| C++ / 构建 | 保留 C++17、CMake。现有项目要求 Qt 6.8 起，本机 Release 使用 Qt 6.8.3 + Ninja，Quick 组合由 NTQ-003 验证 |
| 业务核心 | 保留 libvterm、libssh、libtelnet、LZ4、PTY/ConPTY、Session、历史与 MCP |
| GPU 平台 | Windows D3D11、Linux OpenGL/Vulkan、macOS Metal；均需实测，不保证全部兼容 |
| HuskarUI 版本 | 待验证 Qt kit、固定 commit、构建部署及后端兼容 |
| 发布策略 | 独立重构分支；旧 Widgets 版本作对照，验收后移除旧 UI |
| AI 开发 | 已确定四角色分工：mcode（minimx4）美术指导；Antigravity（gmini 4 neo）主力开发及 UI 实施；dsh hermes（deepseek v4.1 flash）简单自动化测试；Codex（GPT）代码审核及性能算法优化。开发阶段使用 agent-desktop + agent-workspace-linux，测试阶段使用 computer-use-linux；均为研发工具，非产品内置 Agent |

不改变现有业务语义、用户配置格式、会话协议、历史格式与 MCP wire contract；不恢复已退役 SessionManager；不重写已经实现的字形缓存、增量渲染与 parser 背压。若发现跨平台阻塞，先解决 HuskarUI 或 Scene Graph 适配，不擅自更换用户已选定架构。

# 2. 仓库现状与迁移边界

根据 [README](README.md)、[AGENTS.md](AGENTS.md)、[CMakeLists.txt](CMakeLists.txt) 和关键类声明，现有项目并非纯 UI 与空白渲染引擎：TerminalCore 已具备异步 parser、稳定快照和有界队列；TerminalRenderer 基于现有 Widgets 渲染宿主，已有 GPU 批处理、字形图集、历史布局与详细性能统计。

| 现有路径 / 类 | 重构动作 |
| - | - |
| src/main.cpp | 迁移启动到 QGuiApplication/QQmlApplicationEngine；保留崩溃报告、应用标识、必要平台初始化 |
| src/ui/app/Application.\* | 拆分非 UI 服务启动与 Ela 初始化，保留历史、资源、MCP 服务编排 |
| src/ui/app/MainWindow.\* | ElaWindow 替换为 QML ApplicationWindow/经验证 Huskar 窗口；迁移 dock/tab、窗口状态、关闭流程 |
| `src/ui/terminal/TerminalView.*` | 提取 TerminalPaneController，默认独占一个 TerminalSession。借用方不注册、注销或关闭原会话，QML delegate 只负责显示与交互 |
| src/renderer/TerminalRenderer.\* | Widgets 渲染宿主拆分为 GUI 状态控制、CPU 帧计划、SG 节点/GPU 后端；非机械继承替换 |
| src/renderer/font、glyph、gpu、shaders | 复用 FontManager、GlyphAtlas/Cache/Rasterizer、MaterialBatcher、RowSlotMap、BufferBudget、QSB shader；修改线程与绘制坐标相关部分 |
| src/renderer/RenderScheduler.*、RenderCommandBuffer.*、RowBlockDamageTracker.h | 保留调度、dirty row/block、命令和 revision 语义，适配 SG sync 与窗口帧循环 |
| `src/core/{terminal,scrollback,search}/` | 复用解析、历史回看和搜索，不恢复已暂停的正则匹配器替换 |
| `src/{session,transport,platform}/` | 保留 SessionFactory、TerminalSession、SessionDirectory、SessionInputPump、SessionInputArbiter、四类 Transport 及 PTY/ConPTY。迁移串口枚举时解除 [SerialPortInfo](src/transport/serialport_info.h) 对 QWidget 的依赖，保留 Windows 热插拔 |
| src/history、recording、historysearch、evidence、resources | 保持存储、录制、历史授权、证据与查询；UI 消费模型化 |
| `src/{mcp,capabilities}/` | 保留现有无 Widgets 依赖的 MCP 库、协议和授权。迁移 UI 侧的配置、授权模型及 SSH 主机密钥待决状态，保留文件绑定检查 |
| src/service、profile、credential | 保留 ConfigManager、TerminalSchemeStore、LanguageManager、ProfileStore、CredentialStore |
| src/ui/pages、widgets、models | 页面逐一 QML 化；已有 QObject/model 评估复用，抽离 Ela/Widgets 依赖 |
| tests、docs、scripts、resources | 延续现有入口和打包，增加 QML/SG/视觉测试；同步架构及许可证 |

现行入站路径为 `ITransport::readyRead → SessionInputPump → TerminalCore::writeInput → Parser Worker`。由 [SessionInputPump](src/session/SessionInputPump.h) 按 64 KiB 分片，暂存上限 8 MiB。核心另有 8 MiB 有界输入队列。解析器发布快照与 damage，RenderScheduler 合并更新。显示可跳帧，输入须保持顺序和背压。SessionDirectory 仅持弱引用，Session 不持有 UI 或 Renderer。

## 2.1 功能迁移与验收对照

NTQ-001 对照文首提交、开工 HEAD 和工作区差异，按现有入口补齐下表。表中列出容易遗漏的行为，完整范围还包括第 5 节全部页面。各任务交付时关联旧用例、新用例和实测结果。NTQ-501 清理前逐项复核，缺少等价覆盖的功能保留旧实现。

| 现有入口 | 迁移任务 | 必须验证的行为 |
| - | - | - |
| [链接识别](src/renderer/TerminalLinkDetector.h)、[渲染测试](tests/renderer/RendererP3Tests.cpp) | 201、204 | 屏幕与历史保留 OSC 8 目标及自动折行网址。Ctrl 悬停显示手形和下划线，Ctrl 单击打开，右键打开或复制地址，Shift 优先选区。滚动后命中范围随内容更新 |
| [串口传输](tests/session/SerialFileTransferTests.cpp)、[传输对话框](tests/ui/SerialFileTransferDialogTests.cpp) | 402 | 面板与弹窗的 ZMODEM 发送均默认关闭“在设备上执行 rz”。仅用户勾选并开始后，取得串口控制权再发送一次 `rz` 和回车。未勾选、取消启动、接收或其他协议均不注入 |
| [会话面板](tests/ui/SessionPanelTests.cpp)、[MCP 测试](tests/mcp/McpTests.cpp) | 302、404 | 宽松权限默认关闭，仅对应历史条目在连接就绪后恢复。同地址不同条目不串用。取消勾选或撤销读取、执行任一权限后清除偏好，重连不恢复。异步提交复核当前授权 |
| [SSH 配置](src/session/RuntimeConfigCodec.h)、[保活默认值及往返测试](tests/ui/SessionPanelTests.cpp)、[传输测试](tests/transport/SshTransportFailureCheck.cpp) | 205、303 | 旧 SSH 记录缺失保活字段时沿用新会话默认值，显式 0 仍禁用，非零自定义值往返保留。致命套接字错误在对应会话可见，重连不残留旧错误 |
| [主机密钥确认](src/ui/terminal/TerminalView.cpp)、[文件绑定](src/mcp/FileTransfers.cpp) | 203、405A、205、404 | 同一 transport 重连和更换 transport 均隔离旧决定。确认期间禁止建立 MCP 文件传输绑定，旧响应不能解除新请求的限制 |

# 3. 最终系统架构

```mermaid
flowchart TD
  A[QML / HuskarUI Workspace] --> B[UI models and controllers]
  B --> C[TerminalPaneController owns Session]
  C --> D[TerminalSession / SessionInputPump]
  D <--> E[SSH / Serial / Telnet / Local Shell]
  D <--> F[TerminalCore / Parser Worker]
  F --> G[Stable snapshot + damage]
  G --> H[GUI RenderScheduler / frame state]
  H --> I[TerminalItem / SG sync]
  I --> J[TerminalRenderNode]
  J --> K[Existing renderer algorithms + GPU resources]
  K --> L[Qt Quick current render pass]
  M[MCP / capabilities] --> D
  N[History / Recording / Search] --> F
  A --> I
```

## 3.1 职责与所有权

QML/HuskarUI 负责窗口、布局、导航、标签页、面板、弹窗、表单、视觉状态。C++ 负责连接、状态、权限、配置、所有权、输入编码及渲染。QML 通过 typed QObject、QAbstractListModel、Q_PROPERTY、signal/invokable 调用，不直接操作 libvterm/transport 或逐格属性。TerminalPaneController 由稳定的工作台 pane 生命周期持有；QML delegate 重建、隐藏或重新布局不能意外断开连接。关闭会话才销毁 Session，借用既有 Session 时遵守非拥有语义与 QPointer/generation 防护；不引入新全局 SessionManager。

拟新增 `TerminalPaneController`（启动/关闭/输入/滚动/搜索、状态、尺寸去抖、文件传输门禁）、`WorkspaceController`（tab/pane 布局和选择，非全局 Session owner）、`TerminalItem`（QQuickItem，键鼠/IME、坐标、focus、update）、`TerminalRenderNode`（SG 资源和绘制）、`TerminalRenderEngine`（从旧 renderer 拆出的可复用 CPU/GPU 算法，实际名称可按代码审计调整）。会话身份沿用 SessionId。应用主题、终端配色、字体分别管理，主题切换不覆盖终端配色。

## 3.2 Agent 接口契约与冻结点

按 [接口契约 §2](docs/architecture/qml_refactor/Interface_Contracts.md) 分模块冻结设计，再由实现任务用编译签名与测试证据核验。未冻结接口只允许 mock。NTQ-203 开工依赖 NTQ-202 和所用设计冻结，203 自身及 405A 的实现核验在交付时完成。

| 边界 | 输入/输出与所有权 |
| - | - |
| QML → WorkspaceController | 使用稳定 paneId / SessionId 及 typed model；请求创建、激活、关闭、重连；model change signal 通知结果；QML delegate 销毁不等于关闭会话 |
| QML/TerminalItem → TerminalPaneController | GUI 线程发起输入、resize、滚动、搜索；输入必须经过既有仲裁；状态/错误以属性及信号反馈；QML 不持有 transport |
| Session → TerminalCore | 保留现有异步输入队列、背压、单 parser writer、原始字节顺序；仅在明确关闭时释放 owned Session，borrowed Session 不由借用者释放 |
| Parser → GUI → SG | 发布一致的不可变快照及 damage/revision；GUI 合并 update；sync 只交换稳定数据及视口参数；按第 4.2.1 节携带帧身份、基准与目标 revision |
| TerminalItem → TerminalRenderNode | updatePaintNode 创建/更新节点；节点拥有渲染线程资源；prepare 做资源准备/上传，render 记录当前场景绘制；不等待 GUI、不调用可变 QObject |
| Node → 统计/UI | 非阻塞聚合统计，带 generation/revision；旧 session 或旧 viewport 的结果丢弃；统计不可反向改变 parser 状态 |
| C++ 请求 → QML 确认 UI | 请求 ID、session generation、必要展示信息及结果；C++ 校验权限与时效；关闭、取消、超时、重复及过期响应不放行 |

冻结前须为每个跨模块接口记录真实声明位置、参数单位（像素/DIP/行列/字节）、线程、所有权、生命周期、异常语义、测试 fixture。签名变更需要先提交影响分析并获 Codex 审核及受影响任务负责人同意；涉及已冻结技术路线、协议、安全或用户配置的变更须项目方批准。禁止通过伪造信号、绕过输入仲裁、隐藏测试失败来适配 UI。

## 3.3 关键不变量与契约测试

- 一致性：一个绘制帧只消费一个稳定快照；跳过显示帧可以，输入字节不可丢；关闭/重连后旧 generation 不得污染新会话。

- 生命周期：每个 owned Session 仅释放一次；隐藏/重新创建 delegate 不关闭会话；节点释放不等待 parser 或 GUI；窗口/设备重建后重新准备资源。

- 安全：所有外部输入继续经权限与输入仲裁；提示 UI 不能独立授予权限；配置、凭据与历史格式不得无授权改动。

- 性能：不逐字符构造 QML 对象；保持批处理、缓存、增量上传和有界队列；先对照基线再优化。每条不变量必须有正反测试或可复现实测证据。

# 4. QSGRenderNode 改造设计

| 维度 | 现有 Widgets 渲染 | 最终 QSGRenderNode |
| - | - | - |
| 目标 | widget 的渲染纹理 | 场景当前 render target |
| pass | 自己记录 pass | inline 记录 draw |
| 输入 | QWidget events | QQuickItem events |
| 资源 | widget 生命周期 | SG render thread 生命周期 |
| 结论 | 仅性能与功能对照基线 | 一步到位的唯一新渲染接入 |

Qt Quick 官方示例支持 QSGRenderNode 在场景内直接绘制。减少终端自身的中间纹理和合成步骤不等于保证提升，必须 A/B 实测。避免默认对终端或祖先启用 layer.enabled、模糊/复杂效果，因其可能使当前 target 变成离屏纹理。参考 [Qt 6.8 QSGRenderNode](https://doc.qt.io/qt-6.8/qsgrendernode.html)、[Custom QSGRenderNode 示例](https://doc.qt.io/qt-6.8/qtquick-scenegraph-customrendernode-example.html) 与 [Scene Graph](https://doc.qt.io/qt-6.8/qtquick-visualcanvas-scenegraph.html)。

## 4.1 实际改造点

| TerminalRenderer 现有方法 | 目标职责 |
| - | - |
| initialize(...) | 节点 prepare 中按当前图形设备、render pass 兼容性与 sample count 建资源 |
| render(...) | 拆分帧计划、资源上传与 inline draw，复用原算法 |
| acquireConsistentSnapshot / buildFrameCommands / prepareFrameDirtyState | 保留快照一致性、行重建、glyph ready 与 revision 恢复机制；梳理 GUI/render 数据所有权 |
| submitGpuPass | 拆成 prepare 的 resourceUpdate 与 render 的绑定/draw；删除 beginPass/endPass；背景改为 pane 局部矩形 |
| uploadAtlasChanges / uploadCommands / updatePlacementBuffer | 迁入 prepare；保留影子缓冲、上传统计与增量机制 |
| releaseResources | 节点所属渲染线程释放资源，支持 SG 失效和重建 |
| resizeEvent / showEvent / hideEvent | QQuickItem geometryChange、visible/window 变化；维持 resize 节流 |
| keyPressEvent / inputMethodEvent / inputMethodQuery / mouse\* / wheelEvent | QQuickItem 输入适配与 C++ 控制器；保持 KeyMapper、selection、鼠标报告、IME、滚动和输入仲裁 |

参考 [TerminalRenderer.h](src/renderer/TerminalRenderer.h) 与 [TerminalRenderer.cpp](src/renderer/TerminalRenderer.cpp)。现有 submitGpuPass 调用 `beginPass(renderTarget(), _scheme.background, ...)` 清除整个目标：迁移后严禁在当前 Qt Quick pass 再调用 beginPass/endPass 或整目标清除，否则会破坏其他 QML 内容。背景必须画成 terminal bounds 内 quad。GPU 资源必须按当前 Scene Graph 图形设备重新创建，不得跨设备复用旧宿主资源。

## 4.2 线程与生命周期

```mermaid
sequenceDiagram
  participant P as Parser Worker
  participant G as GUI TerminalItem
  participant S as Scene Graph thread
  participant R as Scene Graph GPU commands
  P-->>G: queued damage / stable revision
  G->>G: scheduler coalesces update()
  G->>G: capture immutable frame before sync
  S->>S: updatePaintNode exchanges frame during sync
  S->>R: prepare resource updates/pipeline
  S->>R: render within Qt Quick pass
  S-->>G: acknowledge applied frame or request rebuild
```

GUI 线程拥有 QObject、Session、RenderScheduler、输入和视口交互；parser 单写；SG sync 阶段 GUI 被阻塞（threaded loop），复制/交换快照及控制参数；render thread 只消费稳定快照、构建或消费线程安全帧计划，持有 GPU 资源。禁止 render/prepare 等待 GUI、直接访问 QObject 可变属性或调用会阻塞另一线程的接口。basic render loop 仍须通过同一契约，不假定固定线程 ID。保留 glyph 栅格 worker，结果带 generation，取消过期任务。渲染统计回 GUI 使用非阻塞汇总，不能逐 draw 发信号。

### 4.2.1 跳帧、增量合并与恢复

NTQ-101 冻结以下行为，NTQ-201/202 复用现有字段实现。字段名仅描述语义。当前 [快照获取与补行](src/renderer/TerminalRenderer.cpp#L1149) 和 [视口完成判定](src/renderer/TerminalRenderer.cpp#L1345) 是回归对照。

1. **标识帧和基准。** 每个视口独立维护会话身份与 generation、视口映射、字体与配色版本、节点资源代次。帧序号区分内容版本相同的选区或字形更新。`baseRevision` 指 SG 已确认应用的内容版本，`targetRevision` 取实际快照版本。首帧、映射或资源失效后必须全量建立基准。
2. **GUI 合并变更。** 每个视口最多保留一份等待确认的帧和一份待处理变更集合。发出帧时切分集合，之后到达的脏行、列区间、滚动、覆盖层与字形就绪事件继续累积，同一行再次变化也要保留。集合按可见网格限定，无法精确合并时标记全量重建。等待期间不阻塞 GUI 或 parser，不逐帧排队。
3. **生成一致快照。** GUI 在同步前依据累计范围获取稳定数据。快照版本领先于已收到的 damage 时，沿用逐行 revision 与内容身份补行机制。历史淘汰导致实际锚点改变时重新获取整屏。历史尚未就绪时保留请求，待就绪通知再更新。sync 只交换不可变数据，SG 不回读 core。
4. **SG 应用并回执。** 节点维护实际应用的行身份、历史锚点、内容版本与待补字形。仅当增量基准匹配时应用，完整帧可重新建立基准。缺失基准或应用失败时请求全量重建。GUI 只接受当前身份及在途帧序号匹配的回执，成功后推进基准并调度已累计变更。回执独立于可丢弃的性能统计。
5. **失效与完成。** 隐藏、节点销毁、重连或窗口重建时作废旧在途帧，恢复可见后从最新整屏重建，无需等待旧回执。过期回执和字形结果不得更新新节点。区分快照发布、SG 应用、GPU 提交与实际呈现。仅当内容与当前视口及锚点匹配、历史就绪且字形全部补齐时更新 `completedViewportRevision`。

**确定性回归用例**：以已应用的 99 为基准，100、101、102 分别修改第 1、2、3 行，跳过前两次显示后对照 102 全量快照，三行内容与链接目标均应一致。另测 100 在途时同一行再次变化、基准不匹配、快照领先通知、隐藏期间历史淘汰、重建后旧回执及字形迟到。断言最终视口与全量结果一致、未完成时不提前报完成、待处理集合有界且恢复无需额外输入。

## 4.3 渲染正确性与性能约束

- 当前 renderTarget 像素尺寸、DPR、投影矩阵与 item 变换决定坐标；处理 inheritedOpacity、scissor/stencil 和嵌套 clip，验证 QML popup/menu overlay 叠加。按真实能力声明 flags/rect/changedStates；不能随意标 Opaque 或 DepthAware。

- 当前 Qt Quick pass 与 pipeline 的 renderPassDescriptor/sample count 必须兼容；窗口迁移、设备重建、target 改变时刷新 pipeline/资源。

- 保留现有 glyph atlas、font fallback、历史折行、selection/highlight、RowSlotMap、dirty block 和 revision 补帧；复用 shader 逻辑，改造全窗口 NDC/矩阵与 premultiplied alpha，避免每字一个节点或 draw。

- GPU upload 先在 prepare 提交 resourceUpdate；render 只 bind/draw，不提交 swapchain 或独立 pass；动态 buffer 需保证同帧 draw 的内容不被后续更新覆盖。

- 增量上传不代表只画脏格：Qt Quick 可能重绘整个目标，应确保当前可见内容完整绘制。隐藏 tab 不持续触发绘制，但解析和 MCP/录制保持工作。

- 资源释放由 SG 生命周期驱动；不能在 GUI 析构时直接销毁 render-thread GPU 对象。先 per-node 资源复用，后续按实测考虑同一图形设备内共享 atlas。

# 5. HuskarUI 集成与 UI 设计

HuskarUI 为确定选型，非备选。[上游仓库](https://github.com/mengps/HuskarUI) 提供 Ant Design 风格 QML 控件，MIT 授权；其示例显式设定 OpenGL，因此跨后端是第一阶段阻塞验证，不能直接照抄该设置并破坏 Windows D3D11 策略。固定一个可验证的上游 commit，按仓库现有 third_party 源码管理规范引入，保留 LICENSE 与必要本地 patch，优先项目级构建/部署，不手工污染开发者 Qt SDK。实际 import URI、初始化 API 和 CMake target 按锁定版本确认。若上游组件存在后端特定效果，仅做局部适配、向上游反馈或替换该效果；不重选组件框架。

| 现有 QWidget/Ela 入口 | 新 QML 页面 / 组件 |
| - | - |
| MainWindow、TerminalTabWidget、TabActionWidget、VerticalTabWidget | AppShell、WorkspaceTabs、SideBar、TerminalPane、DockArea；首版保留现有多标签/面板功能 |
| SessionPage、SessionPanel、SshHostKeyDialog | ConnectionDialog、SessionList、HostKeyConfirmation；支持本地/SSH/Telnet/串口及安全确认 |
| TerminalView、TerminalPage | TerminalPane + TerminalItem、Huskar scrollbar/搜索条、上下文菜单 |
| SftpPanel、SshPanelStack | SftpPane + C++ SftpModel，列表、导航、上传下载与权限确认 |
| SerialTransferPanel、SerialFileTransferDialog | SerialTransferPane/Dialog，X/Y/ZMODEM，方向、路径、进度、取消 |
| SystemMonitorPanel、SystemInformationDialog | MonitorPane、SystemInfoDialog |
| HistoryRecordingPanel | HistoryPane：手动录制、历史查询与状态 |
| SettingsPage、TerminalSchemeSettings、AboutPage | SettingsView、TerminalAppearance、AboutDialog |
| McpSettingsDialog、SessionPermissionModel、MessagePrompts | MCP 配置与会话授权表、统一确认/警告；保持权限、撤权和确认语义 |

视觉方向：紧凑的桌面专业工具；HuskarUI 提供 Button/Input/Menu/Dialog/Table 等基础控件，NovaTerm 只封装业务语义（SessionTab、ConnectionForm、PermissionTable、TerminalPane），不重复造一套控件库。统一 ThemeBridge、Spacing、Typography、IconSize，应用主题和终端色板分离。主窗口布局为左侧会话导航、中间终端 tab 工作区、可折叠侧面板与底部状态；现有功能等价优先，新增分屏/拖拽增强可单独排期，不作为本次强制新增功能。验证中文 IME、键盘快捷键、100/125/150/200% DPI、无边框窗口命中测试、首次显示白闪、深浅主题与辅助可访问属性。

# 6. 目标目录与构建

迁移期间保留两个独立入口。现有 Widgets 产品继续用 `src/main.cpp` 构建，作为功能和性能对照。NTQ-003 在 `src/ui/qml/` 下新增最小 Quick 入口，先验证 HuskarUI 和图形后端，再逐步接入终端与工作台。NTQ-501 完成等价验收后，正式产品仍使用 `NovaTerm` 目标和原有平台安装入口。

## 6.1 当前源码与构建归属

[根 CMakeLists.txt](CMakeLists.txt) 将一部分模块建成静态库，其余源码经过递归收集、目录排除和平台筛选后直接编入主程序。下表按实际编译归属列出迁移时需要复用的模块。

| 现有源码 | 当前构建归属 | 迁移处理 |
| --- | --- | --- |
| `src/main.cpp`、`src/ui/{app,pages,widgets,terminal,models}/` | `NovaTerm` 直接编译 | 保留旧入口和 Ela 界面作对照。单独复用无 Widgets 依赖的模型，拆出应用服务的启动与关闭逻辑 |
| `src/renderer/` | `NovaTerm` 直接编译，旧渲染宿主为 `TerminalRenderer` | 复用调度、命令缓冲、字体、字形及 GPU 算法，分离 QRhiWidget 与场景图宿主 |
| `src/session/`、`src/transport/`、`src/platform/`、`src/{service,profile,credential}/` | 除下列独立目标外，主要由 `NovaTerm` 直接编译 | 两端显式共享所需源文件和平台条件。当前没有覆盖全部会话和传输实现的 `novaterm_session` 库 |
| `src/session/SessionDirectory.cpp` | [novaterm_session_automation](src/mcp/CMakeLists.txt) | 通过已有目标复用，避免重复编译目录实现 |
| `src/session/transfer/`、`src/filetransfer/` | `novaterm_serial_transfer`、[novaterm_filetransfer](src/filetransfer/CMakeLists.txt) | 保留 Qt 串口控制器与纯 C++ 协议库的边界 |
| `src/core/`、`src/history/` | `novaterm_core`、[novaterm_history](src/history/CMakeLists.txt) | 核心仍链接 Qt Core/Gui，内存历史单独复用 `novaterm_lz4` |
| `src/recording/`、`src/historysearch/` | [novaterm_history_recording](src/recording/CMakeLists.txt)、[novaterm_history_search](src/historysearch/CMakeLists.txt) | 保留录制、SQLite 索引和离线查询 |
| `src/mcp/`、`src/capabilities/` | [novaterm_mcp_runtime 及其子库](src/mcp/CMakeLists.txt)、[novaterm_capabilities](src/capabilities/CMakeLists.txt) | 保留现有协议与授权实现，界面只接入状态和操作 |
| `src/resources/`、`src/evidence/` | [novaterm_resource_sharing](src/resources/CMakeLists.txt)、[novaterm_evidence](src/evidence/CMakeLists.txt) | 继续提供资源共享与证据读取。图标、翻译、配色等应用资源放在仓库根目录 [resources/](resources/) |

## 6.2 拟新增文件与迁移位置

下图只列增量路径，省略 §6.1 中原地复用的模块。文件名为实施候选，任务范围以 [M0 审计 §7](docs/architecture/qml_refactor/M0_Baseline_Audit.md) 为准，声明与核验状态见 [接口契约](docs/architecture/qml_refactor/Interface_Contracts.md)。

```text
src/
├── renderer/
│   ├── RhiBackendCommon.h             # 后端名称规范化，两端共享
│   ├── QuickRhiBackend.h              # Quick 后端映射
│   ├── engine/TerminalFramePlan.h     # 帧身份、脏区与不可变数据
│   └── scenegraph/TerminalRenderNode.*  # SG 资源准备与绘制
└── ui/
    ├── controllers/
    │   ├── TerminalPaneController.*   # 会话拥有或借用、输入与历史
    │   ├── WorkspaceController.*      # 标签集合与活动 pane
    │   └── PromptService.*            # 异步确认及过期请求处理
    ├── terminal/TerminalItem.*        # QQuickItem 与场景图同步
    └── qml/
        ├── main.cpp                   # 过渡期独立入口
        ├── AppShell.qml               # 工作台窗口
        ├── workspace/TerminalPane.qml
        ├── dialogs/HostKeyConfirmation.qml
        ├── panels/
        ├── pages/
        ├── components/
        └── theme/
third_party/HuskarUI/                  # NTQ-003 锁定源码版本和许可证
tests/
├── qml/                               # 控件、输入、焦点与模型
├── scenegraph/                        # 裁剪、帧回执与资源重建
└── visual/                            # 可复现的视觉测试场景
scripts/dev/                           # 开发预览与取证工具
```

现有 `src/ui/app/`、`src/ui/models/`、`src/ui/terminal/` 和 `src/renderer/shaders/` 继续使用。过渡期 `TerminalItem` 与 `TerminalView` 同目录，分别属于 Quick 和 Widgets 目标。新控制器不放进 `src/session/`，场景图节点不持有会话。

## 6.3 两套目标如何构建

| 阶段 | 构建动作 | 检查点 |
| --- | --- | --- |
| NTQ-002 旧版基线 | 沿用 `build/Release` 的 Ninja、Release 和 Qt 6.8.3，构建 `NovaTerm` 与对应测试、基准目标 | Linux 当前产物为 `build/Release/bin/novaterm`。保留基线提交、构建参数及采样数据 |
| NTQ-003/004 最小 Quick 工程 | 在独立 `build-qml/` 配置。先调整旧目标源文件过滤，再显式注册 Quick 入口和最小 QML 模块 | 两个目标分别构建、启动。旧目标只含 `src/main.cpp`，Quick 目标只含新入口。记录实际目标名、模块 URI、输出路径和图形后端 |
| NTQ-101 至 M4 逐步接入 | 在根 CMake 注册 TerminalItem、渲染节点、控制器、QML 与着色器。在 [tests/CMakeLists.txt](tests/CMakeLists.txt) 注册对应测试 | 先验证真实字形和弹窗合成，再接入会话与业务。分别验证旧测试和新用例，检查切换标签、关闭窗口及设备重建 |
| NTQ-501 至 503 产品切换 | 将 Quick 入口和资源归入正式 `NovaTerm` 目标，移除过渡目标。按消费者清单清理旧 UI、Ela 和 Widgets 依赖 | 从干净目录构建、安装并启动，验证正式目标、包内插件和运行时依赖。保留仍有测试消费者的代码 |

**源码隔离**　根构建使用 `file(GLOB_RECURSE SOURCES CONFIGURE_DEPENDS "src/*.cpp" "src/*.h")`。旧目标须排除 `src/ui/qml/`、`src/ui/controllers/`、`TerminalItem.*`、`QuickRhiBackend.h` 和场景图专用源码。`engine/` 中两端复用的文件按目标显式列入。Quick 目标不复用整份 `SOURCES`，也不直接编入旧 `Application`、`MainWindow`、`TerminalView` 或 `TerminalRenderer`。接入串口枚举前处理 [SerialPortInfo](src/transport/serialport_info.h) 的 QWidget 依赖，验证 Windows 热插拔和 Linux 设备通知。

**依赖与资源**　现有项目使用 C++17 和 Qt 6.8 起的工具链。新增 Qml、Quick、QuickControls2，测试按需引入 QuickTest。HuskarUI 按仓库第三方源码方式接入，核对锁定版本的 CMake 目标、import URI 与许可证。通过 `qt_add_qml_module` 登记 QML 和 C++ 类型。按实际 QRhi 头文件核对 GuiPrivate，避免向业务库传播私有头路径。

- 保留 ShaderTools 与 `qt_add_shaders`。当前 Widgets 着色器使用 `/shaders` 前缀，加载路径包含 `src/renderer/shaders/`。Quick 使用适配局部坐标、场景矩阵与预乘透明度的着色器，分开注册，避免覆盖旧基线。
- 保留 [resources.qrc](resources/resources.qrc)、`novaterm_add_scheme_resources` 和 `qt_add_translations`，核对图标、终端配色预设、中英文翻译和新增 QML 文案。安装包验证 SQLite 驱动、QML imports、HuskarUI 插件及 QSB 资源。
- 现有根配置仍要求 Widgets 并加入 ElaWidgetTools。过渡期分别检查目标链接和整个工程的配置依赖。最终移除旧依赖时同时检查 `find_package`、`add_subdirectory`、测试注册和部署脚本。

构建与测试命令见 §9。当前尚无 Quick 产品目标。`build-qml/` 不在现有 `build/` 忽略规则内，构建产物和证据不纳入提交。

## 6.4 图形后端与安装

[现有入口](src/main.cpp) 使用 `NOVATERM_RHI_API` 选择终端后端，强制 Widgets RHI 时还处理 `QT_WIDGETS_RHI_BACKEND`。旧 [RhiBackend.h](src/renderer/RhiBackend.h) 保留 QRhiWidget 映射。Quick 侧拟优先采用有效的 `NOVATERM_RHI_API`，未指定时沿用 `QSG_RHI_BACKEND` 或 Qt 平台默认值。显式选择在首个 QQuickWindow 创建前完成，记录请求值与实际后端。固定 Qt 补丁版本后逐平台验证。

正式安装沿用现有平台入口。Linux 保留公共 `bin/novaterm` 启动器及私有 `${CMAKE_INSTALL_LIBDIR}/novaterm/bin`，Windows 核对 Qt 部署、ConPTY 和 Clink，macOS 核对应用包。当前根 CMake 引用的 `cmake/Info.plist.in` 在本次检出中缺失，macOS 打包列为待核实项。NTQ-503 需从安装目录独立启动，验证运行时不依赖开发机 Qt SDK。

# 7. AI Agent 开发闭环

```mermaid
flowchart LR
  A[UI brief / theme tokens / fixtures] --> M[mcode: art direction]
  M --> B[Antigravity: QML and C++ implementation]
  B --> C[Edit code and lint]
  C --> D[Build preview target]
  D --> E[agent-workspace-linux: isolated preview with mock sessions]
  E --> F[agent-desktop: PNG / semantic tree / interactions]
  F --> V{Visual self-check}
  V -->|Revise| B
  V -->|Design question| M
  V -->|Pass| G[dsh hermes + computer-use-linux: scripted GUI tests]
  G --> H{Tests pass?}
  H -->|No| B
  H -->|Yes| R[Codex: code review and performance gate]
  R -->|Review findings| B
  R -->|Performance bottleneck| P[Codex: algorithm optimization and benchmark]
  P --> D
  R -->|Approved| I[Delivery / commit on request]
```

建议新增开发专用 preview 模式：固定尺寸、字体、locale、主题、DPR、GPU 后端、mock SSH/串口/历史数据；使用真实已注册 C++ QML 模块和 terminal fixture，而非只跑孤立 qml 文件。开发阶段必须使用 agent-workspace-linux 创建独立图形桌面、启动和管理专用预览实例，使用 agent-desktop 在同一图形会话获取控件树、截图并执行语义化交互，形成修改代码 → 编译 → 启动 → 观察 → 修正闭环；不重启用户真实会话。开发脚本 `scripts/dev/gui.py`（拟新增）提供 preview、capture、interact、verify；capture 通过 QQuickWindow::grabWindow 或经验证的平台截图获取 PNG，附带 ready/frameId、语义树、日志；保证视觉工具实际把图片传给 Agent，不只返回本地路径。固定 golden 用 Qt Quick Test + 截图差分，动态 cursor/time mask；开发阶段的输入/焦点、菜单、Tab 键等通过 agent-desktop 或 Qt Test 验证；独立 GUI 测试及验收阶段统一使用 computer-use-linux 执行真实桌面窗口、截图、键鼠、焦点、DPI、主题和交互回归，结合 Qt Test 与现有性能测试工具。

Agent 分工（按项目方实际使用体验确定，非通用模型跑分）：mcode（minimx4 模型）担任美术指导，发挥审美和设计能力，输出界面布局、视觉语言、主题 tokens、组件规范与截图改进意见；因施工速度较慢，不承担常规代码实施或大规模重构。Antigravity（gmini 4 neo 模型）担任主力开发 Agent，负责 QML/HuskarUI 美术 UI 落地、C++ controllers/models、会话适配及常规功能重构；利用自身美术鉴赏能力做视觉自检，根据 mcode 意见迭代，不必每次改动都请求美术指导。dsh hermes（deepseek v4.1 flash 模型）仅承担低复杂度、确定性的自动化测试：按明确步骤执行用例、构建/测试命令、截图、日志收集及失败复现；基于项目方对其复杂推理能力的评估，不负责架构决策、复杂故障根因分析、代码审核、开放式视觉评价或最终放行，异常交给 Antigravity 或 Codex。Codex（GPT 模型）担任严格的代码审核官和性能算法专家，负责架构一致性、接口契约、并发/生命周期、安全性、资源管理、回归风险与合并前审查，专攻 QSGRenderNode、GPU 批处理、字形缓存、增量渲染、数据通路及性能热点的算法优化；优化必须以 profiler、benchmark 和回归结果证明收益。常规施工由 Antigravity 执行，Codex 直接承担高难度性能优化及关键技术难题，审核问题交回责任 Agent 修复，重新测试后复审；Codex 自己实施的改动应安排独立复核。可并行 worktree，不共享修改中的接口。Computer Use 阶段规则（已确定）：开发阶段 Antigravity（及承担优化实施的 Codex）使用 agent-desktop + agent-workspace-linux，不以 computer-use-linux 作为日常开发工具；mcode 以开发截图和设计资料提供美术指导；测试阶段 dsh hermes 使用 computer-use-linux 执行明确的独立 GUI 测试步骤，提交可复现证据，Codex 结合测试结果进行最终技术审核，缺陷返回开发阶段修复后重新测试。开发阶段先验证图形会话绑定、控件树和截图回传及 GPU 硬件加速；测试阶段验证 Linux X11/Wayland、权限、目标窗口与截图回传，避免与用户或其他 Agent 争抢键鼠。四个 Agent 的实际启动命令、模型标识及工具接入方式通过各自 CLI help 与 PoC 确认（模型名称沿用项目方指定称呼）；三个工具的组合尚未实测，非 Linux 平台另行验证。视觉 feedback 以截图证据为准。MCP 产品接口用于终端操作，GUI 自动化另设 dev-only 能力，不混入正式 MCP、不暴露真实凭据；不自动访问真实设备或真实远端 SSH。

```text
给 Antigravity UI 实施 Agent 的任务模板：
读取 AGENTS.md、计划书、mcode 美术指导及当前主题组件；实现一个 HuskarUI 页面。
保留 C++ 业务契约和终端渲染器，不擅自引入依赖。
完成 qmllint、构建；用 agent-workspace-linux 启动独立 mock 页面，用 agent-desktop 获取控件树、交互和 1440x900 深浅色与 125% DPI 截图；
检查对齐、间距、中文输入、键盘焦点、弹窗遮挡；自行鉴赏实际截图并修复，重大视觉分歧请 mcode 指导。
交付改动文件、测试记录、前后截图与未验证范围；dsh hermes 使用 computer-use-linux 按明确用例复测；Codex 审核代码及测试证据，未通过则修复并复审；不自动提交。
```

## 7.1 Agent 任务领取与协作协议

角色沿用第 7 节已确认的分工；项目方或指定协调者维护任务状态与文件锁，Codex 不审核自己实施的性能改动（另安排独立复核者）。无需为每项常规任务额外引入模型。

| 状态 | 转移条件 |
| - | - |
| TODO | 尚未领取；依赖未通过不得施工 |
| READY | 依赖已 PASS，实际文件白名单与验收用例已核对 |
| IN_PROGRESS | 记录任务负责人、base HEAD、worktree/构建目录、占用文件 |
| TESTING | 实施完成、构建通过，责任 Agent 自测后交独立测试 |
| REVIEW | 必须提供 diff、命令及真实测试证据；Codex 审查 |
| PASS | 所有强制验收通过、无未处理阻塞、独立审核完成 |
| BLOCKED / FAILED | 依赖、工具、环境、测试或审核未通过；记录原因与下一动作；不得标 PASS |

**并行开发规则：**项目方确认工作目录与写入授权后，协调者在干净工作树建立单一集成基线；每个并行任务使用独立 Git worktree、分支、build 目录与临时配置/证据目录。优先并行独立 QML 页面与已冻结接口的 C++ 渲染任务。CMakeLists、跨模块头文件、配置 schema、公共 shader 与构建注册由单一负责人串行修改；禁止多个 Agent 同时修改同一文件。任务完成后先由协调者检查 diff 和冲突，再按依赖顺序集成；创建 commit、merge、push 或 PR 均须遵守仓库 AGENTS.md 与用户授权。未获授权时可提供 diff 和交接记录，不自行提交或改分支历史。禁止 reset --hard、clean -fd、覆盖未提交改动、强推或自动访问真实凭据/设备。

**失败与升级：**先保留首次失败命令和日志，区分已有基线失败、环境缺失、新回归、视觉偏差和性能退化。dsh hermes 只执行确定性步骤并转交异常；常规问题交 Antigravity，复杂渲染/并发/性能问题交 Codex；视觉争议交 mcode。最多两轮同一修复策略失败后提交 BLOCKED 报告，重新诊断，不盲目循环。禁止删测试、放宽阈值、mock 替换真实验收、改架构以绕过问题。失败任务及其下游不得进入 PASS，其他无依赖任务可继续。

## 7.2 每项任务的统一交付格式

建议在本地 docs/architecture/qml_refactor/ 管理规范，在本地独立 evidence 目录保存原始证据；目录及是否纳入 Git 由 NTQ-001 核定。以下为任务交接模板，未执行字段填 NOT_RUN，不允许猜测数据。

```yaml
task_id: NTQ-xxx
status: REVIEW
owner: Antigravity
base_head: <actual git rev-parse HEAD>
worktree: <actual path>
dependencies: [<passed task IDs>]
allowed_files: [<verified paths>]
changed_files: [<actual diff paths>]
commands:
  - command: <actual command>
    exit_code: <actual integer>
    evidence: <local log path>
tests: <pass/fail/not_run counts and reasons>
visual_evidence: <PNG paths and tool/session/backend>
performance: <baseline/candidate/raw data or NOT_RUN>
risks_and_blockers: <known gaps and proposed fix>
review: <reviewer, findings, disposition>
next_task: <eligible ID or BLOCKED>
```

状态、负责人、依赖、路径和证据更新由协调者记录；既有任务勾选框仅在 PASS 后勾选。测试 Agent 的 PASS 仅代表其用例执行结果，不是最终合并批准。每个新 Agent 接手时从记录恢复，不依赖前一轮对话记忆。

## 7.3 项目文档入口

本文件维护目标、执行卡与验收条件。[M0 基线审计](docs/architecture/qml_refactor/M0_Baseline_Audit.md) 维护源码依据、测试列表和任务白名单，[接口契约](docs/architecture/qml_refactor/Interface_Contracts.md) 维护跨模块约定和核验状态。架构落地后按 AGENTS.md 同步对应说明，原始日志和截图保存在独立证据目录。

# 8. 分阶段实施与任务清单

NTQ-001 已有审计交付物，当前为 REVIEW。其余任务按依赖逐项放行。工期由人力与基线验证决定，以下为依赖顺序而非发布日期承诺。建议独立 worktree `refactor/qml-huskarui`（尚未创建），保留 master 基线；每个阶段可构建、可回归、可撤销。M1 直接使用最终 QSGRenderNode 架构，不引入任何临时渲染接入层。 每项任务下方的执行卡给出负责人、硬依赖、文件白名单（候选目录，领取时细化到实际文件）、实施动作和验收门槛。A/B/R/S/F/G/V/P 是第 9.1 节命令与证据组；具体路径和目标注册范围按 M0 审计 §7 核对，未列入白名单的生产代码默认只读，临时构建与证据输出不计入源文件范围。

| 阶段 | 交付物 | 完成条件 |
| - | - | - |
| M0 审计与基线 | 依赖图、测试清单、旧版基线、Qt/Huskar pin | 关键类/调用链明确，旧版测试可复现 |
| M1 最终渲染 PoC | HuskarUI + TerminalItem + QSGRenderNode | 单窗口内真实 GPU glyph 与 QML popup 同场景正确合成 |
| M2 Renderer/会话迁移 | 复用既有 GPU 管线及输入/历史 | 本地 Shell、SSH、Telnet、串口四类通路通过，指标不劣于旧版 |
| M3 UI 工作台 | HuskarUI 窗口、tab、连接和预览闭环 | 同现有工作台功能，主题/DPI/IME 合格 |
| M4 功能迁移 | SFTP、监控、录制、MCP 权限、串口传输 | 业务功能与协议 parity，安全测试通过 |
| M5 清理发布 | 删除旧 Ela UI、更新部署与文档 | 完整构建/测试/性能/长稳/安装，明确未验证平台 |

## M0 — 构建与基线

- [ ] NTQ-001 读取现有 ARCHITECTURE、P5/P6/P8/P9 阶段文档、Renderer 关键函数、CMake/测试目标，记录依赖图和 commit；验收：不恢复退役接口，识别 QWidget 间接依赖。

**执行卡 NTQ-001** — 负责人：Antigravity / Codex 审核；硬依赖：无。

**写入范围**　只读全仓库；输出 docs/architecture/qml_refactor/ 下的基线审计记录（拟新增）。

**实施步骤**　记录 HEAD、git status、相对文首基线的变化与第 2.1 节对照表、现有构建参数、真实测试列表、Session 所有权图、旧 UI 依赖图；列出任务实际文件白名单。

**验收与交付**　A；交付基线提交号、功能对照表、依赖图、测试列表和未解决项；不修改生产代码。

- [ ] NTQ-002 在相同硬件用现有 benchmark/renderer 统计采集旧版基线；验收：原始日志、环境、可重放数据集。

**执行卡 NTQ-002** — 负责人：Codex / dsh hermes 采集；硬依赖：001。

**写入范围**　旧版构建目录和独立证据目录。复用现有 benchmark 与测试，保持基线源码不变。

**实施步骤**　以旧版 Release 采集第 9 节全部可测指标；固定 replay 文件哈希及环境；分离 CPU/GPU/显示延迟。

**验收与交付**　A+B+P；五轮原始数据与汇总，无法测量项注明原因，不捏造基线。

- [ ] NTQ-003 锁定 Qt kit 与 HuskarUI commit/许可；新建独立本地 build 目录和 QML target；验收：Huskar gallery 与最小工程可启动。

**执行卡 NTQ-003** — 负责人：Antigravity；硬依赖：001。

**写入范围**　根 CMake、third_party/HuskarUI、独立 QML 最小工程、§6 的公共解析及两端映射头、构建目录与契约文档。具体路径见 M0 白名单。

**实施步骤**　锁定 Qt kit 和 HuskarUI commit/许可证；记录配置命令及实际 import URI；新增独立构建目标，避免 glob 双 main；不改业务核心。

**验收与交付**　B；从干净构建目录配置和编译，启动 gallery 和最小窗口，记录版本、依赖与日志。

- [ ] NTQ-004 审计 HuskarUI OpenGL 示例及效果组件，验证 D3D11、OpenGL、Vulkan，Metal 按可用设备；验收：明确后端兼容/局部补丁，不悄悄强制全局 OpenGL。

**执行卡 NTQ-004** — 负责人：Antigravity / Codex 审核；硬依赖：003。

**写入范围**　HuskarUI 局部适配、最小 QML 工程、测试及文档。

**实施步骤**　逐后端验证 gallery、菜单、透明/阴影等效果；记录强制后端的来源，局部修复；无设备记 NOT_RUN。

**验收与交付**　B+V；可用后端均有截图及启动日志；M1 再测终端节点，不声称未测后端通过。

## M1 — QSGRenderNode 最终架构验证（依赖 NTQ-003）

- [ ] NTQ-101 注册 TerminalItem + QSGRenderNode；prepare 分配 pipeline/buffer，render inline draw；验收：无自建 pass，HuskarUI popup 正确遮挡。

**执行卡 NTQ-101** — 负责人：Antigravity / Codex 关键设计审核；硬依赖：003、004 的可用后端验证。

**写入范围**　src/ui/terminal/TerminalItem.*（新增）、src/renderer/scenegraph/TerminalRenderNode.*（新增）、最小 QML fixture、CMake 注册。

**实施步骤**　实现 updatePaintNode、prepare、render、releaseResources；使用当前场景绘制局部矩形；按第 3.2、4.2.1 节冻结接口；禁止改 core/session/transport/mcp。

**验收与交付**　B+V+G；彩色矩形位置正确，弹窗覆盖、缩放、关闭重开无错误；审查无独立 pass/整目标清屏。

- [ ] NTQ-102 接入现有 terminal shader 和 glyph atlas 的最小数据集；验收：真实文字、背景、选区，ASCII/CJK 对齐。

**执行卡 NTQ-102** — 负责人：Antigravity / Codex 技术审核；硬依赖：101。

**写入范围**　src/renderer/{scenegraph,engine,font,glyph,gpu,shaders}/、tests/scenegraph/。

**实施步骤**　接入既有 shader/atlas 与固定字符 fixture，复用批处理；背景、文字、选区与终端配色分离；不重写字形系统。

**验收与交付**　B+G+V；ASCII/CJK、宽字符/组合字符、缺字 fallback、选区截图与参考一致，记录上传/draw 统计。

- [ ] NTQ-103 验证 transform、clip、opacity、DPR、resize、窗口/scene graph 重建；验收：无 GPU validation error、错误清屏或资源悬挂。

**执行卡 NTQ-103** — 负责人：Antigravity / Codex 审核；硬依赖：102。

**写入范围**　TerminalItem、TerminalRenderNode、tests/scenegraph/ 与 fixture。

**实施步骤**　校验投影、item 变换、DPR、nested clip、opacity、窗口切换与资源重建；逐设备/target 重新判断资源兼容。

**验收与交付**　B+G+V；100/125/150/200% DPI、遮挡、50 次 resize/重建无 crash 或图形验证错误；缺少设备记录 NOT_RUN。

- [ ] NTQ-104 建立 QML/render fixture 与 SG 测试，保存各后端截图和日志；验收：可复现，确定阻塞项。

**执行卡 NTQ-104** — 负责人：Antigravity / dsh hermes 复测；硬依赖：103。

**写入范围**　tests/{qml,scenegraph,visual}/、CMake 测试注册、fixture 数据。

**实施步骤**　将 101–103 场景自动化；保存稳定截图及后端日志，编写确定性用例供 dsh hermes 执行；登记测试名称。

**验收与交付**　B+G+V；重新配置后 ctest -N 可发现新测试；独立运行与截图可重复，Codex 确认 M1 gate。

## M2 — 渲染器和会话迁移（依赖 M1）

- [ ] NTQ-201 从 TerminalRenderer 拆出 CPU frame plan、GPU resources/draw；保留 shader、atlas、row slot、damage/revision、统计；验收：原 renderer 相关测试仍可运行。

**执行卡 NTQ-201** — 负责人：Antigravity / Codex 负责难点和性能；硬依赖：104。

**写入范围**　src/renderer/TerminalRenderer.\*、engine/、scenegraph/、现有 renderer 算法与对应 tests。

**实施步骤**　抽取 FramePlan 与资源管理/inline draw；保持 row slot、damage、revision、glyph-ready 补帧与统计；先对照旧测试再接入新宿主。

**验收与交付**　B+R+P；renderer/P5 测试通过，回放前后字符、链接目标及历史锚点一致；记录 draw/upload/CPU 时延，不引入逐字 draw。

- [ ] NTQ-202 建立 GUI→SG immutable snapshot 同步、generation 与线程释放契约；验收：持续高吞吐、关闭/重连时无竞态，GUI 不等待 render。

**执行卡 NTQ-202** — 负责人：Antigravity / Codex 并发审核；硬依赖：201。

**写入范围**　src/renderer/{engine,scenegraph}/、RenderScheduler、TerminalItem、相关测试；core 快照接口仅经审核。

**实施步骤**　实现不可变快照交换与 session generation/viewport revision；按第 4.2.1 节实现累计变更、帧回执、失效重建与独立统计；禁止 SG 等待 GUI。

**验收与交付**　B+R+G；通过第 4.2.1 节全部确定性用例，高吞吐并发回放、关闭重开、旧 generation 拒绝，队列有界；可用 sanitizer/validation 日志及无死锁证据。

- [ ] NTQ-203 将 TerminalView 的会话拥有、搜索/历史、resize、输入门禁迁入 TerminalPaneController；保持 SessionDirectory 非 owning；验收：关闭/重建/借用会话无泄漏。

**执行卡 NTQ-203** — 负责人：Antigravity / Codex 所有权审核；硬依赖：202、接口契约冻结。

**写入范围**　src/ui/{controllers,terminal}/、TerminalView、对应 session 测试；src/session 仅批准的适配。

**实施步骤**　迁移拥有/借用语义、输入门禁、resize/search/历史接口；保留原 transport 身份与连接代次供 405A 校验；稳定 pane owner，不以 QML delegate 作为 Session owner，不恢复 SessionManager。

**验收与交付**　B+S；owned/borrowed、tab 隐藏/重建、关闭一次、重连及 stale callback 用例通过。

- [ ] NTQ-204 迁移 keyboard/IME/mouse/selection/scrollbar/粘贴；验收：中文预编辑和提交、alternate screen、鼠标报告、搜索定位与旧版一致。

**执行卡 NTQ-204** — 负责人：Antigravity；硬依赖：203。

**写入范围**　TerminalItem、TerminalPaneController、TerminalPane.qml、tests/qml 与现有 terminal_ops 测试。

**实施步骤**　迁移键盘/IME/剪贴板/鼠标模式/滚轮/选区/搜索；复用 KeyMapper 与输入仲裁；安全粘贴与快捷键不重复触发。

**验收与交付**　B+S+V；中英文预编辑/提交、alternate screen、鼠标上报、历史滚动/选择/复制及第 2.1 节链接交互实测；dsh hermes 按用例复测。

- [ ] NTQ-405A 提前实现通用异步确认服务和 SSH 主机密钥确认，供 M2 首次连接使用。

**执行卡 NTQ-405A** — 负责人：Antigravity / Codex 安全审核；硬依赖：203。与 204 并行，使用最小 QML 窗口，不依赖 302。

**写入范围**　 src/ui/controllers/、SSH 提示适配、QML 确认窗口、会话及文件绑定测试。

**实施步骤**　 在连接启动前接入 `hostKeyRequired`。C++ 以唯一请求 ID 绑定原 pane、Session、transport 弱引用和连接 generation。显示目标、密钥状态及指纹，区分首次连接与密钥变化。QML 仅返回请求 ID 和选择。处理结果前核对对象仍存活、当前绑定和代次一致、请求尚未结束，每个请求只结算一次。

**取消与隔离：** 对仍在等待的原握手，拒绝、关闭、超时或无法展示时显式调用 `rejectHostKey()`，避免 [SSH worker](src/transport/SshTransport.cpp#L811) 一直等待。断开时随原握手取消请求。过期响应不触碰新握手。保持 `novatermHostKeyDecisionPending` 与当前请求一致，仅所属请求可清除，保留 MCP 文件绑定检查。

**验收与交付**　 B+S+V；模拟批准、拒绝、无 UI、关闭、超时、重复响应、同对象重连与对象替换。验证旧决定既不能唤醒新握手，也不能清除新请求的等待标记。205 再用测试 SSH 服务验证真实握手。

- [ ] NTQ-205 真实连接本地 Shell、SSH、Telnet、串口，保持 LF/CR 与 input arbitration；验收：背压、重连、PTY resize 和文件传输期间输入门禁。

**执行卡 NTQ-205** — 负责人：Antigravity / dsh hermes 固定用例；硬依赖：204、405A。

**写入范围**　新 controller/item、tests/session/ 与 transport 集成用例；真实 transport 核心默认只读。

**实施步骤**　以本地 shell、测试 SSH/Telnet endpoint、串口 loopback 先验通路；真实设备须用户授权；隔离测试 known_hosts，验证新密钥、已知密钥与密钥变化时的确认路径，覆盖拒绝后重连及第 2.1 节 SSH 错误显示；检查 CR/LF、背压、resize、重连与传输门禁。

**验收与交付**　B+S+P；四类通路测试记录、发送/接收字节校验、无丢失；mock/loopback/真实设备分开；缺设备阻塞相应 gate。

## M3 — HuskarUI 工作台（mock UI 可与 M2 并行）

- [ ] NTQ-301 应用启动、ThemeBridge、语言、窗口状态、首帧防白闪；验收：深浅主题切换、不覆盖终端配色。

**执行卡 NTQ-301** — 负责人：Antigravity / mcode 美术指导；硬依赖：003、接口草案冻结（可用 mock）。

**写入范围**　src/main.cpp、src/ui/app/、src/ui/qml/{AppShell.qml,theme/}、启动 fixture 与 CMake。

**实施步骤**　迁移应用引导与服务注入；统一主题 tokens、语言、窗口状态、首帧；不把应用主题覆盖终端配色。

**验收与交付**　B+V；深浅主题、中文/英文、窗口恢复、首帧截图；真实服务接入前只能标 MOCK_PASS。

- [ ] NTQ-302 WorkspaceTabs/SessionPanel/ConnectionDialog/TerminalPane，保持旧标签与侧栏行为；验收：创建/切换/关闭/重连，快捷键与焦点正确。

**执行卡 NTQ-302** — 负责人：Antigravity / mcode 视觉复核；硬依赖：301、205（真实会话接入；mock 布局可先做）。

**写入范围**　src/ui/qml/{workspace,dialogs,components}/、WorkspaceController、Session 列表模型与相关 tests。

**实施步骤**　实现标签/侧栏/连接表单/关闭重连，保持现有功能；按冻结契约接入 pane，不扩展分屏需求。

**验收与交付**　B+S+V；多 tab 开关/切换/重连、快捷键焦点、窗口缩放；独立测试真实或授权测试会话，mock 不代替集成。

- [ ] NTQ-303 迁移 Settings、配色/字体、高亮、About；验收：现有 JSON/credentialRef 可读写且旧版兼容性明确。

**执行卡 NTQ-303** — 负责人：Antigravity；硬依赖：301。

**写入范围**　src/ui/qml/{pages,dialogs,theme}/、settings/profile models；既有配置服务只作必要适配。

**实施步骤**　迁移设置/配色/字体/高亮/About；备份并使用临时旧版配置 fixture，保留 credentialRef 与配置字段，不记录明文凭据。

**验收与交付**　B+V+S；旧 JSON 读取→修改→重新加载，配置 round trip（含第 2.1 节 SSH 保活三种取值）、配色独立与密钥引用保持；不覆盖真实配置。

- [ ] NTQ-304 由 Antigravity 开发 preview/capture/verify 脚本、语义 objectName、golden 数据集，集成 agent-workspace-linux + agent-desktop；验收：单命令复现固定 QML 页面，独立桌面、控件树、截图回传及 GPU 后端可验证。

**执行卡 NTQ-304** — 负责人：Antigravity；硬依赖：003、101（真实节点预览）。

**写入范围**　scripts/dev/、tests/{qml,visual}/、dev-only preview 入口、QML objectName。

**实施步骤**　实现第 7 节 preview/capture/interact/verify；固定 fixtures；同一独立图形会话内绑定 agent-workspace-linux 与 agent-desktop，输出 PNG 和语义树。

**验收与交付**　B+V；从干净目录一条已记录命令可启动并捕获；两次固定截图可比；确认 GPU backend 和工具实际回传，失败记 BLOCKED。

- [ ] NTQ-305 四 Agent 协作截图反馈 PoC：mcode 提供美术指导，Antigravity 使用 agent-desktop + agent-workspace-linux 获取真实 PNG 并修复预设布局缺陷；dsh hermes 使用 computer-use-linux 按明确步骤独立复测，Codex 审核变更与测试证据；验收：前后图、美术意见、自动测试、审核结论及失败边界。

**执行卡 NTQ-305** — 负责人：Antigravity 实施 / mcode 指导 / dsh hermes 测试 / Codex 审核；硬依赖：304、301（至少一页可预览）。

**写入范围**　preview fixture、单页 QML 及视觉测试；不改业务核心。

**实施步骤**　用一个明确的对齐/焦点缺陷跑通四角色交接；mcode 提供规范，Antigravity 修复并自检，dsh hermes 用 computer-use-linux 独立复现，Codex 审查。

**验收与交付**　B+V+G；前后 PNG、操作步骤、失败/成功证据、审核结果；工具不通则标阻塞，不伪造视觉反馈。

## M4 — 业务功能与授权（依赖 M2/M3）

- [ ] NTQ-401 SFTP 目录/上传下载/权限管理与系统监控；验收：文件确认、禁止覆盖等安全语义保持。

**执行卡 NTQ-401** — 负责人：Antigravity；硬依赖：205、302、405。

**写入范围**　src/ui/qml/panels/、Sftp/Monitor models/controllers、对应 filetransfer tests；底层 SFTP 服务默认不改。

**实施步骤**　迁移导航、下载上传、进度/取消、系统监控；保留权限、路径校验和覆盖确认。

**验收与交付**　B+F+V；临时目录与测试 endpoint 的正反用例、取消、拒绝覆盖；敏感路径脱敏，不访问真实文件。

- [ ] NTQ-402 串口 X/Y/ZMODEM 面板和弹窗；验收：传输方向、取消、接收目录、输入仲裁，仅按第 2.1 节显式选择执行 `rz`。

**执行卡 NTQ-402** — 负责人：Antigravity；硬依赖：205、302、405。

**写入范围**　串口 QML panel/dialog、控制器与 serial/filetransfer 测试。

**实施步骤**　迁移 X/Y/ZMODEM，保持方向、状态机、进度、取消、接收目录与输入仲裁；不修改协议核心除非获准。

**验收与交付**　B+F+V；两个发送入口核对 `rz` 实际发送次数及串口接管顺序，固定传输样本校验哈希、取消和超时、传输期门禁，真实串口证据另报。

- [ ] NTQ-403 历史录制、回放/查询、搜索与状态；验收：LZ4、持久历史、授权查询不回归。

**执行卡 NTQ-403** — 负责人：Antigravity；硬依赖：203、302、405。

**写入范围**　HistoryPane、录制/历史模型、对应 history/search tests；现有存储格式不改。

**实施步骤**　迁移手动录制、状态、历史搜索/回放；使用临时数据库/录制样本，保持 LZ4 与授权查询。

**验收与交付**　B+F+V；旧样本可读、录制重开、搜索命中/拒权、录制/关闭并发用例，数据不损坏。

- [ ] NTQ-404 MCP 设置、SessionPermissionModel、文件上传确认、历史宽松权限恢复；验收：回环默认、LAN 显式配置、token、撤权、异步 generation、宽松权限语义一致，现有 MCP 契约不变。

**执行卡 NTQ-404** — 负责人：Antigravity / Codex 安全审核；硬依赖：203、302、405。

**写入范围**　MCP 配置/权限 QML、SessionPermissionModel、UI 请求适配及 MCP/capabilities 安全测试。

**实施步骤**　保持回环默认、LAN 显式启用、token、撤权、generation 与文件确认，复用 405A 的主机密钥等待状态；不改 wire contract 或绕过授权。

**验收与交付**　B+F+V；逐项验证第 2.1 节宽松偏好与主机密钥等待期间的文件绑定，默认拒绝、权限授予/撤销、关闭/重连后的过期请求、真实 B4 单列；审核通过前不得放行。

- [ ] NTQ-405 将其余 Widgets 业务提示接入 405A 的 C++ 请求/响应服务；验收：拒绝/关闭/超时默认安全，UI 不直接放行权限。

**执行卡 NTQ-405** — 负责人：Antigravity / Codex 安全审核；硬依赖：405A、302。

**写入范围**　src/ui/controllers/、原 widgets-only prompts、QML dialogs、对应安全测试。

**实施步骤**　复用 405A 的请求 ID、代次校验、异步结果与取消机制；QML 只展示和返回选择，授权决策留 C++；有超时/关闭/撤权 fail-closed。

**验收与交付**　B+F+V；批准/拒绝/取消/超时/重复响应/旧 generation 测试均通过，不依赖同步 QWidget dialog。

## M5 — 交付

- [ ] NTQ-501 按功能与构建依赖移除 ElaWidgetTools 和旧 UI，保留必要测试后再移除 Widgets；验收：QML 产品不链接旧 UI、无冗余资源。

**执行卡 NTQ-501** — 负责人：Antigravity / Codex 审核；硬依赖：205、302、303、305、401–405；迁移功能 smoke 通过。

**写入范围**　CMakeLists.txt、旧 src/ui/widgets/ 与 Ela 入口、third_party/、resources、对应测试构建。

**实施步骤**　根据引用审计逐项清理旧 UI 和依赖；不删除仍有服务/测试消费者的代码；禁止清理用户历史或配置。

**验收与交付**　B+S+F；干净构建成功，产品链接/部署清单证明无旧 UI 依赖；旧测试若变更必须说明等价覆盖。

- [ ] NTQ-502 跑核心、renderer、session、history、filetransfer、MCP、QML/SG 全套；Linux GUI 自动化测试由 dsh hermes 使用 computer-use-linux 执行明确用例；复杂失败升级至 Antigravity/Codex，Codex 负责最终技术审核；验收：新构建的测试结果、GUI 截图及交互记录、审核结论，实机/模拟分开报告。

**执行卡 NTQ-502** — 负责人：dsh hermes 执行 / Antigravity 修复 / Codex 放行；硬依赖：501。

**写入范围**　tests/、scripts/dev/、证据目录；测试 Agent 不改生产代码。

**实施步骤**　按已登记测试命令全量运行新构建；computer-use-linux 执行真实 Linux GUI fixture 和功能用例；复杂失败原样移交。

**验收与交付**　B+R+S+F+G+V；CTest JUnit 或原日志、截图、复现步骤、失败/跳过清单；无未经处理失败，不能把跳过算通过。

- [ ] NTQ-503 Windows/Linux/macOS（按可用设备）打包，QML import、Huskar 插件、shader、字体、SQL、凭据与平台插件验证；验收：干净环境启动与安装升级。

**执行卡 NTQ-503** — 负责人：Antigravity / dsh hermes 固定安装验证；硬依赖：502。

**写入范围**　现有打包/安装脚本、CMake install、资源、LICENSE；不发布到远端。

**实施步骤**　按设备矩阵构建安装包；干净环境验证 QML imports、HuskarUI、shader、字体、平台插件、配置升级。

**验收与交付**　B+V；安装包清单、哈希、干净环境启动及升级结果；缺平台记 NOT_RUN，不宣称跨平台发布完成。

- [ ] NTQ-504 Codex 主导性能算法分析与优化，执行性能 A/B、8h 长稳与生命周期测试；dsh hermes 可按固定脚本采集日志与运行结果，Codex 负责分析及审核；验收：性能数据与回归证据、无严重缺陷，未验证后端明确列出。

**执行卡 NTQ-504** — 负责人：Codex 优化 / 独立复核 / dsh hermes 采集；硬依赖：002、502。

**写入范围**　src/renderer/{engine,scenegraph,font,glyph,gpu}/、RenderScheduler、相关 benchmark/tests；其余模块经审批。

**实施步骤**　定位 profiler 热点，提出假设，按单变量优化，执行第 9 节 A/B、8h 长稳、生命周期；保留原始数据。

**验收与交付**　B+R+P+G；固定环境五轮对比、阈值判定、内存趋势、长稳日志；优化后重跑受影响测试，独立审查，无证据不合入。

- [ ] NTQ-505 同步 docs/ARCHITECTURE.md、Rendering_Architecture.md、Development_Roadmap.md、README、AGENTS 长期约束与 LICENSE；验收：实际接口、构建与许可证一致；仅用户要求时提交。

**执行卡 NTQ-505** — 负责人：Antigravity / Codex 终审；硬依赖：503、504；任何未通过的强制 gate 必须先解决。

**写入范围**　AGENTS.md、README、docs/architecture/、LICENSE、最终证据索引。

**实施步骤**　对照真实实现更新文档、命令与接口；汇总所有任务状态与发布阻塞；无用户授权不提交、不推送、不创建 PR。

**验收与交付**　A+B；文档命令实际验证，链接可定位；最终报告完整，Codex 对非本人实施变更签署审核，其他人复核其自有改动。

## 8.1 依赖图与阶段放行

```mermaid
flowchart TD
  A[001 audit] --> B[002 baseline]
  A --> C[003 toolchain]
  C --> D[004 backend check]
  D --> E[101 direct node]
  E --> F[102 glyphs]
  F --> G[103 lifecycle]
  G --> H[104 M1 gate]
  H --> I[201 renderer]
  I --> I2[202 snapshot]
  I2 --> I3[203 pane controller]
  I3 --> I4[204 input]
  I3 --> IA[405A async prompts and SSH host key]
  IA --> I5[205 connections]
  I4 --> I5
  C --> J[301 mock UI]
  E --> K[304 preview tools]
  J --> L[302 workspace]
  J --> LS[303 settings]
  I5 --> L
  LS --> P
  K --> M[305 agent feedback loop]
  J --> M
  L --> N[405 business prompts]
  IA --> N
  I5 --> O[401-404 features]
  N --> O
  O --> P[501 cleanup]
  M --> P
  L --> P
  P --> Q[502 full tests]
  Q --> R[503 packages]
  Q --> S[504 performance]
  B --> S
  R --> T[505 release report]
  S --> T
```

以各任务执行卡列出的硬依赖为准，图仅展示主路径。M0 的 002/003 可并行，但基线必须来自未重构版本；M1 先验最终渲染方案；M3 的 mock/美术/预览与 M2 并行，203 后并行实施 204 和 405A，两者通过后执行 205，302 真实会话集成等待 205。M4 先用 405 接入其余业务提示，再接入 401–404，不以任务编号大小代替依赖。M5 清理前必须有第 2.1 节逐项等价证据、功能 smoke 测试与审查证据；504 优化后重跑 502 中受影响测试及 503 受影响打包验证。任何阶段仅部分可用后端通过时，明确该平台范围，不把阶段通过当作全平台发布通过。

## 8.2 阶段出口

| 阶段 | 放行责任与条件 |
| - | - |
| M0 | Codex 确认基线、真实构建命令、候选文件范围、接口草案与工具版本 |
| M1 | Codex 确认唯一最终渲染接入，实际 glyph、裁剪/遮挡、生命周期及后端测试 |
| M2 | Codex 确认 parser/session、第 4.2.1 节跳帧恢复、SSH 首次连接与旧请求隔离、原功能回归与初步性能 |
| M3 | mcode 视觉规范复核，Antigravity 实施与自检，独立 GUI 测试证据；Codex 技术审核 |
| M4 | Codex 确认全部授权正反用例及功能等价，未执行真实设备范围显式记录 |
| M5 | 完整测试与长稳、性能对照、平台打包及独立审查；发布由项目方决定 |

# 9. 性能验收与测试

NTQ-002 先以单个活动终端和多标签切换为基线，使用同一机器、Qt、Release 配置、分辨率、DPR、后端、字节流与刷新率，预热后每轮至少 60 秒，重复 5 轮。记录 RenderStatistics 的 CPU 分位数、上传量、绘制次数、字形缓存、revision 恢复和视口完成状态。下表数值是待校准的候选值。旧版未采集的指标单独注明，不能将 CPU 耗时当作 GPU 或显示时延。

| 指标 | 初始目标 / 验证 |
| - | - |
| 单视口 1080p 60Hz | 帧时间 p95 ≤ 16.7ms，p99 ≤ 33.3ms，记录 missed vsync |
| 4K 与多标签 | 测量单个可见终端和多个后台会话下的切换、滚动、恢复与资源占用。4K 帧时间 p95 候选值 ≤ 33.3 ms。四路并发压力测试用独立窗口，单独记录窗口布局与可见性，无需新增分屏 |
| 本地输入到呈现 | mock echo p95 ≤ 50ms；内部提交时间另报，不能当显示器扫描延迟 |
| 高吞吐 | 1/5/10 MiB/s replay 梯度，5 MiB/s 为初步单会话目标；无输入丢失、无无限积压，保留旧版队列限额 |
| CPU/GPU | 同负载不显著劣于旧版；记录 GUI/SG/parser CPU、实际 GPU upload、draw count、帧时间和 RSS/显存 |
| 增量渲染 | 小范围 damage 不全量 rebuild；稳态热缓存命中率 ≥99%（固定字符集目标），对照原统计 |
| 空闲/隐藏 | 无输入无动画不持续绘制；隐藏 tab 不每包 update，parser/MCP 不停止 |
| 生命周期 | 100 次 tab 开关、50 次 resize/DPI/窗口重建，无 crash/validation error、无单调内存增长 |
| 长稳 | 8h 混合 replay 与切换/录制，0 crash/deadlock/data corruption |
| UI 与功能 | 深浅主题、DPI、CJK/IME、焦点、快捷键、overlay、原功能 parity；golden 按平台/后端分开 |

测试阶段由 dsh hermes 使用 computer-use-linux 按明确用例执行 Linux 真实桌面 GUI 黑盒回归，记录目标窗口、截图、键鼠/焦点、主题、DPI 与缺陷复现步骤；不自行宣告复杂问题已解决。Codex 负责技术审核与性能算法优化，以实测数据决定放行；性能验收仍使用 QSG_INFO、QSG_RENDER_TIMING、QML Profiler 与平台 GPU profiler；收集 recv/parser publish/GUI update/SG sync/prepare/render/submission/presentation 各阶段时间；frameSwapped 或 frameSubmitted 并非扫描输出。保持既有安全/业务测试，重点依据 AGENTS.md 运行 novaterm_core_tests、novaterm_terminal_ops_tests、novaterm_renderer_tests、novaterm_renderer_p5_tests、novaterm_session_tests、novaterm_ssh_transport_check、novaterm_sftp_session_safety_tests、MCP/capabilities 与 filetransfer/serial 标签，按 §9.1 区分构建目标和测试用例。迁移依赖广泛，最终运行完整 check。MCP B4 仍只记录真实工具/设备证据，不能用 mock 或构建替代。

```bash
# 本机现有 Linux Release。先核对生成器、Qt 和开关，再构建对应二进制。
grep -E '^(CMAKE_(GENERATOR|BUILD_TYPE|PREFIX_PATH)|BUILD_TESTING|NOVATERM_.*):' build/Release/CMakeCache.txt
ctest --test-dir build/Release -N
cmake --build build/Release -j 16 --target NovaTerm \
  novaterm_core_tests novaterm_terminal_ops_tests novaterm_renderer_tests \
  novaterm_renderer_p5_tests novaterm_session_tests novaterm_pty_tests \
  novaterm_ssh_transport_check novaterm_telnet_transport_tests
ctest --test-dir build/Release --output-on-failure --no-tests=error \
  -R '^novaterm_(core_tests|terminal_ops_tests|renderer_tests|renderer_tab_switch|renderer_p5_tests|session_tests|pty_tests|ssh_transport_check|telnet_transport_tests)$'
```

构建目标以 [tests/CMakeLists.txt](tests/CMakeLists.txt) 和生成器目标列表为准，CTest 用例以 `ctest -N` 为准。`novaterm_renderer_tab_switch` 复用 `novaterm_renderer_tests`，缺少显示环境时可能跳过。当前配置启用测试和基准，关闭 `NOVATERM_RUN_GPU_ACCEPTANCE_TESTS`。常规测试通过不能证明 GPU 验收通过。

NTQ-002 可构建以下现有性能目标。构建和实际采样分别记录。

```bash
cmake --build build/Release -j 16 --target novaterm_renderer_p3_benchmark \
  novaterm_renderer_p3_gpu_benchmark novaterm_renderer_p5_gpu_benchmark \
  novaterm_core_benchmark novaterm_scrollback_benchmark novaterm_history_gui_benchmark
```

以下仅为 NTQ-003 的配置模板。新目标注册后再执行，并确认构建输出包含 Quick 可执行文件。

```bash
cmake -S . -B build-qml -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH=/home/super/Qt/6.8.3/gcc_64 \
  -DBUILD_TESTING=ON -DNOVATERM_BUILD_BENCHMARKS=ON
cmake --build build-qml --parallel 8
ctest --test-dir build-qml -N
```

## 9.1 验收命令及证据组

命令须使用 NTQ-001/003 核实的构建目录、生成器、Qt kit 和测试名称。以下 Bash 命令是可执行起点，不保证当前仓库已注册拟新增测试或脚本；先运行 ctest -N，匹配零测试视为失败，不得用旧二进制冒充新构建。Linux 环境使用真实可用 GPU；Windows/macOS 用对应 kit 与配置参数。

```bash
# A：只读基线与 diff 范围审计
git rev-parse HEAD
git status --short
git diff --stat
git diff --check
# B：重构构建目录（M0 核定）
cmake --build build-qml --parallel 8
ctest --test-dir build-qml -N
# R/S：示例过滤；先确认实际匹配项
ctest --test-dir build-qml -R '^novaterm_(renderer_tests|renderer_tab_switch|renderer_p5_tests|core_tests|terminal_ops_tests)$' --output-on-failure --no-tests=error
ctest --test-dir build-qml -R '^novaterm_(session_tests|ssh_transport_check|telnet_transport_tests|pty_tests)$' --output-on-failure --no-tests=error
# 全量：保存终端输出与 JUnit（版本支持时）
ctest --test-dir build-qml --output-on-failure --no-tests=error --output-junit ctest-results.xml
```

| 组 | 必须收集的证据 |
| - | - |
| A 审计 | HEAD、status、允许/实际修改文件、依赖与工具版本；新文件也用 status 纳入范围检查 |
| B 构建 | 实际 configure/build 命令、exit code、目标及新二进制路径，必要时干净构建；禁止隐藏失败 |
| R 核心/渲染 | core、terminal_ops、renderer、P5 现有测试与 fixture，记录内容/字节和 revision 一致性 |
| S 会话 | session、ssh_transport 等真实注册测试；owned/borrowed、输入、resize、重连、背压、IME/焦点 |
| F 业务/安全 | 从 ctest -N/-N -V 和 AGENTS.md 确认 history、filetransfer、serial、SFTP、MCP、capabilities 对应用例；至少拒绝/撤权/过期/超时负例 |
| G SG 自动测试 | NTQ-104 注册的 QML/scenegraph 测试（名称待定）、图形验证日志、裁剪/变换/资源重建循环 |
| V 视觉 | 开发用 agent-workspace-linux + agent-desktop；独立测试用 computer-use-linux；固定窗口、DPI、后端、主题、PNG、语义树及复现步骤，必要时 qmllint/Qt Quick Test |
| P 性能 | 同机同配置 baseline/candidate、数据集哈希、工具命令、五轮原始值、百分位和回归阈值；8h 长稳按 M5 执行 |

新增预览工具的 CLI（NTQ-304 待实现，未提供前不得声称可运行）建议统一为 python3 scripts/dev/gui.py preview/capture/interact/verify；每个子命令以 --help 核实参数；固定会话内采集图像。HuskarUI/QML lint 采用项目实际 Qt kit 的 qmllint 或生成的 lint target，若不存在由 NTQ-003 登记替代命令。每个执行组日志均注明 platform、backend、真实设备或 mock、构建 SHA、退出码和未执行项；日志中的 token、SSH 主机、凭据等需脱敏。

## 9.2 测试判定

PASS 代表实际执行且满足验收；FAIL 代表执行失败；NOT_RUN 代表工具/设备/依赖未验证；MOCK_PASS 仅代表模拟用例通过。未跑、不匹配测试、图形加速未确认、真实设备缺失不得计作 PASS。基线已有失败单独记录并由 Codex 判断是否阻塞；不得删除测试或直接把新失败归为基线。性能阈值由 NTQ-002 冻结，不能在看到候选结果后单方面降低。性能优化需保留行为等价与新旧数据，未实现或未测量不得承诺提速。

# 10. 风险、执行规则与启动任务

| 风险 | 必须验证 / 缓解 |
| - | - |
| HuskarUI 部分效果强制 OpenGL | 先测锁定版本，替换局部效果，不默认强制全局后端 |
| Widgets → Scene Graph 的线程差异 | 明确 stable snapshot 与资源线程；不把 QWidget render 回调直接搬过去 |
| 背景清屏/裁剪/深度混合错误 | 禁止独立 pass；专门 nested clip、popup、DPR fixture |
| Session 被 QML delegate 重建误销毁 | C++ pane owner 与 UI 对象生命周期解耦，保留 generation 与输入仲裁 |
| MCP 安全与现有业务回归 | 不改 wire contract；权限/确认/录制、四类连接与文件传输逐项验收 |
| Qt 私有 API 与部署 | 锁定版本、构建矩阵、QML 插件和 license 审计 |
| Agent 盲改与无法看图 | mcode 美术指导、Antigravity 实施与视觉自检、dsh hermes 确定性测试、Codex 严格审核；mock/截图真正回传，限制权限与范围，低复杂度测试 Agent 不作最终放行 |
| 源码/需求变动 | 首个任务记录真实 HEAD commit，核对当前 git status；不覆盖用户工作 |

**实施顺序：NTQ-001 复审通过 → NTQ-002/003 → NTQ-004 → NTQ-101 → NTQ-102 → NTQ-103 → NTQ-104。** 首个可执行里程碑是一扇 HuskarUI QML 窗口，其中 TerminalItem 通过 QSGRenderNode 绘制现有 shader/atlas 产生的终端字符，菜单弹窗能够正确遮挡终端，窗口缩放和资源释放通过测试；之后再完整接入现有 TerminalCore/Session。Antigravity 可同期用 mock 完成工作台布局，mcode 提供美术指导，不等待全部 C++ 迁移；Codex 审核关键渲染契约并负责性能热点优化，dsh hermes 按用例收集测试证据。

## 10.1 当前任务接手指令

```text
你是 NovaTerm 的主力开发 Agent（Antigravity）。
阅读仓库 AGENTS.md、docs/ARCHITECTURE.md 和本 Agent-Ready Development Plan v2.1。
最终架构固定为 QML + HuskarUI + QSGRenderNode，一步到位；
本轮从 NTQ-001 的 REVIEW 状态接手，先核对 M0_Baseline_Audit.md 和
Interface_Contracts.md 与当前源码、构建目标和测试入口的差异。
仅修订审计材料和契约。未经授权不要改生产代码、
创建提交、推送、访问真实凭据或设备。
将审计材料交 Codex 审核；审核通过才领取 NTQ-002/003。
后续一次只领取一个 READY 任务，按文件范围施工、自测、归档证据；
开发用 agent-workspace-linux + agent-desktop，测试用 computer-use-linux。
dsh hermes 执行固定测试；mcode 美术指导；Codex 独立审核及性能优化。
不能跑的用例标 NOT_RUN，依赖或审核不通过标 BLOCKED，不越级执行。
```

当前可核验的是 Widgets 源码、构建配置和已登记测试。HuskarUI 版本、Quick 构建产物、性能基线和平台验收需由对应任务提供证据。
