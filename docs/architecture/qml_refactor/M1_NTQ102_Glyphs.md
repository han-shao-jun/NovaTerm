# NTQ-102 既有 GlyphAtlas / FontManager / Shader 接入 `TerminalRenderNode`（M1）

> 任务 ID：`NTQ-102` | 负责人：Antigravity | 审核：Codex（待审核） | 状态：`REVIEW`
> 依赖：`NTQ-101`

---

## 1. 实现摘要

- **复用既有字形与配色管线（零重写）**：
  - 直接链接并复用 `src/renderer/font/FontManager.*`、`src/renderer/glyph/{GlyphAtlas,GlyphCache,GlyphRasterizer}.*` 与 `src/renderer/TerminalColorScheme.*`。
  - `TerminalRenderNode` 维护 64 字节 `GpuInstance`（与既有 `TerminalRenderer::GpuInstance` 字段布局对齐），支持单次 instanced draw 同时合批绘制 pane 局部背景、单元格背景、灰度/彩色 `Texture2DArray` 字形、选区高亮及高对比反色文字、块光标。
  - 跨后端着色器 `src/renderer/shaders/terminal_sg.{vert,frag}` 绑定 `sampler2DArray glyphAtlas`（`QRhiSampler::Nearest`、`ClampToEdge`）与 `FrameBlock { mat4 mvp; float opacity; }`，输出 Qt Quick Scene Graph 所需的 premultiplied alpha。
  - `prepare()` 中通过 `GlyphAtlas::takeUploads()` 执行局部脏矩形纹理上传，不上传未变更区域。

---

## 2. 实测统计与视觉验收（Linux x64 / RTX 4070 Ti）

| 指标 / 场景 | OpenGL（Light + Popup / Dark 全景） | Vulkan（Dark + Popup） |
| --- | --- | --- |
| `drawCalls`（首帧全量） | **1** | **1** |
| `instances` | **350** | **350** |
| `instanceUploadBytes` | **22,400 B**（350 × 64 B） | **22,400 B** |
| `atlasUploadBytes` | **525,228 B**（局部脏矩形） | **525,228 B** |
| `glyphHits` / `glyphMisses` / `glyphRasters` | **177 / 131 / 131** | **177 / 131 / 131** |
| 截图证据 | `build-qml/evidence/ntq102/opengl_glyphs_popup.png`、`opengl_glyphs_full.png` | `build-qml/evidence/ntq102/vulkan_glyphs_popup.png` |

视觉自检确认：
- ASCII 标尺与中文宽字符（`中文宽字符对齐测试...`）严格 2 格对齐，无漂移。
- 组合字符（`café` = `e` + `U+0301`）、日文（`日本語`）、韩文（`한국어`）、制表符与符号回退（`┌────┬────┐ ⌘ ★ ✓ →`）均清晰正确渲染。
- 选区覆盖层与 `TerminalColorScheme::selectionInkFor()` 反色文字对比度清晰；16 色 ANSI 色块与终端配色独立于应用深浅主题；`HusContextMenu` 弹窗正确遮挡终端文字。
- Windows D3D11 / macOS Metal：`NOT_RUN`。

---

## 3. NTQ-102 统一交付卡

```yaml
task_id: NTQ-102
status: REVIEW
owner: Antigravity
base_head: 030122d36d8ea72de67e5cce4a5758409485be03
worktree: /home/super/Documents/qt_app/NovaTerm
dependencies: [NTQ-101]
allowed_files:
  - src/renderer/shaders/terminal_sg.vert
  - src/renderer/shaders/terminal_sg.frag
  - src/renderer/scenegraph/TerminalRenderNode.h
  - src/renderer/scenegraph/TerminalRenderNode.cpp
  - src/ui/terminal/TerminalItem.cpp
  - src/ui/qml/CMakeLists.txt
  - docs/architecture/qml_refactor/M1_NTQ102_Glyphs.md
changed_files:
  - src/renderer/shaders/terminal_sg.vert
  - src/renderer/shaders/terminal_sg.frag
  - src/renderer/scenegraph/TerminalRenderNode.h
  - src/renderer/scenegraph/TerminalRenderNode.cpp
  - src/ui/terminal/TerminalItem.cpp
  - src/ui/qml/CMakeLists.txt
  - docs/architecture/qml_refactor/M1_NTQ102_Glyphs.md
commands:
  - command: cmake --build build-qml --target NovaTermQml -j 16
    exit_code: 0
    evidence: clean build with -Werror
  - command: NOVATERM_RHI_API=opengl ./build-qml/bin/NovaTermQml --open-popup --capture-png build-qml/evidence/ntq102/opengl_glyphs_popup.png --smoke-exit-ms 500
    exit_code: 0
    evidence: build-qml/evidence/ntq102/opengl.log
  - command: NOVATERM_RHI_API=vulkan ./build-qml/bin/NovaTermQml --dark --open-popup --capture-png build-qml/evidence/ntq102/vulkan_glyphs_popup.png --smoke-exit-ms 500
    exit_code: 0
    evidence: build-qml/evidence/ntq102/vulkan.log
  - command: NOVATERM_RHI_API=opengl ./build-qml/bin/NovaTermQml --dark --capture-png build-qml/evidence/ntq102/opengl_glyphs_full.png --smoke-exit-ms 400
    exit_code: 0
    evidence: build-qml/evidence/ntq102/opengl_full.log
tests: OpenGL PASS, Vulkan PASS; Windows D3D11 and macOS Metal NOT_RUN
visual_evidence:
  - build-qml/evidence/ntq102/opengl_glyphs_popup.png
  - build-qml/evidence/ntq102/opengl_glyphs_full.png
  - build-qml/evidence/ntq102/vulkan_glyphs_popup.png
performance: drawCalls=1, instances=350, instanceUploadBytes=22400, atlasUploadBytes=525228, glyphHits=177, glyphMisses=131, glyphRasters=131
risks_and_blockers:
  - Automated transform/clip/opacity/resize/SG-rebuild stress tests scheduled for NTQ-103 and NTQ-104.
review: pending Codex review
next_task: NTQ-103 (transform, clip, opacity, DPR, 50x resize and SG resource rebuild verification)
```
