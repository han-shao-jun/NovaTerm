# agent-desktop MCP 桌面 UI 测试经验与复用手册

本文沉淀在 NovaTerm（Linux X11 + Qt 6 / QML）重构过程中使用 `agent-desktop` MCP（实测版本 `1.4.1`）进行桌面 UI 检查与交互测试的实操经验，供后续回归测试复用。

> [!NOTE]
> 本文仅记录 `agent-desktop` MCP 的测试用法与踩坑总结；NovaTerm 自身暴露给外部 Agent 的终端 MCP 契约见 [MCP 现行契约](architecture/stages/P8_AI_MCP_Interface/02_Current_MCP_Contract.md) 与 [MCP_Usage.md](MCP_Usage.md)。

---

## 1. 启动前检查与策略配置（`--headed` vs 无头语义模式）

### 1.1 健康检查

先核对注册，再检查**当前 MCP 连接**。在启动 Codex 的同一桌面会话中运行以下命令。

```bash
codex mcp get agent-desktop
printf 'DISPLAY=%s  XDG_SESSION_TYPE=%s\n' "$DISPLAY" "$XDG_SESSION_TYPE"
agent-desktop status
```

随后在客户端调用 `desktop_status()` 和 `desktop_list_displays()`。检查返回的 `data.session.display`、`data.session.routes`、`data.permissions.accessibility.state` 和目标显示器边界。

| 观察结果 | 下一步 |
| --- | --- |
| `accessibility=granted`，但 `display=none`，显示器列表报 `PLATFORM_NOT_SUPPORTED` | 无障碍总线可达，但 MCP 进程没有可用显示器。对比宿主机与 MCP 的状态，检查服务进程继承的 `DISPLAY`、桌面用户和会话总线。 |
| 宿主机为 `x11`，内置 MCP 仍为 `none` | 在已登录的图形会话中重载服务。必要时让独立的 stdio 客户端按同一注册配置启动新服务，再做健康检查。分别记录两条连接的结果。 |
| `display=x11`，部分路由标为 `headed_only` | 核对当前服务的启动参数，再用测试窗口做一次可逆操作。仅凭路由名称无法判定点击是否成功。 |

给 `desktop_launch(env=["DISPLAY=:0"])` 传环境变量只影响子进程。即使 NovaTermQml 成功打开，原 MCP 服务仍可能无法截图或读取窗口。若启动返回 `delivered_unverified`，先检查测试 PID、窗口清单或指定的截图文件，避免重复启动。

### 1.2 Codex 有头模式

本机使用 `~/.codex/config.toml`。以下示例适用于已确认显示器为 `:0` 的 X11 会话。更新已有条目时保留其他配置，路径可用 `command -v agent-desktop` 核对。若服务能正确继承桌面环境，可省略显式的 `DISPLAY`。

```toml
[mcp_servers.agent-desktop]
command = "/home/super/.nvm/versions/node/v24.17.0/bin/agent-desktop"
args = ["mcp", "--headed"]
env = { DO_NOT_TRACK = "1", DISPLAY = ":0" }
```

修改后重载 MCP 服务或重新启动客户端。旧 stdio 连接不会自动更新参数。使用有头模式会影响真实桌面的焦点、指针和键盘，只在获准的测试窗口中操作。

### 1.3 交互策略与其他客户端

`~/.gemini/config/mcp_config.json` 中无头模式配置示例：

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
  - 根据平台和当前路由可使用 `desktop_launch`、`desktop_snapshot`、`desktop_click`（基于 `@ref`）、`desktop_mouse_click`（`window_id` + `window_xy` 窗口相对语义点击）、`desktop_screenshot`、`desktop_close_app` 等。
  - 会被拒绝：`desktop_drag` 与绝对屏幕坐标 `desktop_mouse_click(xy=...)`，返回：
    `POLICY_DENIED: drag moves the pointer, which the interaction policy does not allow`（`effect: cursor_move`，`delivery: not_delivered`，`retry: safe`）。
- **有头模式（物理指针投递）**：将配置中的 `"args"` 改为 `["mcp", "--headed"]`，**修改后必须重载 MCP 服务**才会生效。
  - 生效后 `desktop_drag` / `desktop_mouse_click(xy=...)` 走 `physical_synthetic`，可真实测试 SplitView 分隔条拖拽与 Dock 面板停靠。
  - 用完如需恢复无干扰模式，去掉 `"--headed"` 并再次重载 MCP 服务即可。
  - 常用可选参数：`--trace <PATH>`（输出 JSONL 轨迹）、`--session <NAME>`（隔离快照命名空间）、`--wait-for <role:text>`（自动轮询等待元素出现）。

### 1.4 多客户端统一配置（magpie 库）

本机多个客户端的 agent-desktop 条目由 `~/.config/magpie/library.json` 的 `mcp` 数组统一生成（claude、codex、agy、opencode、copilot、dsh、minimax-code、trae-cn）。只改某一份客户端配置会被下一次 `magpie library sync` 覆盖回旧值；应在库条目上把 `args` 改为 `["mcp", "--headed"]`，再执行 `magpie library sync`。`magpie library mcp set` 没有 `args` 子项。sync 后 DSH 三个 profile 的 `cordis.patch.yml` 中 `magpie-mcp-agent-desktop` 的 `config.args` 也会同步，profile 的 `patchReload: live` 会热重载。

改完用 `desktop_status()` 复核：`data.session.display` 为 `x11` 且 `data.session.routes` 为 `headed_only` 才说明新连接已按有头模式启动。`--headed` 只改启动参数，不改变工具 schema，不能从工具目录是否多出工具来判断。

---

## 2. 坐标体系与高 DPI 缩放坑点（重点）

在 Linux X11 + Qt Quick 缩放环境下，实测存在 **逻辑坐标 ≠ 物理像素坐标**：

| 来源 | 示例实测值 | 坐标类型 |
| --- | --- | --- |
| `desktop_snapshot(include_bounds=true)` | `window: 1279×800 @ (414, 171)` | AT-SPI2 **逻辑坐标** |
| `desktop_screenshot` 输出 PNG | `2332×1458`（JSON 中 `scale_factor` 仍可能报 `1.0`） | **物理像素**（实际约 `1.82×`） |
| `desktop_drag(from_xy, to_xy)` / `desktop_mouse_click(xy=...)` | `physical_synthetic` | **物理屏幕坐标** |

### 推荐操作优先级

1. 优先从新快照中按可访问名称、角色和 `native_id` 找到可见控件，用 `desktop_click(ref_id=...)` 操作。无头模式下也可尝试 `desktop_mouse_click(window_id=..., window_xy="162,16", button="left")`。实际投递机制以返回的 `steps` 为准。
2. 若有头模式下按引用操作返回 `manager_evidence_missing`，先检查 `physical_delivery_started` 和 `disposition`。确认没有投递且允许重试后，再考虑物理坐标。
3. 物理点击或拖拽前，确认前台窗口属于测试 PID，目标点未被弹窗遮挡。窗口移动、跨屏或缩放后重新采样。Qt 拖拽可从 `duration=400`、`drop_delay=180` 毫秒开始调整。

### 示例：点击标题栏“关于”并验证结果

用 `desktop_list_windows(app="NovaTermQml")` 取得测试实例的 MCP 窗口 ID。X11 下另用以下命令检查前台窗口的 PID 与物理几何。不要假定 MCP 窗口 ID 和 X11 原生窗口号可互换。

```bash
win=$(xdotool getactivewindow)
xdotool getwindowpid "$win"
xdotool getwindowgeometry --shell "$win"
```

同一时刻、同一客户区的快照边界为 `(414,171,1279,800)`，X11 边界为 `(754,311,2332,1458)`。“关于”按钮的 `native_id.value` 以 `titleBarAboutButton` 结尾，逻辑边界为 `(1539,179,28,28)`。先求按钮中心相对窗口左上角的偏移，再分轴换算为物理屏幕坐标。

```text
x = round(754 + (1539 + 28/2 - 414) * 2332/1279) = 2831
y = round(311 + (179  + 28/2 - 171) * 1458/800)  = 351
```

仅在上述几何条件下调用 `desktop_mouse_click(xy="2831,351", button="left")`。若返回 `physical_synthetic` 和 `delivered_unverified`，重新获取快照，检查弹窗内新增的可见“确定”按钮，并通过窗口截图确认“关于”弹窗已显示。关闭弹窗后再次确认主窗口恢复交互。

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
  no_attach: true
  activate: false   // 仅无头检查时用 false；需快捷键或拖拽时用 true
```

启动前列出同名实例，记录本次返回的 `pid`、`process_instance` 和窗口 ID。`no_attach=true` 在已有实例时可能拒绝启动，此时保留原实例，改在独立桌面测试。`--no-mcp` 只禁用 NovaTerm 自身的接入，不影响外部 agent-desktop，也不会隔离 Shell 启动的第三方 CLI 配置。

默认本地 Shell 从用户主目录启动。若使用 `--send-cmd`，先显式 `cd` 到测试目录，再执行脚本，并检查首条输出。交互测试中使用 `desktop_screenshot(window_id=...)` 分阶段取证。`--capture-png` 会在首帧交换后定时截图并退出，单独使用时延迟约 800 毫秒，适合单张预览。

### 3.2 快照与 `@ref` 纪律

- 常用参数：`desktop_snapshot(window_id="<测试窗口 ID>", compact=true, include_bounds=true, interactive_only=true, max_depth=15)`。
- **每次状态变化后重新 snapshot**：弹窗开闭、面板折叠/展开、切换页签或语言后，旧的 `@s...:eNN` 引用可能失效，应从新快照重新定位。
- **检查返回信封**：
  - `disposition.delivery`: `delivered_verified` 表示工具已验证投递，业务结果仍需检查；`delivered_unverified`（常见于 `physical_synthetic` 拖拽/点击）必须紧跟 `desktop_screenshot` 或 `desktop_snapshot` 验证结果。
  - `disposition.retry`: 标记为 `unsafe` 时禁止盲目重试，先拍快照确认当前状态。
- **焦点提示**：`desktop_launch` 有时返回 `"The window could not be brought forward"`；发送 `desktop_press`（如 `escape`）前先确认窗口焦点，否则按键可能发到其他窗口。

### 3.3 TUI 退出后的 Shell 恢复与提示符重叠检查

使用完整的 `NovaTermQml` 主程序和专用本地 Bash 标签。每个应用单独测试。先把提示符推到屏幕底部，再进入应用，这样更容易发现退出后光标落在旧输出上、行数不一致或滚动少一行的问题。

**准备基线**。在隔离目录中保存以下内容为 `baseline.sh`，然后在测试 Shell 中执行 `source /实际路径/baseline.sh`。使用 `source` 让函数和提示符留在同一个交互式 Shell 中。

```bash
PS1='TEST> '
rows() {
    printf 'LINES=%d COLUMNS=%d  stty=' "$LINES" "$COLUMNS"
    stty size
}
full() {
    local i
    for ((i=1; i<LINES; i++)); do
        printf 'ROW-%03d | test | END-%03d\n' "$i" "$i"
    done
}
clear
for ((i=1; i<=LINES+18; i++)); do printf 'NT-%02d original shell row\n' "$i"; done
printf '\033[32mCOLOR-OK\033[m | 终端测试 | %075d | END-ROW\n' 1
rows
before=$(stty -g)
```

**两种缩放顺序都要覆盖**。第一轮在应用中缩小窗口、用 `Ctrl++` 放大字号，保持小窗口直接退出。第二轮先用 `Ctrl+0` 和原窗口尺寸恢复网格，再退出。每次调整后等内容和光标位置稳定。对比原始画面时使用同一窗口尺寸和字号。

| 应用 | 可复用操作 | 退出后的判定 |
| --- | --- | --- |
| Codex、OpenCode | 等输入区就绪。获准发送测试对话后仅发送固定短句，例如 `Reply only with Hello NovaTerm 12345. Do not use tools.`。Codex 可用 `/quit`，OpenCode 按界面提示退出。 | 允许新增会话摘要和恢复命令。核对摘要之前的编号行、长行末尾及新提示符。 |
| Claude Code | 分别测试普通模式与全屏模式。本机 Claude Code 2.1.353 可用 `CLAUDE_CODE_NO_FLICKER=1 claude` 单次启动全屏模式，其他版本以实际画面和控制序列为准。 | 普通模式可能直接在主屏上移到左上角并逐行清除，退出后允许留下对话。全屏模式检查备用屏退出后原主屏是否恢复。 |
| Vim | `vim -Nu NONE -i NONE` 打开临时文本，按 `G` 到末行，`Esc` 后输入 `:q` 并回车。 | 编辑区、状态栏应消失，原 Shell 内容和提示符可见。 |
| htop | `htop -p $$`，用 `F1` 打开帮助，返回主界面后按 `q`。 | 进程表、色块和功能键栏应消失，Shell 可继续接收输入。 |

按键前核对测试窗口 PID 和终端焦点。可用 `desktop_press(window_id="<测试窗口 ID>", combo="return")` 发送回车。若按退出键后已出现 Shell 提示符，不再补发 `Ctrl+C`。终端正文由场景图绘制，控件树只能辅助定位，行内容和光标要看窗口截图。使用 `xdotool` 辅助时，给 `key`、`type` 显式指定 `--window "$win"`，并区分 MCP 投递和 X11 辅助操作的结果。

**退出后先截图，再逐条执行**。不要先清屏或调用 `reset`、`stty sane`，这些操作会掩盖现场。

```bash
rc=$?; printf 'exit=%s\n' "$rc"
[[ $(stty -g) == "$before" ]] && echo TTY-OK || echo TTY-CHANGED
rows
echo OK-1
echo OK-2
full
echo LAST
```

- **网格与模式**。`LINES`、`COLUMNS` 应与同一时刻 `stty size` 的行、列一致。`stty -g` 用于比较 TTY 模式，不能证明备用屏、鼠标上报、光标可见性或括号粘贴模式已经复位。另测退格、上下键历史、鼠标选择和无害短文本粘贴。
- **提示符位置**。执行 `full` 后先截图，再输入下一条命令。若当前为 21 行、85 列，应看到 `ROW-001` 至 `ROW-020` 各占一行，`TEST>` 独占第 21 行。输入 `echo LAST` 后应从 `ROW-003` 开始，末三行依次为 `TEST> echo LAST`、`LAST`、`TEST>`。检查首尾编号匹配、行距一致、没有残字或覆盖。
- **恢复与归因**。恢复原尺寸后再执行 `rows`，核对 Bash、PTY 和实际可见行数。若三者一致但旧内容缺失，可在隔离会话中用 `script -qefc claude ./claude-test.typescript` 复核应用发出的控制序列。关注 `CSI ?1049h/l` 切换备用屏、`CSI H` 回到左上角和 `CSI 2K` 清除整行。录制会引入额外 PTY，仅作辅助诊断。使用无敏感信息的测试数据，截图与录制不入库。

### 3.4 终端正文读取：选中全部 + Ctrl+Shift+C

`TerminalItem` 是场景图自定义绘制，`desktop_snapshot` 的 AT-SPI 树看不到屏幕文字，OCR 也不适合精确断言。可走终端的复制路径拿到完整正文（含 scrollback）：

1. 先 `xdotool windowactivate --sync <X11 窗口号>`。`desktop_list_windows` 的 `is_focused` 在调用之间可能变 false；`desktop_launch` 返回 focused 后也可能被其他窗口抢走。`xdotool windowactivate --sync` 在此环境打印 `XGetWindowProperty[_NET_WM_DESKTOP] failed` 但焦点仍会生效，用 `xdotool getactivewindow getwindowname` 复核。
2. 在终端区用绝对物理坐标右键：`desktop_mouse_click(xy="<屏幕坐标>", button="right")`。`desktop_mouse_click(window_id=..., window_xy=...)` 的无头语义点击**只支持普通左键**（右键报 `ACTION_NOT_SUPPORTED: A window click without synthetic input supports a plain single left click only`）。
3. QML 右键菜单不是独立平台 surface：`desktop_snapshot(surface="menu")` 会报 `ELEMENT_NOT_FOUND`（`surface_absent`）。用普通 `desktop_snapshot` 或 `desktop_find(text="选中全部")`，在返回的 `dialog/menu/group` 树里找目标。`desktop_find` 的 `matches` 往往只有 `group` 带 `bounds`、`button` 没 `bounds`，取 `group` 的 `bounds` 中心。再按 2 节的换算：`x_screen = win_x + (x_snapshot - win_x_snapshot) * screenshot_width / snapshot_width`，y 同理。
4. 点击「选中全部」后 `xdotool key ctrl+shift+c`，再 `desktop_clipboard_get` 的 `data.text` 就是完整终端文本；可用 `str.count()` / 行号断言检查 `PRE-001..PRE-080` 是否完整、是否有重复。选中后按 `ctrl+shift+v` 粘贴会自然清除选区。
5. 发送较长命令用 `desktop_clipboard_set(text)` → `xdotool key ctrl+shift+v` → `xdotool key Return`，不要逐字输入。`desktop_type(ref_id=...)` 需要可访问的 text 目标，`TerminalItem` 不在可访问树里，不能直接用。

### 3.5 收尾清理

先退出终端内的应用，完成上节的 Shell 验收，再用 `desktop_close_app(app="NovaTermQml", window_id="<测试窗口 ID>")` 正常退出并处理确认框。检查窗口清单和原 PID。仅在确认测试实例无待保存内容且已获准丢弃时才使用 `force=true`，该操作会终止窗口所属的整个应用实例。

---

## 4. 按场景选择验证工具

| 验证目标 | 推荐工具 | 原因 |
| --- | --- | --- |
| 布局/越界/无障碍树/按钮文案与语义点击 | `agent-desktop` `desktop_snapshot` + `desktop_click` | 真实暴露 AT-SPI2 层级、边界与可访问性名称 |
| 面板拖拽停靠、SplitView 分隔条缩放 | `agent-desktop`（`--headed`）+ `desktop_drag` + `desktop_screenshot` | 验证真实合成指针事件与视觉落点 |
| 多主题 / 多尺寸（如 `1280×800`、`800×520`）/ 多弹窗批量截图 | `NovaTermQml --capture-png=... --open-dialog=... --smoke-exit-ms=650` | 无窗口管理器焦点干扰、帧缓冲像素级清晰、可脚本批量跑 |
| TUI 退出与满屏滚动 | 完整主程序、窗口截图、`stty` 与编号行 | 控件树看不到逐格内容，需同时核对 Shell、PTY 和画面 |
| 渲染性能对比 | `novaterm_render_compare widgets` 和 `novaterm_render_compare qml` | 使用相同的网格、字体和后端，记录吞吐、延迟与绘制帧数。MCP 调用耗时包含自动化开销，不能代替帧耗时。 |
| 交互状态机与回归断言（防退化） | Qt Test（如 `novaterm_qml_dock_drag_tests`） | 毫秒/秒级可重复执行，可进 CI |

> [!TIP]
> 在 QML 中为需要测试的关键控件保持稳定的 `objectName` 和 `Accessible.name`，能显著提升 `desktop_snapshot` 可读性与 `@ref` 定位效率（例如图标按钮、折叠/关闭按钮、标题栏快捷按钮）。

---

在 Xvfb 下测试快捷键时，若窗口可见但 Esc 无效，先确认窗口管理器已成功启动且焦点正确。可用 `glxinfo -B` 核对 OpenGL 设备，分别标明 llvmpipe 软件渲染与实际显卡结果。

## 5. 常见问题速查

| 现象 | 原因 | 处理方式 |
| --- | --- | --- |
| `POLICY_DENIED`（`cursor_move`） | 未启用 `--headed` | 优先使用 `@ref` 或 `window_xy`。需要实际指针时，按 1.2 或 1.3 节配置对应客户端并重载服务。 |
| `desktop_mouse_click(xy=...)` 点偏 | 混淆了 AT-SPI2 逻辑坐标与 X11 物理像素坐标 | 改用 `desktop_click(ref_id=...)` 或 `desktop_mouse_click(window_id=..., window_xy=...)`；必须用 `xy` 时先按 `screenshot` 与 `snapshot` 窗口尺寸计算实际缩放比 |
| `desktop_screenshot` JSON 里 `scale_factor: 1.0` 但图片尺寸翻倍 | 平台返回的 `scale_factor` 与 Qt/X11 实际缩放不一致 | 以 PNG 实际 `width/height` 与 `snapshot` 窗口宽高之比为准 |
| `desktop_close_app` 卡在退出确认框 | 默认启用了退出确认 | 核对窗口 ID，处理测试实例的确认框，按 3.5 节收尾。 |
| `desktop_mouse_click(window_id=..., window_xy=...)` 报 `ACTION_NOT_SUPPORTED`（`Nothing at that point of the window can be pressed`） | `window_xy` 是**窗口截图物理像素**相对坐标（窗口左上为 0,0），不是 `desktop_snapshot` 的 AT-SPI 逻辑 bounds；本机 1.82× 下逻辑 `216,52` 对应截图 `394,95` | 先按 `screenshot_width/snapshot_width` 换算后再点；无头语义点击只支持普通左键，右键用 `--headed` 的绝对 `xy` |
| `desktop_snapshot(surface="menu")` 报 `ELEMENT_NOT_FOUND`（`surface_absent`） | QML 右键菜单是同一 QQuickWindow 的 `dialog/menu` 节点，不是独立平台 menu surface | 用普通 snapshot 或 `desktop_find(text="选中全部")` 找 `group` 的 bounds，取中心绝对坐标点击 |
| `desktop_resize_window(width=1600, height=900)` 报 `ACTION_FAILED`，`cause: readback_mismatch`，observed 1600×948 | 窗口管理器将高度约束到 948，动作其实已生效（`delivered_unverified`） | 不要重试；以 `desktop_list_windows` 的实际 bounds 为准，再用 `stty size` / `$LINES` / `$COLUMNS` 复核网格 |
| `desktop_type` 找不到 TerminalItem 的 text 目标 | TerminalItem 由场景图绘制，不在 AT-SPI 可访问树里 | 按 3.4 节用 `desktop_clipboard_set` + Ctrl+Shift+V 发送；读正文用「选中全部」+ Ctrl+Shift+C |
| `desktop_press(combo="escape")` 没关弹窗 | 测试窗口未获得键盘焦点 | `desktop_launch` 传 `activate: true`，或先点击窗口内目标再按键 |
| `desktop_click` 后状态没变/不确定 | 返回 `delivered_unverified` 或异步动画未完成 | 等待后重新 `desktop_snapshot` 或 `desktop_screenshot` 核对，勿盲目连点 |
| `ACTION_FAILED`，原因是 `manager_evidence_missing` | 窗口管理器未提供工具所需的状态证据，QWindowKit 无边框窗口上遇到过此情况 | 按第 2 节复核前台 PID、窗口几何和投递状态。若只检查弹窗布局，可用 `--open-dialog=...`，此路径不验证按钮。 |
| 语义点击“历史会话”后返回 `TIMEOUT`（`frames_unanswered`） | 曾观察到主线程持续等待，单次 `wchan` 采样不足以判定死锁 | 停止重复点击，核对窗口能否重绘、主线程等待位置及 CPU 时间是否持续无变化。可用 `novaterm_qml_dock_drag_tests` 对照，单测结果不能替代实际点击。 |
