# NovaTerm QML + HuskarUI + QSGRenderNode 接口契约（草案）

> 状态：**DRAFT**。基线 `030122d36d8ea72de67e5cce4a5758409485be03`。各节分别记录设计冻结和实现核验，见 §2。
> 原则：优先复用既有类型（`SessionId`、`TerminalSession`、`SessionDirectory`、`PublishedTerminalState`、`NovaTerm::RendererSnapshot`、`SessionTerminalController`、`NovaTerm::RenderScheduler`、`NovaTerm::RenderCommandBuffer`），不创建同义 DTO，不引入新的全局 `SessionManager`。

---

## 1. 跨模块边界契约总览

### 1.1 QML ↔ `WorkspaceController`

- **拟声明位置**：`src/ui/controllers/WorkspaceController.h`
- **线程**：仅 GUI 线程访问。
- **所有权**：`WorkspaceController` 维护活动工作台内的 `TerminalPaneController` 集合（1 Tab/Pane : 1 `TerminalPaneController`），不作为全局单例 `SessionManager`。QML 通过 `QAbstractListModel`（typed roles：`paneId`、`sessionId`、`title`、`transportKind`、`sessionState`、`canReconnect`、`hasActivity`）驱动标签栏与视图容器。
- **生命周期不变量**：
  - QML `Delegate` 的创建、隐藏、复用或销毁**绝不**触发 `TerminalPaneController` 销毁或 `TerminalSession::close()`。
  - 仅显式调用 `WorkspaceController::closePane(paneId)` 时释放该 pane 及其 owned `TerminalSession`。
- **关键操作（`Q_INVOKABLE` / signals）**：
  - `createLocalShellPane(...)` / `createRemotePane(RuntimeConfig, ...)` → 返回稳定 `paneId`（`QString` / `QUuid`）。
  - `activatePane(paneId)`、`closePane(paneId)`、`reconnectPane(paneId)`、`disconnectPane(paneId)`。
  - 变更通过标准 model 信号 + `activePaneChanged(paneId)` 发布。

### 1.2 QML / `TerminalItem` ↔ `TerminalPaneController`

- **拟声明位置**：`src/ui/controllers/TerminalPaneController.h`
- **线程**：仅 GUI 线程。
- **所有权**：
  - 默认 `ownsSession == true`：构造并独占一个 `TerminalSession`（与原 `TerminalView::_ownsSession` 语义一致）。
  - 借用模式 `ownsSession == false`：仅持 `QPointer<TerminalSession>`，析构时不关闭或删除 `TerminalSession`。
  - 仅会话所有者负责目录注册。自建会话由 owning controller 调用 `SessionDirectory::add()`，关闭时在释放前调用一次 `remove()`。目录按会话去重，没有借用计数。
  - 借用 pane 不调用 `add()` / `remove()`，关闭时只解除自身绑定。原会话先销毁时清空借用状态并停止输入，丢弃旧回调。NTQ-203 测试同一会话一主一借，先关借用方应保持目录项、epoch 和 MCP 绑定，先关所有者应仅失效一次。
- **参数单位**：
  - 网格尺寸：`columns`、`rows` 以字符单元格计。绑定已有尺寸的视口时立即同步，后续尺寸变化经 40 ms 去抖后同步。控制器先向 `TerminalCore::resize` 提交解析网格，再通过 `TerminalSession::resize` 通知传输层。
  - 终端缩放：基准字号与缩放步数按当前屏幕的逻辑 DPI 换算为逻辑像素，渲染与输入共用相同的单元格度量。设备像素比只用于字形栅格化。网格按终端可用宽高计算，总量不超过 131072 个单元格。
  - 滚动偏移：`scrollOffset`（单位：显示行，0 = 实时底部，向上为正；`maximumScrollOffset` = 历史显示行数，备用屏恒为 0）。
- **输入与仲裁**：
  - 所有键盘/IME/粘贴/鼠标上报均经 `TerminalCore` 有界命令队列与 `TerminalSession` / `SessionInputArbiter` 仲裁；文件传输活动期间（`SerialFileTransferController` 独占时）禁止向远端写入键盘/粘贴字节，仅允许本地滚轮滚动。
- **状态反馈**：通过 `Q_PROPERTY` 与信号向 QML 暴露 `title`、`sessionState`、`canReconnect`、`scrollOffset`、`maximumScrollOffset`、`searchMatchCount`、`historyStatus`、`lastError`；QML 不直接接触 `ITransport` 或 `TerminalCore`。

### 1.3 `TerminalSession` ↔ `TerminalCore`（保持既有契约不变）

- **真实声明位置**：`src/session/TerminalSession.h`、`src/session/SessionInputPump.h`、`src/core/terminal/TerminalCore.h`
- **不变量**：
  - 唯一入站路径：`ITransport::readyRead` → `SessionInputPump`（64 KiB 分片，8 MiB 有界暂存）→ `TerminalCore::writeInput`（8 MiB `BoundedByteQueue`）。
  - Parser Worker 单写；UI/Renderer/MCP 只读不可变快照（`NovaTerm::RendererSnapshot` / `NovaTerm::PublishedTerminalState`）。
  - 每个 owned `TerminalSession` 仅关闭和释放一次。

### 1.4 Parser → GUI（`TerminalItem`）→ Scene Graph（`TerminalRenderNode`）

- **拟声明位置**：`src/ui/terminal/TerminalItem.h`、`src/renderer/scenegraph/TerminalRenderNode.h`、`src/renderer/engine/TerminalFramePlan.h`
- **线程边界**：
  1. GUI 线程处理输入、damage、调度与几何变化。按 §1.5 在同步前取得不可变帧，携带逻辑 DIP、有效 DPR、字体及配色，调用 `update()` 请求绘制。
  2. SG 同步阶段由渲染线程调用 `TerminalItem::updatePaintNode()`。threaded 模式下 GUI 此时阻塞。创建或复用节点，只交接稳定帧和视口参数，不回读 core 或等待工作线程。
  3. SG 线程在 pass 外调用无参 `prepare()`。节点独占其创建的 GPU 资源，借用窗口 QRhi、当前 `renderTarget()` 和 `commandBuffer()`。检查设备、render pass 兼容性及采样数，准备所需 pipeline 变体，按节点的 `projectionMatrix()`、`matrix()` 和 `inheritedOpacity()` 更新 uniform，通过 `resourceUpdate()` 上传 atlas 增量和实例数据。此处没有 `RenderState` 参数。
  4. SG 线程在现有 pass 内调用 `render(const RenderState *state)`。按目标像素尺寸设置 viewport，选择匹配裁剪的 pipeline，绑定 SRB 和顶点缓冲，依次画局部背景、背景实例、正文和覆盖层。使用投影矩阵乘模型视图矩阵，预乘颜色和 alpha 同时应用继承透明度。禁止另开、结束 pass 或清屏。
- **裁剪与状态**：按 `scissorEnabled()` / `scissorRect()` 应用矩形裁剪。若 `stencilEnabled()`，启用相等测试并使用 `stencilValue()` 作为参考值，保留 SG 已写入的模板。两者同时启用时取交集。按实际修改声明 `changedStates()`（viewport、scissor 等），按实际覆盖范围声明 `rect()` 和 `flags()`。参见 [Qt 6.8 QSGRenderNode](https://doc.qt.io/qt-6.8/qsgrendernode.html)。
- **释放与重建**：节点析构和 `releaseResources()` 均在渲染侧释放自有资源，释放后可重新准备。`releaseResources()` 只释放 GPU 资源，保留 CPU 侧已应用行与行实例缓存，重建后整块重传。`updatePaintNode()` 删除或新建节点、`ItemSceneChange` 时 GUI 作废在途帧，节点代次由 GUI 单调分配。render pass 兼容性按 `serializedFormat()` 比较，管线引用节点自持的兼容描述符。basic 模式允许 GUI 与 SG 同线程，保持上述阶段边界，禁止反向等待。
- **未绑定核心**：生产节点只绘制背景；M1 fixture 仅在定义 `NOVATERM_SG_TEST_FIXTURE` 的测试目标编译。
- **NTQ-101/104 验证**：在 basic 和 threaded 下覆盖嵌套矩形与旋转裁剪、不同 DPR、弹窗遮挡和设备重建，检查越界像素及后绘制兄弟项的裁剪状态。

### 1.5 跳帧、增量合并、回执与失效恢复契约（对应计划书 §4.2.1）

由 NTQ-101 核验帧字段，NTQ-201/202 实现，须满足以下语义：

1. **帧身份与基准**：
   - 每个视口携带：`sessionId`、`sessionGeneration`、`viewportMappingRevision`、`fontGeneration`、`schemeGeneration`、`nodeResourceGeneration`、`frameSequence`（区分内容 revision 相同但选区/字形/光标变化的帧）、`baseRevision`（SG 已确认应用的内容版本）、`targetRevision`（本次快照实际版本）。
2. **GUI 侧有界合并**：
   - 每个视口最多保留 1 份在途待确认帧 + 1 份待处理变更集合（按可见网格裁剪的脏行/列区间、滚动、覆盖层、字形就绪标志）。
   - 发出帧时切分待处理集合，等待回执期间新到达的变更继续合并到待处理集合（同一行再次变化必须保留）；无法精确合并时提升为全量重建。不逐帧无限排队，不阻塞 GUI 或 Parser。
3. **一致快照获取**：
   - GUI 同步前基于累计脏范围调用 `TerminalCore::rendererSnapshot(...)`；若 `screen.revision > requestedContentRevision`，沿用现行逐行 `visibleRowRevisions` + `visibleRowIdentities` 补行机制（对照 `src/renderer/TerminalRenderer.cpp:1149-1202`）。
   - GUI 保存最近成功回执对应的可见行身份和历史锚点，用作补行比较基准。在途帧保留本次拟更新的行身份，成功后才合入，失败则丢弃。SG 独立维护已应用状态。
   - 历史淘汰导致 `historyAnchor` 变更时降级全量重建；`historyPending == true` 时保留请求并等待缓存就绪通知。SG 线程绝不回读 `TerminalCore`。
4. **SG 应用与回执**：
   - 节点维护已应用的行内容身份、`appliedHistoryAnchor`、`appliedRevision` 与待补字形行标记。
   - 增量帧仅在 `baseRevision == appliedRevision` 且身份/映射代次匹配时应用；全量帧可重建基准。基准不匹配或资源失效时，回执标记 `needsFullRebuild = true`。
   - 每个视口独立接收回执。GUI 逐项核对当前 `sessionId`、`sessionGeneration`、`viewportMappingRevision`、`fontGeneration`、`schemeGeneration`、`nodeResourceGeneration` 和在途 `frameSequence`。过期或重复回执不得清除新在途帧或推进基准。匹配成功且 SG 已应用时置 `baseRevision = targetRevision`，继续调度累计变更。匹配的失败回执释放在途槽，标记全量重建，资源可用时重新调度。
   - **回执通道与性能统计分离**：统计可丢弃/聚合，帧回执不可因统计丢弃而丢失。
   - **回执投递**：接收器由视图一次性构造，每次 sync 传入；节点把它与帧包一起保存，只随新包替换。`prepare()` 先在 CPU 侧消费包，即使拿不到渲染目标也回执；字形上传之后才发出，`hasPendingGlyphs` 反映延后的图集上传，GUI 据此再推进一帧。渲染线程只复制 `QPointer` 并投递到 `QCoreApplication`，在 GUI 线程判活后处理，绝不解引用视图。
   - **行级增量**：节点按行缓存实例，增量帧只重建脏行；仅光标或选区变化时只上传尾部 overlay 段。图集代次变化时整体重建行缓存。
5. **失效与完成判定**：
   - 首帧采用全量快照。视口映射、字体、配色、会话或节点资源代次变化，以及隐藏、节点销毁、重连或窗口重建，均立即清空旧在途槽并作废基准。可见且资源就绪时主动以最新整屏重建，无需新输入或旧回执。迟到字形按原身份过滤。
   - 回看历史时首帧按偏移定位，回执被接受且视口映射一致时，以 `appliedHistoryAnchor` 锁定锚点（`adoptScrollAnchor`，不重建）。历史增长时偏移同步增加；锚点已锁定且整屏均为历史时只同步偏移（`rebaseScrollOffset`）。回看时活动屏幕 damage 按可见历史行数下移。
   - NTQ-202 测试在帧在途时分别滚动、换字体、换配色、重建节点，再注入旧成功和失败回执，断言新帧仍在途，最终内容与全量快照一致。SG 应用回执仅表示节点接受该帧，GPU 提交和实际呈现另行记录。
   - 仅当内容与当前视口/历史锚点一致、`!historyPending` 且所有待补字形均已就绪时，才更新 `completedViewportRevision`（对照 `src/renderer/TerminalRenderer.cpp:1345-1358`）。

### 1.6 渲染统计回传（Node → GUI）

- SG 线程在帧提交后以无锁/非阻塞快照汇总更新 `RenderStatistics`（沿用现有字段口径，携带 `sessionGeneration` 与 `viewportMappingRevision`），不逐 draw call 发 Qt 信号。
- 过期 generation 的统计结果直接丢弃；统计读取不得反向修改 Parser 或 SG 状态。

### 1.7 C++ 确认请求 → QML 确认 UI（NTQ-405A / NTQ-405）

- **拟声明位置**：`src/ui/controllers/PromptService.h`
- **真实底层接口对照**：
  - `SshTransport::hostKeyRequired(const SshHostKeyInfo& info)`（`src/transport/SshTransport.h:107`）
  - `SshTransport::acceptHostKey()` / `rejectHostKey()`（`src/transport/SshTransport.h:79-80`）
  - `ssh->property("novatermHostKeyDecisionPending")`（`src/mcp/FileTransfers.cpp:63` 检查该属性以禁止在主机密钥待决期间建立 MCP 文件传输绑定）
- **请求/响应契约**：
  - C++ 发起异步请求，分配唯一 `requestId`，绑定 `paneId`、`QPointer<TerminalSession>`、`QPointer<ITransport>` 与连接 `connectionGeneration`；在目标 `SshTransport` 上维护 `novatermHostKeyDecisionPending = true`（仅由所属活动 `requestId` 结算或取消时清除）。
  - QML 仅展示目标主机、端口、密钥类型、指纹及「首次连接 / 主机密钥已变更」状态，并仅回传 `(requestId, accepted)`。
  - **Fail-Closed 规则**：
    - 结算前 C++ 复核：请求未结束、目标对象仍存活、当前绑定 transport 与 `connectionGeneration` 一致。
    - 每个 `requestId` 最多结算一次；重复、过期、未知 ID 的响应直接忽略，不得清除新请求的 pending 标记或唤醒新握手。
    - 拒绝、弹窗关闭、超时、无可用 UI、或原会话断开/换绑时，若原握手仍在等待，必须显式调用原 transport 的 `rejectHostKey()` 解除 SSH worker 阻塞。

---

## 2. 分模块冻结与核验

设计冻结在使用方接入前完成。各节须明确拟用声明、单位、线程、所有权、生命周期、失败语义及测试用例，经审核后单独标记 `FROZEN`。设计未冻结时仅允许 mock。实现任务通过编译和对应测试后，回填真实声明路径、签名及证据，单独标记 `VERIFIED`。签名偏差先按计划书 §3.2 审核变更。单节通过不改变其他节状态。

| 边界 | 设计冻结节点 | 实现核验任务 | 设计 | 核验 |
| --- | --- | --- | --- | --- |
| §1.1 工作台 | NTQ-301 前 | NTQ-302 | DRAFT | NOT_RUN |
| §1.2–1.3 Pane 与现有 Session | NTQ-203 开工前 | NTQ-203 | DRAFT | NOT_RUN |
| §1.4–1.6 渲染与回执 | NTQ-101 设计阶段，真实接入前 | NTQ-101 核验节点与帧声明，NTQ-201/202 核验增量、回执与统计 | DRAFT | NOT_RUN |
| §1.7 确认服务 | NTQ-405A 开工前 | NTQ-405A | DRAFT | NOT_RUN |

NTQ-203 依赖 NTQ-202 完成及所用接口的设计冻结。NTQ-203 自身的实现核验和后续 NTQ-405A 的交付均不作为其开工条件。
