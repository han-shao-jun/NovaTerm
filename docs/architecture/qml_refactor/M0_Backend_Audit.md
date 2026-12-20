# NTQ-004 HuskarUI 跨后端与效果组件审计（M0）

> 任务 ID：`NTQ-004` | 负责人：Antigravity | 审核：Codex（待审核） | 状态：`REVIEW`
> 依赖：`NTQ-003`

---

## 1. 上游 OpenGL 强制来源与源码审计结论

全量扫描 `third_party/HuskarUI/{src,src_impl,gallery}`：

1. **强制全局 OpenGL 的唯一来源**：仅位于示例程序 `third_party/HuskarUI/gallery/cpp/main.cpp:17`：
   ```cpp
   #ifndef Q_OS_MAC
       QQuickWindow::setGraphicsApi(QSGRendererInterface::OpenGL);
   #endif
   ```
2. **库本体跨后端情况（`src/` 与 `src_impl/`）**：
   - 无任何 `setGraphicsApi` 或 `QOpenGL*` 调用。
   - 全部自定义着色器（`husrate.frag`、`husliquidglass.vert/frag`）均为 `#version 450` 并通过 `qt_add_shaders` 编译为跨后端 `.qsb`（支持 OpenGL / Vulkan / D3D11 / Metal）。
   - **无需对 HuskarUI 本体打后端补丁**；NovaTerm 通过 `src/renderer/RhiBackend.h` 的 `preferredQuickGraphicsApi()` 依据 `NOVATERM_RHI_API` 选择平台默认或用户指定后端，不强制全局 OpenGL。
3. **离屏合成与 `layer.enabled` 约束（面向 M1 `TerminalRenderNode`）**：
   - `HusShadow`、`HusAcrylic`、`HusLiquidGlass`、`HusSwitchEffect`、`HusAvatar`、`HusCheckerBoard`、`HusRate` 使用了 `MultiEffect` / `ShaderEffectSource` / `layer.enabled: true`。
   - M1 及后续工作台布局中，**禁止**将 `TerminalItem` 或其祖先容器默认包裹在 `layer.enabled: true`、`HusAcrylic`、`HusLiquidGlass` 或 `HusSwitchEffect` 下，确保终端直接绘制到当前 swapchain render pass。

---

## 2. 后端验证矩阵（本机：Linux x64 / NVIDIA RTX 4070 Ti / X11）

| 后端 | 状态 | 验证内容 | 实测日志与截图证据（`build-qml/evidence/ntq004/`） |
| --- | --- | --- | --- |
| Linux OpenGL | **PASS** | `HusWindow` 无边框标题栏、`HusButton`、`HusSwitch`、`HusTag`、`HusInput`、`HusShadow`（`MultiEffect`）、`HusContextMenu` 弹窗遮挡与阴影、深/浅主题 | `opengl_light_popup.png`、`opengl_dark_popup.png`（1749×1094）；`opengl_light.log`、`opengl_dark.log`（OpenGL 4.6.0 NVIDIA，0 报错） |
| Linux Vulkan | **PASS** | 同上全部控件、阴影与弹窗遮挡、深/浅主题 | `vulkan_light_popup.png`、`vulkan_dark_popup.png`（1749×1094）；`vulkan_light.log`、`vulkan_dark.log`（Vulkan 1.4.329 NVIDIA，swapchain 3 buffers，0 报错） |
| Windows D3D11 | **NOT_RUN** | 无本地 Windows 实机 | 待 Windows 主机实测 |
| macOS Metal | **NOT_RUN** | 无本地 macOS 实机 | 待 macOS 主机实测 |

视觉自检结论：已直接审阅 `opengl_light_popup.png` 与 `vulkan_dark_popup.png`，两后端渲染结果一致：无边框标题栏图标清晰、阴影柔和、`HusContextMenu` 正确遮挡下方卡片、无 Y 轴翻转、无透明异常。

---

## 3. NTQ-004 统一交付卡

```yaml
task_id: NTQ-004
status: REVIEW
owner: Antigravity
base_head: 030122d36d8ea72de67e5cce4a5758409485be03
worktree: /home/super/Documents/qt_app/NovaTerm
dependencies: [NTQ-003]
allowed_files:
  - src/main_qml.cpp
  - src/ui/qml/AppShell.qml
  - docs/architecture/qml_refactor/M0_Backend_Audit.md
changed_files:
  - src/main_qml.cpp
  - src/ui/qml/AppShell.qml
  - docs/architecture/qml_refactor/M0_Backend_Audit.md
commands:
  - command: /home/super/Qt/6.8.3/gcc_64/bin/qmllint -I build-qml/HuskarUI/qml src/ui/qml/AppShell.qml
    exit_code: 0
    evidence: 0 warnings
  - command: NOVATERM_RHI_API=opengl QSG_INFO=1 ./build-qml/bin/NovaTermQml --open-popup --capture-png build-qml/evidence/ntq004/opengl_light_popup.png --smoke-exit-ms 500
    exit_code: 0
    evidence: build-qml/evidence/ntq004/opengl_light.log
  - command: NOVATERM_RHI_API=vulkan QSG_INFO=1 ./build-qml/bin/NovaTermQml --dark --open-popup --capture-png build-qml/evidence/ntq004/vulkan_dark_popup.png --smoke-exit-ms 500
    exit_code: 0
    evidence: build-qml/evidence/ntq004/vulkan_dark.log
tests: OpenGL PASS, Vulkan PASS; Windows D3D11 NOT_RUN, macOS Metal NOT_RUN
visual_evidence:
  - build-qml/evidence/ntq004/opengl_light_popup.png (OpenGL, 1749x1094)
  - build-qml/evidence/ntq004/opengl_dark_popup.png (OpenGL, 1749x1094)
  - build-qml/evidence/ntq004/vulkan_light_popup.png (Vulkan, 1749x1094)
  - build-qml/evidence/ntq004/vulkan_dark_popup.png (Vulkan, 1749x1094)
performance: NOT_RUN (scheduled for NTQ-002)
risks_and_blockers:
  - Windows D3D11 and macOS Metal remain NOT_RUN on Linux host.
review: pending Codex review
next_task: NTQ-101 (TerminalItem + QSGRenderNode inline draw PoC)
```
