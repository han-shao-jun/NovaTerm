# NovaTerm 统一架构设计

2026-11-04 MCP工作区更新（0.2.132收口）：终端交互、任务启动及提权请求默认省略inputToken。Service在客户端审批后的请求到达点捕获内部保护凭据，原样传到最终准入，业务判重先于旧序号校验；任务身份仍取原请求。公共入口按值保存请求/上下文/凭据，防止同步释放回调使调用方参数失效。新路径不绑定审批前观察，显式旧令牌仍严格校验。全20工具要求1_action/2_target/3_content，固定操作名由schema核验，目标/内容仍是调用方摘要，不进入业务DTO/授权/判重。见[直接准入记录](architecture/stages/P8_AI_MCP_Interface/records/Direct_Input_Admission_2026-11-04.md)与[中文提示记录](architecture/stages/P8_AI_MCP_Interface/records/Required_Approval_Presentation_2026-11-04.md)。


2026-10-30 工作区精简：当前20工具，目录/串口目标预授权与独立文件授权窗口退役；文件直接指定路径，上传首次由工具返回确认要求，外部Agent向用户询问一次并自动携确认凭据续调，本机按源路径/目标/覆盖意图记忆。历史统一接入后可直接读搜，无逐条授权。仍复用原Session文件owner和固定句柄I/O；旧连接/身份与幂等/取消事实保持。下文旧文件授权描述属历史设计，以[现行契约](architecture/stages/P8_AI_MCP_Interface/02_Current_MCP_Contract.md)为准。

2026-10-29 工作区 MCP 接入调整：所有 AI 使用单一令牌及统一授权主体；旧多客户端状态升级为 version=2，旧令牌失效。默认开启当前及新就绪连接的读取、输入、提权选择与清空，同连接人工撤销保留；MCP 不再暴露或打开保存的连接配置，目录列出获准读取的在线会话及保留终端缓存的断开会话，后者仅可读取滚动日志。内部身份/连接代际与文件、历史独立授权保持。范围及验证见 [统一接入记录](architecture/MCP_Shared_Access_2026-10-29.md)。

2026-10-28 MCP现行源码为三十工具，SFTP上传/下载显式覆盖阶段Windows软件回归已完成，B4仍待用户验收，本轮按Windows交付，B4仍未验收。`FileTransfers`统一持有上传/下载的有界授权、幂等与结果事实；两方向复用终端SftpPanel原SftpSession队列/worker，下载在原worker读取远端固定源句柄并交给安全LocalFileWriter分块写入及按显式意图发布；默认不覆盖，true只授权可信目录中的目标路径替换，不承诺CAS，不增加连接、线程或执行器。`SerialFileTransfers`只在GUI线程持有有界的授权、幂等索引与结果事实；原Session持有的`SerialFileTransferController`继续管理协议操作，原`TransferFileWorker`独占打开、随机读取与销毁固定句柄文件源。接收字节仍经唯一输入泵，出站仍经原lease/协议owner；SerialIoState在原队列锁内复核捕获的I/O代际，旧payload、取消CAN和清队列不能作用于新连接。

UART发送同时复核独立本地read资源和UART target授权，调用方独立准备接收端并显式release已有MCP输入lease，不自动rz、不抢占。SFTP上传需要local.read+remote.write，下载需要local.write+remote.read；终端权限不推导文件权限，下载的published/publication/temporary仅指本地目标与本次临时文件，contentVerified保持false。Core与串口生产库不依赖MCP文件I/O。本地pinPath不检查目录ACL/owner，可信写入者是调用方前提；目标快照/最终复核与rename之间仍有竞争窗口。Windows关闭目标检查句柄后以原parent执行NtSetInformationFile替换，不删除目标再rename、不清目标readonly、不复制旧ACL/执行位。Linux/macOS安全文件后端尚未实现，B4由用户实测；托管提权保留unavailable，不作为本轮闭环前置。

当前字段与边界见[现行契约](architecture/stages/P8_AI_MCP_Interface/02_Current_MCP_Contract.md)，本阶段进度见[覆盖记录](architecture/stages/P8_AI_MCP_Interface/records/B3b_File_Overwrite_2026-10-28.md)，下载历史证据见[下载记录](architecture/stages/P8_AI_MCP_Interface/records/B3b_Sftp_Download_2026-10-28.md)，UART既有边界与历史验证见[发送记录](architecture/stages/P8_AI_MCP_Interface/records/B3b_Uart_Send_2026-10-28.md)。既往终端、连接、文件授权和SFTP子批统一见[验收档案](architecture/stages/P8_AI_MCP_Interface/records/README.md)，不从历史工具数量或成绩推断当前版本验收。

资源共享继续由Application独立持有授权/查询/证据服务，MCP负责协议与可信身份；独立导入文件不随MCP关闭删除，见[资源边界记录](https://gitee.com/han-shao-jun/NovaTerm/blob/411ec15c36aa5ac56fddb204761fae830f785947/docs/architecture/stages/P8_AI_MCP_Interface/records/P3_Architecture_Fixes_2026-10-24.md)。

NovaTerm 的统一架构文档集中在本文件；文档索引、配置与主题、渲染架构、路线图及阶段实施说明仍位于 [architecture/README.md](architecture/README.md)。

本文件合并自原 `docs/ARCHITECTURE.md`、`docs/architecture/NovaTerm_Architecture.md` 和 `docs/01_Architecture.md`，完整保留三者内容。

该文档集包含：

- 当前实现与目标架构；
- 分层、数据流、线程、所有权、生命周期和背压设计；
- Profile、Session、配置和主题系统；
- QRhi 增量渲染与 Glyph/GPU 管线；
- P0～P9 路线图及每个阶段的独立实施文档。

`docs/` 中原有的设计和 P0～P3 实施记录继续作为历史资料保留；发生冲突时，以本文件、`docs/architecture/` 配套文档和当前源码为准。

2026-10-25 目录边界：内存历史/LZ4、持久录制与离线查询已经分置 `src/history/`、`src/recording/`、`src/historysearch/`；MCP/应用可引用各模块。三构建目标、类型名与持久格式保持，具体录制源端口适配位于 resources 组合边界。见 [本轮目录重构](architecture/History_Module_Layout_2026-10-25.md)。

## 1. 愿景与范围

NovaTerm 是基于 Qt 6、libvterm 和 QRhi 的跨平台 GPU 终端。核心目标是：协议解析与 UI 解耦、不同 Transport 共享同一数据通路、持续高输出下 UI 可响应、增量 GPU 渲染、百万行可控 Scrollback。

本文同时描述三类内容：

- **当前实现**：P0～P5 已完成；P5 已完成 Linux Vulkan/OpenGL、Windows D3D11/D3D12 与 Windows 30 分钟长稳验收，macOS Metal 和真实高刷硬件仍待补充；
- **近期目标**：P6；
- **P7**：系统资源查询，SSH 远端资源监控面板与系统信息窗口已作为内置功能落地；
- **P8**：AI MCP（Model Context Protocol）接口，提供 Session 只读上下文与独立授权的终端操作。
  [MCP当前接口契约](architecture/stages/P8_AI_MCP_Interface/02_Current_MCP_Contract.md)记录进程内 Streamable HTTP、
  已连接会话的读取、终端交互、任务和文件传输；会话操作授权包括读取、完整输入、
  托管提权与清空四项，新就绪连接默认开启，用户可逐项撤销。凭据读取不向 MCP 开放，托管提权适配器尚不可用。
  另有默认关闭的宽松权限，复用绑定/行版本授权事务，通过会话列表的 `permissions.relaxedPermissions`
  和共享 `Server.instructions` 表达普通命令的持续授权。`relaxedAdmission=true` 要求在原有终端输入链路
  复核该权限。Codex 可通过 `PermissionRequest` hook 按客户端策略放行，并在本次会话显示工具记录。
  首期功能及 Windows 功能验证已完成；跨平台和完整性能验收状态见阶段文档。

P9 的 XMODEM/YMODEM/ZMODEM 独立协议库已落地于 `src/filetransfer/`。
协议引擎只消费字节、单调时钟和宿主文件结果，输出有界字节与异步文件动作，
不依赖 Qt、终端解析或 Transport。Linux 验证记录与平台缺口见
[P9 阶段文档](architecture/stages/P9_File_Transfer_Protocols.md)；
三个协议先独立验证，再通过 `src/session/transfer/` 的 Qt 门面接入串口。
主程序链接 `novaterm_serial_transfer`；Session 管理控制器和文件任务的生命周期，
唯一 InputPump 分流协议字节，InputArbiter 独占出站；UI 只负责手动传输窗口。

## 2. 架构原则

1. Parser 单写，Renderer 和 Search 只读。
2. libvterm 类型只能存在于 VTAdapter 实现边界。
3. 核心层（`src/core/`）不依赖任何 UI 框架。Qt 类型（QObject/信号槽、QString、
   QByteArray、QVector、QKeyEvent、QRegularExpression 等）只能出现在 `src/coreqt/`
   门面层及以上；核心层用标准库等价物（std::string(UTF-8)、std::vector、
   std::mutex、ByteView、NovaTerm::Key 等）。目标是核心可在无 Qt 环境编译、
   测试、复用，为替换 UI 框架留出空间。
4. Transport 只处理字节和连接状态，不理解终端 Cell。
5. Renderer 不理解 ANSI、SSH 或配置文件格式。
6. 所有跨线程队列必须有上限、统计和停止语义。
7. 通过不可变快照或版本化共享数据跨线程，不共享无保护可变对象。
8. 先建立正确性测试和基线，再优化。
9. UI Theme、Terminal Scheme 和 Font Config 分离。
10. Session 是运行期资源和生命周期边界，Profile 是创建模板。
11. 每个阶段保持可构建、可测试、可回退定位。

## 3. 系统分层

```mermaid
flowchart TB
    UI[UI Layer<br/>MainWindow / Tabs / Settings / TerminalView]
    APP[Application Services<br/>Config / Profile / Theme / SessionFactory]
    SES[TerminalSession<br/>生命周期与流控]
    TR[ITransport<br/>PTY / SSH / Serial / Telnet]
    CORE[Terminal Core<br/>ByteQueue / Parser Worker / VTAdapter]
    MODEL[Terminal Model<br/>ScreenBuffer / Scrollback / Snapshot]
    RS[Render Support<br/>RenderScheduler / RenderCommandBuffer]
    GPU[QRhi Renderer<br/>Glyph / Buffer / Pipeline]
    OS[OS & Runtime<br/>PTY / ConPTY / Socket / Serial / GPU]

    UI --> APP
    APP --> SES
    SES --> TR
    SES --> CORE
    TR --> OS
    TR -->|bytes| CORE
    CORE --> MODEL
    MODEL -->|snapshot + dirty| RS
    RS --> GPU
    GPU --> OS
```

### 3.1 UI Layer

主窗口标题栏在 Logo 右侧首先放置“＋”新建连接入口，其后平铺 SFTP、系统资源、
设置、AI MCP、历史录制和关于图标；面板图标与 Dock 显隐状态同步。
功能图标使用 Ela 控件及主题绘制，仅使用 Ela 悬停提示并支持语言切换，点击区域不参与窗口拖拽。

历史会话树支持 Ctrl 多选、Shift 点击选择两端及中间会话，以及单选/多选的
Enter/小键盘 Enter 重连、Delete 删除。范围选择使用 Qt ExtendedSelection，
分组标题不可选中，只操作范围内的会话叶子。
选中会话使用主题强调色的半透明底色（深色 alpha 56、浅色 alpha 45），
与灰色悬停底色区分；标题、详情文字和焦点边框保持原样。
批量重连按面板分组与叶子的显示顺序执行，先复制稳定会话 ID，避免同步
更新历史重建树后使用失效条目。批量删除统一显示会话列表并确认一次，
确认后重新按 ID 查找、删除凭据与历史，最后统一保存并重建树。

会话配置窗口的确认/取消按钮固定在页面底部，不放入滚动内容；右侧四种协议
表单分别使用独立滚动区域，内容过长时仅滚动表单，左侧类型切换和底部操作保持可见。
串口会话表单使用 ElaMultiSelectComboBox 选择多个端口，一次确认生成每个
端口的独立 SerialConfig 快照，波特率、帧格式、流控、重连间隔与标签共用。
系统端口刷新保留已选端口（包含暂时离线的端口），历史编辑回填原端口。
MainWindow 在模态对话框销毁后逐个记录历史并创建终端；编辑已有会话时，
第一个所选端口替换原会话，其余端口新建会话。

负责窗口、标签、设置、输入事件、选择和用户反馈。UI 不解析 ANSI，不持有 libvterm，不实现 Transport 缓冲策略。每个终端标签的 `TerminalView` 拥有并驱动一个 `TerminalSession`（1 View : 1 Session），Session 内聚合 Core、Transport 与 InputPump；竞争窗口中的未入队输入由 `SessionInputPump` 暂存，不由 `TerminalView` 保存。

设置弹窗使用 ElaDialog 自动保留的标题栏空间，外层布局不再重复添加上边距。
设置页自身顶部留 8 px，内容布局直接从语言分组开始，不再叠加额外的 30 px
空白。程序主题与终端外观仍为两个独立设置入口。
设置页的「应用」分组保留窗口绘制模式、窗口特效和页面切换模式，不再提供
用户卡片显示开关或导航栏显示模式选项。

终端标签宽度按当前字体完整容纳 `192.168.10.100`，更长标题由 ElaTabBar 在右侧
显示省略号，完整文本保留在 Tooltip。同一 SSH 主机或基础别名打开多个标签时，按
现有标签名去重并依次追加 `:2`、`:3` 后缀（仅作用于显示名与工具面板/MCP 标题，
不改变已保存的会话配置别名）。每个标签的关闭按钮左侧有一个 22×22 Ela
连接动作：Running 时显示断开，Failed 且可重连时显示重连，连接/重连/关闭过渡态
隐藏。主动断开只关闭传输链路并保留 Transport 附加关系，后续仍走 Session 的
`reconnect()`，UI 不直接操作 Transport。
SSH 主动断开立即使旧代回调失效，已连接时同步发布一次断开通知，恢复标签和 Enter
重连入口。关闭标签不等待 SSH 工作线程退出；同一 Transport 的重连请求在旧线程退出后启动。

终端鼠标中键点击与右键菜单“粘贴”共用系统剪贴板入口，仍经 Core 的粘贴编码
和 Session 输入通路发送。中键按下时粘贴一次，释放事件只消费，不向远端上报。
终端活动屏幕中的 `http://`、`https://` 或 `www.` 网络链接支持 Ctrl+左键打开；
由系统默认浏览器处理。回看历史（滚动偏移非 0）时不识别链接，Ctrl+左键按普通选择处理。
启用 VT 鼠标跟踪或按住 Shift 时，鼠标跟踪/本地选择优先；
链接按下后拖过系统阈值转为普通文本连选；键盘/IME/粘贴输入、左键新手势及主屏与
备用屏切换会清除旧选区。右键保留选区，以便上下文菜单复制。

终端右键菜单在“清除滚动回显”后提供“全部清除”和“选中全部”。
菜单各动作统一使用 Ela 图标：查找为放大镜、全部清除为宽扫帚、选中全部为
勾选方框；复制、粘贴、缩放及清除滚动回显保留原有图标。
全部清除经 Core 的有界 Parser 命令队列，在此前已提交字节解析完成后清空
当前屏幕和历史、归位光标；保留连接与终端模式，不向远端发送清屏命令，同时
取消未完成的控制序列。备用屏中仅清空活动屏幕及历史，不改动隐藏的主屏。
清除接口返回命令是否成功入队。队列拒绝时 UI 保留选区和搜索状态，显示
“全部清除失败”的警告，用户可稍后重试；不扩大队列或自动无限重试。
全选由 Renderer 建立覆盖历史显示行和活动屏幕的本地选区，沿用已有复制入口
和软换行拼接；备用屏只选择当前屏幕。历史布局尚未就绪时沿用异步分批重排。
终端右侧 Ela 滚动条宽度为 16 个逻辑像素（原为 10），收起及悬停时的滑块
宽度同步增加；其他页面保留 Ela 默认宽度。

快速连接侧栏保持按连接类型分组，使用无内框的单列树：分组为文件夹图标与标题，会话为设备图标、名称和次要连接信息两行。会话名称与分组标题文字左对齐，分组位置不变；叶子条目收回额外层级缩进及图标宽度差。委托按字体度量计算行高（分组至少 28、会话至少 38 个逻辑像素，文字高度外保留 5 像素余量；会话字号为 10 逻辑像素，度量与绘制一致），长文本省略并通过悬停显示完整内容。名称/主机搜索忽略大小写，隐藏无匹配分组并显示无结果提示，不修改历史记录。展开时左右边距各 8，控件间隔 8；折叠后保留 40 像素侧栏。新建按钮使用局部紫色强调，列表颜色跟随深浅主题，保留键盘焦点、双击重连与右键编辑/删除。

SFTP 文件列表使用紧凑行高 24 个逻辑像素，减少图标上下留白；表头高度与文字、
图标大小保持不变。
SFTP 下载的保存对话框只选择目标路径，不弹系统覆盖确认；覆盖由下载队列统一
提示一次，单文件、双击下载和多选下载共用该确认入口，取消后不启动该批下载。
SFTP 使用独立于终端的 SSH 连接，空闲保活间隔沿用对应 SSH 配置；连接关闭后可在
终端仍连接时通过面板刷新重试。目录读取期间、读取失败或连接换代后，旧文件列表
不能用于面板文件操作；刷新或选择路径成功后才恢复，MCP 显式路径传输仍按原绑定
和队列准入。递归删除复用同一 SFTP worker，面板等待完成并显示扫描/删除进度，
完成后刷新目录；中断可能留下部分删除，不能自动重放。远端目录可被其他写入者
并发修改，已读取的列表不是原子快照或覆盖保护。
SFTP 与系统资源 Dock 使用 `SshPanelStack`，按 `SshTransport` 保留各自的面板。
切换终端只更换可见页面，不断开 SFTP、不取消正在传输的批次、不重建资源监视
通道，路径、文件列表、采样基线与图表随原会话保留；关闭会话后回收对应页面。
SFTP 反向同步目录查询在发起时绑定来源 SSH；成功和超时即使发生在后台标签也只交给
对应面板，不经“当前标签”过滤或重定向，避免保留面板持续 busy。
SFTP Dock 内容为 `QStackedWidget`：当前标签为串口时切换到单例 `SerialTransferPanel`，
标题改为「串口文件传输 — 会话名」，其余标签回到 `SshPanelStack<SftpPanel>`。
`TerminalPage::currentSerialTransferContextChanged` 随 SFTP 上下文一并发出，只在串口
可传输时交出 Session 持有的 `SerialFileTransferController`；面板只保存观察指针，
切换会话时解除原控制器连接并清空未提交的选择。
首列附加左边距为 1（Ela 默认
为 11），使图标与文件名向左靠近边框。通过 `ElaTreeWidget::setItemHeight()`
和 `setItemLeftPadding()` 局部设置，保留原有主题与其他树控件的默认布局。
会话名称通过 `SftpPanel::windowTitle` 发布，并合并为「SFTP 传输 — 会话名」，不加
「会话：」前缀，面板内不再显示重复的会话标签。会话和语言变化时同步刷新；最小宽度按完整纯文本标题、
拖动柄、按钮及布局边距计算，左右折叠时仍允许收窄到 40 个逻辑像素。
系统资源面板采用相同的标题发布与最小宽度策略，显示「系统资源 — 连接信息」，
移除面板内的会话标签及其分隔线；信息图标位于 CPU 指标行最右侧，与占用条
垂直居中，内存和交换分区的容量文字仍在各自行右侧。
面板仅保留 CPU、内存、交换和网络监视；文件系统容量统一在系统信息窗口查看，
不再显示路径/容量表头、分区列表或对应空状态。
面板移除原先 360 像素最小高度及底部弹性留白，按当前内容和提示文字换行高度
限制展开高度；停靠或浮动时均不拉出多余空白，窗口较小时仍可滚动查看内容。
面板内 CPU、内存、交换标签使用 12 个逻辑像素字号；百分比、容量、网速、网卡、
状态提示使用 11 个逻辑像素字号，停靠标题字号不变。
内存与交换容量按字节、1024 进位换算：M 表示 1024² 字节，G 表示 1024³ 字节。
已用与总量分别选择单位，小于 1 G 时按整数 M 向下取整，达到 1 G 时保留两位
小数；相同单位只在末尾显示，如「31/496M」「1.50/8.00G」，不同单位显示为
「512M/8.00G」。未配置交换空间时显示「0/0M」。网速保留原有单位格式。
网速以远端网卡为准：接收（RX）显示下行「↓」，发送（TX）显示上行「↑」；
主色图例与柱形表示接收，按压主题色表示发送，无数据时的箭头遵循同一规则。
系统资源面板的信息按钮打开独立的“系统信息”窗口，窗口沿用 NovaTerm/Ela
深浅主题与可见滚动条，按 Overview、CPU、GPU、CPU usage、Memory/Swap、
Network interfaces、Filesystems 卡片依次展示。
内存、交换、磁盘、CPU 缓存与网络累计收发容量沿用上述字节换算与 M/G 显示规则，
每项独立选择单位，如「512M」「1.00G」；缺失值仍显示占位符。
窗口尺寸变化后，在滚动区视口完成布局时重算内容高度，避免首次显示保留旧滚动范围。
详情消费资源面板共享的采样结果，不另发远端查询；按 Static / Fast / Slow 分频，
不新增指标。静态 CPU 型号、
核心数、OS、Kernel、主机、架构及 GPU 信息在会话接入后**分批**查询（概览最先、
`lspci` 最后，首批延后 1.2 秒、批次起始间隔至少 1 秒、完成冷却 250 毫秒），
缓存随 transport 的连接失效，切回标签或重开详情不重复查询。
CPU 累计计数、内存、网络、load、uptime 从 `/proc` 读取，客户端解析并计算
CPU/网络相邻样本差值；CPU 总时间仅累加前八项，guest/guest_nice 不重复计数。
每条连接最多一个在途采样。首次先立即取得基础指标，显示内存/交换并建立差分
基线，并在本地处理完成后立即补取一次基础差分样本，再转入 1 秒固定周期。
详细系统信息保持原来的延后、分批采集，走独立命令通道，不阻塞基础采样；详情
完成也不会额外触发基础采样。常规采样在途时跳过本轮、不堆积请求。
CPU 频率随静态批次查询，优先读 sysfs，回退 `/proc/cpuinfo`。文件系统容量仅在
系统信息窗口可见且未最小化时查询：首次立即附加到可用的常驻采样请求，之后
每隔 10 秒附加到下一次快速采样，避免重建 exec channel。`df -Pk` 输出在本地
解析，失败保留已有缓存；磁盘段超预算时只截断该段，保留其他有效指标。
首批到达前展示卡片结构与占位值，不显示「采集中」；有数据即填入，CPU 首个
有效相邻差分即可显示，不再额外跳过两帧。连接/采样错误仍退避 1 秒后重试。
切换标签继续后台采样；Dock 与详情均不可见或主窗口最小化时暂停，恢复后重建
差分基线。磁盘读取与快速指标串行，因此慢挂载会延长整轮耗时；通道响应超时仍生效。

AI MCP 接入表格的会话列按常见主机名的字体宽度及树缩进初始化，可拖动调整，
不随窗口自动拉宽；状态、权限和凭据列按内容适配，当前操作列填充剩余宽度。
长会话名仍由 tooltip 提供全文，隐藏旧权限列后多出的空间也归当前操作列。
权限委托沿用 Ela 主题色：可编辑空心强调色、已选实心强调色、不可编辑灰底灰框。
托管提权的授权勾选按客户端输入授权、连接状态和凭据更新状态控制；可信身份与认证
适配器是实际执行条件，不再阻止保存授权，未就绪原因显示在单元格/tooltip。
未验证身份不能绑定凭据，无适配器仍不取密/发送密码。授权模型与界面均只保留
读取、完整输入、托管提权与清空，不再保存固定诊断、受控命令或脚本选择。
按列拦截真正不可编辑的事件，不因某项不可用而锁住整行。

### 3.2 Application Services

负责配置加载、Profile 解析、主题解析、Session 创建与列表管理。服务层输出结构化对象，不要求 Renderer 自行读取 JSON。

终端配色由 `TerminalSchemeStore` 在服务层解析为 `TerminalColorScheme`。
设置页以「终端深色/浅色分类 → 命名方案」组织，与 `ui.theme` 独立；用户
明确「保存并应用」后，`TerminalView` 监听合并的配置通知更新渲染器，不重建
Session、不清空内容。JSON 的 `schemes` 使用 Windows Terminal 的命名 16 色格式，
默认色、光标与选区分开配置。详见配置架构文档的「当前实现：终端配色」。
完整方案库与选择一起原子写入 `novaterm.json`，首次启动从 Qt 资源中的
`resources/terminal-color-schemes.json` 补齐预置方案；已有持久化值优先。
保存后的变更通知触发现有终端全帧重绘，包括已显示的文字与背景。

### 3.3 TerminalSession

串口配置的 `lfImpliesCr` 默认关闭，旧历史缺省值也按关闭处理；用户可在
串口会话表单开启。它只影响该会话 VT 解析器收到 LF 时的光标列，原始接收字节
仍由 InputPump 原样送入 Core。SSH、PTTY 与其他传输默认关闭，保持严格 VT
行为；此开关独立于 ANSI LNM，不改变 Enter 输出编码。

Windows 串口在每次成功打开、线路参数校验后，请求 256 KiB 驱动 RX 队列，
并通过同一 QSerialPort 句柄查询实际容量。Qt 软件读缓冲仍为独立的 256 KiB
上限，不能代替驱动队列。请求成功不代表实际容量达标；容量未报告、查询失败
或实际值不足时保留连接，经 `ITransport::warningOccurred`、Session 转发到
视图的黄色非致命警告。该通路不触发文件传输取消，也不被串口重连错误去重
规则过滤。请求失败但实际容量已足够时仍可核验通过；每次重连重新初始化。
本机复现、修复验收和 I/O 隔离评估见
[固定串口行定位记录](architecture/Serial_Fixed_Line_Diagnosis_2026-10-10.md)。

串口配置的 `reconnectSeconds` 为非负整秒数，默认 0 禁用自动重连。串口
断线或打开失败后，Session 以单次定时器等待该间隔，再走既有 `reconnect()`
入口；失败后重新计时。主动断开、关闭和换绑取消待执行重试，成功连接停止
定时器。该配置随串口历史记录保存并在编辑时回填，不改变字节输入通路。

串口交互命令的提示符正则、命令行结束符和远端回显由会话表单显式配置，
随 SerialConfig/历史快照保存。提示符规则留空时不开放旧 run_command 路径；
新版已授权的 text/key/paste 基础输入不要求提示符，command 快捷动作仍需就绪证据；
规则有效且活动行提示符通过静默窗口后，仍需客户端独立取得交互命令授权。
UI 每次附着传输都把本次 RuntimeConfig 同步到 Session，再配置 Framer、
Coordinator 和唯一 InputPump，防止编辑或跨类型复用标签时继承旧目标规则。
Transport 只消费帧格式与连接配置，不解释提示符；串口仍不提供脚本写入后端。

新版 MCP 终端闭环对 LocalShell/SSH/Serial/Telnet/Custom 共用读屏、文本、粘贴、
按键和输入仲裁，不以连接类型禁用基础交互。显式 Shell/提示符 Profile 描述对端
环境，可跨传输复用；类型简写 attach 跨类型时清除旧传输配置，显式 RuntimeConfig
入口使用新快照，避免继承旧提示符。命令快捷操作仍需就绪证据，未知设备不自动探测。
新版观察后端每会话复用至少 250 ms 的基础快照，状态变化单独发布；采样时间与
命令/控制状态时间不能混为一谈。最近完成记录独立保留最多 10 分钟。

自动重连成功由 Session 发布独立通知，TerminalView 写入终端状态提示。
成功、断开警告、传输错误分别使用当前终端方案的 ANSI 绿色、黄色、红色，
不硬编码 RGB，不跟随程序主题；首次连接与手动重连不显示自动重连成功提示。

串口详细传输错误仅在新会话首次打开失败时输出，后续重连不重复刷屏。
定时自动重试在终端追加黄色「正在重连，等待串口恢复」提示，每次重试按
配置间隔在文本末尾追加一个点；成功输出绿色成功提示，关闭时结束等待行。

`TerminalSession` 聚合一条 `ITransport`、`SessionInputPump`、`TerminalCore` 与 Scrollback，负责 start、close、resize、reconnect 和错误传播，但不负责绘制细节。**采用「1 TerminalView 拥有 1 TerminalSession」模型**：每个终端标签的 `TerminalView` 自建、驱动并销毁其 Session（`_ownsSession` 默认 true），Session 不反向持有 View/Renderer。原设想的「SessionManager 拥有 Session、View 非 owning attach、Session 脱离 View 后台存活」已放弃，`SessionManager` 类已移除。详见 `docs/architecture/stages/P6_Session_and_Transport.md`。

串口文件传输由 Session 按需拥有 `SerialFileTransferController`；
`SessionInputPump` 在唯一 readyRead 入口把活动协议字节送给控制器，普通字节
仍经 Framer/Core。InputArbiter 的准备 Lease 允许旧 Core 命令排空，queued
屏障与串口待写排空后转为独占，键盘、粘贴、Core 应答和 MCP 输入不得混入。
文件 I/O 仅在 `nvterm-file` worker 内执行，消息按传输代际失效，GUI 不等待文件。
Parser 暂停与文件队列暂停独立；成功尾随文本先返回原泵；用户/对端取消使用协议 CAN 并保持会话，
文件/协议错误仍可在清理后断开。实际重连不续传。预算与平台验收见 P9 的串口接线记录。

### 3.4 Terminal Core

字体或窗口尺寸变化仍由 Parser Worker 重排活动屏幕。resize 历史回填按目标
列宽取出逻辑行尾段并恢复软换行标志；顶行跨越历史与屏幕时，先取回历史前缀
再合并重排。放不进视口的逻辑行完整进入历史，光标按逻辑偏移映射到可见尾段。

`TerminalCore` 是线程安全门面；Worker 独占 `VTAdapter` 和 libvterm 可变状态。
`VTAdapter` 把 libvterm callback 转换成 NovaTerm 的 Cell、DirtyRegion、Cursor 和
属性变化。

Parser Worker 采用事件驱动等待：字节入队、Parser 命令入队和停止事件共同唤醒
Worker。空闲时在条件变量上无限等待，不使用固定周期轮询；命令仍受已提交字节
完成屏障约束。一次取出的 64 KiB 字节批次若跨越命令屏障，Worker 在屏障处
切分解析并执行命令，保证模式更改不会延迟到整批结束。关键解析模式命令入队
失败时，调用方停止传输附着，不以错误模式开始接收。字节队列容量、6/4 MiB
高低水位和背压恢复判据不受等待方式影响。

**去 Qt 化进度（原则 3）**：核心层的数据类型与多数组件已不依赖 Qt ——
`VTAdapter`、`ScreenBuffer`、`ScrollbackBuffer`/`ChunkedScrollback`、`LineLayout`、
`BoundedByteQueue`、`KeyMapper` 及所有跨模块数据结构（Cell、快照、DisplayLine、
SearchRequest/Batch 等）改用标准库等价物（`std::string`(UTF-8)、`std::vector`、
`std::shared_ptr`、`std::mutex`、`ByteView`、`NovaTerm::Key`/`KeyModifier`）。
尚未完成：`TerminalCore` 本身仍是 `QObject` 门面（信号仍用 QString/QByteArray，
输入仍收 QKeyEvent，Qt→核心的翻译已集中在其匿名命名空间的 `coreKeyFromQt` 等
处）；`SearchEngine`/`ReflowEngine` 仍是 `QObject` 且 `SearchEngine` 内部仍用
`QRegularExpression`（搜索重构暂停）。因此 `novaterm_core` 目前仍链接 `Qt::Core`/
`Qt::Gui`；"核心零 Qt 链接"的收口有待 `QObject` 剥离 + 门面拆分（`src/coreqt/`）
与搜索匹配器注入完成，届时把 QObject/QRegularExpression 相关代码移入门面层。

面向 Agent 的内置文本通路为 `TerminalCore::terminalState()` →
`TerminalContextProvider` → `TerminalSession::terminalContext()`，不经过 Renderer。
Core 在同一模型锁内读取 revision、光标、标题、alternate-screen 模式和文本；
仅返回解析后的 UTF-8，过滤控制字符并拼接软换行（含历史与可见屏幕接缝）。
抽取与缓存硬上限均为 256 KiB / 1024 行，调用方可进一步降低 maxBytes/maxLines。
活动光标行只更新 viewport，完成行进入去重增量缓存；alternate screen 只返回
当前 viewport。模式切换、缓存淘汰或采样截断通过 resetRequired/truncated 表达。
Provider 按需在 Session 线程调用，返回独立值对象；它是 Session 内置接口。

P8 的读取走 `TerminalSession::tryTerminalContext()` 与 Core 的 try-lock 文本快照；
模型忙时返回 Busy，GUI 不等待 Parser。`SessionDirectory` 仅持弱引用并跟踪 epoch，
不接管 View-owned 生命周期。`src/mcp/` 负责进程内 HTTP、授权、schema、预算、捕获与任务。
`HttpMcpServer` 使用 Qt HTTP Server 处理 HTTP，`WireSession` 适配两代协议，
`HttpMcpEndpoint` 在 GUI 线程关联 HTTP exchange 与授权上下文。
现行输入经 `SessionTerminalController`、`SessionInputArbiter` 与原 Transport 提交；
`InteractiveStreamFramer` 解析集成标记，`SessionCommandCoordinator` 仅维护提示符候选、
静默窗和就绪证据，不再执行旧命令或管理脚本发布。
`SessionCommandFacade`、旧 Executor/ScriptProvider、本地诊断 helper 与其有界 SSH exec
接口已删除；系统资源监控仍使用自己的只读采样通道。文件上传下载复用原 SFTP 队列与 worker，
旧脚本字节发布接口已删除。需要执行上传后的文件时，由已授权终端显式输入命令。
目标身份由 `SessionDirectory::targetFingerprintFor()` 直接计算，McpAccess 的凭据绑定
复用同一核验入口，不再通过创建执行器获取指纹。

`SessionTerminalController` 由 Session 按需拥有，
通过 Core 有界队列编码文本、按键、粘贴和设备行尾，再经唯一 Arbiter/Transport
写入。普通用户输出、协议回复和 Agent 编码结果按 Parser 顺序发布；同一批次
更早的用户输入会先触发抢占，DSR/DA 回复不会冒充用户输入。非空 Agent 输入
使 Coordinator 中的提示符证据失效，并由 Controller 跟踪输入状态，空输入保留原就绪状态。

`TerminalInteraction` 负责客户端绑定的输入/观察令牌、最近操作去重、最多 32 个
观察等待器及有界 capture；当前二十工具覆盖终端、历史、等待/任务与文件传输，
工具目录及五项会话授权以现行契约为准。compact 默认 4 KiB/24 行、最终含双份兼容内容的工具结果最多 8 KiB；
省略内容用同一 capture 的 expandToken 分页，源缺口单独报告。无变化或普通滚屏
到期不等于命令结束，完成状态只消费既有 Shell/设备事件。等待最多 30 秒，
不阻塞 GUI；完整性能验收与设计差距见 MCP实施与验收记录。

输入判重由共享`ObservationState`除最近Replay外，保留固定10分钟的已受理ID，
按client/session/epoch/grant/cacheGeneration隔离；control释放或后续输入不会遗忘旧ID。
每作用域4096、全局16384条，满时拒绝新受理，不驱逐未过期记录；当前owner另留释放余量。
`TerminalInteraction`经 `CapabilityDispatcher` 准入并在副作用前预留，成功受理提交、失败回滚；弱引用回滚及QPointer存活检查
覆盖同步回调销毁，serial阻止迟到外层覆盖较新事实。仍复用原Controller/Arbiter/Transport，
不新增执行器。原失败及定向实机复验见[HTML记录](architecture/stages/P8_AI_MCP_Interface/B4_Test_Report.html#s15-fix-detail)。

本机 sudo/su 凭据分开保存；UI 的异步凭据入口由专用工作线程拥有独立系统连接。
历史 P3 增量：录制接收流、只读原文/搜索、来源无关 Evidence 分别由 `novaterm_history_recording`、`novaterm_history_search`、`novaterm_evidence` 拥有。搜索只依赖异步记录端口和 Qt Core；Evidence 只见来源读取与授权端口，不链接 History/Session/诊断实现。MCP 集成层创建可信身份、装配 P1 准入及来源适配；UI 仅发本机共享/撤回意图。capture grant 不继承 Session grant，读取和搜索固定提交高水位，证据默认期限内存；完整性与页扫描 complete 分开。具体资源上限、原九工具兼容和未验收范围见 [P3 实施记录](https://gitee.com/han-shao-jun/NovaTerm/blob/411ec15c36aa5ac56fddb204761fae830f785947/docs/architecture/stages/P8_AI_MCP_Interface/records/P3_Implementation_and_Verification.md)。
MCP 协议状态读取只查询引用元数据，不取密。当前可信认证适配器为空，托管提权
在取密或输入前返回 `ELEVATION_ADAPTER_UNAVAILABLE`；保存密码不开放代填能力。

SFTP 的阻塞 worker 只持有共享状态、不可变连接参数和受生命周期保护的通知
邮箱，不捕获 SftpSession。放弃超时线程后，其队列、取消记录及 libssh 租约继续
存活，QObject 析构撤销接收者；晚到结果不会访问已析构窗口或会话对象。

MCP 只提供 NovaTerm 进程拥有的 Streamable HTTP 入口；旧 stdio 程序及
QLocalServer/QLocalSocket MCP 服务已删除。HTTP I/O worker 在 `nvterm-mcp-http`
事件循环内拥有服务器与连接，GUI 线程保留授权、会话目录和作业调度。
工具参数由 `ToolCodec` 解码为 `ToolCall`，通过统一 `BackendCall` 进入调度队列；
`PendingRequest` 保留同一 variant，不再为每类工具维护并行的可选字段。
能力准入复用目录的工具到能力映射，目录与观察输出共用能力元数据编码。
旧确认状态在 Wire 入口拒绝，不传入业务层；上传的 `confirmationToken/confirmed`
仍由独立上传确认流程处理。工具 description 只概括核心用途；initialize/discover 共用
instructions，按选择、观察、执行、查询和文件传输组织调用流程，并集中说明预览字段、
精确重试、上传确认和结果证据，避免各工具重复展开。
HTTP JSON 请求最多 12 MiB + 256 KiB，
响应保持 2 MiB；HTTP 原始交换、解析与排队共用 49.1875 MiB 输入额度。
默认 URL 为 `http://127.0.0.1:38973/mcp`，应用重启后保持稳定；启动前可设置
`NOVATERM_MCP_HTTP_PORT` 覆盖端口。默认只监听回环地址；MCP 设置页可显式开启
局域网访问并选择本机网卡地址，此时在回环之外额外绑定该地址，Host 与 Origin 按
连接实际命中的本机地址校验，每个请求仍核验 Bearer token。端口冲突明确失败，
不自动换端口或改投另一个实例。
2025 协议用 initialize 与 `MCP-Session-Id`；旧 SSE elicitation 确认已退役，TCP 断开不等于
取消，DELETE 结束协议会话。2026 使用无会话的每请求 metadata/MRTR，断流取消
该请求；取消不证明目标命令已终止，未知结果仍用 `COMMAND_OUTCOME_UNKNOWN`。
`clientConfiguration()` 导出 `{type:"http",url,headers:{Authorization:"Bearer …"}}`；
Codex 使用 `url`/`http_headers`，旧 `command`/`args`/`env` 配置需迁移。

Qt HTTP Server 6.8.3 安装头标记 `LicenseRef-Qt-Commercial OR GPL-3.0-only`。
开源依赖构建的组合程序分发需满足 GPLv3，项目 GPLv2+ 的后续版本选择不等于
免除其他依赖与源码交付义务；详见 [README 许可说明](../README.md#许可证)及
[Qt 官方模块许可](https://doc.qt.io/qt-6.8/qthttpserver-index.html#licenses)。
本记录不作法律合规保证。本轮 HTTP 验收成绩由实际测试另行记录，历史 stdio
成绩不证明新传输通过。

### 3.5 Renderer

通用界面使用 QWidget / ElaWidgetTools。终端的 `TerminalRenderer` 是 `QRhiWidget`，
它把终端画到 GPU 纹理，由 Qt 与该顶层窗口的 QWidget 内容合成。Windows 在创建主窗口
的 HWND 前，通过隐藏的 `QRhiWidget` 声明终端使用的后端。首个终端沿用该窗口及其
图形后端，独立的纯 QWidget 弹窗默认使用光栅绘制。
启用全局合成时，启动代码为 Qt 和终端统一选择后端，优先使用有效的终端配置。
Windows 上，Ela 的交互缩放同步刷新只用于光栅窗口。启用 RHI 的窗口由 Qt
调度重绘，可以合并连续尺寸变化引起的绘制请求。

Renderer 读取稳定 Snapshot，把 DirtyRegion 转为 row-local、按 8-cell block 缓存的 Render Command，仅上传变化的 GPU Buffer 区间。P5 Renderer 使用完整 cluster GlyphKey、字体 fallback、灰度/彩色多页 Atlas、局部纹理上传、实例化 Quad、material batch 和 GPU 行槽位环；Glyph Atlas 和 GPU 资源只属于 Renderer。

历史显示行布局（`TerminalRenderer::_historyLayout`）**常驻有效**，不再按是否回看丢弃：

- 仅当**列数**变化时发起一次异步全量 reflow（`ReflowEngine`，worker 线程、256 行分批、代际取消）。行数变化不影响折行，不触发重排。
- scrollback 增长或淘汰走增量维护：头部丢弃已淘汰行的显示行，尾条逻辑行重折（`appendContinuation` 会原地追加、`sb_popline` 会原地截断），其后新行逐条追加。代价 O(新增内容)。
- 因此滚动条量程始终是真实显示行数，而不是折行前偏小的逻辑行数。

2026-10-31 B4-01：宽字符提前软换行留下的填充格由libvterm内部明确标记，
随Cell移动/resize保留、写入/擦除清除；VTAdapter写入逻辑历史时过滤标记格。
显式空格和光标跳格不按空Cell推断删除，历史布局收到的是不含人工填充的逻辑内容。
布局调度策略不变，未重新运行GPU长稳性能验收。

2026-09-10 增量：`HistoryLayout` 使用逻辑 head，头部淘汰只移动索引；累计
至少 4096 个且达到存储一半时才 compact。`uploadCommands()` 直接构造实例，
不再缩放容器后 append/takeLast。Glyph 位图由 `AsyncGlyphRasterizer` 专用线程
生成，请求/去重上限 512，结果上限 32，每个位图上限 256 KiB；结果与在途位图
最多约 8.25 MiB（不含字体后端缓存）。字体 generation 取消旧任务，析构停止并
join。结果通知合并，由 GUI 线程上的 `QRhiWidget` 绘制回调消费位图、重建仍缺字形的行，
并维护 Atlas 和 QRhi 资源。字形 worker 的异步结果只携带位图，不持有 QRhi 对象。

### 3.6 Transport

SSH event loop 同时监听网络与可靠 wakeup socket（Unix socketpair、Windows
本地 TCP 对），由控制入口主动唤醒，并按 keepalive/命令/monitor deadline 等待。
SSH→GUI 输入暂存上限 1 MiB，单次交付 64 KiB，最多一个 queued delivery；
暂停时保留数据并停止交付，恢复时重新调度，远端 EOF 等待已接收字节交付后再
发布 disconnected，显式关闭/重连使旧投递失效。`inboundStatistics()` 提供统计。
主 Shell 单轮读取上限 256 KiB 或 2 ms，辅助通道每 stream 为 64 KiB 或 2 ms；
预算耗尽而 libssh 仍有缓冲时立即进入下一轮，避免等待新网络事件。输入泵与
SSH 待写缓冲使用 head offset 消费，仅在空间不足或排空时整理。

所有连接实现 `ITransport`：连接、断开、写入、resize、暂停读取、错误和字节到达。SSH、Serial、Telnet 必须使用与 Local PTY 相同的数据入口。

SSH 的 SFTP、单次命令和资源遥测等辅助 channel 必须复用所属 Transport 的
既有连接，并与交互 Shell 一起只在 SSH 工作线程访问 libssh session。资源快速
采样使用无 PTY 的请求驱动常驻 exec channel：会话切换时保留，真正暂停时关闭，
空闲时阻塞等待请求；详情可见时 `df` 在同一轮顺序读取，不再另开 exec channel。
基础指标独立采样；静态详情使用延后分批的串行单次命令，两者不互相等待。辅助通道
必须具有独立的建立/响应超时、输出上限、取消和 generation/请求 ID 校验。

## 4. 端到端数据流

### 4.1 远端输出到屏幕

```mermaid
sequenceDiagram
    participant T as Transport
    participant S as Session/InputPump
    participant Q as BoundedByteQueue
    participant P as Parser Worker
    participant V as VTAdapter/libvterm
    participant M as ScreenBuffer
    participant R as RenderScheduler
    participant G as QRhi Renderer

    T->>S: readyRead(bytes)
    S->>Q: 非阻塞批量入队
    alt 达到高水位
        S->>T: setReadPaused(true)
    end
    P->>Q: 最多 64 KiB 批量读取
    P->>V: input(bytes)
    V->>M: 更新 Cell/Cursor/Properties
    V-->>P: 合并 DirtyRegion 与事件
    P-->>R: 发布 damage/状态
    R->>R: 合并并按刷新率节流
    R-->>G: frameRequested
    G->>M: 获取稳定 Snapshot
    G->>G: 重建脏行并局部上传
```

### 4.2 用户输入到远端

```mermaid
flowchart LR
    E[Qt 键盘/鼠标/粘贴事件] --> C[平台无关命令或 KeyMapper]
    C --> Q[Worker 命令队列]
    Q --> V[VTAdapter 编码]
    V --> O[outputData bytes]
    O --> S[TerminalSession]
    S --> T[ITransport.write]
```

命令必须按“此前已接收字节完成屏障”排序，避免 resize、输入和输出状态越序。

## 5. 线程模型

NovaTerm 不采用固定“七线程”设计。队列和 ScreenBuffer 是数据结构，不是线程。推荐的最小运行模型如下：

```mermaid
flowchart TB
    subgraph GUI[Qt GUI / Render Thread]
      U[UI Events]
      RR[QRhi Render]
    end
    subgraph IO[Transport I/O Context]
      T[PTY/Socket/Serial]
    end
    subgraph PW[Parser Worker]
      P[Command + Byte Batch]
      V[VTAdapter]
      W[Writable Model]
    end
    subgraph OPTIONAL[按需 Worker]
      SE[Search]
      GR[Glyph Rasterization]
    end

    T -->|bounded queue| P
    U -->|bounded command queue| P
    P --> V --> W
    W -->|immutable publication| RR
    W -->|chunk snapshot| SE
    RR -. cache miss .-> GR
```

Transport 可以使用 Qt 事件循环、专用读线程或 OS 异步 I/O；这属于实现策略。关键约束是不能因 Parser 积压阻塞 GUI，也不能静默丢失普通终端输出。

SerialTransport 保留 GUI 线程的 ITransport 门面；独立 `nvterm-serial`
事件循环内构造、打开、读取、写入和关闭 QSerialPort。收件箱上限 8 MiB，
Qt 软件读缓冲 256 KiB；GUI 停顿或暂停交付时 I/O 继续收件，收件箱满后
保留已有字节、停止排空并报告一次警告。GUI 每次最多交付 256 KiB，最多
一个待处理收件通知，仍经过唯一 SessionInputPump 入站。无流控链路在
缓冲耗尽后仍可能由驱动丢字节，隔离不替代硬件流控。

出件箱加在途字节共限 1 MiB，每次底层提交最多 1 KiB。同步部分接受不
等于写完成，`bytesWritten` 只报告底层完成；积压从同一锁下的快照查询。
清写丢弃未提交字节，已提交的有限前缀排空后确认屏障，新写不得越过屏障。
文件传输取消预算包含该前缀，屏障超时先断开再释放独占；不能把关闭时
丢弃输出误认为成功排空。关闭、重连和清写以 generation / writeEpoch
失效旧数据及通知；GUI 不阻塞等待 worker，原生端口回收不依赖 GUI 往返。
Windows 驱动 RX 初始化与容量核验仍在 I/O 线程的每次打开中执行。

各工作线程的 **OS 级线程名**由 `NovaTerm::setCurrentThreadName()`
（`src/core/ThreadNaming.h`）在线程入口第一行固定下来，便于用 `ps -L`、
`top -H`、VS 调试器或性能分析器直接识别：

| 线程 | 名字 | 位置 |
| --- | --- | --- |
| Parser Worker | `nvterm-parser` | `TerminalCore.cpp`（`Runtime::workerMain`） |
| Search Worker | `nvterm-search` | `SearchEngine.cpp`（`Impl::run`） |
| Reflow Worker | `nvterm-reflow` | `LineLayout.cpp`（`ReflowEngine::Impl::run`） |
| Glyph Rasterization Worker | `nvterm-glyph` | `GlyphRasterizer.cpp`（`AsyncGlyphRasterizer::run`） |
| SSH 会话 Worker | `nvterm-ssh` | `SshTransport.cpp`（`workerMain` → `WorkerLoop`：建连/主机密钥/认证/事件循环分阶段，统一 `teardown()` 释放 libssh 资源；持有 `shared_ptr<WorkerState>` 与连接代际，支持标签关闭后独立收尾） |
| 串口 I/O Worker | `nvterm-serial` | `SerialTransport.cpp`（`SerialIoThread::run`） |
| SFTP 会话 Worker | `nvterm-sftp` | `SftpSession.cpp`（`workerMain`） |
| ConPTY 生命周期线程 | `nvterm-conpty` | `ConPtySession.cpp`（`start`，运行在 `LocalShellTransport` 建的生命周期线程上） |
| ConPTY 读/写/等待/关闭线程 | `conpty-reader` / `conpty-writer` / `conpty-wait` / `conpty-close` | `ConPtySession.cpp` |

`QThread::setObjectName()` 只在 Linux/Unix 上会同步到内核线程名，Qt 文档明确
Windows release 构建下不可用，因此 QThread 站点也在 worker 入口显式设置一次。

## 6. 数据模型与所有权

| 数据 | 唯一写入者 | 读取者 | 发布方式 |
| --- | --- | --- | --- |
| libvterm state | Parser Worker / VTAdapter | VTAdapter | 不跨边界 |
| ScreenBuffer | Parser Worker | Renderer、测试 | Snapshot |
| Scrollback active chunk | Parser Worker | 无直接共享 | seal 后发布 |
| Scrollback sealed chunks | 无写入者 | Renderer、Search | 引用计数只读快照 |
| Cursor | Parser Worker | UI、Renderer | Snapshot；`cursorState()` 等读取 64 位打包原子字（行/列/形态/可见/闪烁同一次发布，不取 modelMutex） |
| Properties | Parser Worker | UI、Renderer | 批次事件/Snapshot |
| RenderCommandBuffer | GUI/Render 侧 | QRhi 提交 | Renderer 内部 |
| Selection | View/Renderer | Renderer | Overlay |
| Profile | ProfileManager | Session factory、UI | 不可变解析结果 |

早期为整屏值语义拷贝；现已按 §6 的方向落地：每帧渲染路径 `RendererSnapshot` 改为分行不可变存储（每行 `std::shared_ptr<const std::vector<Cell>>` + 每行 revision/内容指纹），未脏行只回填身份哈希、跳过 Cell 拷贝，仅脏行物化；Scrollback 侧以尾部增量窄接口 `scrollbackTail` 替代每批全量快照。整屏值语义 `TerminalSnapshot`/`snapshot()` 仍保留，但仅用于测试与一次性渲染，不在每帧路径。稳定读取语义保持不变。

## 7. 背压和过载

```mermaid
stateDiagram-v2
    [*] --> Normal
    Normal --> Paused: backlog >= 6 MiB
    Paused --> Normal: backlog <= 4 MiB
    Paused --> Overload: Transport 无法暂停或暂存预算耗尽
    Overload --> Normal: 队列恢复且数据完整
    Normal --> Stopping: Session close
    Paused --> Stopping: Session close
    Stopping --> [*]: 队列唤醒并完成线程回收
```

当前 ByteQueue 容量为 8 MiB，高低水位为 6/4 MiB。目标架构中，未入队片段由 Session/InputPump 管理，不由 TerminalView 管理。任何丢弃策略必须显式、可统计，并区分普通输出、遥测或可重试数据。

## 8. 生命周期

Session 状态建议统一为 `Created → Connecting → Running → Paused/Reconnecting → Closing → Closed/Failed`。关闭顺序为：停止接收新任务、暂停 Transport、按策略排空已提交任务、停止并唤醒队列、等待 Worker、销毁 VTAdapter、关闭 Transport、释放视图和 GPU 资源。

禁止 QObject 跨线程无所有权迁移、Worker 持有已销毁 UI 指针，以及 Session 销毁后仍投递回调。

## 9. 当前目录映射

专项文档位于 docs/architecture/stages/P8_AI_MCP_Interface/；根目录只保留当前架构、契约、缺口、游标设计、使用流程和实施顺序，records/ 仅保存测试与故障证据。旧 mcp/P0～P8 方案已删除，不再作为实施路线。

2026-10-30 按用户要求清理过程性设计与实施计划目录，共15份Markdown文件；它们不参与构建或运行。现行架构、接口契约和分轮验证记录继续保留，原计划可从Git历史查阅。

```text
src/
├── history/            # C++17 codec/共享预算缓存/后台服务；无 Qt
├── core/                # 不依赖 Qt（原则 3）；CoreTypes.h 提供 isize/u8/u32/u64/ByteView
│   ├── terminal/        # BoundedByteQueue、TerminalCore、VTAdapter、ScreenBuffer、KeyMapper
│   ├── scrollback/      # ChunkedScrollback、ScrollbackChunk、Snapshot、LineLayout(reflow)
│   └── search/          # SearchEngine（异步、generation 取消）
├── filetransfer/        # P9 独立 X/Y/ZMODEM Codec/Engine，纯 C++17，通过 Session Qt 门面接线
├── transport/           # ITransport ← LocalShell / Ssh / Serial / Telnet
├── session/             # TerminalSession、SessionFactory、InputPump、
│                        # SessionStore、SftpSession
│   └── transfer/        # 串口文件门面/单任务文件 worker，Qt 边界
├── credential/          # CredentialStore（Windows 凭据库 / freedesktop
│                        # Secret Service / 无密钥环时内存回退）
├── profile/             # ProfileStore（当前仅 MemoryProfileStore）
├── renderer/
│   ├── font/            # FontManager（主字体 + fallback，generation 失效）
│   ├── glyph/           # GlyphAtlas(多页)、GlyphCache、GlyphRasterizer
│   ├── gpu/             # QRhi 资源与提交
│   └── shaders/         # .vert/.frag，经 qt_add_shaders 编译为 .qsb
├── platform/
│   ├── windows/conpty/  # ConPtyApi、ConPtySession、WinHandle
│   └── linux/pty/       # PtySession
├── service/             # Config、Language
├── history/             # 纯 C++ 内存历史/LZ4、后台预算/冷读；无 Qt/MCP
├── recording/           # 持久接收流录制、块文件/SQLite/保留策略
├── historysearch/       # 离线资源授权/读取/搜索/投影；端口注入数据源
├── resources/           # 共享事务/证据；具体录制源适配供组合根使用
├── capabilities/        # 目录、准入、类型化领域端口（无 HTTP/UI；Recipe/本机 Agent 原型已退役）
├── mcp/                 # P8 Streamable HTTP、wire、授权、终端任务与文件传输
└── ui/                  # app/(MainWindow)、pages/、terminal/(TerminalView)、widgets/
tests/
├── core/  renderer/  session/  transport/  mcp/  filetransfer/  history/  recording/  historysearch/
├── history-noqt/       # 不经过根 Qt 配置的完整历史后端验收
└── benchmarks/
    ├── history/         # 独立进程 OFF/ON 合成语料及 JSON 矩阵
    └── serial-stress/   # Windows 手工串口压力验收、驱动队列对照与 WPR/xperf 采样
third_party/
└── lz4-1.10.0/          # LZ4 v1.10.0 完整上游源码；仅 lib/lz4.c 接入私有静态库
```

`src/session/`、`src/profile/`、`src/credential/` 已落地；主题目前由 service 与
UI 层承担，未单独建 `src/theme/`；搜索位于 `src/core/search/` 而非顶层。
仍不为追求目录形式而提前搬迁代码。

去 Qt 化（原则 3）尚未收口：计划中的 Qt 门面目录 `src/coreqt/`（承载
QObject 门面、QtTextMatcher、QtKeyTranslator、metatype 注册）**尚未创建**；
当前 `TerminalCore`/`SearchEngine`/`ReflowEngine` 仍作为 QObject 留在 `src/core/`，
`novaterm_core` 仍链接 Qt。见 §3.4。

## 10. 非功能目标

| 指标 | 目标 | 说明 |
| --- | ---: | --- |
| 持续 Parser 吞吐 | > 20 MiB/s | 分纯解析与完整发布链路 |
| 突发输入 | > 100 MiB/s | 必须注明持续时间与队列变化 |
| UI 线程 Parser 时间 | 0 ms | 入队操作本身另测 P95/P99 |
| 输入端到端延迟 | < 10 ms | 报告 P50/P95/P99 |
| 普通输出帧率 | 60 FPS | 支持 120/144 Hz 配置 |
| 默认 Scrollback | 不限制历史行数 | 四种 Transport 共用此默认策略，旧 scrollbackLines 配置已弃用 |
| 内存 | 有明确预算 | 历史仍按 256 MiB 保守记账预算淘汰最早内容 |

所有性能结果必须注明 OS、CPU、GPU、Qt、编译器、Release 配置、数据集、时长和统计口径。

## 11. 架构决策检查表

- 新类型是否泄漏 libvterm、QRhi 或具体 Transport？
- 跨线程数据是否不可变或受明确同步保护？
- 队列是否有容量、背压、统计、停止和取消？
- Session 关闭、resize、重连时事件顺序是否确定？
- 单字符变化是否避免全屏扫描和全量上传？
- 配置热更新是否明确影响应用、Profile 或当前 Session？
- 新功能是否有正确性测试、压力测试和 Release 指标？

---

## 附录 A：NovaTerm Architecture Design（原 docs/01_Architecture.md）

> **本附录是 2026-07-12 的早期概念设计，仅供追溯，不是当前依据。**
> 与上文第 1–11 节或当前源码冲突时，一律以上文和源码为准；其中的类名、目录
> 结构与阶段规划均可能已过时。

> Version: 1.0
>
> Author: NovaTerm Project
>
> Last Update: 2026-07-12

---

### 1. Project Vision

NovaTerm 是一款现代 GPU 加速终端，目标定位类似：

- WindTerm
- Windows Terminal
- WezTerm
- Ghostty

设计目标：

- 高性能 GPU 渲染
- 百万行 Scrollback
- ANSI/VT100/VT220/xterm 完整兼容
- 多 Session（SSH、Serial、PTY、Telnet）
- 支持 SFTP、服务端资源监视等功能
- 后续支持 AI Assistant
---

### 2. Design Principles

整个项目遵循以下原则：

#### 高内聚

每个模块只负责一种职责。

例如：

- Parser 负责解析 ANSI
- Renderer 负责 GPU 绘制
- Session 负责网络通信
- UI 负责用户交互

彼此互不关心实现细节。

---

#### 低耦合

任何模块均可独立替换。

例如：

```
libvterm
        ↓
Contour Parser
```

Renderer 不需要修改。

例如：

```
OpenGL
        ↓
QRhi
        ↓
Vulkan
```

Terminal Core 不需要修改。

---

#### 数据驱动

所有数据最终汇聚到：

```
ScreenBuffer
```

Renderer 只读取数据。

Parser 只修改数据。

---

### 3. Overall Architecture

```
                    +--------------------------------------+
                    |          FluentUI (QML)              |
                    | MainWindow / Dock / Tabs / Settings  |
                    +------------------+-------------------+
                                       |
                              ITerminalView
                                       |
                +----------------------+----------------------+
                |                                             |
        QQuickItem (QML)                           QOpenGLWidget
                |                                             |
                +----------------------+----------------------+
                                       |
                               Terminal Renderer
                                       |
              +------------------------+------------------------+
              |                                                 |
       Render Scheduler                              Glyph Atlas
              |                                                 |
              +------------------------+------------------------+
                                       |
                                 ScreenBuffer
                                       |
       +-------------+-----------------+----------------+--------------+
       |             |                                  |              |
 DirtyRegion      Cursor                         Selection      Scrollback
                                       |
                                  VT Adapter
                                       |
                                   libvterm
                                       |
                                  Session Layer
                                       |
      +--------------+----------------+---------------+--------------+
      |              |                |               |
    Serial          SSH              PTY           Telnet
```

---

### 4. Layer Responsibilities

#### UI Layer

负责：

- 主窗口
- Dock
- Tab
- Theme
- Settings

不负责：

- ANSI
- VT100
- Parser
- GPU

---

#### Terminal View

TerminalView 只是 GPU Renderer 的容器。

可提供两种实现：

- QWidget(QOpenGLWidget)
- QQuickItem(QML)

两者共享同一个 Renderer。

---

#### Renderer

Renderer 负责：

- Draw Glyph
- Draw Background
- Draw Cursor
- Draw Selection
- Draw Underline
- Draw Hyperlink

Renderer 永远不知道：

- libvterm
- ANSI
- SSH

Renderer 只读取：

```
ScreenBuffer
```

---

#### Render Scheduler

新增独立模块。

负责：

- Dirty Merge
- Frame Scheduling
- FPS 控制
- Render Trigger

避免：

```
Parser

↓

立即 Render
```

正确流程：

```
Parser

↓

Dirty Queue

↓

Merge

↓

Render Once
```

---

#### Glyph Atlas

统一管理：

- FreeType
- Glyph Cache
- Emoji
- Font Fallback
- Texture Atlas

Renderer 永远只使用：

```
Glyph ID
```

而不是：

```
FreeType API
```

---

### 5. ScreenBuffer（核心）

ScreenBuffer 是整个 Terminal Core 的中心。

推荐：

```cpp
struct Cell
{
    uint32_t codepoint;

    uint32_t foreground;

    uint32_t background;

    uint16_t attributes;

    uint16_t fontIndex;
};
```

每一行：

```cpp
class Line
{
    std::vector<Cell> cells;
};
```

整个屏幕：

```cpp
class ScreenBuffer
{
    std::vector<Line> visibleLines;
    // 每行一位软换行标志：该行是否为上一行的自动换行延续。
    std::vector<bool> rowContinuation;
};
```

活动屏幕除 Cell 矩阵外还持有**每行的软换行状态**。它由 `VTAdapter` 从 libvterm 的 `VTermLineInfo::continuation` 全量同步（`vterm_state_get_lineinfo`），libvterm 是该状态的唯一真源 —— `moverect` 收到的是任意矩形，无法从 Cell 拷贝推断行语义，因此在 `writeInput` / `flushDamage` / `onResize` 这些全量同步边界重读整屏。

没有它，超宽输出被自动换行成的多个屏幕行就没有逻辑行身份，复制选区会在行间插入不存在的换行。

原则：

Parser：

```
Write
```

Renderer：

```
Read
```

任何时候：

不要：

```
Renderer 修改 Cell
```

---

### 6. Scrollback

Scrollback 不放在 ScreenBuffer 内。

推荐：

Chunk 化。

例如：

```
Chunk0

4096 Lines
```

```
Chunk1

4096 Lines
```

```
Chunk2

4096 Lines
```

优点：

- 百万行
- 快速滚动
- Search 快
- 内存连续

---

### 7. Dirty Region

libvterm：

产生：

```
Damage Rect
```

不要：

立即 Render。

正确：

```
Damage Rect

↓

Dirty Queue

↓

Merge

↓

Renderer
```

连续多个 Rect：

```
Rect1

Rect2

Rect3
```

合并：

```
Merged Rect
```

减少 GPU Draw Call。

---

### 8. Selection Model

不要：

```
Cell.selected = true
```

推荐：

```
SelectionModel
```

Renderer：

Overlay。

优势：

- Copy
- Search
- Undo
- Hyperlink

全部互不影响。

---

### 9. Search Engine

Search 独立线程。

流程：

```
Scrollback

↓

Search Thread

↓

Match List

↓

Highlight
```

不会阻塞 UI。

---

### 10. VT Adapter

新增：

```
VTAdapter
```

作用：

负责：

```
libvterm callback

↓

ScreenBuffer
```

以后：

如果 Parser 更换：

```
libvterm

↓

Contour Parser

↓

自研 Parser
```

Renderer：

无需修改。

---

### 11. Session Layer

统一接口：

```cpp
class ISession
{
public:

    virtual Read();

    virtual Write();

    virtual Resize();

    virtual Close();
};
```

实现：

- SSH
- Serial
- PTY
- Telnet

统一 Transport。

---

### 12. Thread Model

推荐四线程：

```
Transport Thread

↓

Byte Queue

↓

Parser Thread

↓

ScreenBuffer

↓

Dirty Queue

↓

Render Thread

↓

GPU

↓

UI Thread
```

职责：

Transport：

负责 IO。

Parser：

负责 ANSI。

Render：

负责 GPU。

UI：

负责事件。

互不阻塞。

---

### 13. Data Flow

整个 Terminal Pipeline：

```
Transport

↓

Byte Queue

↓

libvterm

↓

VT Adapter

↓

ScreenBuffer

↓

DirtyRegion

↓

Render Scheduler

↓

Renderer

↓

GPU

↓

TerminalView
```

核心原则：

Parser：

永远不 Render。

Renderer：

永远不解析 ANSI。

UI：

永远不操作 libvterm。

---

### 14. Future Extensions

未来可直接扩展：

- AI Assistant
- AI MCP 接口
- Session Recording
- Replay
- Macro
- SFTP
- File Browser
- Terminal Split
- Workspace
- Cloud Sync

Terminal Core 无需修改。

---

### 15. Final Architecture

最终形成：

```
Transport
      │
      ▼
Parser (libvterm)
      │
      ▼
VT Adapter
      │
      ▼
ScreenBuffer
      │
      ▼
RenderCommand（可选）
      │
      ▼
Renderer
(OpenGL / QRhi / Vulkan)
      │
      ▼
TerminalView
(QML / QWidget)
      │
      ▼
Modern UI
(FluentUI)
```

---

### 16. Core Design Philosophy

NovaTerm 的核心思想：

- Parser 与 Renderer 解耦
- Renderer 与 UI 解耦
- UI 与 Session 解耦
- ScreenBuffer 是唯一的数据中心
- GPU Renderer 只负责绘制
- Parser 只负责协议解析
- 所有模块均可独立替换

最终实现：

**高性能、低耦合、可维护、可扩展的现代 GPU Terminal 架构。**

### P0/P1 性能优化带来的边界约定（2026-09-13）

- **VTAdapter 边界新增按行批量读取**：`vterm_screen_get_cells()` 是 vendored
  libvterm 的 NovaTerm 扩展，只允许在 `VTAdapter` 实现内使用；`VTermScreenCell`
  仍不外泄到 core 其他模块（§2 原则 2 不变）。`syncRegion()` 按行读取 + 复用
  行缓冲，`ScreenBuffer::writableRowSpan()` 是配套的按行写入入口。
- **Renderer 行命令的排序不变量**：`RenderCommandRow::backgrounds` 与
  `contents` 恒按 `cellColumn` 升序；增量重建由
  `NovaTerm::mergeRowCommandsIncremental()` 一次按列线性扫描完成（不再有
  `stable_sort`），因此新增列级命令时必须保证生成回调也按列升序。
- **快照携带块指纹**：`RendererSnapshot::visibleRowBlockIdentities` 与整行
  identity 由 Core 同一次 Cell 遍历产出，Renderer 不再自行扫描 Cell 计算块
  哈希（`RowBlockDamageTracker` 只消费快照值）。
- **两处 UI/服务热路径移除常驻轮询定时器**：dock 分隔条高亮由应用级事件过滤器驱动，
  `HistoryService` 完成投递改为队列事件合并唤醒，这两条链路不再维护常驻定时轮询；
  需要"持续跟踪"的拖动场景用单次定时器续订。

实现细节、逐项证据与未达标项见 [P5 阶段文档](architecture/stages/P5_Glyph_and_GPU_Pipeline.md) 的「P0/P1 性能优化实施记录」。

## LZ4 历史压缩增量（2026-10-19）

统一适用于 Serial、SSH、Telnet、LocalShell，保持 Transport 字节边界不变。
`novaterm_core` 单向依赖纯 C++17 `novaterm_history`；后者包含生产 ChunkedScrollback、
ScrollbackSnapshot/Chunk、codec、HistoryReadContext 和 HistoryCompressionService，
PRIVATE 链 LZ4，仅实现文件包含 `lz4.h`。纯 `TerminalData.h`/`ScrollbackData.h`
承载同一套数据声明，旧 Types 入口只补 Qt 元类型，未扩展为 coreqt 重构。

所有权与数据流：Application 创建一个共享历史服务，经 MainWindow、TerminalPage、
TerminalView 明确注入 Core；SessionFactory 也接受显式 `SessionHistoryConfig`。
Parser 单写活动块和 live 索引；封存块不可变。worker 不接触 QObject 或存储容器，
携带 source identity/epoch 的结果通过有界完成队列交还 Parser，使用现有 ByteQueue
唤醒链，不轮询。clear/策略变更失效旧任务，close 线性撤销 wake；应用退出先销毁
Core，再 stop/join 共享 worker，只收束当前普通块，不排空历史。

读取返回 `PinnedHistoryLine`（顺序/块读取返回 `PinnedHistoryChunk`），cache 淘汰只解除 cache 引用。活动行复制并申请同一
共享额度；首尾 ID、contains、rowForLineId 和 tail 定位只读索引。
Search/Reflow 用顺序 cursor，读最近一个块，不污染共享 LRU；GUI 冷视口只查缓存，
未命中返回 Pending/Busy/Error，保留上一份画面，完成后唤醒重绘。复制在后台消费
不可变快照。MCP 在模型锁内先采集屏幕，历史缓存未命中时由共享 worker 在锁外解码。
历史未就绪且允许返回屏幕时，先交付已采集屏幕及历史状态，历史摘要水位保持原位。
尚无可用屏幕或请求只读摘要时，RPC 有界异步重试采样。
Parser `sb_popline` 的同步冷读使用预留槽，完全不等后台队列或 cache 额度。

默认普通块目标 512 KiB，最大 1 MiB，至少 1024 行条件也封块；活动块和最近
2 MiB 保持热区（2026-10-21 三轮 GUI 调参；原初值为 4 MiB）。超长逻辑行不拆
LineId，保持独立 Raw，预算不足按最旧优先淘汰。选型与默认调度复验见
[三轮调参报告](../tests/benchmarks/archive/lz4/history-gui-tuning-linux-2026-10-21/README.md)。
Live 块 charge 含容量和元数据，压缩必须节省至少 12.5% 和 4 KiB 才采用。
遗留快照/任务持有的替换/淘汰块用分配 token 跟踪到真实生命周期结束，不提前减账；
部分淘汰仍计整个不可变 payload。统计另列 cache/pin 和临时工作区，pin 是 cache
子集，不能再相加。token 只改变诊断计数，历史内容及已发布索引始终不可变。

进程共享限额：等待/在途/完成共最多 32 项，源块合计 16 MiB；每存储最多 2 个
压缩任务及额外一个冷读槽。单 worker 同级按存储轮转、冷视口优先。完成 payload
合计最多 1 MiB，包含于 4 MiB worker 峰值工作区。共享解码额度 32 MiB/进程、
8 MiB/存储，已 pin 以及序列化临时空间也保守计入，满即 Busy，不旁路分配。
工作区共 64 MiB，含每获准 Core 的 3 MiB Parser 槽，故默认最多 20 个 Core
获准创建压缩历史；申请失败保留 Raw 并提示，不能把降级会话列为 ON 成绩。

`terminal.historyCompression.enabled` 默认 false，切换不清历史、不重置 ID、不重连。
关闭后不继续压缩，但保留旧块读取和必要资源，直到遗留块释放。

GUI 性能观测复用 Renderer 的值类型统计，不增加采样线程或历史 owner。
`completedViewportRevision/completedScrollOffset/completedHistoryAnchor` 只在当前
映射已完整重建并实际完成绘制、且历史与字形均就绪时更新；锚点取自本次完整重建
实际采用的不可变 RendererSnapshot，而非可能已经淘汰的请求锚点。同一映射发生
淘汰回退时需要完整重建，后续稀疏字形帧也必须与该内容锚点匹配。等待冷数据或旧增量帧
先于完整重绘执行时保留旧完成标记。`historyPendingFrames` 单列等待帧，不能把
重复提交旧画面等同于正确历史内容更新。手工 GUI 基准使用 `frameSubmitted`
关联请求与完成视口；合成器/显示器呈现仍在该测量边界之外。
所有活动终端的 live/retained 诊断及跨 Core 生命周期 payload charge 由共享服务汇总；
UI 显示节省、淘汰和错误，并在 Windows/Linux 可用物理内存低于 512 MiB 时提示。
每终端仍有自己的 1 GiB live budget，未加入全进程 live 公平淘汰；RSS 另测。

GUI 滚动目标变更时，每事件轮次最多投递一次 CacheOnly 准备，执行时读取最新目标。
准备沿用列宽匹配的 HistoryLayout，以可见首尾 LineId 在模型锁内二分定位现有封存块，
最多检查可见行数个块，仅对 encoded 块执行 CacheOnly；不构造完整历史快照、不封存
活动尾块，也不按输入事件重新折行。查询为 O(log(历史块数) + 可见行数)，没有额外
长期快照或缓存。整页移动后，当前页内容和字形完成绘制时，渲染器沿移动方向
用同一接口预读至多一页。已完成视口收到缓存就绪通知时，核对视口映射与历史
逻辑版本；两者均匹配可省去一次整屏重绘。当前页仍待数据时保留通知唤醒。
正常 render 遇首个 Pending 时，也在剩余可见行数限定的候选
范围内请求后续块，避免跨块逐帧发现；
仍返回 Pending、保留旧画面，原队列/缓存/临时额度及完成标记判据不变。未开始的
GUI 准备采用最新目标，已提交 worker 的过期单块任务仍可执行至结束；布局未就绪、
改宽或淘汰时沿用原绘制兜底。复测见
[2026-10-21 GUI 报告](../tests/benchmarks/archive/lz4/history-gui-linux-2026-10-21/README.md)，
最新审查修复与复验见[审查修复报告](../tests/benchmarks/archive/lz4/history-gui-review-fixes-linux-2026-10-21/README.md)。

独立入口实际编译/链接/运行上述完整生产后端，没有 Qt 搜索路径或 Qt 事件循环。
Qt 门面仍依赖 Qt，不能据此宣称整个 core 去 Qt。性能发布门槛未完成，具体 RED/
GREEN、Release JSON、未测指标和长稳/跨平台缺口见 LZ4 实施计划增量记录。

### 2026-10-22：mcp/P2 接收流录制

`novaterm_history_recording` 为独立 Qt Core/Sql 目标，与上述纯 C++ scrollback 库分离。
唯一 InputPump 在文件传输分流后、Framer 前发只读原始字节信号；重投/remainder 不触发录制。
TerminalSession 只报告连接/环境边界，不依赖 History 类型；Application 组合根接入 HistoryService。
录制 owner 管理有界队列、后台 chunk/manifest/SQLite、异常尾部、容量、租约和清理；worker 不持 Session/UI 指针。
UI 只发本机意图，默认关闭，不自动共享或增加 MCP 历史工具。

manifest 与逐记录校验共同限定已提交前缀；正常 seal 与已知 gap 分开，异常/未封口保持 unknown_tail，
不把未知丢失数量填零。Windows 已跑专项及影响范围回归，跨平台、断电与真实终端性能门槛未关闭。
具体契约、默认容量依据和结果见 [P2 实施与验证](https://gitee.com/han-shao-jun/NovaTerm/blob/411ec15c36aa5ac56fddb204761fae830f785947/docs/architecture/stages/P8_AI_MCP_Interface/records/P2_Implementation_and_Verification.md)。
