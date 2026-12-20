/**
 * @file   Application.cpp
 * @brief  应用程序单例实现：启动流程与翻译加载。
 *
 * init() 依次确定主题、按主题设置应用调色板、初始化 ElaApplication、加载
 * LanguageManager 翻译、构建并显示 MainWindow。shutdown() 在 a.exec() 返回
 * 后调用，提前释放窗口避免退出崩溃。
 *
 * 原生 Qt 控件的深色外观依赖两件事：这里设置的 QApplication 调色板，以及
 * Windows 10 上由 main() 改用的 windows11 style（详见 main.cpp 的说明）。
 */
#include "Application.h"
#include "history/HistoryCompressionService.h"
#include "recording/HistoryService.h"
#include "resources/RecordingHistoryReadAdapter.h"
#include "resources/ResourceSharingService.h"
#include <QStandardPaths>
#include "MainWindow.h"
#include "UiThemeApplier.h"
#include "mcp/McpService.h"
#include "ElaApplication.h"
#include "ElaTheme.h"
#include "service/LanguageManager.h"
#include "service/ConfigManager.h"
#include "ui/pages/SettingsPage.h"

#include <QApplication>
#include <QPalette>

#ifdef Q_OS_WIN
#include <QCoreApplication>
#endif

Application::~Application() = default;

Application& Application::instance()
{
    // Meyers 单例 — 线程安全的延迟初始化，程序退出时销毁。
    static Application app;
    return app;
}

void Application::shutdown()
{
    if (_mcpService) _mcpService->stop();
    _mainWindow.reset();
    if (_mcpService) _mcpService->setHistorySource(nullptr);
    _historyRecording.reset();
    _mcpService.reset();
    _resourceSharing.reset();
    if (_historyRuntime) _historyRuntime->stop();
    _historyRuntime.reset();
}

QPalette Application::makePalette(bool darkMode)
{
    return NovaTerm::Ui::UiThemeApplier::makePaletteForMode(darkMode);
}

void Application::init()
{
    // 顺序很重要：
    //   1. 加载持久化配置。
    //   2. 从配置读取主题设置，若为 "auto" 则检测系统主题；
    //      必须在 eApp->init() 之前设置，因为 ElaApplication 构造时会读取
    //      eTheme->getThemeMode() 来初始化内部状态。
    //      提前设置主题可避免跟随系统时，系统为深色主题而程序启动出现
    //      短暂的白色主题闪烁。
    //   3. 按主题设置 QApplication 调色板，原生 Qt 控件靠它取色。
    //   4. eApp->init() 启动 ElaWidgetTools 运行时（主题、字体、特效）；
    //      必须在任何 Ela 控件构造之前调用。
    //   5. 应用语言，然后构建主窗口，使控件在首次绘制时即可看到最终状态。
    //
    // Windows 10 的 style 替换比这里更早，在 main() 里 QApplication 构造之前
    // 通过 QT_STYLE_OVERRIDE 完成（见 main.cpp）。

    // 第一步：加载（或创建）持久化配置，以便尽早确定 UI 主题与预设
    ConfigManager::instance().load();

    // 第二步：在 eApp->init() 之前应用 UiThemeStore 预设到 ElaTheme 与 QPalette，
    // 防止默认亮色主题闪烁；同时安装 Qt 6 系统深浅色监听。
    NovaTerm::Ui::UiThemeApplier::instance().applyFromConfig(true);
    NovaTerm::Ui::UiThemeApplier::instance().installSystemThemeWatcher();

    // 第四步：初始化 ElaWidgetTools 运行时
    eApp->init();

    // ── 语言 ──────────────────────────────────────────────
    QString savedLang = ConfigManager::get<QString>("ui.language");
    LanguageManager::instance().install(savedLang);

    // 稳定本机端点便于客户端重连；测试门面默认使用系统分配端口。
    const QString portSetting = qEnvironmentVariable("NOVATERM_MCP_HTTP_PORT");
    bool validPort = false;
    const uint configuredPort = portSetting.toUInt(&validPort);
    const quint16 mcpPort = validPort && configuredPort > 0 && configuredPort <= 65535
        ? quint16(configuredPort) : quint16(38973);
    // 默认仅回环；显式启用局域网访问时才恢复保存的网卡地址，地址已失效则回退。
    const bool mcpLanAccess = ConfigManager::get<bool>("mcp.lanAccess", false);
    QString mcpListenAddress = ConfigManager::get<QString>("mcp.listenAddress", QStringLiteral("127.0.0.1")).trimmed();
    if (!mcpLanAccess || !NovaTerm::Mcp::Service::availableLanAddresses().contains(mcpListenAddress))
        mcpListenAddress = QStringLiteral("127.0.0.1");
    _mcpService = std::make_unique<NovaTerm::Mcp::Service>(
        QString{}, QString{}, nullptr, nullptr, mcpPort, mcpListenAddress);
    _resourceSharing = _mcpService->resources();
    _historyRuntime = std::make_shared<NovaTerm::HistoryCompressionService>();
    _historyRecording = std::make_unique<NovaTerm::Recording::HistoryService>(
        QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + "/history");
    _resourceSharing->setHistorySource(NovaTerm::Recording::recordingReadPort(_historyRecording.get()));
    _mainWindow = std::make_unique<MainWindow>(nullptr, _historyRuntime);

    // ElaWindow 构造函数中 setObjectName("ElaWindow") 并设
    // 样式表 #ElaWindow{background:transparent}。
    // 窗口拖动时 Qt 不填充 backing store，脏帧透出造成闪烁。
    // 两重修复：
    //   1. 改 objectName 使原 #ElaWindow 选择器失效
    //   2. 追加 #NovaTermMainWindow 选择器用主题色填充背景，并随主题切换重写
    _mainWindow->setObjectName("NovaTermMainWindow");
    _mainWindow->setAutoFillBackground(true);
    {
        // ElaWindow 的原始样式表留作基准：下面按主题重写背景规则时必须以它为底
        // 重建，反复 append 会不断堆积同名规则。
        const QString baseStyleSheet = _mainWindow->styleSheet();
        auto* const window = _mainWindow.get();
        const auto applyWindowBackground =
            [window, baseStyleSheet](ElaThemeType::ThemeMode mode) {
            const QColor bg = ElaThemeColor(mode, WindowBase);
            QPalette palette = window->palette();
            palette.setColor(QPalette::Window, bg);
            window->setPalette(palette);
            window->setStyleSheet(
                baseStyleSheet
                + QStringLiteral("\n#NovaTermMainWindow { background-color: %1; }")
                      .arg(bg.name()));
        };
        applyWindowBackground(eTheme->getThemeMode());

        // 这条连接不能省：**QSS 的 background-color 优先级高于 QPalette**，所以
        // 只靠 MainWindow 的 themeModeChanged 处理器同步 palette 改不动窗口底色。
        // 漏掉它的后果是切换主题后底色停留在启动时的值 —— 深色启动再切浅色时，
        // 各控件都转成浅色而窗口底色仍是 #202020，「系统资源」这类大面积透出窗口
        // 背景的自绘面板会呈现深底 + 浅色控件的割裂外观。
        QObject::connect(eTheme, &ElaTheme::themeModeChanged, window,
                         applyWindowBackground);
        QObject::connect(&NovaTerm::Ui::UiThemeApplier::instance(),
                         &NovaTerm::Ui::UiThemeApplier::themeChanged,
                         window, [applyWindowBackground](const NovaTerm::Ui::ResolvedUiTheme& t) {
                             applyWindowBackground(t.isDark ? ElaThemeType::Dark
                                                            : ElaThemeType::Light);
                         });
    }

#ifdef Q_OS_WIN
    // 全局安装系统主题变更监听，不依赖 SettingsPage 是否打开
    static ThemeChangeWatcher themeWatcher;
    QCoreApplication::instance()->installNativeEventFilter(&themeWatcher);
#endif
}
