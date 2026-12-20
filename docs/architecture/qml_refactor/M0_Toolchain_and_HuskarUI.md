# NTQ-003 工具链与 HuskarUI 锁定记录（M0）

> 任务 ID：`NTQ-003` | 负责人：Antigravity | 审核：Codex（待审核） | 状态：`REVIEW`
> 依赖：`NTQ-001`（基线提交 `030122d36d8ea72de67e5cce4a5758409485be03`）

---

## 1. 锁定版本与许可证

| 组件 | 路径 / 位置 | 锁定版本 / Commit | 许可证 |
| --- | --- | --- | --- |
| Qt SDK | `/home/super/Qt/6.8.3/gcc_64` | `Qt 6.8.3`（`gcc_64`） | LGPLv3 / GPLv3（QtHttpServer 为 GPLv3） |
| HuskarUI | `third_party/HuskarUI` | `v0.7.0.2-beta` (`3de7402d6f86e9fed3ae497ef4307120713d23cb`) | MIT（`third_party/HuskarUI/LICENSE`） |
| QWindowKit（HuskarUI 子模块） | `third_party/HuskarUI/3rdparty/qwindowkit` | `4f683f2e0e4f3a7d6061d0224de9ed30e7c17e0f` | Apache-2.0 |
| qmsetup（QWindowKit 子模块） | `third_party/HuskarUI/3rdparty/qwindowkit/qmsetup` | `a63c44c9a452f016fe849470d66f825609354c92` | MIT |
| stdcorelib（qmsetup 子模块） | `third_party/HuskarUI/3rdparty/qwindowkit/qmsetup/src/stdcorelib` | `2d134f10852475e3c90d0c0495e5b3f8ab868079` | MIT |
| QR-Code-generator（HuskarUI 子模块） | `third_party/HuskarUI/3rdparty/QR-Code-generator` | `2c9044de6b049ca25cb3cd1649ed7e27aa055138` | MIT |

---

## 2. 实际 QML 模块、CMake 目标与初始化 API

- **实际 Import URI**：
  - `import HuskarUI.Basic`（模块版本 `1.0`，依赖 `HuskarUI.Impl` `1.0`）
  - `import NovaTerm.App`（模块版本 `1.0`，入口 `qrc:/NovaTerm/App/AppShell.qml`）
- **静态构建与部署策略（不污染开发机 Qt SDK）**：
  - 根 `CMakeLists.txt` 新增选项 `NOVATERM_BUILD_QML`（默认 `OFF`，保持既有 `build/Release` 零干扰）与 `NOVATERM_BUILD_HUSKARUI_GALLERY`（默认 `OFF`）。
  - 强制 `BUILD_HUSKARUI_STATIC_LIBRARY=ON`、`INSTALL_HUSKARUI_IN_DEFAULT_LOCATION=OFF`，并在 `add_subdirectory(third_party/HuskarUI EXCLUDE_FROM_ALL)` 前后保存/恢复 `CMAKE_INSTALL_PREFIX`，将 `HuskarUIBasic`/`HuskarUIImpl` 头目录标记为 `SYSTEM`。
  - 消费目标链接 `HuskarUIBasic`、`HuskarUIImplPlugin`、`HuskarUIBasicPlugin`，并在 C++ 入口声明：
    ```cpp
    Q_IMPORT_QML_PLUGIN(HuskarUI_ImplPlugin)
    Q_IMPORT_QML_PLUGIN(HuskarUI_BasicPlugin)
    ```
  - 根 `CMakeLists.txt` 对 `file(GLOB_RECURSE SOURCES ...)` 显式排除了 `src/main_qml.cpp`、`src/ui/qml/`、`src/ui/controllers/`、`src/ui/terminal/TerminalItem.{cpp,h}`、`src/renderer/scenegraph/`、`src/renderer/engine/`，避免旧 `NovaTerm` 与新 `NovaTermQml` 产生双 `main()` 或符号污染。
- **后端配置接口**：
  - `src/renderer/RhiBackend.h` 新增 `#ifdef QT_QUICK_LIB` 下的 `NovaTerm::preferredQuickGraphicsApi()` 与 `quickGraphicsApiName()`，沿用 `NOVATERM_RHI_API` 环境变量，在创建首个 `QQuickWindow` 前调用 `QQuickWindow::setGraphicsApi()`，不照抄 HuskarUI Gallery 的全局强制 OpenGL。

---

## 3. 实测构建、Lint 与启动验证

### 3.1 干净配置与编译命令

```bash
cmake -S . -B build-qml -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH=/home/super/Qt/6.8.3/gcc_64 \
  -DNOVATERM_BUILD_QML=ON \
  -DNOVATERM_BUILD_HUSKARUI_GALLERY=ON

cmake --build build-qml --target NovaTermQml Gallery -j 16
```

结果：配置耗时 7.5s（exit 0），全量编译 538 步耗时 26s（exit 0），生成：
- `build-qml/bin/NovaTermQml`
- `third_party/HuskarUI/bin/Release/Gallery`

### 3.2 `qmllint` 命令与结果

```bash
/home/super/Qt/6.8.3/gcc_64/bin/qmllint -I build-qml/HuskarUI/qml src/ui/qml/AppShell.qml
```

结果：exit 0，无警告。

### 3.3 启动日志实测（Linux x64 / NVIDIA RTX 4070 Ti / X11 `DISPLAY=:0`）

1. **`NovaTermQml`（默认 OpenGL）**：
   ```text
   [NovaTermQml] Qt=6.8.3 HuskarUI=0.7.0.2 RequestedAPI=OpenGL
   [NovaTermQml] SceneGraphInitialized ActiveAPI=OpenGL
   [NovaTermQml] FirstFrameSwapped
   ```
   exit 0（`NVIDIA GeForce RTX 4070 Ti/PCIe/SSE2`，OpenGL 4.6.0，threaded render loop）。
2. **`NovaTermQml`（`NOVATERM_RHI_API=vulkan`）**：
   ```text
   [NovaTermQml] Qt=6.8.3 HuskarUI=0.7.0.2 RequestedAPI=Vulkan
   [NovaTermQml] SceneGraphInitialized ActiveAPI=Vulkan
   [NovaTermQml] FirstFrameSwapped
   ```
   exit 0（`Physical device 0: 'NVIDIA GeForce RTX 4070 Ti'`，Vulkan 1.4.329，swapchain 3 buffers）。
3. **HuskarUI `Gallery`**：
   运行 `timeout --signal=TERM 3s ./third_party/HuskarUI/bin/Release/Gallery`，正常加载首页（日志输出 `onClickMenu 0 HomePage`），无 QML 报错，3s 后由 `timeout` 正常终止（exit 124）。
4. **旧版 `build/Release` 回归构建**：
   `cmake --build build/Release --target NovaTerm -j 16` exit 0，确认未影响旧 Widgets 主程序。

---

## 4. NTQ-003 统一交付卡

```yaml
task_id: NTQ-003
status: REVIEW
owner: Antigravity
base_head: 030122d36d8ea72de67e5cce4a5758409485be03
worktree: /home/super/Documents/qt_app/NovaTerm
dependencies: [NTQ-001]
allowed_files:
  - CMakeLists.txt
  - third_party/HuskarUI/
  - src/renderer/RhiBackend.h
  - src/main_qml.cpp
  - src/ui/qml/CMakeLists.txt
  - src/ui/qml/AppShell.qml
  - docs/architecture/qml_refactor/M0_Toolchain_and_HuskarUI.md
changed_files:
  - CMakeLists.txt
  - third_party/HuskarUI/ (cloned v0.7.0.2-beta + submodules)
  - src/renderer/RhiBackend.h
  - src/main_qml.cpp
  - src/ui/qml/CMakeLists.txt
  - src/ui/qml/AppShell.qml
  - docs/architecture/qml_refactor/M0_Toolchain_and_HuskarUI.md
commands:
  - command: cmake -S . -B build-qml -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=/home/super/Qt/6.8.3/gcc_64 -DNOVATERM_BUILD_QML=ON -DNOVATERM_BUILD_HUSKARUI_GALLERY=ON
    exit_code: 0
    evidence: build-qml configured in 7.5s
  - command: cmake --build build-qml --target NovaTermQml Gallery -j 16
    exit_code: 0
    evidence: 538/538 built cleanly
  - command: /home/super/Qt/6.8.3/gcc_64/bin/qmllint -I build-qml/HuskarUI/qml src/ui/qml/AppShell.qml
    exit_code: 0
    evidence: 0 warnings
  - command: ./build-qml/bin/NovaTermQml --smoke-exit-ms 300 && NOVATERM_RHI_API=vulkan ./build-qml/bin/NovaTermQml --smoke-exit-ms 300
    exit_code: 0
    evidence: OpenGL and Vulkan SceneGraphInitialized + FirstFrameSwapped
  - command: cmake --build build/Release --target NovaTerm -j 16
    exit_code: 0
    evidence: legacy Widgets NovaTerm build unaffected
tests: B verified (NovaTermQml OpenGL/Vulkan + Gallery + qmllint + legacy NovaTerm build); Windows D3D11 and macOS Metal NOT_RUN (Linux host only)
visual_evidence: NOT_RUN (scheduled for NTQ-004)
performance: NOT_RUN (scheduled for NTQ-002)
risks_and_blockers:
  - HuskarUI Gallery CMakeLists writes its binary under third_party/HuskarUI/bin/Release (default NOVATERM_BUILD_HUSKARUI_GALLERY=OFF avoids touching source tree during normal builds).
  - third_party/HuskarUI currently retains .git metadata from clone; before committing to master/refactor branch, decide whether to vendor without .git (matching ElaWidgetTools/libvterm) or keep as submodule.
review: pending Codex review
next_task: NTQ-004 (HuskarUI cross-backend & effects audit on OpenGL/Vulkan, plus visual capture)
```
