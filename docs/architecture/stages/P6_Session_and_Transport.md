# P6：TerminalSession 与 Transport（架构：1 View 拥有 1 Session）

**状态：进行中 —— Transport 四种已完成，会话编排采用「1 TerminalView 拥有 1 TerminalSession」并已在生产；剩少量自包含项**

> **2026-09-11 架构决策（取代原 P6 编排设计）**：本项目**采纳**「每个 `TerminalView`
> （单个标签）自建并拥有一个 `TerminalSession`，全程管理其生命周期，1 View : 1
> Session」这一既定实现，**放弃**原 P6 设想的「`SessionManager` 拥有 Session、View
> 只做非 owning attach、Session 脱离 View 后台存活、1 Session → N Views」。据此：
> - 生产零使用的 `SessionManager` 类已删除（`refactor(session): 删除未采用的
>   SessionManager`）；`SessionFactory` 保留。
> - 原先因「与 Manager-owns 设计相反/未接入」而记的缺口（步骤 2、10、11 的一部分）
>   **不再是缺口**——View-owned 就是采纳的设计。下表已按新架构改判。
> - 由此作废的剩余工作：把 SessionManager 接入生产（原 #1）、detach 改为不关闭
>   Session、1 Session→N Views。
> - 本决策改变了所有权，已同步 `docs/ARCHITECTURE.md` §3.1/§3.3/§9 与
>   `README.md`/`Development_Roadmap.md` 的 P6 行。
>
> 代码验证（改前跑、改完再跑）：`novaterm_session_tests` before 11 passed →
> after 10 passed / 0 failed（删 2 个仅用 SessionManager 的用例、新增 1 个
> session 级生命周期用例）；主程序 `NovaTerm` Debug 构建通过。
>
> **仍待完成（自包含，均不依赖已放弃的编排层）**：keyboard-interactive SSH 认证
> （唯一真实功能缺口）、`close(CloseMode)` 区分 Graceful/Abort、`exited` 接到 UI、
> `ProfileStore` 持久化实现、`TransportContractTests`。ConPTY 句柄泄漏是平台缺陷
> （见步骤 6），非本项目可修。

> 历史核对记录（保留供追溯）：2026-09-02 首次逐条核对；2026-09-10 复核并修正
> `TerminalView.*`/`TerminalPage.*` 从 `src/ui/` 迁到 `src/ui/terminal/`、
> `src/ui/pages/` 的引用漂移。

## 实现进度

（状态列按 2026-09-11 采纳的 View-owned 架构判定。）

| 步骤 | 状态 | 说明 / 缺口 |
| --- | --- | --- |
| 0 盘点 View 运行期职责 | 已完成 | — |
| 1 Session 类型与状态契约 | 已完成 | — |
| 2 `TerminalSession` + View 拥有 | 已完成 | **符合采纳架构**：每个 `TerminalView` 自建自持一个 `TerminalSession`（`_ownsSession` 默认 true，`src/ui/terminal/TerminalView.cpp:137/151`；`.h:123`）。构造保留可注入 Session 的形参但生产不用。这是既定模型，不再视为缺口 |
| 3 `SessionInputPump` | 已完成 | 暂存点为 `SessionInputPump.h:85` 的 `_pending`（上限 `MaxPendingBytes` 8 MiB / 单次 `InputChunkBytes` 64 KiB，`SessionInputPump.h:80-81`）；`src/ui/` 下无未入队 Transport 字节残留 |
| 4 生命周期与关闭协议 | 部分完成 | `TerminalSession::close(CloseMode)` 首行 `Q_UNUSED(mode)`（`TerminalSession.cpp:317-319`），Graceful 与 Abort 未区分。**仍待做**（自包含） |
| 5 `ITransport` 契约扩展 | 部分完成 | `transportError` 已接通：四种 Transport 全部 emit（按 ITransport.h 约定先发结构化错误、再发 `errorOccurred`），`TerminalSession` 据此把分类映射为 `SessionErrorCategory`，不再硬编码 `Io`，且仍只上报一条 `sessionError`。剩余缺口：`exited` 仅 Local 发出，转发到 `TerminalSession::exited` 后 UI 无消费者 |
| 6 Local PTY/ConPTY | 已完成（句柄断言受平台缺陷阻塞） | 2026-10-19 本机 Windows 19045.6456 独立对照定位为系统 ConPTY API 遗留已退出 conhost 的 Process 句柄，200 次 +200，等待及关闭顺序对照均未消除；仅管道对照零增长。旧句柄失败日志不能证明后续线程/子进程断言通过，现已调整检查顺序并修正线程减少误报。保留严格句柄断言，生产路径未改；详见[排查记录](../ConPTY_Handle_Investigation_2026-10-19.md)。另有 `duplexLoadAndBackpressure` 偶发超时待查（与句柄无关）|
| 7 SSH Transport | 大部完成 | 资源监控辅助通道已改为请求驱动常驻 channel，快速 `/proc` 与低频 `df` 分离并在同一工作线程非阻塞推进（见下方 2026-09-06 记录）。工作线程共享状态（配置快照、队列、wakeup 与 `ssh_init`/`ssh_finalize` 配对）收拢于 `std::shared_ptr<WorkerState>`，析构置空 `owner` 且所有工作线程→GUI 回调按 `connectionGeneration()` 门控，关闭标签不等待线程，`ssh_finalize()` 随共享状态释放；同一实例的重连在旧线程退出后启动。host-key 首信任经 `SshHostKeyDialog` 用户确认（`src/ui/terminal/TerminalView.cpp:447-453`）——在 View 拥有 Session 的架构下，由拥有 transport 的 View 直接处理该决策是自洽的，原「结构化 Challenge 层」为已放弃的 Manager-owns 目标服务，现降为可选。**真实缺口：keyboard-interactive 认证未实现**（连需要它的服务器会失败）|
| 8 Serial Transport | 已完成 | 独立 I/O worker、8 MiB 有界收件箱、1 MiB 写侧与清写屏障；Windows 每次打开请求并核验 256 KiB RX。Session／取消回归及虚拟串口＋D3D11 GUI 停顿验收已实施，真实 UART／跨平台线程验收待补 |
| 9 Telnet Transport | 已完成 | — |
| 10 会话集合管理 | 已完成（采纳 View-owned） | 会话集合即 `TerminalPage::_terminalViews`（每 Tab 一个 View、各拥有一个 Session）。原 `SessionManager`（Manager-owns 注册表）已删除。跨标签的枚举/统一关闭由 `TerminalPage` 直接遍历 View 完成 |
| 11 attach/detach | 已完成（采纳 View-owned） | 1:1 模型下 `TerminalView::detach()` 走 `TerminalSession::detach()`≈`close(Graceful)` 后由 `resetForReuse()` 复用同一 Session 承接下一次连接（`attachTransport`）；这是采纳语义，不再是「与设计冲突」。可见性→GPU 帧策略仍缺失（`RenderScheduler`/`TerminalView` 无 `isVisible`/`occluded` 逻辑），列为剩余项 |
| 12 持久化分层 | 部分完成 | `SessionStore`、`CredentialStore` 已接入 `SessionPanel`；`ProfileStore` 只有 `MemoryProfileStore`（`ProfileStore.h:88`，基类接口在 `ProfileStore.h:40`），无持久化实现，生产代码仅用其静态方法 `containsSensitiveValues`。**仍待做** |
| 13 重连与恢复 | 部分完成 | `SessionStatistics::generation` 已投入消费：`connectTransportSignals()` 把世代号绑进每个处理器，`start()`/`beginReconnect()` 自增后调用 `rewireTransportSignals()` 重建接线。`SshTransport` 内部跨线程投递已按 `connectionGeneration()` 丢弃旧代回调，但**通用 `ITransport` 契约层仍未携带 generation**（如 `LocalShellTransport` 队列信号仍可能落在新代重接线之后），故 `isConnected()` 启发式必须保留。彻底解法需把 generation 写进 ITransport 的信号契约（属步骤 5 的接口变更）。另无指数退避、最大重试次数与最大间隔 |
| 14 压力验证与切换 | 部分完成 | `tests/transport/TransportContractTests.cpp` 不存在，四种 Transport 各写一套独立测试（SSH 那份还不是 QTest）；SSH 无压力/泄漏/背压测试；无多 Session 并发输出测试；无 sanitizer 配置 |

### 本地终端启动尺寸（2026-09-06）

`TerminalView` 用 `terminalSizeChanged` 的最新目标行列数初始化 Transport，
不再在 `startLocalShell` 或 `attachTransport` 中用异步 Core 的旧尺寸覆盖它。
否则布局已放大而 Core 尚未处理 resize 时，ConPTY 会按旧高度滚动，
造成 PowerShell `dir` 的提示符和文件列表错行。缓存仅在创建 Renderer 前
从 Core 初始化，后续由 Renderer 的尺寸信号更新。
`terminalViewStartupPreservesPendingSize` 用真实 ConPTY 子进程查询窗口尺寸，
确定性模拟目标已发布、模型尚未更新的窗口；修复前失败，修复后通过。
验证：Windows / Qt 6.8.3 / MSVC Release 构建通过，
`novaterm_terminal_session_tests` 9 项通过，`novaterm_core_tests` 37 项通过。
真实 PowerShell 的 `dir` 诊断运行中，屏幕模型与 D3D11 截图的文件列对齐，
提示符位于列表末尾；原截图的启动时序由上述尺寸竞态测试覆盖。

### 快速连接展示（2026-09-05）

`SessionPanel` 保留原有连接类型分组及存储格式，改为设备图标与名称/连接信息两行的单列树，增加名称和主机搜索、无匹配提示、长文本省略及完整 tooltip。此变更仅涉及 UI 展示，不改变本阶段的 Session 编排状态。

2026-09-06：移除会话面板顶部重复的 `_titleLabel`，将 `_newSessionButton`
移入原标题栏并与折叠按钮同行，减少一行纵向占用；折叠后仍只保留展开按钮。
串口历史条目的详情行由仅显示波特率改为“串口号 @ 波特率”，并同步用于搜索、
tooltip 和无障碍文本。
展开状态的最小宽度统一限制为 190 px，并在配置加载、拖动记录与折叠恢复时共同
执行该下限，避免历史会话名称和连接详情被压缩到无法辨认。

2026-09-08：终端页将标签交互从 `TerminalPage` 抽离到专用
`TerminalTabWidget`。所有标签支持与历史会话条目一致的右键“编辑”入口；右击
标签会先将其设为当前标签，再用该标签保存的运行配置和 SSH 运行期凭据回填同一
个会话对话框。确认后复用原 `TerminalView`，替换 Transport 并立即连接，因此
已断开的标签也能就地修正主机、端口或凭据后重连，不会另开重复标签；远程会话
复用原 Core 和既有屏幕/回滚内容，本地 Shell 继续遵循已有的重启缓冲策略。
专用控件只负责标签命中和菜单，不持有 Session/Transport；配置快照由
`TerminalPage` 随标签生命周期清理，敏感凭据不写入持久化或日志。

2026-09-15：终端标签增加单一连接动作按钮，位于关闭按钮左侧。Running 状态显示
断开，Failed 且 `canReconnect()` 时显示重连，其他过渡态隐藏；按钮绑定标签页对象，
拖动换位后不依赖旧索引。`TerminalSession::disconnectForReconnect()` 主动断开但
保留 Transport，断开完成后继续复用既有 `reconnect()`；重连入口恢复用户输入，
避免出现“连接成功但键盘无响应”。标签宽度按当前字体容纳 `192.168.10.100`，
超长标题右侧省略并保留完整 Tooltip。Session 单测覆盖断开→Failed→重连→输入恢复，
UI 回归覆盖按钮状态、目标标签、紧凑宽度和 Tooltip。

同日补充：修复 SSH 主动断开后连接动作一直隐藏的问题。此前 `disconnect()`
清空连接标志并使旧 EOF 投递失效，却没有发布断开通知，导致 Session 停在
Running。现清理结束后同步发布一次 `disconnected`，Session 进入 Failed，
标签显示重连；同时恢复断开后的 Enter 重连入口。SSH 回归覆盖主动断开通知、
重复断开及旧输入/EOF 不影响下一代连接，Session 回归覆盖按钮和 Enter 两种
重连入口及重连后的输入恢复；无需连接真实 SSH 服务器。
验证：Windows / Qt 6.8.3 / MSVC Release 构建通过，
`novaterm_ssh_transport_check`、`novaterm_session_tests`、
`novaterm_ui_dialog_layout_tests` 三项通过；未连接真实服务器做人工验收。

2026-10-06：修复本地 Shell 大粘贴（> 1 MiB）被整段按 Overload 拒绝的问题。
`LocalShellTransport::write()` 不再把整段数据一次性交给会话层
`tryEnqueueInput()`（PTY/ConPTY 输入队列上限 1 MiB），而是先进入传输层积压，
按 256 KiB 分块送入；会话队列满时由 5 ms 单次定时器重试，积压总量超过
64 MiB 才先发 `transportError(Overload)` 再发 `errorOccurred`。断开与会话关闭时
清空积压。验证：`novaterm_conpty_tests` 的 `inputDispatchOverloadIsBounded`
（5 MiB 不报错、再写 64 MiB 报一次 capacity 错误）通过；整项 9/12，失败为
两项已知句柄泄漏与偶发 `latestResizeWins`（子进程固定 500 ms 后探测尺寸）。
未覆盖：经 ConPTY 端到端送达 > 1 MiB（conhost VT 输入仅 7~60 KB/s）；
Linux `novaterm_pty_tests` 未在本机运行。

2026-09-15：终端增加鼠标中键粘贴，与右键菜单共用 `pasteFromClipboard()`，
读取系统剪贴板并经 `TerminalCore::pasteText()` 保留换行和括号粘贴语义。
TerminalView 消费中键按下、双击与释放事件，每次按下只粘贴一次，不再向远端
上报中键鼠标事件；滚轮滚动与左右键行为不变。

同日修复 Ela 标签拖出浮窗在 Windows 上偶发无法最大化、无法关闭的问题。
拖拽期间浮窗会临时启用 `Qt::WindowTransparentForInput`；`QDrag::exec()` 的嵌套
事件循环可能替换浮窗或重建原生句柄，旧实现只清一次 Qt 标志，最终窗口会残留
`WS_EX_TRANSPARENT`，导致整个标题栏收不到输入。现由 `ElaCustomTabWidget`
集中管理拖拽输入穿透：结束时同时清 Qt 标志与 Windows 原生扩展样式，并回到主
事件循环后对最终句柄再次复核。关闭浮窗仍按 Ela 原有语义把标签送回来源页，
不会关闭 Terminal Session。

2026-09-09：上一项只修复了拖拽后的输入与定时器生命周期，未覆盖浮窗进入
Maximized 状态后 native HWND 仍保留 700×500 矩形的问题。该问题只发生在带
native owner 的标签浮窗，不应通过改写所有 Ela 窗口的 `WM_GETMINMAXINFO` 处理。
现由 `ElaCustomTabWidget::changeEvent()` 监听 `WindowStateChange`，确认状态已经
最大化后回到主事件循环，使用 `MonitorFromWindow` 取得浮窗所在显示器并把 HWND
校正到 `rcWork`。修复只作用于标签浮窗，最大化不覆盖任务栏，还原仍使用 Windows
保存的 normal placement。

### SSH 远端资源监控（2026-09-06）

`SystemMonitorPanel` 通过 `SshTransport` 在既有连接上维护一个无 PTY 的常驻
exec channel；远端 Shell 阻塞等待请求。当前分频策略见下方 2026-09-12 记录，
替代此前 2 秒快速采样、30 秒文件系统查询及远端 `awk` 计算的实现。

常驻协议包含请求 ID 和明确起止标记，`SshMonitorFrameParser` 覆盖任意分片、
多帧合并、错误标记、单帧/接收缓冲/行长/条目数上限。channel 建立与单次响应
分别有 5 秒超时，stderr 限 16 KiB，失败后按 1–30 秒有界指数退避；快速请求
最多一个在途。面板和详情均隐藏、最小化或标签切换时停止定时器、发送 EOF 并关闭
channel，恢复后立即采样并重建 CPU/网络差分基线。辅助 channel 和交互 Shell
全部继续由同一 SSH 工作线程访问，认证完成后以非阻塞状态机处理 `SSH_AGAIN`。

本地自动验证在 `novaterm_ssh_transport_check`：覆盖协议分片、合帧、错误帧、
单帧/接收缓冲/条目超限，以及未连接时拒绝启动采样。另用
`novaterm_ssh_monitor_integration_check` 读取已有 Zynq 历史会话与凭据引用实测：
10.221 秒内收到 10 个有效快速样本；人为制造的 7 秒慢命令在 5 秒超时，期间
快速通道仍收到 5 个样本；交互 Shell 标记正常回显；停止后 1 秒通过远端进程表
确认采集脚本为 0；断开重连后的首帧成功；迟到样本为 0。该检查不输出主机凭据，
也不注册到默认 ctest。尚未使用服务端独立观测工具完成原始实现与各中间方案的
整机 CPU/进程树 CPU 时间对比，因此不能据此声明具体性能收益。

2026-09-06 Zynq 实测又发现，libssh 的
`ssh_channel_read_nonblocking()` 在正常通道结束时返回负值 `SSH_EOF`；通用命令
读取路径曾把所有负值误归类为“输出超过 1 MiB”，导致资源面板的文件系统区域
错误告警。现已把 `SSH_EOF` 作为正常流结束处理，并将 `SSH_ERROR` 与实际累计
超限分别报告。同一历史会话执行面板原始 `df` 命令实测 stdout 115 字节、
stderr 0 字节并正常完成。

2026-09-08：修复单次命令在收到 EOF 后立即读取退出状态的竞态。SSH 的 EOF、
`exit-status` 与 close 是独立消息，服务端可先发 EOF、随后才发退出状态；旧实现
此时调用已弃用的 `ssh_channel_get_exit_status()`，会把“状态尚未到达”的 -1
误报为命令失败。现改为注册 libssh 的异步 exit-status 回调，只有输出结束且
退出状态已收到才完成请求；若通道关闭后仍无退出状态，则报告明确的协议错误。
`novaterm_ssh_transport_check` 增加 EOF/exit-status 两种到达顺序及缺失状态的
确定性回归检查。

2026-09-09：资源面板的信息按钮改为可点击，并新增独立
`SystemInformationDialog`。窗口按参考布局使用 Overview、CPU、GPU、CPU usage、
Memory/Swap、Network interfaces 与 Filesystems 卡片，通过当前
`SshTransport` 的既有有界辅助 channel 获取数据，不建立第二条 SSH 连接。
详情最初采用独立单次查询，现已改为消费面板共享结果（见下方 2026-09-12 记录）。
请求 ID、transport 指针与 QObject 生命周期共同屏蔽迟到结果；窗口支持运行时
语言与主题切换。

2026-09-12：资源采集分为 Static / Fast / Slow，保留现有指标范围：

- Static：会话接入后用 `ResourcePrefetch` **分批**读取 CPU 型号/核心数、OS、
  Kernel、主机、架构、IP、连接及 GPU 信息（概览+ip 首批、`cpuinfo` 独立一批、
  `lspci` 最后；首批 1.2s、批间隔 1.0s、共 3 批 —— 见 P7「采集时机与分批调度」，
  含 2 核 ARM 实机实测：每条远端命令约 15ms CPU，旧计划首个采样区间 4.0%、
  新计划 1.0%）；缓存绑定 transport，断线清除。静态请求切走标签仍完成
  并写入原连接缓存；显式重连用 `connectionGeneration()` 使缓存与在途 ID 失效，
  迟到结果不得回填新连接。静态命令使用原始文件、
  一次性 `uname -m`、`ip` 和可选 `lspci`；本地解析，不执行 os-release 内容。
- Fast：固定 1 秒，shell 内建 read 读取 `/proc/stat` 首行、loadavg、uptime，
  一次 `cat` 读取 meminfo 与 net/dev。无周期 `awk/top/free/lscpu/ps` 计算链。
  `service/LinuxResourceData.h` 负责解析；CPU 前八项做区间差值，guest 不重复
  累加，首帧及计数回退重建基线。内存保留有效的零 MemAvailable，缺字段才回退。
- Slow：固定 10 秒，频率优先读 sysfs scaling_cur_freq，回退 cpuinfo；文件系统
  保留独立通道 `df -Pk`（回退 `df -k`），原始输出在本地解析。慢容量查询不阻塞
  快速通道，仍使用既有超时与输出上限。
- `SystemInformationDialog` 只展示共享结果，打开/重开不触发重复采集，也不取消
  正在执行的慢查询。详情可见时继续共享动态采样；整体暂停后恢复重新建立差值。

本次验证使用 `scripts/build-novaterm.bat` 和 `novaterm_ssh_transport_check`，
后者增加 CPU delta/guest/计数回退、内存回退、网络原始计数、静态字段、频率及
文件系统本地解析检查。人工 SSH 检查同步新 payload 格式，本次未连接真实
服务器，尚未实测服务端 CPU 降幅；上方历史实测数据不代表本次方案的验收。
（2026-09-12 同日补做真机验收：`novaterm_ssh_monitor_integration_check` 连真实
Zynq 服务端通过 —— `samples=10 during_slow=5 slow_timeout=1 terminal_io=1
process_gone=1 reconnect=1 late=0`；它验证并发/回收/重连，**不代表**服务端 CPU
峰值已量化。）

同日统一资源面板字体层级：与 `SessionPanel` 相同，下拉框和表头采用 13 px，
CPU、内存、交换指标名采用 12 px，数值详情、速率、进度条文字和磁盘列表采用
10 px；文件系统表头加粗，
磁盘单行高度按字体度量且不低于 28 px，避免高 DPI 下文字裁切。此调整只涉及
展示，不改变采样或 Transport 生命周期。CPU、内存、交换三条占用条的垂直间距
同步由 8 px 收紧为 4 px，使指标组更紧凑且保持三列对齐。

### 性能增量改进（2026-09-10）

SSH worker 将合并的本地唤醒 socket 加入 libssh event loop；write、resize、
command、monitor、暂停恢复和 disconnect 主动通知。空闲等待网络或控制事件，
keepalive 与辅助通道采用剩余 deadline，移除固定 20 ms 轮询。唤醒资源由 RAII
管理，所有会话 libssh 调用仍在 worker。`novaterm_ssh_transport_check` 增加提前
通知、通知合并及阻塞等待唤醒检查；隔离本机 OpenSSH 的 idle CPU、大流量、
Ctrl+C、辅助命令、monitor、resize 与 32 目标 Ninja 构建已验证；广域网及用户
远端主机尚未验收。

同批完成 SSH→GUI 1 MiB 有界合并交付、EOF 尾部交付顺序、主/辅助读取预算，
以及输入泵与 SSH 待写 offset。`TerminalSession::terminalContext()` 提供内置的
有界 Agent 状态接口，完成 progress/soft-wrap/重复日志/alternate-screen 过滤，
作为 Session 内置能力实现。实现明细、命令、数据和剩余边界见
[本轮优化记录](../Performance_Optimization_2026-09-10.md)。该批为 SSH/性能与
Agent 上下文改进，未改变本阶段采纳的 View-owned 编排。

## 剩余工作

采纳 View-owned 架构后，原「接入 SessionManager」及其派生项已作废。剩下的都是
**自包含**项，互不依赖已放弃的编排层，可按需单独取用：

1. **keyboard-interactive SSH 认证**（唯一真实功能缺口）。连到要求该方式的服务器
   目前会失败；password / host-key / pubkey 均已支持。`novaterm_ssh_transport_check`
   可部分兜底。
2. **`close(CloseMode)` 区分 Graceful 与 Abort**（步骤 4）。当前 `close()` 忽略
   `mode`；正常 UI 关闭走 Graceful、析构走有界 Abort。1:1 模型下 `detach()`
   继续等价 Graceful 关闭 + `resetForReuse()` 复用，无需改为「不关闭」。
3. **`exited` 接到 UI**（步骤 5）。`TerminalSession::exited` 目前无消费者，本地
   shell 退出码/原因未在 UI 呈现。
4. **`ProfileStore` 持久化实现**（步骤 12）。现只有 `MemoryProfileStore`。
5. **建立 `TransportContractTests`**（步骤 14），四种 Transport 跑同一套契约；补
   Serial 测试与 SSH 压力/背压测试。
6. **可见性→GPU 帧策略**（步骤 11）：隐藏/遮挡的 View 降低刷新率。
7. （可选）**把 generation 写进 ITransport 信号契约**（步骤 13），覆盖跨线程投递
   后可移除 `isConnected()` 启发式；无退避策略也在此项。

已作废（随架构决策）：接入 `SessionManager`、`detach()` 改为不关闭 Session、
结构化 Challenge 层（View 直接处理 host-key 决策在 1:1 模型下自洽）、1 Session→N
Views。已查明非本项目缺陷：ConPTY 句柄回收（平台缺陷，步骤 6）。

## 目标

以「1 TerminalView 拥有 1 TerminalSession」为运行期单元，把 Transport、输入暂存
（InputPump）和 Core 组合收拢在 Session 内，四种 Transport（Local/SSH/Serial/
Telnet）共享同一数据通路。每个标签一个 View、各自拥有并驱动一个 Session 的完整
生命周期；跨标签的集合由 `TerminalPage` 的 View 列表代表。

## 结构

```mermaid
flowchart TB
    P[TerminalPage<br/>标签集合 = View 列表] -->|每 Tab 一个| V[TerminalView]
    V -->|拥有 owns| S[TerminalSession]
    V --> R[TerminalRenderer]
    S --> T[ITransport]
    S --> IP[SessionInputPump]
    S --> C[TerminalCore/Worker]
    S --> ST[State + RuntimeConfig Snapshot]
    PS[ProfileStore] --> F[SessionFactory]
    SS[SessionStore] --> F
    CS[CredentialStore] --> F
    F -.创建后交给.-> V
    IP --> C
    T <--> IP
    R -->|只读| C
```

`SessionFactory` 按 Profile/overrides/credentialRef 解析出 `RuntimeConfig` 并创建
`TerminalSession`，交给拥有它的 `TerminalView`。不存在独立于 View 的会话注册表。

## 开发重点

1. `TerminalSession` 为轻量运行期单元，聚合一个 `ITransport` + 一个 `TerminalCore` + `SessionInputPump`。
2. `_pendingTransportInput`、暂停/恢复和 overload 已从 TerminalView 下沉到 InputPump。
3. Session 统一 start、close、resize、reconnect、错误、title、activity 和状态机。
4. **会话集合 = `TerminalPage` 的 View 列表**：每个 Tab 一个 `TerminalView`、各拥有一个 Session。当前激活 Tab/Window 由 UI 层管理，不引入独立会话注册表。
5. **1 View : 1 Session，View 拥有 Session**：View 自建、驱动、销毁其 Session；Session 不反向持有 View/Renderer（不得保存 `TerminalView*`/`QWidget*`/GPU 资源）。Session 随其 View 存活，不做「无 View 后台运行」。
6. 扩展 ITransport：异步连接/关闭、部分写、写队列、bytesWritten、错误类别、keepalive 和 reconnect。
7. 接入顺序：Local PTY/ConPTY → SSH → Serial → Telnet → Custom。Local/SSH/Serial/Telnet 四种 Transport 均已实现；Custom 仍需外部工厂，`SessionFactory::create()` 目前对其返回错误。
8. 后台策略由 View/RenderScheduler 根据可见性决定：隐藏/遮挡时降低 GPU 帧率，但 Parser、Scrollback 和连接继续保持正确。
9. Profile、RuntimeConfig、Session 恢复元数据和 Credential 分层保存，禁止把敏感凭据直接序列化到 Profile/Session 文件。

## 落地实现步骤

### 步骤 0：盘点当前 View 中的运行期职责

列出 `TerminalView` 当前承担的 Core 创建、LocalShellTransport 创建、attach/detach、`_pendingTransportInput`、背压、output 转发、resize debounce、title/activity 和断开提示。为现有单会话行为增加 smoke test，迁移时逐项下沉，不一次性重写 UI。

### 步骤 1：定义 Session 类型和状态契约

建议新增 `src/session/SessionTypes.h`，包含稳定 `SessionId`、SessionState、错误类别、关闭原因、连接统计和解析后的 RuntimeConfig。状态变更只能经过统一 transition 函数，非法转换记录错误。

Profile 是创建模板；`SessionFactory` 读取 Profile、Session overrides 和 Credential 引用，解析生成不可变或受控可变的 `RuntimeConfig` 快照。TerminalSession 创建时取得该快照，后续 Profile 修改默认不影响已经运行的 Session，除非用户明确应用可热更新字段。

配置分层如下：

- `ProfileStore`：持久化用户定义的连接模板；
- `SessionStore`：持久化应用重启所需的 Session restore metadata、ProfileId 和 overrides；
- `CredentialStore`：持久化密码、token、私钥口令等敏感凭据，Profile/Session 只保存 `credentialRef`；平台后端为 Windows Credential Manager 与 Linux/BSD 的 freedesktop Secret Service，两者都不可用时回退进程内内存实现（重启后历史会话取不到密码，UI 提示重新输入）；
- `RuntimeConfig`：当前 Session 实际使用的解析后配置快照，只属于运行期，不允许 Transport 直接读取 Profile JSON/UI 控件。

恢复 Session 时默认应保持“原 Session 的连接语义”：使用保存的 ProfileId + overrides + 必要的配置版本/快照信息重新生成 RuntimeConfig。若产品明确选择“恢复时跟随最新 Profile”，必须作为显式策略，不能隐式改变连接目标。

### 步骤 2：引入最小 `TerminalSession`

先让 Session 聚合一个 `ITransport` 和一个 `TerminalCore`，连接现有信号，但仍由单个 TerminalView 使用。建议接口：

```cpp
class TerminalSession : public QObject {
public:
    SessionId id() const;
    SessionState state() const;
    TerminalCore* core() const;
    void start();
    void close(CloseMode mode);
    void writeUserInput(const QByteArray&);
    void resizeTerminal(int columns, int rows);
signals:
    void stateChanged(SessionState);
    void errorOccurred(SessionError);
};
```

Session 不持有 TerminalRenderer；拥有它的 View 读取 Session 暴露的 Core/Snapshot 交给 Renderer。

Ownership 必须明确（采纳 View-owned 架构）：

- `TerminalView` 拥有其 `TerminalSession`（自建、驱动、销毁；`_ownsSession` 默认 true）；
- `TerminalSession` 拥有或独占其 `ITransport`、`SessionInputPump` 和 Core/Worker；
- `TerminalSession`、`TerminalCore` 禁止保存 `TerminalView*`、`QWidget*`、Renderer 或任何 GPU 资源（单向依赖 UI→Session）；
- Session 随其 View 存活；View 关闭即关闭其 Session（Graceful），不做无 View 后台会话。

Session 对 UI 只暴露状态、事件、Snapshot 和命令接口。Session 负责描述“发生了什么”，UI 决定“如何展示”。例如 Session 只发送 `titleChanged`、`activityChanged`、`errorOccurred`，不得直接修改 Tab 标题、弹 QMessageBox 或操作状态栏。

### 步骤 3：实现 `SessionInputPump`

把 Transport `readyRead` 到 `TerminalCore::writeInput()` 的 64 KiB 分片、pending 后缀、高低水位暂停/恢复和 overload 迁到 InputPump。InputPump 本身也必须有 pending bytes 上限、统计和停止语义。

```mermaid
flowchart LR
    T[ITransport] -->|readyRead| IP[SessionInputPump]
    IP -->|64 KiB nonblocking| C[TerminalCore]
    C -->|backpressure true/false| IP
    IP -->|setReadPaused| T
    IP -->|overload| S[TerminalSession State/Error]
```

迁移后删除 `TerminalView::_pendingTransportInput`。用集成测试证明数据顺序和字节总数不变，再删除旧连接代码，禁止长期存在两个 pump。

### 步骤 4：完善 Session 生命周期和关闭协议

`start()` 建立信号连接后启动 Transport；connected 后进入 Running。关闭顺序：停止新用户输入、暂停/断开 readyRead、按 CloseMode 排空或丢弃明确可丢数据、停止 Core、关闭 Transport、等待句柄/线程回收、断开 queued callback、进入 Closed。

CloseMode 至少区分 Graceful 与 Abort。析构可执行有界 Abort，但正常 UI 关闭优先 Graceful。所有异步 callback 携带 SessionId/generation，已关闭 Session 的迟到事件被忽略。

### 步骤 5：扩展 `ITransport` 契约

现有 bool/QString 接口逐步扩展为异步、结构化语义：

- `connectAsync()` / connected；
- `close()` / disconnected；
- 有界写队列、部分写和 `bytesWritten`；
- `TransportError { category, code, message, retryable }`；
- `setReadPaused()`；
- `resizeTerminal()`；
- 可选 keepalive、reconnect policy 和统计。

接口只传字节、尺寸和连接状态，不出现 ScreenBuffer、Profile JSON 或 Renderer 类型。能力差异使用 capability 查询，不能用大量空实现掩盖不支持功能。

### 步骤 6：巩固 Local PTY/ConPTY

把当前 LocalShellTransport 作为参考实现：Unix PTY 用 notifier 暂停读取，Windows ConPTY reader 用条件变量暂停。补齐部分写、子进程退出码、关闭超时、SIGWINCH/ConPTY resize、shell 环境和句柄回收测试。

Local shell 命令解析属于 Profile/SessionFactory，Transport 接收已解析启动参数，不读取 UI 控件。

伪控制台来源：`ConPtyApi::resolve()` 优先加载 NovaTerm.exe 同目录随包的 `conpty.dll`
（需同目录 `OpenConsole.exe`，来源见 `third_party/conpty-1.25.261109001/README.md`），
只按绝对路径加载、依赖限定 DLL 目录与 System32；缺文件或缺导出时整组回退 kernel32，
两套函数不混用，`ConPtyApi::backend()` 报告实际来源，`NOVATERM_CONPTY=system` 强制系统版本。
原因：Windows 10 系统 ConPTY 对全屏 TUI 只转发视口重绘并吞掉 `?1049h` 与鼠标模式，
Claude Code 等程序的历史不进回滚区、滚轮也无法上报。本机 19045 对照（`! seq 1 200`）：
系统版 34/200 行到达，随包版 200/200；`bundledConPtyIsPreferredAndForwardsTuiModes` 验证模式透传。
随包后 `latestResizeWins` 由失败变为通过；两项句柄计数用例仍失败（结束句柄低于基线），
随包 ConPTY 是否消除步骤 6 的句柄问题未单独排查。
2026-12-05 本机 Windows 19045 实机（0.2.166 构建，本地 PowerShell 会话中运行 Claude Code 2.1.336）：
伪控制台进程为 exe 同目录的 `OpenConsole.exe`；全屏模式下滚轮可回看对话、右侧滑块占满轨道
（备用屏无量程，见 `alternateScreenHasNoScrollRange`）；经典渲染器（`/tui default`）下内容进入
NovaTerm 回滚区，拖动滚动条可回到欢迎框；退出后主屏历史保留。
未验证：arm64、安装包。实机 NovaTerm 从 Claude 会话内启动，继承了 `CLAUDE_CODE_*` 变量，
不影响滚动结论。

2026-10-19 ConPTY 句柄专项：独立工具增加类型/PID/存活状态诊断、管道对照、
关闭顺序和等待参数；诊断 NT API 仅用于手工复现，不进入生产。
当前 Windows 的泄漏仍存在，未验证其他 Windows 版本或独立 conpty.dll。
项目定向测试、原始日志及测试断言修正见
[ConPTY 句柄排查](../ConPTY_Handle_Investigation_2026-10-19.md)。

### 步骤 7：实现 SSH Transport

SSH 使用独立 I/O 上下文，阶段化完成 DNS/TCP、host-key 验证、认证、channel、PTY 请求和 shell 启动。凭据通过 credentialRef 获取，不记录密码/私钥内容。实现窗口调整、keepalive、断线分类、部分读写和背压；暂停应用读取时仍需处理协议必要的控制流，不能造成 SSH 死锁。

主机密钥首次信任和变更必须通过 UI 决策流程，不允许默认静默接受。认证 callback 不得阻塞 GUI。

用户确认后写入 `~/.ssh/known_hosts` 只用于持久化这次判定：写盘失败（文件只读、被其他进程独占、目录 ACL 受限等）时按 OpenSSH 的方式降级为“仅本次会话信任”并发出告警，不中断已获准的连接，下一次连接重新要求确认。SFTP 独立连接仍要求本机记录可用或与活动终端指纹一致；密钥变更、记录冲突或无法读取记录一律拒绝。

SSH Transport 不得直接调用 UI。需要用户决策时通过 Session/Application 层发布结构化 Challenge，例如 `HostKeyChallenge`、`PasswordChallenge`、`KeyboardInteractiveChallenge`、`PassphraseChallenge`，UI 返回对应 `ChallengeResponse`。Challenge 必须带 `SessionId`/generation/ChallengeId，Session 关闭或 generation 变化后迟到响应必须被忽略。

### 步骤 8：实现 Serial Transport

Serial 配置包含设备、baud、data bits、parity、stop bits、flow control。连接和错误使用统一 Session 状态；断开设备、权限失败和热插拔可区分。背压优先使用串口/驱动流控，无法停止读取时使用有界接收线程并报告过载策略。

resize 对 Serial 是明确 no-op capability，不应伪装成功的远端 PTY 调整。

### 步骤 9：实现 Telnet Transport

Telnet 层负责 IAC 协商、字节转义、NAWS、终端类型和二进制模式，然后把净终端数据送入 InputPump。协议状态机属于 Transport，不属于 VTAdapter。写端对 `0xFF` 正确转义，resize 通过 NAWS；默认明确提示 Telnet 非加密风险。

**已实现**：`src/transport/TelnetTransport.*`。`QTcpSocket` 负责链路，协议状态机由 vendored 的 libtelnet 承担（`third_party/libtelnet`，纯 C 单文件，public domain，覆盖 RFC 854/855/1091/1143/1572）。`libtelnet.h` 经 PImpl 隔离在 `.cpp` 内，与 `VTAdapter` 对 libvterm 的边界约束一致。capabilities 为 `PauseReads | ResizeTerminal | KeepAlive | Reconnect`。未申报 NEW-ENVIRON：UI 未提供环境变量输入，申报后无值可送。

选用 libtelnet 而非自写状态机的关键理由是 RFC 1143 Q-method 协商由库承担——这是 Telnet 唯一容易写错到产生协商死循环的部分。使用该库有三处语义必须留意（均已在代码注释中标注）：

- **telopt 表不会发起协商。** 该表只被 libtelnet 的 `_check_telopt` 用于决定是否*接受*对端发起的协商。客户端意向必须在连接建立后显式调用 `telnet_negotiate()` 申报（`DO/WILL SGA`、`DO ECHO`、`WILL TTYPE`，以及按配置的 `WILL NAWS` 和双向 `BINARY`）。只填表不申报会得到一个"能连上但窗口尺寸与终端类型永不上报"的静默故障。
- **telopt 表必须与 `telnet_t` 同寿命。** `telnet_init()` 只保存该表指针，此后每次协商都会回读，因此它是状态机对象的成员而非局部变量。
- **出站统一走 `telnet_send_text()`。** `TELNET_FLAG_TRANSMIT_BINARY` 由协商结果自动置位，该函数据此选择行为：未协商 BINARY 时按 RFC 854 把裸 CR 转为 CR NUL、LF 转为 CR LF，协商成功后原样透传；两种模式都会把 `0xFF` 加倍。Transport 内无需自行分支。

与 SSH 不同，Telnet 不需要独立工作线程：`QTcpSocket` 本身异步，全部逻辑在 GUI 线程信号槽内完成。背压也不需要步骤 7 中"暂停时仍须处理协议控制流"的特殊处理——Telnet 没有应用层流控窗口，停止 drain socket 即让 TCP 接收窗口收缩、由对端自然减速；socket 读缓冲设有上界以保证该反压真实生效。

净数据在 `telnet_recv()` 返回之后统一投递，而不是在解析回调内直接 emit：同一 chunk 可能既含数据又含协商，若在 libtelnet 栈内回调上层，调用方的 `write()`/`disconnect()` 会重入解析器。

NAWS 在对端回 `DO NAWS` 之前只缓存尺寸、不发报文，协商成功时立即补报；对端回 `DONT NAWS` 后不再发送，不伪装成功（与步骤 8 中 Serial 的 no-op resize 同一原则）。子协商载荷内的 `0xFF` 由 `telnet_subnegotiation()` 加倍，终端恰好 255 列时报文不会被截断。

### 步骤 10：会话集合（View-owned，无独立 Manager）

**本步骤原为「实现 SessionManager」，随 2026-09-11 架构决策作废。** 采纳的模型下
会话集合就是 `TerminalPage::_terminalViews`——每个 Tab 一个 `TerminalView`、各拥有
一个 `TerminalSession`。跨标签的枚举、closeAll、按标签查找都由 `TerminalPage`
直接遍历 View 完成，不引入独立的 SessionId 注册表。当前激活 Tab/Window 的关系属于
UI 层（`TerminalTabWidget`/`TerminalPage`）。生产零使用的 `SessionManager` 类已删除。

```mermaid
sequenceDiagram
    participant UI as TerminalPage/Tab
    participant V as TerminalView
    participant F as SessionFactory
    participant S as TerminalSession
    UI->>V: new TerminalView（新标签）
    V->>F: resolve profile + transport（或本地自建）
    F-->>V: TerminalSession（交 View 拥有）
    V->>S: start
    S-->>V: stateChanged / title / error
    UI->>V: 关闭标签
    V->>S: close(Graceful) + 销毁
```

### 步骤 11：View 拥有 Session 与后台策略

**原为「attach/detach 与非 owning 后台策略」，随架构决策改写。** 采纳的模型是
`1 View : 1 Session`、View 拥有 Session：View 构造时自建 Session、连接 title/
activity/state 等事件与 Core 只读接口，销毁时关闭其 Session。同一 Session 在其
生命周期内被同一 View 复用（`detach()`+`resetForReuse()` 承接下一次连接）。不做
`1 Session -> N Views`，也不做无 View 的后台会话。

前台目标刷新率正常；隐藏/遮挡的 View 应降低 `RenderScheduler` 频率（此项仍待实现，
见剩余工作）。Parser、Scrollback、Search 和连接按策略运行。渲染频率/当前 Tab 状态
属 View/UI，不进 Session。

Snapshot 必须是线程安全的 CPU-side 数据，不包含 QWidget、Renderer、Texture、
GlyphAtlas、SwapChain 等 GPU/UI 对象，并携带 revision/generation 供 View 判断
全量重建或增量刷新。GPU 资源只属于 View/Renderer。

### 步骤 12：会话参数持久化与恢复存储

新增清晰的持久化边界：

1. `ProfileStore` 保存可复用连接模板，例如 SSH host/port/user、Serial baud/parity、Local shell 启动参数等；
2. `SessionStore` 保存应用重启所需的 restore metadata，例如 SessionId（如需稳定恢复）、ProfileId、Session overrides、reconnectOnRestore、必要的 RuntimeConfig schema/version，以及 Workspace 可引用的恢复键；
3. `CredentialStore` 保存密码、token、私钥口令等敏感信息，Profile/SessionStore 中只允许出现 `credentialRef`；
4. `RuntimeConfig` 是 SessionFactory 解析后的运行期配置快照，不由 Transport 持久化，也不允许 Transport 读取 UI 控件或原始 Profile JSON；
5. Workspace 的 Tab 顺序、Pane 布局、View scroll position/selection 等 UI 状态不写入 SessionStore，应由独立 WorkspaceStore（若实现）持久化。

推荐恢复链路：

```text
SessionStore(ProfileId + overrides + restore metadata)
        +
ProfileStore
        +
CredentialStore(credentialRef)
        ↓
SessionFactory::resolve()
        ↓
RuntimeConfig Snapshot
        ↓
TerminalSession
```

配置文件具体采用 JSON、SQLite 或 QSettings 不在 P6 强制指定，但 Store 接口必须隔离存储格式，避免 Session/Transport 依赖具体序列化实现。

### 步骤 13：重连和恢复

Reconnect 创建新的 Transport connection generation，但保持 SessionId；Core/Scrollback 是否保留由策略决定。旧 generation 的 readyRead/disconnected 不得影响新连接。指数退避设置最大次数、最大间隔和用户取消；认证/host-key 错误默认不自动无限重试。

应用级 restore 与网络 reconnect 分离：restore 是“根据持久化元数据重新创建 Session”，reconnect 是“同一个运行 Session 建立新的 Transport generation”。两者不能共用同一状态语义。

### 步骤 14：压力验证和切换

按 Local→SSH→Serial→Telnet 顺序接入，每种 Transport 通过相同 contract tests。运行多 Session 并发输出、前后台切换、关闭时洪流、resize 风暴、网络断连、应用退出和百次创建销毁。确认 View 不再保存 Transport 字节后切换默认架构。

## Session / UI 状态归属

| 状态/资源 | 所属层 | 说明 |
| --- | --- | --- |
| Transport connection / reconnect policy | Session | 生命周期随其拥有的 View |
| RuntimeConfig | Session | 创建时解析后的运行期快照 |
| Terminal screen / scrollback / parser state | Core/Session | 由 View 拥有的 Session 持有 |
| title / activity / error | Session event | Session 产生事件，UI 决定展示方式 |
| current Tab / Window focus | UI（TerminalPage/TabWidget） | 不进入 Session |
| View scroll position / selection | View | 属于具体 View |
| Font / Scheme | View/Presentation config | 可由 Profile 提供默认值，但实际渲染资源属于 View |
| GPU glyph cache / texture / swapchain | Renderer | 禁止进入 Session |
| Tab 顺序 / split layout | UI | 若需要持久化，应进入独立 WorkspaceStore |
| password / token / private-key passphrase | CredentialStore | Profile/Session 只保存 credentialRef |

依赖方向必须保持为 `UI -> Session API -> Core/Transport`，Session/Core/Transport 不允许反向依赖具体 UI 类型。

## 建议文件结构

| 文件 | 职责 |
| --- | --- |
| `src/session/SessionTypes.h` | ID、状态、错误和配置 |
| `src/session/TerminalSession.*` | 生命周期和信号编排 |
| `src/session/SessionInputPump.*` | 分片、pending 和背压 |
| `src/session/SessionFactory.*` | Profile/overrides/credentialRef 到 RuntimeConfig、Session/Transport；创建后交拥有的 View |
| `src/session/RuntimeConfigCodec.h` | `RuntimeConfig` 与 Local/Serial/SSH/Telnet 配置快照的单一编解码与端口边界校验（供 SessionFactory、TerminalPage、SessionPanel、SessionPage 共用） |
| `src/session/SessionStore.*` | Session restore metadata 持久化接口 |
| `src/profile/ProfileStore.*` | Profile 模板持久化接口 |
| `src/credential/CredentialStore.*` | 敏感凭据存取，Profile 仅保存引用；Windows Credential Manager / Linux Secret Service（QtDBus），无密钥环时内存回退 |
| `src/transport/ITransport.h` | 统一异步契约 |
| `src/transport/*Transport.*` | Local/SSH/Serial/Telnet 实现 |
| `tests/session/SessionTests.cpp` | 状态、关闭和多会话测试（目标 `novaterm_session_tests`）|
| `tests/transport/TransportContractTests.cpp` | 所有实现共享契约 —— **尚未建立**（见"剩余工作"第 7 项）|
| `tests/transport/TelnetTransportTests.cpp` | Telnet 协商、转义、背压和失败路径（loopback QTcpServer，无需 telnetd） |
| `tests/transport/PtyTransportTests.cpp` / `ConPtyTransportTests.cpp` | Local PTY / ConPTY，各自独立而非共享契约；ConPTY 另有 `conpty_handle_leak_repro.c` 平台缺陷复现 |
| `tests/transport/SshTransportFailureCheck.cpp` | SSH 失败路径与资源监控帧协议（分片、合帧、错误、上限）—— 非 QTest，仅返回退出码；无真实服务端压力/泄漏/背压覆盖 |

Serial Transport 目前**没有对应测试文件**（见"实现进度"步骤 8 行）。

### 串口自动重连（2026-09-17）

- 历史面板支持 Ctrl 多选、Shift 点击范围选择，Enter 按面板显示顺序重连，Delete 统一确认后
  删除所选历史；单选共用同一快捷键逻辑。操作复制稳定 ID，避免重连信号
  引发树重建后的悬垂指针；确认框返回后重新查找记录，不保留旧迭代器。

- 串口表单使用 ElaMultiSelectComboBox，批量确认的端口共用其余串口参数。
  SessionPage 逐个发布快照，MainWindow 收集后在模态窗口销毁后创建会话，
  避免循环中提前创建 QRhi 控件。热插拔刷新保留选择，历史编辑回填原端口；
  多选编辑时第一个端口替换原项，其余端口新建。真实多串口验收尚未执行。

- 后续串口重连不重复输出详细打开错误；`automaticReconnectAttemptStarted`
  驱动同一条黄色等待文本，每个重试间隔追加一个点，成功或关闭结束等待行。
  新建会话首次打开失败仍保留传输错误提示。

- 自动重连成功发布 `automaticReconnectSucceeded`，视图输出绿色成功提示；
  断开提示使用黄色、传输错误使用红色，均由终端 ANSI 调色板解析。
  `serialAutomaticReconnect` 同时验证首次/手动连接不发自动成功通知。

- 会话表单、SerialConfig、RuntimeConfig 和历史记录贯通 `reconnectSeconds`，
  非负整秒数，0 禁用；旧历史缺少该字段时按 0 处理。
- TerminalSession 负责断线/打开失败后的单次定时重试，复用既有重连入口；
  主动断开、关闭和换绑取消重试，手动重连后恢复自动重试策略。
- `SessionTests::serialAutomaticReconnect` 验证断线重试及主动断开/关闭取消；
  `automaticReconnectDisabledForZeroAndOtherProtocols` 验证禁用、协议隔离与
  连续打开失败后的恢复。真实串口拔插验收尚未执行。

### 串口 LF 自动回车兼容模式（2026-09-30）

`SerialConfig::lfImpliesCr` 默认为 false，表单提供可开启选项；历史记录
`transport.lfImpliesCr` 持久化该值，旧记录缺字段时按 false 恢复。
`TerminalView::attachTransport` 在传输启动前将模式作为 Parser 命令提交，
非串口传输传 false；`SessionFactory::createSerial` 同样设置自有 Core。
模式命令入队失败时，View 不接管 Transport、工厂不返回会话，避免会话配置
与实际解析模式不符。
接收字节不改写，libvterm 的 LF 控制字符处理在下移一行后按该独立状态
将光标列归零。VT/FF 与键盘 Enter 仍遵从原有 ANSI LNM 语义。
回归为 `TerminalCoreTests::lfImpliesCrChangesOnlyLfCursorBehavior`；真实串口
设备上的显示验收尚未执行。

## Windows 串口驱动接收队列修复（2026-10-11）

Windows 串口 RX 队列修复已在生产接入：每次打开请求 256 KiB 并查询实际
容量，容量不可核验时保留连接，经独立 warningOccurred 显示黄色提示。
重连与能力警告不会触发文件传输取消。策略、Session 转发与首次连接／重连
显示均有回归测试；共用接口变化后的 Windows Release CTest 为 23/23。
带事件循环发送线程的真实虚拟串口＋D3D11 双向、重开和 1 秒 GUI 停顿四项
验收完整。以下为随后完成的 I/O worker 隔离；证据和评估见
[固定串口行定位记录](../Serial_Fixed_Line_Diagnosis_2026-10-10.md)。

### 串口 I/O 与 GUI 解耦（2026-10-11）

QSerialPort 在 `nvterm-serial` 线程内创建及析构，GUI 仅保留 ITransport
门面。8 MiB 收件箱、1 MiB 写侧均有统计、停止和代际失效；最多一个
收件通知和控制唤醒，GUI 单次交付不超过 256 KiB，保留 SessionInputPump
唯一入口。底层写完成与软件入队分开记账，清写丢弃未提交字节，最多
1 KiB 已提交前缀排空后确认；文件传输取消预算随之扩展，屏障超时先
断开再释放独占。关闭回收不依赖 GUI 往返。

实际 COM1↔COM2、D3D11 下，固定 83 字节行在 RX 4 KiB、GUI 停顿
5 秒时完整；双向 8M 定速各 8 MiB 同样完整，停顿时各积累约 4 MB，
反向实际 RX 4 KiB。另验证 GUI 停顿期间 1 MiB 出站完成及 worker 回收。
此处限于虚拟串口与指定负载，不替代真实 UART、不同驱动和跨平台验收。
本轮主工程／压力夹具构建及校验器自检通过，Windows Release CTest
23/23（207.84 s），不据此清除其他机器和历史已知失败。

## 实施禁止项

- 禁止 TerminalView 继续拥有 pending Transport 字节；
- 禁止 TerminalSession、TerminalCore、Transport 保存 `TerminalView*`、`QWidget*`、Renderer 或 GPU 资源（依赖单向 UI→Session）；
- 禁止把 current Tab、Selection、View scroll position 等 UI 状态塞入 Session；
- 禁止 Transport 理解 ANSI、Cell 或 Renderer；
- 禁止密码、token、私钥口令写入 Profile、SessionStore 或日志，只允许保存 credentialRef；
- 禁止迟到 callback 操作已关闭或新 generation Session；
- 禁止隐藏/遮挡的 View 继续无意义地产生高频 GPU 帧；
- 禁止用阻塞 GUI 的连接、认证或关闭流程；
- 禁止不同 Transport 绕过 InputPump/Core 建立第二数据通路。

## 状态机

```mermaid
stateDiagram-v2
    [*] --> Created
    Created --> Connecting
    Connecting --> Running
    Connecting --> Failed
    Running --> Reconnecting
    Reconnecting --> Running
    Reconnecting --> Failed
    Running --> Closing
    Failed --> Closing
    Closing --> Closed
```

## 测试

反复创建/关闭、连接失败、断线重连、关闭时大输出、resize 风暴、部分写、多标签
（多 View × 各自 Session）并发输出、应用退出。增加：Session 关闭后 View 拆卸不
UAF、`detach()`+`resetForReuse()` 复用同一 Session 承接新连接、Profile 修改不
污染运行中 RuntimeConfig、Session restore metadata round-trip、Credential 不落盘
到 Profile/SessionStore 等测试。使用 sanitizer/平台诊断验证无 UAF、线程和句柄泄漏。

## 退出标准

Local/SSH/Serial/Telnet 共享同一数据通路；多标签会话互不阻塞；View 不保存
Transport 输入；每个 View 拥有并驱动一个 Session 的完整生命周期；Session/Core/
Transport 不反向依赖 UI 类型；隐藏/遮挡 View 不产生不必要高频 GPU 帧；Profile/
Session/Credential 分层持久化；restore 与 reconnect 语义分离；所有状态和错误
可观察；压力关闭可靠。


## 本地 Shell 启动目录

本地 Shell 会话表单提供“启动目录” `ElaLineEdit`。新建时默认填充当前用户家目录（由 `QDir::homePath()` 提供，Linux 和 Windows 均适用）；空值在 `LocalShellConfig::effectiveWorkingDirectory()` 中同样回退到家目录。用户输入会随 RuntimeConfig 持久化，并贯穿新建、编辑、快捷连接重连和 TerminalView 重启路径，最终由 Linux PTY / Windows ConPTY 使用。

回归覆盖 `novaterm_pty_tests::defaultWorkingDirectoryIsHome` 以及已有的自定义目录子进程测试。

<a id="sftp-upload-packet-20261109"></a>

## SFTP 上传大包与错误覆盖排查（2026-11-09）

用户在向 `root@192.168.10.1` 上传 one-kvm 安装包时遇到
`SFTP is disconnected or busy; please try again.`，截图同时保留之前的删除摘要。
只读终端观察发现曾生成 0 字节 `.novaterm-upload-*` 文件；板端诊断显示
OpenSSH 8.2p1、根目录剩余约 43 GB。`sshd -V` 在该版本不支持，但错误输出
包含版本信息；journalctl 只见登录记录，未提供该次 SFTP 拒绝原因。
运行版本为 0.2.134，PID 3880 的可执行文件与已安装文件 SHA-256 相同，
与工作区旧构建不同，未把源码构建冒充运行二进制。

**观察 → 假设 → 验证：** 临时文件已创建但无数据，重点检查首个 WRITE。
vendored libssh 的 `sftp_limits_use_default()` 曾把未协商的读写数据上限均
改为 256 KiB。OpenSSH 8.2 的整包上限为 256 KiB，且没有 limits 扩展；
WRITE 还有类型、请求 ID、handle、偏移和数据长度字段，不能把整包上限直接
用作数据长度。依据是 [OpenSSH 8.2 常量](https://github.com/openssh/openssh-portable/blob/V_8_2_P1/sftp-common.h)
及 [服务端处理](https://github.com/openssh/openssh-portable/blob/V_8_2_P1/sftp-server.c)。

新增 `tests/mcp/sftp_upload_packet_loopback.py`，通过 Paramiko SSH 通道转发到
真实本机 `/usr/lib/openssh/sftp-server -e -P limits`，核验 VERSION 不含 limits，
再使用生产 `SftpSession::uploadFile()` 上传 1 MiB + 137 字节并刷新目录。
修复前抓到 WRITE 长度 **262169**，服务端报 `bad message`，上传收到 EOF，
最终文件不存在且临时文件大小为 0。此为本机真实 OpenSSH 协议复现，
不是用户原始上传的数据包抓取，也不是 one-kvm 安装包实机复验。

另一个独立 UI 回归确认：worker 已将连接状态置为 false，但 GUI 尚未处理
`disconnected`；上传错误处理仍按旧 `_backendConnected` 发起刷新，队列拒绝
后发布第二条通用错误，覆盖上传失败原因。定向测试修复前为 2 pass / 1 fail，
实际错误数 2、预期 1。

修正范围：

- 未协商写入恢复上游 32 KiB；读取仍为 256 KiB，服务端 limits 协商路径保持。
  选择保守写入值兼容未声明能力的服务端，不为旧 OpenSSH 特判成 255 KiB。
- 上传批次继续/收尾同时核对后端真实连接；断线时跳过尚未发送条目，保留原始
  失败摘要，不向已断开的队列自动提交下一上传或目录刷新。
- 不自动重试失败上传或清除用户遗留文件，不更改安装包或板端 SSH 配置。

验证分轮记录：

- 初次回环在沙箱因 socket 权限被拒绝；首次宿主机测试有测试脚本
  `SubsystemHandler.server` 接口错误，修为 `get_server()` 后再取得上述真实 RED。
  两次环境/夹具失败均不作为生产缺陷证据。
- 修正后同一真实 OpenSSH 回环：uploaded=1、refreshed=1、errors=0，WRITE 最大
  32793 字节，源与目标逐字节一致，临时文件残留为空，服务端 stderr 为空。
- Release 主程序及两个 SFTP 测试目标构建成功；相关 CTest **2/2，15.53 秒**，
  UI QTest **34/34**，包括保留原始错误的新回归。未跑无关全套或其他平台。
- 日志保存在 `build/Release/tests/sftp-upload-20261109/`（不纳入 Git）；
  独立协议脚本未注册到默认 CTest，需要 Paramiko、本机 OpenSSH 和回环网络。
  复现命令：`python3 tests/mcp/sftp_upload_packet_loopback.py build/Release/bin/novaterm_sftp_session_safety_tests`。

板端另外提交了禁写模式 `sftp-server -R` 的协议诊断，随后 MCP 连接中断、
实例与 session/epoch 均改变；未取得结果、未重发，因此不计为板端复现通过。
本轮未安装/重启用户应用、未重新上传实际安装包、未提交/推送，版本仍为
0.2.134。工作区修复构建与当前用户运行实例的状态分开记录，B4 台账不变。

<a id="mainwindow-shutdown-core-20261109"></a>

## 主窗口退出期间 SSH 面板回调崩溃（2026-11-09）

用户随后提供 `/home/super/core`。文件时间为 2026-11-09 23:02:15，
大小 541052928 字节，来自已安装的 `/usr/lib/novaterm/bin/novaterm`。
从 core 自身保存的 ELF 映射页提取到 Build ID
`f298cda40151bee186bc859195b9d9012850ed85`，与安装程序一致；安装程序
SHA-256 为 `3847a10b9ca85d989c8a84d38bcadb3e610855b204528ec8653e49af04e7314f`。
这次二进制身份已核验，不能与此前初始化失败的 `sftp_free` core 混同。

主线程 SIGSEGV 的关键栈，从外到内为：

```text
Application::shutdown → MainWindow::~MainWindow
→ QWidget 析构 / 中央页面与 TerminalView、TerminalSession 清理
→ SshTransport::~SshTransport → QObject::destroyed
→ SshPanelStack<SftpPanel>::ensurePanelFor 的销毁回调
→ SftpPanel::refreshAvailability → windowTitleChanged
→ MainWindow::updateSftpDockTitle
→ DraggableDockWidget::updateTitleBarControls
→ QMainWindow::dockWidgetArea → Qt Widgets 内部崩溃
```

反汇编确认 `DraggableDockWidget` 返回地址紧跟 `dockWidgetArea()` 调用；
崩溃指令访问 `0x50(%rsi)`，其中 rsi=0x1e0。主窗口进入基类销毁后布局已拆除，
但中央页面下的 transport 随后才析构，标题转发还在调用 MainWindow 派生类槽。
此时 `_dockHost` 的 QPointer 尚非空，单纯非空检查不能证明主窗口布局有效。
这条栈解释的是退出崩溃，与上一节上传包超限是两个独立缺陷。

新增 `tests/ui/MainWindowShutdownProbe.cpp` 和独立运行器
`tests/ui/main_window_shutdown_probe.py`。运行器复用当前 Ninja 构建的生产对象，
替换入口并链接真实 MainWindow，使用临时配置和 offscreen 平台，不建立网络连接。
用中央页面拥有的 SshTransport 触发真实面板销毁链；先验证正常移除单个会话
会清掉对应面板和旧标题，再重新绑定并销毁主窗口。

验证分轮：

- 初版测试误直接访问 ElaWindow 的私有 `centralWidget()`，编译失败；改用
  QMainWindow 公共接口后才执行真实测试，编译失败不计为产品 RED。
- 修复前 SFTP、资源监控两个独立进程均退出 **-11**，最后输出为开始销毁主窗口。
- 在 `~MainWindow()` 保存布局后解除两个面板栈的 `windowTitleChanged` 转发，
  避免随后子对象析构再调用已退出生命周期的 MainWindow 槽。
- Release 主程序重建成功。同一专项两种面板均退出 **0**，确认 transport
  已析构、主窗口完成销毁。沙箱轮配置提交失败和无 Secret Service 警告分列保留；
  宿主机隔离复核 **2/2，stderr 为空**，正常单会话移除检查同样通过。
- 命令：`python3 tests/ui/main_window_shutdown_probe.py build/Release`，
  需要已构建的 Linux Ninja Release；此专项未注册默认 CTest。
  这轮未重复跑此前 2/2 SFTP CTest，不把两个轮次合并为一轮。

脱敏栈、构建及分轮输出保存在 `build/Release/tests/mainwindow-shutdown-20261109/`
（不纳入 Git）；原 core 大小和修改时间复核保持。未安装或重启用户实例，
未连接板卡、未提交/推送，版本仍为 0.2.134；前一节上传修复与用户无关文件保持。

<a id="sftp-review-fixes-20261110"></a>

## SFTP 审查四项确认缺陷修复（2026-11-10）

用户要求修复上一轮 qt-cpp-review 确认的四项缺陷。保留此前上传大包与主窗口
退出修复，不处理纯机械风格提示。未操作无关 `HDMI_RX_Test_Process.md`；
本轮开始时该文件未跟踪，收尾时已不在工作区，未尝试恢复或推断外部操作。

### 改动及行为

1. **名称/路径边界**：`SftpDirectoryListing.h` 提供共享文件名验证和下载子路径
   词法检查。协议 List、递归扫描、UI 入表及下载队列都拒绝路径分隔符、点目录、
   空名称和控制字符；wire 额外拒绝 UTF-8 解码无法往返的名称。Windows 额外拒绝
   设备名、驱动器/ADS 分隔符及尾点/尾空格等非法名称。发现异常时整次列表失败，
   不显示可下载的部分结果；本地路径检查只保证词法边界，不等于本地软链接隔离。
   Windows 对含本机非法 Unix 名称的目录采取整目录拒绝策略。
2. **固定源句柄最终复核**：`LocalFileReader::read()` 在 EOF 时也调用
   `verifyUnchanged()`；MCP 上传发布 guard 在远端复核后再次检查源文件。
   Linux 比较固定 fd 的身份、模式、链接数、大小、mtime/ctime，Windows 比较
   固定句柄快照。它不是内容摘要，也不能消除最后一次复核到发布之间的竞态；
   源文件其他写入者可信的边界保持。
3. **错误快照**：目录上传 WRITE/CLOSE/RENAME、脚本 WRITE 及普通上传 RENAME
   失败时先保存原始 SSH/SFTP 错误，再清理。即使 close/unlink 又改变 libssh
   错误状态，也不替换主因。清理仍是尽力而为，不承诺断线后临时文件已删除。
4. **扫描预算及停止**：普通浏览、递归下载及删除扫描的 READDIR 前后均检查停止。
   新预算为每次扫描最多16384条、累计路径字节8 MiB、单路径4096字节、递归深度64、
   30秒；超限明确失败，不开始基于不完整扫描的下载或删除。独立 browser 请求
   原有更小的条目预算及 truncated 语义保持。点目录条目也消耗数量/字节预算，
   但不增加真实递归深度；EOF 返回后及递归扫描成功收尾前也检查预算。
   预算检查不承诺在单次 libssh 阻塞 I/O 中立即中断；持续成功响应之间已有取消点。

### 真实失败及复测

| 轮次 | 结果与解释 |
|---|---|
| UI 原始 RED | 8种异常名称全部进入树列表，QTest 2 pass / 8 fail |
| Reader 原始 RED | 末块后增长、空文件增长、同长度改写均未拒绝，2 pass / 3 fail |
| 协议原始 RED | 本机 Paramiko SSH/SFTP 夹具11项全部失败：越界名称/超量列表被接受、递归超量后继续打开文件、停止标志未结束枚举、错误显示CLEANUP_FAILED而非PRIMARY_DENIED |
| 夹具修正 | 初次构建目标名错误、C++忽略nodiscard返回值、沙箱socket拒绝分别保留；CLOSE夹具改为真正返回拒绝，深度夹具设有限终点，两项复测仍RED，不把夹具错误算生产失败 |
| 第一轮 GREEN | UI10/10；协议11/11。Reader增长两项通过，同长度改写因同一时钟刻度元数据未变化仍失败；明确设置不同mtime后纳入后续相关CTest，不冒充内容哈希能力 |
| 第一轮相关 CTest | 4/4，18.44秒；此时两个新预算边界尚未修复 |
| 修复复核 RED | 深度恰好64且含点目录误拒绝；最后READDIR约31秒返回EOF被当成功；两项0/2 |
| 最终相关 CTest | `novaterm_mcp_local_file_io_tests`、`novaterm_mcp_serial_file_source_tests`、`novaterm_sftp_session_safety_tests`、`novaterm_sftp_panel_tests`：4/4，18.41秒 |
| 最终协议回归 | `sftp_review_loopback.py` 13/13；异常/超限明确失败，两种持续READDIR停止各约20ms，深度边界成功，延迟EOF拒绝，原始错误均保留 |
| 正常传输/删除 | 真实本机OpenSSH上传1 MiB+137字节、刷新目录、逐字节比较及临时文件检查通过；600文件递归删除和排队浏览通过，取消返回2ms、保留474文件及sentinel |

最终主程序及相关测试目标构建成功。新增三条错误/提示补齐中英文 TS，最后
Release 构建和 XML 解析检查通过；翻译后不重复业务测试，未拼接成全套成绩。

命令入口：

```bash
ctest --test-dir build/Release -R '^(novaterm_sftp_(session_safety|panel)_tests|novaterm_mcp_(local_file_io|serial_file_source)_tests)$' --output-on-failure
python3 tests/mcp/sftp_review_loopback.py build/Release/bin/novaterm_sftp_session_safety_tests
python3 tests/mcp/sftp_upload_packet_loopback.py build/Release/bin/novaterm_sftp_session_safety_tests
python3 tests/mcp/sftp_delete_loopback.py build/Release/bin/novaterm_sftp_session_safety_tests
```

协议脚本需 Paramiko 和本机回环，OpenSSH正常上传另需 `/usr/lib/openssh/sftp-server`；
使用临时目录，不连接设备，未注册默认 CTest。分轮日志保存于
`build/Release/tests/sftp-review-fixes-20261110/`，不纳入 Git。

三个原审查代理分别只读复核错误/验证、扫描预算及生命周期；扫描代理提出的
两处边界已补复现并整改，定向再次复核无新增高可信问题。`stopWorker` 同步销毁
重入、权限模态父对象销毁两个候选仍未发现实际生产触发，不据此添加防御代码。
本轮未安装、重启用户应用、连接板卡、执行one-kvm实机上传或提交推送；
Windows/macOS未实测，版本0.2.134保持，B4工具台账不变。

### 打包安装追加（2026-11-10）

用户随后要求打包安装。确认 Release 主程序目标无需再编译后，执行：

```bash
cpack --config build/Release/CPackConfig.cmake -G 'DEB;ZIP' -B build/packages/20261110-sftp-fixes
pkexec /usr/bin/dpkg -i /home/super/Documents/qt_app/NovaTerm/build/packages/20261110-sftp-fixes/novaterm-0.2.134-linux-x64.deb
```

DEB/ZIP生成成功，版本仍0.2.134、架构amd64，同版本重装；此前旧包保留。
ZIP完整性检查通过，DEB与ZIP主程序逐字节一致，包内helper、SQLite、XCB、
输入法和平台主题插件齐全。首次ZIP载荷核对脚本误按DEB的`usr/`前缀定位，
返回StopIteration；按实际ZIP根目录结构定位后核对通过，不是包损坏。

- DEB SHA-256：`60170e5e6967beb5e53c2c362e056f5954c866d1f16fae63336753e6f03b2dfa`
- ZIP SHA-256：`05ab37e6ab057c17ecbeb13e7f9e2fcc71c4aa5fef5464181577914b9313cc65`
- 安装后状态：`novaterm 0.2.134 install ok installed`，`dpkg --verify novaterm`无输出。
- 安装程序与DEB载荷SHA-256均为
  `bead0b735e18c12299bb28e22879ef69f23cbc1545e11370563031b604a3f122`。
  构建/载荷Build ID同为`e85ec4593db9386252ab7e8de92828dfc13385ce`；构建文件哈希
  与安装载荷不同，已核对部署时RUNPATH从构建目录改为`$ORIGIN/../lib`，不宣称
  构建文件与安装文件逐字节相同。

宿主机安装后核对无运行中的NovaTerm进程，未启动应用；下次启动加载新载荷。
本阶段未重跑业务或板卡测试、未提交推送；前述测试仍属于各自修复验证轮次。

## P8.6 Session 级终端输入与文件传输边界

现行 `TerminalSession` 组合 `SessionInputArbiter`、`InteractiveStreamFramer`、
`SessionCommandCoordinator` 与 `SessionTerminalController`。Coordinator 仅维护提示符候选、
静默窗和就绪证据；Controller 负责当前终端的输入、控制权及命令状态。
用户输入代际改变时，提示符就绪证据立即失效；活动 MCP Lease 被抢占时先使
尚未提交的 MCP 输入失效，再写入用户字节。MCP 命令和任务经 Core 编码、Arbiter 与原 Transport
提交，入站仍走唯一 `SessionInputPump` 与 `TerminalCore`，不得新增输入或读取旁路。

`SessionDirectory` 不拥有 Session；`targetFingerprintFor()` 从当前会话与活动 Transport
直接计算目标指纹，McpAccess 凭据绑定复用同一核验入口。旧 `SessionCommandFacade`、
命令 Executor 与 `ISessionScriptProvider` 已删除，不再为查询身份创建执行器或安装脚本后端。

SFTP 文件上传下载继续复用原 `SftpSession` 队列与 worker，以及固定句柄的安全本地文件后端。
旧 `uploadBytes`、`cancelUpload`、`uploadBytesFinished` 和专属脚本字节发布流程已删除。
文件传输与随后执行分别受理；文件发布不自动注入命令，后续执行须使用当前连接的终端输入授权。
旧诊断使用的有界 SSH exec 接口已删除，P7 系统资源监控的只读辅助通道独立保留。

## 2026-10-07：P9 串口文件传输接线

Session 按需拥有 `SerialFileTransferController`。现有 InputPump 分流活动
X/Y/Z 协议字节，不另接 readyRead、不把文件载荷送入 VT/交互标记解析；
InputArbiter 的准备/活动 Lease 与 MCP 互斥。旧 Core 输出和串口待写排空后
才启动协议独占，普通输入与 Core 自动应答统一受门禁。

SerialTransport 新增有界部分写、pending 查询和取消输出清理，保持字节层。
控制器驱动独立协议与单任务 `nvterm-file` 文件线程，消息按代际失效，
stopPump 在暂停入口后终止旧任务；关闭/重连不继续旧传输，GUI 不等待文件。
成功的尾随文本返回原泵。用户/对端取消发送协议 CAN，保留 Session Running；
文件/协议错误仍有限发送 CAN 后走 Session 断开路径。

终端右键以“串口文件传输”打开非模态 Ela 窗口，协议和方向在窗口选择。
Linux Session、串口门面和 UI 专项通过，真实 QSerialPort/raw PTY 通路由
`SessionTests::realSerialSessionUsesExistingPumpForFileTransfer` 覆盖。
Windows 取消发布竞争用例有已知失败；macOS/真实 UART 文件验收待补。
实现、预算、停止策略与证据见 [P9](P9_File_Transfer_Protocols.md)。
本增量不改变 P6 其余未完成项的阶段状态。
