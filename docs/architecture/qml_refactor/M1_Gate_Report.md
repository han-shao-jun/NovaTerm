# M1 Gate 验收报告（NTQ-103 + NTQ-104）

> 任务 ID：`NTQ-103`、`NTQ-104` | 负责人：Antigravity | 审核：Codex（待审核） | 状态：`REVIEW`
> 依赖：`NTQ-101`、`NTQ-102`

---

## 1. NTQ-103 关键缺陷发现与修复

- **实测发现**：Qt 6.8.3 RHI 下，`QSGRenderNode::RenderState::scissorRect()` 在嵌套 `clip: true` 场景下可能返回空矩形（OpenGL `(0,0,0,0)`）或未初始化坐标（Vulkan `(913,516,2456,703)`），导致裁剪区内的 `TerminalItem` 整块消失。
- **根因修复**（`src/renderer/scenegraph/TerminalRenderNode.cpp`）：在 `render()` 中直接遍历 `clipList()` 的全部矩形 `QSGClipNode`，经 `(*projectionMatrix()) * (*clip->matrix())` 投影到 NDC，再按 `_rhi->isYUpInFramebuffer()` 统一转换到 `QRhiScissor` 的左下角像素坐标系求交集；交集为空时直接跳过 `draw`。
- **无锁状态计数**：新增 `TerminalSgSharedCounters`（`std::atomic<quint64>`），在 SG 线程记录 `framesRendered`、`resourceGeneration`、`releaseCount`、`lastInstanceCount`、`lastAtlasUploadBytes`，不阻塞 GUI 线程。

---

## 2. NTQ-104 自动化测试注册与全矩阵实测结果

新增测试目标 `novaterm_sg_tests`（`tests/scenegraph/SceneGraphRenderNodeTests.cpp`，标签 `scenegraph;qml;m1`），`ctest --test-dir build-qml -N` 已发现（Test #37）。覆盖 4 项确定性用例：
1. `rendersWithinBoundsWithoutClearingTarget`：验证 `TerminalItem` 仅绘制自身边界与真实字形，不清除窗口其余区域。
2. `nestedClipAndOpacity`：验证双层嵌套 `clip: true` 严格裁切无溢出，且 `opacity: 0.5` premultiplied alpha 混合正确。
3. `popupOcclusionOnTopOfTerminal`：验证上层 QML 覆盖层正确遮挡 `TerminalItem`。
4. `rapidResize50TimesAndResourceRebuild`：验证 50 次连续窗口缩放 + `hide()` / `releaseResources()` 销毁节点 + `show()` 重建 GPU 资源后无崩溃、无悬挂且画面恢复正常。

| 后端 | DPR | `novaterm_sg_tests` 结果 |
| --- | --- | --- |
| Linux OpenGL | 默认 / 100% / 125% / 150% / 200% | **PASS**（6/6 × 5 轮，0 失败） |
| Linux Vulkan | 默认 / 150% | **PASS**（6/6 × 2 轮，0 失败） |
| Windows D3D11 | — | **NOT_RUN**（无本地 Windows 主机） |
| macOS Metal | — | **NOT_RUN**（无本地 macOS 主机） |

---

## 3. M1 Gate 统一交付卡

```yaml
task_id: NTQ-103/NTQ-104
status: REVIEW
owner: Antigravity
base_head: 030122d36d8ea72de67e5cce4a5758409485be03
worktree: /home/super/Documents/qt_app/NovaTerm
dependencies: [NTQ-101, NTQ-102]
allowed_files:
  - src/renderer/scenegraph/TerminalRenderNode.h
  - src/renderer/scenegraph/TerminalRenderNode.cpp
  - src/ui/terminal/TerminalItem.h
  - src/ui/terminal/TerminalItem.cpp
  - tests/scenegraph/SceneGraphRenderNodeTests.cpp
  - tests/CMakeLists.txt
  - docs/architecture/qml_refactor/M1_Gate_Report.md
changed_files:
  - src/renderer/scenegraph/TerminalRenderNode.h
  - src/renderer/scenegraph/TerminalRenderNode.cpp
  - src/ui/terminal/TerminalItem.h
  - src/ui/terminal/TerminalItem.cpp
  - tests/scenegraph/SceneGraphRenderNodeTests.cpp
  - tests/CMakeLists.txt
  - docs/architecture/qml_refactor/M1_Gate_Report.md
commands:
  - command: cmake --build build-qml --target novaterm_sg_tests NovaTermQml -j 16
    exit_code: 0
    evidence: clean build
  - command: NOVATERM_RHI_API=opengl ctest --test-dir build-qml -R '^novaterm_sg_tests$' --output-on-failure
    exit_code: 0
    evidence: 6 passed, 0 failed
  - command: NOVATERM_RHI_API=vulkan ctest --test-dir build-qml -R '^novaterm_sg_tests$' --output-on-failure
    exit_code: 0
    evidence: 6 passed, 0 failed
  - command: QT_SCALE_FACTOR={1.00,1.25,1.50,2.00} ./build-qml/bin/novaterm_sg_tests
    exit_code: 0
    evidence: all 4 DPR levels 6 passed, 0 failed
tests: 6/6 PASS on OpenGL (100/125/150/200% DPR) and Vulkan (default/150% DPR); D3D11/Metal NOT_RUN
visual_evidence: M1 NTQ-101/102 PNGs + pixel assertions inside novaterm_sg_tests
performance: drawCalls=1 per frame
risks_and_blockers:
  - Windows D3D11 and macOS Metal remain NOT_RUN on Linux host.
review: pending Codex M1 gate review
next_task: NTQ-201 / NTQ-202 (M2: TerminalCore snapshot, §4.2.1 frame handoff & incremental sync)
```
