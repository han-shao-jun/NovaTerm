# NovaTerm

NovaTerm 是基于 Qt 6 的跨平台终端模拟器和 SSH 客户端，适用于日常终端操作、
远程服务器管理和嵌入式设备调试。界面采用 ElaWidgetTools 的 FluentUI 风格，
终端解析使用 libvterm，渲染使用 Qt QRhi。

## 主要特性

- **多协议连接**：本地 Shell、SSH、Telnet 和串口，支持多标签会话。
- **终端显示**：ANSI/VT 解析、Unicode 文本、历史回看、内容搜索与高亮。
- **GPU 渲染**：使用 QRhi，支持 OpenGL、Vulkan、D3D 等图形后端。
- **外观设置**：深浅色界面、独立终端配色方案、字体与文本高亮配置。
- **SFTP 文件管理**：上传、下载、目录浏览、创建、重命名、权限修改与删除。
- **串口文件传输**：支持 XMODEM、YMODEM、ZMODEM 发送和接收，提供进度与取消操作。
- **远程系统监控**：查看 SSH 主机的系统资源信息。
- **历史与录制**：可选 LZ4 内存历史压缩，以及手动启停的持久录制和离线查询。
- **AI MCP 接入**：外部 Agent 可观察和操作已连接终端、查询历史、等待文本、跟踪任务及传输文件。

项目面向 Windows、Linux 和 macOS。具体平台能力见 [MCP 使用说明](docs/MCP_Usage.md)
和[架构文档](docs/architecture/README.md)；macOS 的 MCP 本地文件访问后端尚未实现。

## 使用说明

Windows 上，主窗口在首次显示前准备终端所需的 GPU 合成，普通弹窗默认使用光栅绘制。
需要对照排查时，可在启动前设置 `QT_WIDGETS_RHI=1` 对所有窗口启用 GPU 合成。
此时若覆盖图形后端，
NovaTerm 优先采用有效的 `NOVATERM_RHI_API`，其次采用有效的 `QT_WIDGETS_RHI_BACKEND`，
并让终端和普通界面使用同一个后端。

### 连接与文件传输

在会话界面选择本地 Shell、SSH、Telnet 或串口并填写连接参数。
QML 版可拖动标签调整顺序，切换标签时保留各自的历史回看位置、字号缩放和搜索状态。双击单词默认选中并复制，可在“设置 → 常规”关闭自动复制。菜单键在输入光标处打开终端菜单，支持跳到顶部或底部。中键默认粘贴；终端程序接管鼠标时，中键交给程序，Shift+中键仍可本地粘贴。
右键终端标签选择“编辑”。确认重连会结束原会话并在原位置使用新参数连接；若该标签关联自历史记录，会同步更新该历史条目（更改连接参数时会清除宽松权限偏好）；原记录已被其他会话改写或删除时，只替换当前标签，不改动历史。QML 版编辑默认本地终端标签时按新建会话登记，默认终端的记录和偏好保持不变。
SSH 密码和私钥口令在 QML 版中不会回填：编辑时留空会保留当前凭据，勾选“清除已保存的口令”可移除私钥口令；更改主机、端口、用户名、认证方式或私钥文件后需重新输入。
SSH 会话可通过 SFTP 面板管理远端文件，也可打开系统资源监控面板。
在 QML 版 SFTP 面板中，点击上传按钮可选择文件或文件夹，也可将本地文件或文件夹拖到远端文件列表，上传到当前目录。

按住鼠标左键上下拖动或用 Shift 连选，Ctrl 点击可增减选中项，Ctrl+A 全选。多选后按 Enter 或点击下载按钮，选择一次本地目录即可批量下载。悬停在文件或目录上可查看按本地时区显示的修改时间。

单选远端文件或目录，右键选择“修改权限”，可勾选读写执行权限或直接输入 3～4 位八进制值，确认后生效。
多选时不提供删除、重命名或修改权限。

QML 版新建串口会话时，若检测到多个串口，可勾选“多选”，为各端口使用相同参数分别打开标签。编辑已有会话时只处理单个端口。

已连接的8数据位串口可直接在侧边“串口文件传输”面板（串口标签下替换 SFTP 面板）
选择协议、方向和文件或接收目录并开始传输，也可从终端右键菜单打开完整的传输窗口。默认先在设备端启动对应收发程序，再点击“开始”。

发送 ZMODEM 文件时，两个入口都可勾选“在设备上执行 rz”（默认关闭）。确认对端已停在空白 Shell 提示符且安装了 `rz`，再点击“开始”。NovaTerm 接管串口后只发送一次 `rz` 和回车，等待设备握手。若已手动运行 `rz`，请勿勾选；终端不会自动识别或隐藏手动命令的输出。

XMODEM 接收可填写真实文件长度，留空时保留末包填充；YMODEM/ZMODEM 接收选择目录。
已有接收文件不会被覆盖，接收目录需支持硬链接。

### 终端缩放

在 QML 版中，按住 Ctrl 滚动鼠标滚轮，或用 `Ctrl + +`、`Ctrl + -` 调整终端字号。`Ctrl + 0` 恢复设置中的字号。窗口或侧栏改变终端可用空间时，行列数会随之调整。

### 打开网页链接

在终端或滚动历史中按住 Ctrl，将鼠标移到网址上，手形光标和下划线会标出链接范围。
Ctrl + 左键使用系统默认浏览器打开，右键可选择“打开链接”或“复制链接地址”。
支持 `http://`、`https://`、`www.`、自动折行的网址和 OSC 8 网页链接。按住 Shift 可优先选择文本。

### 历史与录制

设置中的“压缩终端历史”为可选功能，默认关闭。关闭压缩后已有历史仍可回看、
复制和搜索，无需重连；达到历史预算时仍会淘汰最旧内容。
内存历史压缩不等于持久保存，需要保留接收流时可在主菜单“历史录制”中手动启停录制。

### AI MCP 接入

MCP 服务默认关闭，启用后默认地址为 `http://127.0.0.1:38973/mcp`，默认只监听回环；
可在 MCP 设置中显式开启局域网访问并选择本机网卡地址。
所有 AI 客户端共用统一 Bearer token 和权限，只访问已连接会话。
新就绪连接默认开启读取、文件传输、输入、提权选择和清空五项权限，用户可逐项撤销；
权限开启不代表该连接的提权适配器可用。
授权表还提供默认关闭的“宽松权限”：勾选后向 AI 声明当前任务内的普通命令已获授权，无需逐条对话确认。
历史会话会记住此选择，重连就绪后自动恢复。QML 版从历史列表打开会话或手动重连关联标签时，会先重读磁盘上的历史配置。QML 版普通启动的默认本地终端也会记住此选择，带启动命令的临时终端除外。取消勾选或撤销读取、执行权限会清除该偏好。客户端强制工具审批仍由客户端控制。

文件传输使用完整路径，首次上传需要确认，相同路径组合可记忆；SFTP 默认不覆盖目标。
启用 MCP 后可读取已有录制，录制本身仍由用户手动开启。
客户端配置、工具说明和权限边界见 [MCP 使用说明](docs/MCP_Usage.md)。

## 从源码构建

### 环境要求

- CMake 3.20+、Qt 6.8+、支持 C++17 的编译器。
- Qt 组件：Widgets、Svg、ShaderTools、LinguistTools、SerialPort、Network、HttpServer、Sql；测试还需 Test。
- Linux 另需 Qt DBus、系统 OpenSSL 开发库、libudev 开发库，以及 Qt GUI 所需的 OpenGL / XKB 开发库；macOS 需 OpenSSL 开发库。
- Windows 需 Windows 10 1809+、MSVC 2022，并预编译仓库内 OpenSSL。
- 以下 Ninja 构建示例需要安装 Ninja。第三方源码随仓库提供。

### Linux 依赖安装

除 Qt 6.8+ SDK（需包含上述组件）外，Linux 从源码构建和运行还需安装编译器、构建工具及系统开发库：

- **Debian / Ubuntu**：

  ```bash
  sudo apt install build-essential cmake ninja-build pkg-config \
    libssl-dev libudev-dev libgl1-mesa-dev libegl-dev libxkbcommon-dev libxcb-cursor0
  ```

  如需打包 DEB，还需安装 `dpkg-dev`（供 CPack 生成动态库依赖）。

- **Fedora / RHEL**：

  ```bash
  sudo dnf install gcc-c++ cmake ninja-build pkgconf-pkg-config \
    openssl-devel systemd-devel mesa-libGL-devel mesa-libEGL-devel libxkbcommon-devel xcb-util-cursor
  ```

- **Arch Linux**：

  ```bash
  sudo pacman -S --needed base-devel cmake ninja pkgconf \
    openssl systemd-libs mesa libxkbcommon xcb-util-cursor
  ```

若不使用 Qt 官方 SDK 而改用发行版仓库中的 Qt 6.8+ 开发包，还需一并安装 Qt Widgets 私有头文件（例如 Debian / Ubuntu 上的 `qt6-base-private-dev`）以构建 `ElaWidgetTools`。

### Linux / macOS

从仓库根目录运行：

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="/path/to/Qt/6.8.3/platform"
cmake --build build --parallel 4
```

将 `CMAKE_PREFIX_PATH` 替换为本机 Qt SDK 路径。项目也提供按平台预置的路径，
与本机一致时可以省略该参数。已有构建目录应继续使用原生成器；切换生成器请新建目录。

QML 版 `NovaTermQml` 默认直接构建，需要 Qt Quick、Quick Controls 2
与 Qt Labs QmlModels 模块。界面库 HuskarUI 已随仓库提供于 `third_party/HuskarUI`。

QML 版使用 `--no-mcp` 可禁用 MCP 接入并启用临时预览存储。传入 `--config`、`--sessions-file`、
`--capture-png` 或 `--smoke-exit-ms` 也会进入预览模式，显式指定的配置和会话文件仍会保存。

启用基准目标后，可构建 `novaterm_render_compare`，在同一显示环境分别传入
`widgets` 和 `qml`，比较输入到渲染版本追平的耗时、进程 CPU 时间和连续输出吞吐。
对比时请核对两次输出的终端行列数一致。

### Windows

首次构建前运行 OpenSSL 预编译脚本，PATH 中需要 `perl.exe` 和 `nasm.exe`：

```bat
scripts\build-OpenSSL-thirdparty.bat
```

在 **x64 Native Tools Command Prompt for VS 2022** 中运行：

```bat
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="C:/path/to/Qt/6.8.3/msvc2022_64"
cmake --build build --parallel 4
```

也可使用 Visual Studio 多配置生成器：

```bat
cmake -S . -B build-vs -G "Visual Studio 17 2022" -A x64 -DCMAKE_PREFIX_PATH="C:/path/to/Qt/6.8.3/msvc2022_64"
cmake --build build-vs --config Release
```

`scripts/build-novaterm.bat` 含本机固定路径，不作为通用构建入口。

## 打包与安装

QWidget 和 QML 版共用项目版本号，默认同时启用并可分别打包，按需执行以下命令。
每条命令会构建对应的主程序及其依赖，产物写入构建目录。

```bash
cmake --build build --config Release --target package-widgets
cmake --build build --config Release --target package-qml
```

| 版本 | 包名前缀 | 仅打包 ZIP | CPack 配置 | Linux 启动命令 |
| --- | --- | --- | --- | --- |
| QWidget | `novaterm-` | `package-zip` | `CPackConfig.cmake` | `novaterm` |
| QML | `novaterm-qml-` | `package-qml-zip` | `CPackQmlConfig.cmake` | `novaterm-qml` |

原有 `package` 目标仍打包 QWidget 版。Linux 生成 DEB 和 ZIP，Windows 生成 ZIP，macOS 生成 DMG 和 ZIP。
文件名包含版本、平台和架构。若已构建对应主程序，可直接用 CPack 指定生成器和输出目录，
例如仅生成 QML 版 DEB，也可用安装组件将单个版本部署到临时目录。

```bash
cpack --config build/CPackQmlConfig.cmake -C Release -G DEB -B build/packages
cmake --install build --config Release --component Qml --prefix build/stage-qml
cmake --install build --config Release --component Widgets --prefix build/stage-widgets
```

若使用 `build-qml` 或 `build-vs` 等构建目录，请相应替换命令中的 `build`。
Debian / Ubuntu 可用 `sudo apt install ./实际文件名.deb` 安装。两个 DEB 可并存，
各自使用独立的桌面入口和运行库目录，默认仍共用用户配置。解压 ZIP 后，从包内 `bin/`
运行对应启动程序，Windows 下分别为 `NovaTerm.exe` 和 `NovaTermQml.exe`。macOS 直接打开对应的 `.app`。

更新安装不会自动重启已有实例；保存当前工作后重新启动以加载新程序。
便携包需要完整解压，不能只拷贝单个可执行文件。Linux 包包含输入法及桌面主题插件，
输入法服务仍由系统提供；历史录制需要包内 QSQLITE 插件。

## 配置与凭据

全局设置保存在用户配置目录的 `NovaTerm/novaterm.json`：

| 平台 | 默认位置 |
| --- | --- |
| Linux | `~/.config/NovaTerm/novaterm.json`，遵循 `XDG_CONFIG_HOME` |
| Windows | `%LOCALAPPDATA%\NovaTerm\novaterm.json` |
| macOS | `~/Library/Preferences/NovaTerm/novaterm.json` |

首次运行使用默认配置。会话历史和凭据由独立存储服务管理。
Linux 凭据使用 freedesktop Secret Service（如 gnome-keyring / KWallet）；
没有可用密钥环时仍可运行，但 SSH 密码不会持久保存到下次启动。

## 文档与参与

- [MCP 使用说明](docs/MCP_Usage.md)
- [统一架构](docs/ARCHITECTURE.md)与[模块文档索引](docs/architecture/README.md)
- [开发协作与测试指南](AGENTS.md)
- [项目仓库与问题反馈](https://gitee.com/han-shao-jun/NovaTerm)

欢迎提交 Issue 和 Pull Request。代码贡献应遵循现有风格、完成相关验证并同步使用说明。

## 许可证

项目源码采用 GPLv2+，详见 [LICENSE](LICENSE)。使用开源 Qt HTTP Server 构建并
分发的组合程序需遵守 GPLv3 分发要求，发行包附带 [LICENSE.GPL3](LICENSE.GPL3)。
LZ4 库采用 [BSD-2-Clause](third_party/lz4-1.10.0/lib/LICENSE)；
Windows 发行包随附微软 ConPTY 运行时（`conpty.dll`、`OpenConsole.exe`），采用
[MIT](third_party/conpty-1.25.261109001/LICENSE)，来源与哈希见
[说明](third_party/conpty-1.25.261109001/README.md)；本地 Shell 优先使用它，
设置环境变量 `NOVATERM_CONPTY=system` 可改用系统 ConPTY。
QML 版使用的 HuskarUI 采用 [MIT](third_party/HuskarUI/LICENSE)，其内含的
QWindowKit 采用 [Apache-2.0](third_party/HuskarUI/3rdparty/qwindowkit/LICENSE)。
其他依赖的许可见各自源码目录。
