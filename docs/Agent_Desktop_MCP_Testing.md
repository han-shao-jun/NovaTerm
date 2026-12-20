# agent-desktop MCP 桌面 UI 测试经验与复用手册

本文沉淀在 NovaTerm（Linux X11 + Qt 6 / QML）重构过程中使用 `agent-desktop` MCP（实测版本 `1.4.1`）进行桌面 UI 检查与交互测试的实操经验，供后续回归测试复用。

> [!NOTE]
> 本文仅记录 `agent-desktop` MCP 的测试用法与踩坑总结；NovaTerm 自身暴露给外部 Agent 的终端 MCP 契约见 [MCP 现行契约](architecture/stages/P8_AI_MCP_Interface/02_Current_MCP_Contract.md) 与 [MCP_Usage.md](MCP_Usage.md)。

---

## 1. 启动前检查与策略配置（`--headed` vs 无头语义模式）

### 1.1 健康检查

每次测试开始前先调用：

- `desktop_status`：确认 `platform`、`session.display`（本机为 `x11`）、`permissions.accessibility.state`（须为 `granted`）及 `routes` 能力。
- `desktop_list_displays`：涉及物理坐标拖拽前确认屏幕分辨率与多屏偏移。

### 1.2 交互策略限制（`POLICY_DENIED`）

`~/.gemini/config/mcp_config.json` 中默认配置：

```json
{
  "mcpServers": {
    "agent-desktop": {
      "command": "/home/super/.nvm/versions/node/v24.17.0/bin/agent-desktop",
      "args": ["mcp"],
      "env": {
        "DO_NOT_TRACK": "1"
      }
    }
  }
}
```

- **默认模式（无 `--headed`）**：严格无头语义投递（strict headless semantic delivery）。
  - 可用：`desktop_launch`、`desktop_snapshot`、`desktop_click`（基于 `@ref`）、`desktop_mouse_click`（`window_id` + `window_xy` 窗口相对语义点击）、`desktop_screenshot`、`desktop_close_app` 等。
  - 会被拒绝：`desktop_drag` 与绝对屏幕坐标 `desktop_mouse_click(xy=...)`，返回：
    `POLICY_DENIED: drag moves the pointer, which the interaction policy does not allow`（`effect: cursor_move`，`delivery: not_delivered`，`retry: safe`）。
- **有头模式（物理指针投递）**：将配置中的 `"args"` 改为 `["mcp", "--headed"]`，**修改后必须重载 MCP 服务**才会生效。
  - 生效后 `desktop_drag` / `desktop_mouse_click(xy=...)` 走 `physical_synthetic`，可真实测试 SplitView 分隔条拖拽与 Dock 面板停靠。
  - 用完如需恢复无干扰模式，去掉 `"--headed"` 并再次重载 MCP 服务即可。
  - 常用可选参数：`--trace <PATH>`（输出 JSONL 轨迹）、`--session <NAME>`（隔离快照命名空间）、`--wait-for <role:text>`（自动轮询等待元素出现）。

---

## 2. 坐标体系与高 DPI 缩放坑点（重点）

在 Linux X11 + Qt Quick 缩放环境下，实测存在 **逻辑坐标 ≠ 物理像素坐标**：

| 来源 | 示例实测值 | 坐标类型 |
| --- | --- | --- |
| `desktop_snapshot(include_bounds=true)` | `window: 1279×800 @ (414, 171)` | AT-SPI2 **逻辑坐标** |
| `desktop_screenshot` 输出 PNG | `2332×1458`（JSON 中 `scale_factor` 仍可能报 `1.0`） | **物理像素**（实际约 `1.82×`） |
| `desktop_drag(from_xy, to_xy)` / `desktop_mouse_click(xy=...)` | `physical_synthetic` | **物理屏幕坐标** |

### 推荐操作优先级

1. **首选语义 `@ref` 操作**：`desktop_click(ref_id="@<snapshot>:e17")` 等，完全不受 DPI 缩放和窗口位置变化影响。
2. **次选窗口相对点击（无头）**：`desktop_mouse_click(window_id="...", window_xy="162,16", button="left")`，走 `Action.DoAction` / `semantic_api`，不抢占物理鼠标、不受缩放干扰。
3. **最后才用绝对物理坐标**：仅在测试真实指针拖拽（SplitView 调整、Dock 面板拖放）时使用 `--headed` + `desktop_drag`。
   - 不要把 `desktop_snapshot` 的逻辑 `bounds` 直接当成 `from_xy/to_xy`，先用 `desktop_list_displays` 和实际截图尺寸核算比例与窗口偏移。
   - **Qt 拖拽建议参数**：`duration: 350~450`、`drop_delay: 150~200`（留足拖动阈值触发与落点悬停识别时间）。

---

## 3. 标准测试流程（以 NovaTermQml 为例）

### 3.1 隔离启动，避免污染用户环境

使用 `--no-mcp` 禁用测试实例的 MCP 接入。预览实例在独立临时目录中保存 MCP 状态、运行文件和录制，退出时清理。需要跨次测试保留配置或会话时，显式传入测试专用的 `--config` 和 `--sessions-file`。

```text
desktop_launch:
  app: "/home/super/Documents/qt_app/NovaTerm/build-qml/bin/NovaTermQml"
  args: [
    "--config=<隔离目录>/test_config.json",
    "--sessions-file=<隔离目录>/test_sessions.json",
    "--no-mcp"
  ]
  activate: false   // 仅无头检查时用 false；需快捷键或拖拽时用 true
```

### 3.2 快照与 `@ref` 纪律

- 常用参数：`desktop_snapshot(app="NovaTermQml", compact=true, include_bounds=true, interactive_only=true, max_depth=15)`。
- **每次状态变化后必须重新 snapshot**：弹窗开闭、面板折叠/展开、切换页签或语言后，旧的 `@s...:eNN` 引用会失效，不可复用。
- **检查返回信封**：
  - `disposition.delivery`: `delivered_verified` 表示已验证生效；`delivered_unverified`（常见于 `physical_synthetic` 拖拽/点击）必须紧跟 `desktop_screenshot` 或 `desktop_snapshot` 验证结果。
  - `disposition.retry`: 标记为 `unsafe` 时禁止盲目重试，先拍快照确认当前状态。
- **焦点提示**：`desktop_launch` 有时返回 `"The window could not be brought forward"`；发送 `desktop_press`（如 `escape`）前先确认窗口焦点，否则按键可能发到其他窗口。

### 3.3 收尾清理

- 用 `desktop_close_app(app="NovaTermQml", force=true)` 关闭测试进程（避免被退出确认框 `ExitConfirmDialog` 阻塞）。
- 若会话中断或重启，收尾前检查 `pgrep -af NovaTermQml` 确认无孤儿窗口进程。

---

## 4. 混合验证策略（更快更稳）

不要只靠 `agent-desktop` 承担所有视觉回归，按场景分工效率最高：

| 验证目标 | 推荐工具 | 原因 |
| --- | --- | --- |
| 布局/越界/无障碍树/按钮文案与语义点击 | `agent-desktop` `desktop_snapshot` + `desktop_click` | 真实暴露 AT-SPI2 层级、边界与可访问性名称 |
| 面板拖拽停靠、SplitView 分隔条缩放 | `agent-desktop`（`--headed`）+ `desktop_drag` + `desktop_screenshot` | 验证真实合成指针事件与视觉落点 |
| 多主题 / 多尺寸（如 `1280×800`、`800×520`）/ 多弹窗批量截图 | `NovaTermQml --capture-png=... --open-dialog=... --smoke-exit-ms=650` | 无窗口管理器焦点干扰、帧缓冲像素级清晰、可脚本批量跑 |
| 交互状态机与回归断言（防退化） | Qt Test（如 `novaterm_qml_dock_drag_tests`） | 毫秒/秒级可重复执行，可进 CI |

> [!TIP]
> 在 QML 中为需要测试的关键控件保持稳定的 `objectName` 和 `Accessible.name`，能显著提升 `desktop_snapshot` 可读性与 `@ref` 定位效率（例如图标按钮、折叠/关闭按钮、标题栏快捷按钮）。

---

## 5. 常见问题速查

| 现象 | 原因 | 处理方式 |
| --- | --- | --- |
| `POLICY_DENIED`（`cursor_move`） | 未启用 `--headed` | 在 `mcp_config.json` 为 `agent-desktop` 添加 `"--headed"` 并重载 MCP 服务；或改用 `@ref` / `window_xy` |
| `desktop_mouse_click(xy=...)` 点偏 | 混淆了 AT-SPI2 逻辑坐标与 X11 物理像素坐标 | 改用 `desktop_click(ref_id=...)` 或 `desktop_mouse_click(window_id=..., window_xy=...)`；必须用 `xy` 时先按 `screenshot` 与 `snapshot` 窗口尺寸计算实际缩放比 |
| `desktop_screenshot` JSON 里 `scale_factor: 1.0` 但图片尺寸翻倍 | 平台返回的 `scale_factor` 与 Qt/X11 实际缩放不一致 | 以 PNG 实际 `width/height` 与 `snapshot` 窗口宽高之比为准 |
| `desktop_close_app` 卡在退出确认框 | NovaTerm 默认开启退出确认 | 测试实例传 `force: true` 终止 |
| `desktop_press("escape")` 没关弹窗 | 测试窗口未获得键盘焦点 | `desktop_launch` 传 `activate: true`，或先点击窗口内目标再按键 |
| `desktop_click` 后状态没变/不确定 | 返回 `delivered_unverified` 或异步动画未完成 | 等待后重新 `desktop_snapshot` 或 `desktop_screenshot` 核对，勿盲目连点 |
| `--headed` 下 `desktop_click`、`desktop_press(app=...)` 返回 `ACTION_FAILED`（`manager_evidence_missing`） | NovaTermQml 是 QWindowKit 无边框窗口（`_KDE_NET_WM_WINDOW_TYPE_OVERRIDE`），KWin 不为其设置 `_NET_FRAME_EXTENTS`，agent-desktop 无法确认窗口位置；`mouse-click(window_xy=...)` 在 1.82× 缩放下同样定位不到元素 | 按键：先用 `xprop -root _NET_ACTIVE_WINDOW` 确认测试窗口在前台，再用不带 `app` 的 `desktop_press`（或 `xdotool key`）；拖拽：`desktop_drag(from_xy, to_xy)` 按物理屏幕坐标可用（窗口 `bounds` 已是物理坐标，截图像素加窗口原点即得屏幕坐标；实测 `duration: 400`、`drop_delay: 180` 可完成 Dock 停靠），返回 `delivered_unverified` 后须截图确认；打开对话框用 `--open-dialog=...` 启动参数代替点击；焦点用 `desktop_find(states=["focused"])` 核对 |
| 语义点击标题栏“历史会话”后，后续所有调用都返回 `TIMEOUT`（`frames_unanswered`） | 已知问题（改动前的基线同样复现）：经 AT-SPI `DoAction` 打开历史会话面板后，主线程停在 `futex_wait_queue`，不再处理事件；点击 SFTP 开关、设置等按钮不会触发 | 用 `/proc/<pid>/task/<pid>/wchan` 区分：`do_poll` 为正常，持续 `futex_wait_queue` 且 utime 不变即已卡死。卡死后只能 `force` 关闭；该面板改用 `--capture-png` 截图或 `novaterm_qml_dock_drag_tests` 验证 |
