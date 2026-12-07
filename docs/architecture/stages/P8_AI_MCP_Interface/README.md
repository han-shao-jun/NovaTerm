# 外部 Agent 的 SSH/UART MCP 终端工具

主线由本地外部 Agent 负责编码、编译和部署，通过 NovaTerm MCP 操作已连接的 SSH/UART 终端并观察反馈；NovaTerm 只提供明确授权的工具，不内置 Agent、不托管模型、不编排开发流程。

现行接口为 **20 个工具**，所有 AI 客户端共用统一 Bearer 令牌与授权主体，仅暴露已连接会话（保存目标四工具与旧诊断/命令/脚本四工具均已退役）。每个新就绪连接默认开启读取、文件传输、完整输入、托管提权选择和清空五项权限，用户可逐项撤销；另有默认关闭的“宽松权限”。Windows 与 Linux 安全本地文件读写后端已实现，macOS 文件后端与 B4 真机验收仍未完成，托管提权适配器保持不可用。范围见 [软件收口账本](08_Software_Closeout.md)，历史验证见 [验收档案](records/README.md)。

UART发送复用原Controller、worker、唯一输入泵和协议owner，使用直接本地文件路径和上传确认。调用方独立准备接收端；同主体空闲输入控制可自动衔接；工具不自动rz、不抢占人工传输。protocolCompleted与fileConfirmed分别表示协议结束与单文件确认，ZSKIP不是送达；remotePublication始终unknown、contentVerified始终false。按真实大小/波特率计算总期限，超预算在首个协议字节前拒绝。

SFTP上传和下载直接使用本地、远端完整文件路径；上传首次确认后可记忆，下载无需上传确认；overwrite可选、默认false，true只授权可信目录中的目标路径替换，不承诺CAS，本地pinPath也未检查目录ACL/owner。下载的发布与临时文件事实仍指本地，contentVerified=false。托管提权保持unavailable且不作为闭环前置。软件范围见[收口账本](08_Software_Closeout.md)，历史证据见[验收档案](records/README.md)。

## 阅读顺序

| 文档 | 职责 |
| --- | --- |
| [总体架构](00_Overall_Architecture.md) | 目标、分工、唯一数据通路、所有权和兼容边界 |
| [现行契约](02_Current_MCP_Contract.md) | 当前二十工具、直接路径/上传确认记忆、精确字段与有限预算 |
| [闭环缺口与证据](03_Gaps_and_Evidence.md) | 当前软件缺口与待验场景；历史静态盘点按日期追溯 |
| [游标与清空](04_Cursor_Observation_and_Clear.md) | 日志位置/分页/失效与清空事务语义 |
| [Agent使用流程](05_Agent_Workflow.md) | 从目标确认到部署、观察、重试和结果判断 |
| [等待、任务、传输与连接](06_Terminal_Workflow_Extensions.md) | 各工具分工，SFTP/UART交付与独立接收准备边界 |
| [实施顺序与验收](01_Phases_and_Acceptance.md) | B0～B4工作项、测试选择和退出条件 |
| [B4 测试工作台](B4_Test_Report.html) | 清单与结果统一主记录：87条有效用例、准备与收口检查、20工具映射、历史证据；支持组合筛选、步骤展开、双向跳转和打印，B4未完成 |
| [软件收口账本](08_Software_Closeout.md) | 当前阶段、剩余软件任务与B4用户验收分工 |
| [验收档案](records/README.md) | 日期、平台、命令、失败和限制；不作为新方案 |

测试工作台单文件离线可用，清单及结果已合并，旧两份Markdown不再维护。维护数据位于HTML的 `b4-data` JSON块（`schemaVersion: 1`）；页面布局由 `scripts/export_b4_report.py` 重绘，需Python-Markdown。普通阅读直接打开HTML，无需运行脚本。

更新记录时，先运行 `python3 scripts/export_b4_report.py --export-data /tmp/b4-data.json` 导出临时数据，编辑后运行 `python3 scripts/export_b4_report.py --data /tmp/b4-data.json` 写回HTML。无参数运行只从HTML现有数据重新生成页面，不依赖已删除文档，也不另存一份持久结果文件。

数据字段：`checklist.cases` 保存编号、标题、所属节、操作和判据；`checklist.sections/tools` 保存准备说明和工具映射；`results.cases` 保存状态、已测范围、事实、缺口和记录引用；`results.runs/evidence/issues/references` 保存轮次、证据、问题及跳转；`overview` 保存当前摘要。详细轮次追加到 `results.historyMarkdown`，`results.migrationSnapshotMarkdown` 仅为迁入时的历史快照，不改写为新成绩。

## 范围与边界

提供显式目标、屏幕观察、终端缓存增量读取、文本/按键输入、有界文本条件等待、长任务事实、可选清空与直接路径文件交付。SFTP与UART各自复用已有后端；查询不执行、上传/下载不运行文件、取消不自动证明远端回滚。

不建设聊天侧栏、模型宿主/压缩/规划循环、自动诊断平台、自动烧录平台或任意设备扫描。已有录制、历史搜索和证据能力独立保留；启用MCP后已有录制可读取和搜索，录制仍须手动开启，实时缓存观察不依赖录制。

sinceToken/nextToken的观察分支与日志位置游标各自使用；recentOutput是有过滤与去重的摘要。UART静默、命令完成、文件确认和板上测试成功分别判断。连接须由用户在本机建立；新就绪连接默认开启会话权限，同连接人工撤权不会被刷新恢复。

现行 20 工具目录与 Schema 在 [02](02_Current_MCP_Contract.md) 和测试 fixture 中维护；已退役的旧方案与工具不再作为入口。全项目约束以 [统一架构](../../../ARCHITECTURE.md) 为准，精确行为以 [02](02_Current_MCP_Contract.md) 和当前源码为准。

B4台账仅收录模拟实际用户或Agent使用MCP工具的测试；代码级夹具、单元/集成测试、审查、构建和消毒器结果另见[工程验证记录](records/MCP_Engineering_Verification_2026-10-31.md)。
