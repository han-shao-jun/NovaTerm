# NovaTerm 统一架构设计

本文件为 NovaTerm 的统一架构总览；配套的配置与主题、渲染架构、路线图及 P0～P9 阶段实施文档见 [architecture/README.md](architecture/README.md)。外部 Agent 的 MCP 工具目录、授权与精确字段以 [MCP 现行契约](architecture/stages/P8_AI_MCP_Interface/02_Current_MCP_Contract.md) 和当前源码为准。

## 1. 愿景与范围

NovaTerm 是基于 Qt 6、libvterm 和 QRhi 的跨平台 GPU 终端。核心目标是：协议解析与 UI 解耦、不同 Transport 共享同一数据通路、持续高输出下 UI 可响应、增量 GPU 渲染、百万行可控 Scrollback。

当前架构范围：

- **P0～P5（已完成核心管线）**：异步解析、有界背压、增量渲染、分块 Scrollback（含可选 LZ4 压缩）与多页 Glyph/QRhi 管线；Linux Vulkan/OpenGL、Windows D3D11/D3D12 与 Windows 30 分钟长稳验收已完成，macOS Metal 与真实高刷硬件仍待补充。
- **P6（Session 与 Transport）**：LocalShell、SSH、Serial、Telnet 四种 Transport 已落地并采用「1 `TerminalView` 拥有 1 `TerminalSession`」模型；剩余自包含项见 [P6 阶段文档](architecture/stages/P6_Session_and_Transport.md)。
- **P7（系统资源查询）**：SSH 远端资源监控面板与系统信息窗口已作为内置功能落地。
- **P8（AI MCP 接口）**：提供进程内 Streamable HTTP、统一 Bearer 令牌与 20 个工具，只操作用户已连接的会话及已有录制。每个新就绪连接默认开启读取、文件传输、完整输入、托管提权选择与清空五项权限，用户可逐项撤销；`SessionPanel` 在传输启动前将传输实例与历史条目 ID 关联，`AccessStore` 初始化新绑定时读取该条目默认关闭的“宽松权限”偏好，授权修改成功后由面板写回 `SessionStore`（通过 `permissions.relaxedPermissions`、`Server.instructions` 与 `relaxedAdmission=true` 配合客户端策略使用）。凭据读取不向 MCP 开放，托管提权适配器当前不可用；Windows 与 Linux 安全本地文件读写后端已实现，macOS 文件后端与 B4 真机验收仍待完成。
- **P9（串口文件传输协议）**：XMODEM/YMODEM/ZMODEM 独立纯 C++17 协议库落地于 `src/filetransfer/`，经 `src/session/transfer/` 的 Qt 门面（`novaterm_serial_transfer`）接入串口。Session 管理控制器和文件任务生命周期，唯一 InputPump 分流协议字节，InputArbiter 独占出站；UI 提供侧边“串口文件传输”面板（串口标签下替换 SFTP 面板）及完整传输对话框。两处均可显式选择在 ZMODEM 发送时启动远端 `rz`，命令与协议帧共用独占输出队列，普通终端流不做检测。详见 [P9 阶段文档](architecture/stages/P9_File_Transfer_Protocols.md)。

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
9. UI Theme、Terminal Scheme 和 Font Config 在配置层分离；渲染侧 QWidget 版保持应用主题与终端配色独立，QML 版切换应用主题会通过 `UiThemeStore::applyToTerminalScheme()` 覆盖终端有效配色（不改写已保存的方案名与字体配置）。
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
打开配置窗口时枚举串口。Windows 和 Linux 在收到设备通知后合并刷新，只有列表变化时才更新下拉框。
刷新保留仍可用的已选端口，移除已拔出的端口。编辑历史会话时，原端口离线仍可回填，
并在下拉框内标为不可用。
MainWindow 在模态对话框销毁后逐个记录历史并创建终端；编辑已有会话时，
第一个所选端口替换原会话，其余端口新建会话。

负责窗口、标签、设置、输入事件、选择和用户反馈。UI 不解析 ANSI，不持有 libvterm，不实现 Transport 缓冲策略。每个终端标签的 `TerminalView` 拥有并驱动一个 `TerminalSession`（1 View : 1 Session），Session 内聚合 Core、Transport 与 InputPump；竞争窗口中的未入队输入由 `SessionInputPump` 暂存，不由 `TerminalView` 保存。

并行的 `NovaTermQml` 目标由 `WorkspaceController` 管理标签，每个拥有会话的
`TerminalPaneController` 独占一个 `TerminalSession`。显式命名的会话忽略终端 OSC 标题；未命名会话的 OSC 标题只更新标签文字，
面板上下文和录制目标使用创建时分配的会话名。编辑运行中的标签按 `paneId` 定位，
参数校验后在原行替换窗格与会话，并按更新后的历史条目重新绑定。SSH 凭据留空且连接目标未变时沿用原标签的凭据。编辑历史记录则只更新保存的配置。
工作区共用一个 `TerminalItem`，切换时保存原窗格的历史行与格位置，解除输入、核心和尺寸绑定，
再绑定活动窗格并按连接代际恢复回看锚点。各窗格独立保存字号偏移、搜索栏状态和匹配序号；
切回时仅对打开且非空的搜索重新查询，不保留后台结果集。串口窗格将只读高亮规则交给渲染节点，
仅在可见行缓存重建时匹配，不因光标或选区更新重新匹配。QML 通过
`ControllerTypes.h` 引用应用提供的控制器。连接对话框按协议拆分表单，SSH 历史
通过 `CredentialStore` 存取密码或私钥口令，模型只持久化 `credentialRef`。
批量重连按顺序补输 SSH 凭据，恢复时用原连接快照核对目标，不允许把权限偏好转绑到其他目标。
SFTP 待确认操作绑定原连接和代际，目录同步在交互 Shell 中通过 OSC 2 获取 `$PWD`。
目录链接允许进入，删除只作用于链接本身。每个连接的上传和下载共用一个批次队列，按操作类型和远端路径匹配完成通知，首个失败会停止剩余传输。
下载按当前目录快照解析选中项，跳过符号链接，整批确认覆盖后逐项检查本地目标。
两种视图共用 `HistoryLayout` 的显示行增量更新，以及 `TerminalDocument.h` 的逻辑行链接识别与快照复制。
QML 选区以活动屏首行为原点，按滚动偏移投影到视口，后台重排按逻辑行 ID 和格位置恢复回看锚点。

设置弹窗使用 ElaDialog 自动保留的标题栏空间，外层布局不再重复添加上边距。
设置页自身顶部留 8 px，内容布局直接从语言分组开始，不再叠加额外的 30 px
空白。程序主题与终端外观仍为两个独立设置入口。
设置页的「应用」分组保留窗口绘制模式、窗口特效和页面切换模式，不再提供
用户卡片显示开关或导航栏显示模式选项。

主窗口最小尺寸为 800×520。会话栏展开后终端可用宽度不足 640 逻辑像素时临时折叠，
回升到 688 时恢复。手动收起的侧栏保持收起，自动折叠不写入用户折叠偏好。
终端标签按标题与操作按钮宽度布局，限制在 112–300 逻辑像素，超长标题由 ElaTabBar 在右侧
显示省略号，完整文本保留在 Tooltip。同一 SSH 主机或基础别名打开多个标签时，按
现有标签名去重并依次追加 `:2`、`:3` 后缀（仅作用于显示名与工具面板/MCP 标题，
不改变已保存的会话配置别名）。每个标签的关闭按钮左侧有一个 22×22 Ela
连接动作：Running 时显示断开，Failed 且可重连时显示重连，连接/重连/关闭过渡态
隐藏。主动断开只关闭传输链路并保留 Transport 附加关系，后续仍走 Session 的
`reconnect()`，UI 不直接操作 Transport。
SSH 主动断开立即使旧代回调失效，已连接时同步发布一次断开通知，恢复标签和 Enter
重连入口。关闭标签不等待 SSH 工作线程退出；同一 Transport 的重连请求在旧线程退出后启动。
本地 Shell 异步关闭，旧进程退出前的重连请求由 Session 记下，关闭完成后启动；关闭会话会取消该请求。

终端鼠标中键点击与右键菜单“粘贴”共用系统剪贴板入口，仍经 Core 的粘贴编码
和 Session 输入通路发送。中键按下时粘贴一次，释放事件只消费，不向远端上报。
`TerminalLinkDetector` 按文档坐标识别活动屏与历史中的网页链接。`TerminalCore` 在同一模型锁下复制相关活动行并按需获取历史快照，渲染器按历史行 ID 和显示切片拼接软折行。宽字续格与折行占位不产生文本。OSC 8 目标优先于可见文字，普通文字匹配 `http://`、`https://` 和 `www.`，仅打开通过严格校验的 HTTP(S) 地址。

`VTAdapter` 经 libvterm 的 OSC 回调接收分片，每条载荷最多 8192 字节。会话内地址表最多保留最近 8192 个目标、合计 4 MiB，淘汰的标识失效。单元格随滚动、重排和历史压缩携带标识。内存历史块 v2 每格增加 4 字节，仍可读取 v1。

Ctrl 悬停通过覆盖层标出链接，Ctrl+左键命中时由默认浏览器打开，右键菜单保存点击时的地址。启用 VT 鼠标跟踪时未命中的点击交给终端应用。按住 Shift 优先本地选择。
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
配置层将 `ui.theme` 与 `terminal.appearance` / `terminal.colorScheme` 独立存储；
渲染行为按前端版本区分：QWidget 版切换应用主题不覆盖终端配色（用户明确「保存并应用」后，
`TerminalView` 监听合并的配置通知更新渲染器，不重建 Session、不清空内容）；QML 版则由
`UiThemeStore::applyToTerminalScheme()` 将当前 UI 主题的背景/前景/强调色及对比度校正
覆盖到终端有效配色上（仍保留已保存的 ANSI 方案名与字体配置）。JSON 的 `schemes` 使用
Windows Terminal 的命名 16 色格式，默认色、光标与选区分开配置。详见配置架构文档的「当前实现：终端配色」。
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
复用当前会话配置快照的交互能力和提示符正则。控制器通过 Core 有界队列编码文本、按键、粘贴和设备行尾，再经唯一 Arbiter/Transport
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
内存历史/LZ4（`novaterm_history`）、持久接收流录制（`novaterm_history_recording`）、离线历史读取与搜索（`novaterm_history_search`）与来源无关 `novaterm_evidence` 分别作为独立模块维护，组合边界与资源共享服务位于 `src/resources/`。
- **内存历史与 LZ4**：`novaterm_core` 单向依赖纯 C++17 `novaterm_history`。`terminal.historyCompression.enabled` 默认 `false`；默认普通块目标 512 KiB、上限 1 MiB，热区保留 2 MiB，每终端 live 预算 1 GiB，进程共享解码缓存 32 MiB（每存储 8 MiB）。读取返回 `PinnedHistoryLine`/`PinnedHistoryChunk`，GUI 滚动仅触发有界 `CacheOnly` 准备与整页预读，不阻塞 Parser/UI。重排、搜索与选区复制的后台顺序游标在解码竞争时等待共享资源通知，并定期复核取消与缓存 pin 释放。
- **持久录制与离线查询**：唯一 `SessionInputPump` 在文件传输分流后、Framer 前向 `HistoryService` 提供只读原始字节；录制默认关闭、手动启停。启用统一 MCP 后已有录制可直接读取和搜索，不随终端关闭或 MCP 停用删除。
- **终端解析批读约束**：`vterm_screen_get_cells()` 是 vendored libvterm 的 NovaTerm 扩展，只允许在 `VTAdapter` 内使用，与 `ScreenBuffer::writableRowSpan()` 配合按行同步。
- **MCP 准入与文件后端**：终端交互、任务启动及提权请求默认省略 `inputToken`（采用请求到达点内部准入，显式旧令牌仍严格校验）；全 20 工具要求必填英文显示字段 `a1_action`/`a2_target`/`a3_content`。`FileTransfers` 与 `SerialFileTransfers` 分别复用原 `SftpSession` 与 `SerialFileTransferController`/`TransferFileWorker`，本地安全读写后端已支持 Windows 与 Linux（macOS 未实现）。MCP 协议状态读取只查引用元数据不取密；托管提权适配器当前不可用，返回 `ELEVATION_ADAPTER_UNAVAILABLE`。

SFTP 的阻塞 worker 只持有共享状态、不可变连接参数和受生命周期保护的通知
邮箱，不捕获 SftpSession。放弃超时线程后，其队列、取消记录及 libssh 租约继续
存活，QObject 析构撤销接收者；晚到结果不会访问已析构窗口或会话对象。

MCP 只提供 NovaTerm 进程拥有的 Streamable HTTP 入口；旧 stdio 程序及
QLocalServer/QLocalSocket MCP 服务已删除。HTTP I/O worker 在 `nvterm-mcp-http`
事件循环内拥有服务器与连接，GUI 线程保留授权、会话目录和作业调度。
工具参数由 `ToolCodec` 解码为 `ToolCall`，通过统一 `BackendCall` 进入调度队列；
`PendingRequest` 保留同一 variant，不再为每类工具维护并行的可选字段。
文件传输请求在路径赋值时保存规范绝对路径、目录与文件名，供确认、重放和执行复用。发布前仍按当前授权与连接代际复核。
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

Renderer 读取稳定 Snapshot，把 DirtyRegion 转为 row-local、按 8-cell block 缓存的 Render Command（`RenderCommandRow::backgrounds`/`contents` 恒按 `cellColumn` 升序，由 `mergeRowCommandsIncremental()` 线性合并），仅上传变化的 GPU Buffer 区间；块指纹与整行 identity 由 Core 同一次遍历产出。备用屏在同批写入相距较远的位置时限量发布离散脏区，滚动仍沿用矩形搬移与合并。普通备用屏内容帧按块指纹剔除未变块，字体、配色、图集或尺寸失效时重建全帧。快照在模型锁内确定活动屏与尺寸，备用屏只读取活动行。P5 Renderer 使用完整 cluster GlyphKey、字体 fallback、灰度/彩色多页 Atlas、局部纹理上传、实例化 Quad、material batch 和 GPU 行槽位环；Glyph Atlas 和 GPU 资源只属于 Renderer。纯色图元直接输出颜色；块光标在其背景上重绘当前格的字形与装饰。

历史显示行布局（`TerminalRenderer::_historyLayout`）**常驻有效**，不再按是否回看丢弃：

- 仅当**列数**变化时发起一次异步全量 reflow（`ReflowEngine`，worker 线程、256 行分批、代际取消）。行数变化不影响折行，不触发重排。
- scrollback 增长或淘汰走增量维护：头部采用逻辑 head 移动索引（累计 ≥4096 且占存储一半时 compact），尾条逻辑行重折，其后新行逐条追加；宽字符提前软换行填充格在 `VTAdapter` 写入逻辑历史时按 libvterm 内部标记过滤。
- 整页翻页完成后沿移动方向预读至多一页冷块，缓存就绪通知核对视口映射与历史逻辑版本，匹配时避免重复全屏重绘。

Glyph 位图由 `AsyncGlyphRasterizer` 专用线程生成（请求/去重上限 512，结果上限 32，单图上限 256 KiB），只携带位图不持有 QRhi 对象；字体 generation 取消旧任务，析构停止并 join。GUI 线程在 `QRhiWidget` 绘制回调中消费位图并维护 Atlas 与 QRhi 资源。灰度和彩色字形优先分页存放，预算用满时可使用其他 RGBA8 页的空位，着色方式由每个字形决定。需要回收且所有页都在途时，位图保留在有界结果队列内，渲染器推进到最早回收帧后重新插入。

### 3.6 Transport

SSH event loop 同时监听网络与可靠 wakeup socket（Unix socketpair、Windows
本地 TCP 对），由控制入口主动唤醒，并按 keepalive/命令/monitor deadline 等待。
SSH→GUI 输入暂存上限 1 MiB，单次交付 64 KiB，最多一个 queued delivery；
暂停时保留数据并停止交付，恢复时重新调度，远端 EOF 等待已接收字节交付后再
发布 disconnected，显式关闭/重连使旧投递失效。`inboundStatistics()` 提供统计。
主 Shell 单轮读取上限 256 KiB 或 2 ms，辅助通道每 stream 为 64 KiB 或 2 ms；
预算耗尽而 libssh 仍有缓冲时立即进入下一轮，避免等待新网络事件。输入泵与
SSH 待写缓冲使用 head offset 消费，仅在空间不足或排空时整理。SSH 工作线程退出时，
无论建连失败还是远端断开，都停止本代写入并释放剩余写队列和额度，不丢弃待交付的入站尾包。

所有连接实现 `ITransport`：连接、断开、写入、resize、暂停读取、错误和字节到达。SSH、Serial、Telnet 必须使用与 Local PTY 相同的数据入口。

SFTP 由 `SftpSession` 的工作线程独立建连和回收，先释放 SFTP channel，再断开并释放其 SSH session。
单次命令和资源遥测等辅助 channel 复用终端连接，与交互 Shell 一起只在 SSH 工作线程访问该 libssh session。资源快速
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

本地 Shell 在平台输入队列腾出足够容量后继续发送积压输入。Linux 支持 pidfd 时用进程退出通知回收子进程，缺少该能力的环境沿用 waitpid 轮询。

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
| 内存历史压缩/冷读 Worker | `nvterm-history` | `HistoryCompressionService.cpp` |
| Search Worker | `nvterm-search` | `SearchEngine.cpp`（`Impl::run`） |
| Reflow Worker | `nvterm-reflow` | `LineLayout.cpp`（`ReflowEngine::Impl::run`） |
| Glyph Rasterization Worker | `nvterm-glyph` | `GlyphRasterizer.cpp`（`AsyncGlyphRasterizer::run`） |
| 后台文本复制 Worker | `nvterm-copy` | `TerminalRenderer.cpp` |
| SSH 会话 Worker | `nvterm-ssh` | `SshTransport.cpp`（`workerMain` → `WorkerLoop`：分阶段建连/认证/事件循环，统一 `teardown()`；持有 `shared_ptr<WorkerState>` 与连接代际，支持标签关闭后独立收尾） |
| 串口 I/O Worker | `nvterm-serial` | `SerialTransport.cpp`（`SerialIoThread::run`） |
| 串口文件传输 Worker | `nvterm-file` | `TransferFileWorker.cpp` |
| SFTP 会话 Worker | `nvterm-sftp` | `SftpSession.cpp`（`workerMain`） |
| MCP HTTP I/O Worker | `nvterm-mcp-http` | `HttpMcpServer.cpp` |
| MCP 提权凭据 Worker | `nvterm-mcp-cred` | `McpAccess.cpp` |
| MCP 历史搜索 Worker | `nvterm-mcp-srch` | `McpService.cpp` |
| ConPTY 生命周期线程 | `nvterm-conpty` | `ConPtySession.cpp`（`start`） |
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

P8 MCP 专项文档位于 `docs/architecture/stages/P8_AI_MCP_Interface/`；根目录保留架构、契约、缺口、游标、流程与验收顺序，`records/` 仅保存阶段验证与故障证据。

```text
src/
├── core/                # CoreTypes.h、ThreadNaming；核心算法不依赖 Qt（门面仍待拆分）
│   ├── terminal/        # BoundedByteQueue、TerminalCore、VTAdapter、ScreenBuffer、KeyMapper
│   ├── scrollback/      # ChunkedScrollback、ScrollbackChunk、Snapshot、LineLayout、TerminalLog
│   └── search/          # SearchEngine（异步、generation 取消）
├── history/             # 纯 C++17 内存历史/LZ4 块编解码、共享预算缓存与后台压缩服务；无 Qt
├── recording/           # 持久接收流录制、块文件存储、SQLite 索引与保留策略
├── historysearch/       # 离线历史授权、分页读取、字面搜索与投影；端口注入数据源
├── evidence/            # 来源无关 Evidence 存储与导入资源
├── resources/           # 资源共享应用服务与录制源端口适配
├── filetransfer/        # P9 独立 X/Y/ZMODEM 协议库，纯 C++17，无 Qt
├── transport/           # ITransport ← LocalShell / Ssh / Serial / Telnet
├── session/             # TerminalSession、SessionFactory、InputPump、SessionDirectory、SessionStore、SftpSession
│   ├── automation/      # TerminalEvidenceModel
│   └── transfer/        # 串口文件传输 Qt 门面与单任务文件 worker
├── credential/          # CredentialStore（Windows 凭据库 / freedesktop Secret Service / 内存回退）
├── profile/             # ProfileStore（当前仅 MemoryProfileStore）
├── renderer/
│   ├── font/            # FontManager（基于 Qt QFontDatabase 的主字体 + fallback，generation 失效）
│   ├── glyph/           # GlyphAtlas（多页）、GlyphCache、AsyncGlyphRasterizer
│   ├── gpu/             # RowSlotMap、BufferBudget、MaterialBatcher、RendererCapabilities
│   └── shaders/         # .vert/.frag，经 qt_add_shaders 编译为 .qsb
├── platform/
│   ├── windows/conpty/  # ConPtyApi、ConPtySession、WinHandle
│   └── linux/pty/       # PtySession
├── service/             # ConfigManager、LanguageManager、TerminalSchemeStore、ResourcePrefetch、HistoryRecordingBinding
├── capabilities/        # 能力目录、准入与类型化端口（无 HTTP/UI）
├── mcp/                 # P8 Streamable HTTP、wire、授权、观察/任务与文件传输
└── ui/                  # app/、models/、pages/、terminal/、widgets/
tests/
├── core/  renderer/  session/  transport/  mcp/  capabilities/  filetransfer/
├── history/  recording/  historysearch/  resources/  evidence/  ui/
├── history-noqt/        # 不经过根 Qt 配置的独立纯 C++ 历史后端验证
└── benchmarks/          # core/、renderer/、history/、repro/、serial-stress/、archive/
third_party/
├── ElaWidgetTools/      # FluentUI Qt 控件库
├── libvterm-0.3.3/      # VT 解析器（含本地扩展与修复）
├── libssh-0.12.2/       # SSH/SFTP 库
├── libtelnet/           # Telnet 协议库（保持上游源码）
├── lz4-1.10.0/          # LZ4 压缩库（保持上游源码）
├── openssl-3.5.7/       # OpenSSL 源码（Windows 预编译）
├── conpty-1.25.261109001/ # Windows 随附 ConPTY 运行时
└── clink.1.9.27.83514e/ # Windows CMD 增强组件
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
| 内存 | 有明确预算 | 每终端历史默认按 1 GiB live 预算（`ChunkedScrollback::DefaultMaxBytes`）淘汰最早内容 |

所有性能结果必须注明 OS、CPU、GPU、Qt、编译器、Release 配置、数据集、时长和统计口径。

## 11. 架构决策检查表

- 新类型是否泄漏 libvterm、QRhi 或具体 Transport？
- 跨线程数据是否不可变或受明确同步保护？
- 队列是否有容量、背压、统计、停止和取消？
- Session 关闭、resize、重连时事件顺序是否确定？
- 单字符变化是否避免全屏扫描和全量上传？
- 配置热更新是否明确影响应用、Profile 或当前 Session？
- 新功能是否有正确性测试、压力测试和 Release 指标？
