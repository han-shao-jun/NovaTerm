# 开发调试闭环：现状、缺口与证据

当前 MCP 接口为 **20 个工具**，所有客户端共用统一令牌与授权主体，仅暴露已连接会话及已有录制；Windows 与 Linux 安全本地文件读写后端已实现，macOS 文件后端未实现，托管提权适配器保持不可用，B4 真机/真实客户端/性能验收仍待用户执行。

精确契约以 [02](02_Current_MCP_Contract.md) 和源码为准，软件收口与历史验证见 [08](08_Software_Closeout.md) 与 [验收档案](records/README.md)。

## 1. 已具备能力

| 能力 | 当前实现 | 边界 |
| --- | --- | --- |
| 本地外部 Agent 接入 | 进程内 Streamable HTTP、统一 Bearer 与五项默认会话权限 + 可选宽松权限；[02](02_Current_MCP_Contract.md) | 应用和目标 Session 必须已存在；工具发现不等于工具可用 |
| 选择 SSH/UART | `SessionDirectory`、显式 `sessionId`/`epoch`、权限与 `availability` | 不按活动标签隐式选目标，不自动建连（保存目标四工具已退役） |
| 屏幕观察与日志游标 | `read_context` 分离默认观察投影与 `source=log` 稳定历史分页（保留真实重复行、`oldest`/`tail`、UTF-8 分页、淘汰缺口） | 摘要投影仍有过滤与上限；日志仅消费已提交历史，未换行提示仍看屏幕观察 |
| 独立清空事务 | `novaterm_clear_terminal`（独立授权、Parser 队列字节屏障、统一缓存代际失效旧游标/投影/capture） | 仅清空本地终端缓存，不发远端命令，不删除独立录制 |
| 终端输入与长任务 | `interact_terminal`、`wait_text`、`start_task`/`query_task`/`stop_task`，复用 `SessionTerminalController`/`TerminalInteraction`/`TerminalTasks` | 默认省略 `inputToken`（直接准入，显式旧令牌仍严格校验）；旧诊断/命令/脚本工具及 `CommandRuntime` 已删除 |
| 文件交付 | `upload_file`/`download_file`/`query_transfer`/`cancel_transfer`（SFTP，支持可选 `overwrite`）与 `upload_serial_file`/`query_serial_transfer`/`cancel_serial_transfer`（UART/ZMODEM） | 直接路径 + 首次上传确认记忆；Windows/Linux 本地安全读写已实现，macOS 未实现；覆盖非 CAS，不自动执行或烧录 |
| 离线历史读取与搜索 | `list_captures`、`read_history`、`search_history` | 启用统一 MCP 后可直接读搜已有录制；录制仍手动启停 |

## 2. 尚未完成或需持续守住的缺口与边界

| ID | 类型 | 事实与边界 | 下一步 / 验收要求 |
| --- | --- | --- | --- |
| G07 | 运行边界 | UART 静默不是成功：旧 `allowIdleCompletion` 已删，`SessionCommandCoordinator` 仅维护提示符证据，UART 原始任务静默不合成 `exitCode=0` | 对迟发错误、静默长任务做设备验收 |
| G08 | 运行边界 | SSH/UART 原始输入位置不可盲猜：`command` 要求就绪，但原始 `text`/`key` 仍可能作用于 TUI、密码提示或未提交命令 | 输入前先观察终端状态，不盲发探测 Enter/Ctrl+C |
| G09 | 运行边界 | 断连与同链路重启：重连会推进 `epoch`，但板子重启可能保持 UART 链路（Linux ↔ U-Boot） | 由用户明确配对，Agent 核对启动/固件标识；不按标题自动配对 |
| G10 | 运行边界 | 长任务与取消：单次 `waitMs` 上限 30 秒；取消等待不发 Ctrl+C，停止请求不保证远端进程已停 | 长任务通过 `query_task`/多次有界等待延续；未知结果不换 `operationId` 重放 |
| G12 / B4 | **未完成验收** | 真实 SSH、UART 启动、双通道重启、文件传输、真实客户端审批及持续高输出性能尚未完成 B4 实机验收 | 按 [B4 测试工作台](B4_Test_Report.html#checklist) 逐项实机验收；软件/替身成绩不充当 B4 证据 |
| 平台缺口 | **未实现代码** | `src/mcp/files/LocalFileAccess.cpp` 已实现 Windows 与 Linux 安全本地读写，**macOS 本地文件后端仍返回 `UnsupportedPlatform`**；Linux 真实设备 SFTP 下载/文件系统组合仍待实机验收 | 后续单独实现 macOS 后端并补真机验收 |
| 托管提权 | **未实现适配器** | 权限开关与凭据存储元数据已就位，但可信认证适配器为空，调用 `novaterm_request_elevation` 保持返回 `ELEVATION_ADAPTER_UNAVAILABLE` | 非当前闭环前置；不绕过适配器直接读取或代填密码 |

## 3. 已收口的历史缺口索引

以下原静态盘点项已在软件层面完成实现与回归（历史过程见 [验收档案](records/README.md)）：

- **G01～G03 / G06（日志与屏幕分离）**：B1 已通过 `read_context(source=log)` 实现稳定历史位置、真实重复行、UTF-8 分页与缺口报告，与屏幕观察显式分离。
- **G04～G05（清空事务与代际失效）**：B2 已通过 `novaterm_clear_terminal`、Parser 队列屏障与统一缓存代际实现。
- **G11（说明一致性）**：两代握手共用 `agentInstructions()`，与 20 工具目录及 `a1_action`/`a2_target`/`a3_content` 英文必填字段对齐。
- **G13（基线清理）**：未发布 P4 工具、旧诊断/命令/脚本四工具及无消费者原型已删除。
- **G14～G16（等待、长任务与文件交付）**：B3a/B3b 已实现 `wait_text`、`start_task`/`query_task`/`stop_task`、SFTP 上传/下载（含显式 `overwrite`）与 UART/ZMODEM 发送；真机验收归入 G12/B4。
- **G17（目标连接）**：保存目标四工具已退役，现行契约固定为“用户本机建连，MCP 仅操作已连接会话”。

## 4. 不纳入当前闭环的范围

- 不在 NovaTerm 内建设聊天 UI、模型宿主、自动诊断/烧录编排平台或任意设备扫描。
- MCP 串口文件接收、递归目录同步、新增传输协议及自动烧录不属于当前范围。
- 不保证毫秒级 U-Boot 短倒计时抢键或远程电源/JTAG 控制。

## 5. 证据使用规则

测试名称仅表示存在对应断言，不代表当前版本已实跑通过；代码级夹具、替身测试、真机设备、跨平台与性能分别记录，不互相替代。具体验收映射见 [01](01_Phases_and_Acceptance.md)。
