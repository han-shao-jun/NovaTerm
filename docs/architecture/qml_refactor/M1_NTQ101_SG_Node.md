# NTQ-101 `TerminalItem` + `QSGRenderNode` 直接参与 Scene Graph 验证（M1）

> 任务 ID：`NTQ-101` | 负责人：Antigravity | 审核：Codex（待审核） | 状态：`REVIEW`
> 依赖：`NTQ-003`、`NTQ-004`

---

## 1. 实现摘要

- **`TerminalRenderNode`**（`src/renderer/scenegraph/TerminalRenderNode.{h,cpp}`）：
  - 直接继承 `QSGRenderNode`，声明 `flags() = BoundedRectRendering | NoExternalRendering`、`changedStates() = BlendState | ScissorState | ViewportState`。
  - `sync(const TerminalSgSyncState&)` 在 SG sync 阶段接收不可变视口参数，不触碰 GPU 对象。
  - `prepare()` 按当前 `renderTarget()->rhi()`、`renderPassDescriptor()->isCompatible(...)` 与 `sampleCount()` 按需创建或重建 `QRhiGraphicsPipeline`、`QRhiShaderResourceBindings` 与动态 `QRhiBuffer`；通过 `commandBuffer()->resourceUpdate()` 提交 uniform（`mvp = (*projectionMatrix()) * (*matrix())` + `inheritedOpacity()`）与实例缓冲。
  - `render(const RenderState*)` 在 Qt Quick 当前 render pass 内执行 **inline draw**，**无 `beginPass()` / `endPass()`、无整目标清屏**；背景绘制为 pane 局部 quad，严格遵守 `state->scissorEnabled()` / `state->scissorRect()` 与 premultiplied alpha 混合。
  - `releaseResources()` 在 SG 线程释放全部 `QRhi` 资源并递增 `_resourceGeneration`，支持 SG 失效后重建。
- **`TerminalItem`**（`src/ui/terminal/TerminalItem.{h,cpp}`）：
  - 继承 `QQuickItem`，通过 `QML_ELEMENT` 注册至 `NovaTerm.App` 模块，在 `updatePaintNode()` 中创建/同步 `TerminalRenderNode`；在 `geometryChange()` 中触发更新。
- **跨后端着色器**（`src/renderer/shaders/terminal_sg.{vert,frag}`）：
  - `#version 440`，通过 `qt_add_shaders` 编译为 `.qsb`，4-corner instanced quad + premultiplied alpha 输出。
- **未修改任何业务核心**：`src/core/`、`src/session/`、`src/transport/`、`src/mcp/` 零改动。

---

## 2. 实测验证结果（OpenGL + Vulkan）

| 检查项 | 结果 | 证据 |
| --- | --- | --- |
| `cmake --build build-qml --target NovaTermQml -j 16` | **PASS**（exit 0，`-Wall -Wextra -Wpedantic -Werror` 零警告） | 构建输出 |
| `qmllint -I build-qml/HuskarUI/qml -I build-qml/src/ui/qml src/ui/qml/AppShell.qml` | **PASS**（exit 0，0 警告） | lint 输出 |
| Linux OpenGL（Light 主题 + `HusContextMenu` 遮挡 `TerminalItem`） | **PASS** | `build-qml/evidence/ntq101/opengl_light_terminal_popup.png` + `opengl_light.log` |
| Linux Vulkan（Dark 主题 + `HusContextMenu` 遮挡 `TerminalItem`） | **PASS** | `build-qml/evidence/ntq101/vulkan_dark_terminal_popup.png` + `vulkan_dark.log` |
| Windows D3D11 / macOS Metal | **NOT_RUN** | 仅 Linux x64 实机 |

视觉自检确认：
- 终端背景 `#161920` 严格限制在 `TerminalItem` 边界内，与应用程序浅/深主题独立，未破坏外部 HuskarUI 标题栏与控件。
- 四角定向块（左上红、右上绿、左下蓝、右下琥珀）及半透明青色横条在 OpenGL 与 Vulkan 下位置和朝向完全一致，无 Y 轴翻转。
- `HusContextMenu` 弹窗及其阴影正确遮挡在 `TerminalItem` 之上。

---

## 3. NTQ-101 统一交付卡

```yaml
task_id: NTQ-101
status: REVIEW
owner: Antigravity
base_head: 030122d36d8ea72de67e5cce4a5758409485be03
worktree: /home/super/Documents/qt_app/NovaTerm
dependencies: [NTQ-003, NTQ-004]
allowed_files:
  - src/ui/terminal/TerminalItem.h
  - src/ui/terminal/TerminalItem.cpp
  - src/renderer/scenegraph/TerminalRenderNode.h
  - src/renderer/scenegraph/TerminalRenderNode.cpp
  - src/renderer/shaders/terminal_sg.vert
  - src/renderer/shaders/terminal_sg.frag
  - src/ui/qml/CMakeLists.txt
  - src/ui/qml/AppShell.qml
  - docs/architecture/qml_refactor/M1_NTQ101_SG_Node.md
changed_files:
  - src/ui/terminal/TerminalItem.h
  - src/ui/terminal/TerminalItem.cpp
  - src/renderer/scenegraph/TerminalRenderNode.h
  - src/renderer/scenegraph/TerminalRenderNode.cpp
  - src/renderer/shaders/terminal_sg.vert
  - src/renderer/shaders/terminal_sg.frag
  - src/ui/qml/CMakeLists.txt
  - src/ui/qml/AppShell.qml
  - docs/architecture/qml_refactor/M1_NTQ101_SG_Node.md
commands:
  - command: cmake --build build-qml --target NovaTermQml -j 16
    exit_code: 0
    evidence: clean build with -Werror
  - command: /home/super/Qt/6.8.3/gcc_64/bin/qmllint -I build-qml/HuskarUI/qml -I build-qml/src/ui/qml src/ui/qml/AppShell.qml
    exit_code: 0
    evidence: 0 warnings
  - command: NOVATERM_RHI_API=opengl QSG_INFO=1 ./build-qml/bin/NovaTermQml --open-popup --capture-png build-qml/evidence/ntq101/opengl_light_terminal_popup.png --smoke-exit-ms 500
    exit_code: 0
    evidence: build-qml/evidence/ntq101/opengl_light.log
  - command: NOVATERM_RHI_API=vulkan QSG_INFO=1 ./build-qml/bin/NovaTermQml --dark --open-popup --capture-png build-qml/evidence/ntq101/vulkan_dark_terminal_popup.png --smoke-exit-ms 500
    exit_code: 0
    evidence: build-qml/evidence/ntq101/vulkan_dark.log
tests: OpenGL PASS, Vulkan PASS; Windows D3D11 and macOS Metal NOT_RUN
visual_evidence:
  - build-qml/evidence/ntq101/opengl_light_terminal_popup.png (OpenGL, 1749x1094)
  - build-qml/evidence/ntq101/vulkan_dark_terminal_popup.png (Vulkan, 1749x1094)
performance: NOT_RUN (scheduled for NTQ-002/M2)
risks_and_blockers:
  - Automated SG unit/lifecycle tests (resize/clip/opacity/window rebuild) scheduled for NTQ-103 and NTQ-104.
  - Real glyph atlas & terminal text rendering scheduled for NTQ-102.
review: pending Codex review
next_task: NTQ-102 (wire existing FontManager/GlyphAtlas/GlyphCache + instanced terminal text into TerminalRenderNode)
```
