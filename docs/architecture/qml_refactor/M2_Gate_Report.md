# M2 Gate 验收报告（NTQ-201 / 202 / 203 / 204 / 405A / 205）

> 任务 ID：`NTQ-201`、`NTQ-202`、`NTQ-203`、`NTQ-204`、`NTQ-405A`、`NTQ-205`
> 负责人：Antigravity | 审核：Codex（待审核） | 状态：`REVIEW`

---

## 1. 核心交付与架构对齐

1. **NTQ-201 / NTQ-202（§4.2.1 不可变快照同步、跳帧合并与回执）**：
   - `src/renderer/engine/FrameHandoffCoordinator.{h,cpp}`：实现 GUI 侧 `FrameHandoffCoordinator`（1 份在途帧 + 1 份有界待处理变更集、快照领先补行、历史锚点淘汰降级、`historyPending` 延迟完成、隐藏/重连失效丢弃过期回执）与 SG 侧 `SgRowStateTracker`（增量基准校验、不匹配触发全量重建）。
   - `src/renderer/scenegraph/TerminalRenderNode.{h,cpp}`：消费不可变 `SgFramePacket` 渲染真实 `TerminalCore` 单元格（16/256/RGB 颜色、粗体/斜体/反色/下划线/删除线/宽字符/选区反色/块状与竖线光标），SG 线程不回读 `TerminalCore`，经 `QueuedConnection` 回传 `SgFrameReceipt`。
   - 回归测试：`novaterm_sg_frame_handoff_tests`（`tests/scenegraph/FrameHandoffTests.cpp`）覆盖 §4.2.1 全部确定性用例（99→102 跳帧、在途同行再修改、基准不匹配重建、快照领先补行、`historyPending`/锚点淘汰、过期回执丢弃与待补字形延迟完成）。
2. **NTQ-203 / NTQ-204（`TerminalPaneController` 1:1 Session 所有权 + 键鼠/IME/选区/滚轮）**：
   - `src/ui/controllers/TerminalPaneController.{h,cpp}`：保持 `1 Pane : 1 TerminalSession`（支持 owned 与 borrowed 模式），`SessionDirectory` 保持非 owning，不引入 `SessionManager`；`bindView`/`unbindView` 与 QML delegate 生命周期解耦；保留 40 ms resize 去抖与串口文件传输输入门禁。
   - `src/ui/terminal/TerminalItem.{h,cpp}`：完整迁移键盘（含 Tab/Shift+Tab 防焦点窃取、Ctrl+Shift+C/V）、中文/CJK IME（`inputMethodEvent`/`inputMethodQuery` + `preeditText` 浮层）、鼠标左键选区/中键粘贴/VT 鼠标上报、滚轮回看/备用屏滚轮，剪贴板走 `QGuiApplication::clipboard()`（零 `QWidget` 依赖）。
3. **NTQ-405A（通用异步确认服务与 SSH 主机密钥确认）**：
   - `src/ui/controllers/PromptService.{h,cpp}` + `src/ui/qml/dialogs/HostKeyConfirmation.qml`：绑定 `requestId`、`paneId`、`QPointer<TerminalSession>`、`QPointer<SshTransport>` 与 `connectionGeneration()`；等待期间维护 `novatermHostKeyDecisionPending=true`（保护 `src/mcp/FileTransfers.cpp:63`）；拒绝/关闭/超时/无 UI/断开/换绑均 fail-closed 并显式调用 `rejectHostKey()`，重复与过期响应静默忽略。
4. **NTQ-205 + M3 工作台底座（`WorkspaceController` + 实时 LocalShell PTY）**：
   - `src/ui/controllers/WorkspaceController.{h,cpp}`、`src/ui/qml/workspace/TerminalPane.qml`、`src/ui/qml/AppShell.qml`、`src/main_qml.cpp`：`NovaTermQml` 已支持多标签实时本地 Shell（OpenGL 与 Vulkan 双后端实机截图验证，含中文渲染与 HuskarUI 菜单遮挡）。

---

## 2. 实测验证结果

- `novaterm_sg_tests`（M1/M2 SG 渲染、嵌套裁剪、透明度、遮挡、50 次 resize 与资源重建）：**PASS**（6/6）
- `novaterm_sg_frame_handoff_tests`（§4.2.1 确定性跳帧/恢复/回执）：**PASS**（7/7）
- `novaterm_pane_and_prompt_tests`（owned/borrowed 会话生命周期、NTQ-405A 主机密钥全部安全与隔离用例、真实 Linux LocalShell PTY echo 往返）：**PASS**（7/7）
- `NovaTermQml` 实时本地 Shell 实拍：
  - OpenGL（深色主题 + `uname -sr` + 中文输出）：`build-qml/evidence/m2_live/live_shell_opengl.png`
  - Vulkan（浅色主题 + 独立深色终端 + `HusContextMenu` 遮挡）：`build-qml/evidence/m2_live/live_shell_vulkan.png`
- 既有核心/渲染/会话回归测试：见本轮同步执行的 `ctest` 结果。
- 未验证范围：真实远端 SSH/Telnet/串口硬件设备、Windows D3D11/ConPTY 与 macOS Metal 均记为 `NOT_RUN`。
