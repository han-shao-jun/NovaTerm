# ConPTY 1.25.261109001（随包伪控制台）

微软 Windows Terminal 项目发布的 ConPTY 运行时，NovaTerm 本地 Shell 优先加载它，
找不到或加载失败时回退系统 kernel32 ConPTY。

- 来源：NuGet 包 `Microsoft.Windows.Console.ConPTY` 1.25.261109001
  （项目 <https://github.com/microsoft/terminal>），nupkg SHA-256
  `3D77F535DF848E44225C2A8912AC844FECB23F3057732B639F3034B587496F09`。
- 许可：MIT，见同目录 [LICENSE](LICENSE)（取自 microsoft/terminal 仓库）。
- 文件：只保留 x64 与 arm64 的 `conpty.dll`（包内 `runtimes/win-<arch>/native/`）和
  `OpenConsole.exe`（包内 `build/native/runtimes/<arch>/`），均为 Microsoft Corporation
  Authenticode 签名，文件版本 1.25.2611.09001。二进制未经修改。

| 文件 | SHA-256 |
| --- | --- |
| x64/conpty.dll | E971856F89748DC3B458125E9AFDD79B5E9574A7C937676116D3CBBD3B71F492 |
| x64/OpenConsole.exe | B17E48B07EF153B420F0A6E178BACD31FB4C3390E21AE746586213FC0719A775 |
| arm64/conpty.dll | 3608CEF830A1C4FBBF3981594AD3F64EBE2DF6DB98FE43A48A4CA7D2875D8959 |
| arm64/OpenConsole.exe | C04334F450B5731930B63A28AC4DA8A058367242DBCF2FB9B323EA25E5A23252 |

为什么需要：Windows 10 自带的 ConPTY 对全屏 TUI 只转发视口重绘，并吞掉
`?1049h` 备用屏和鼠标模式，导致 Claude Code 等程序的历史无法回滚、滚轮无法上报。
新版 ConPTY 透传这些模式。

升级：从同名 NuGet 包取对应文件替换本目录，更新目录名、本说明的版本与哈希，
以及根 `CMakeLists.txt` 中的 `NOVATERM_CONPTY_DIR`。
