/**
 * @file AppController.h
 * @brief M3 应用级配置、主题、语言与终端外观控制器（NTQ-301 / NTQ-303）。
 *
 * 配置层分离应用 UI 主题（ui.theme）与终端方案（terminal.appearance / terminal.colorScheme）
 * 及字体（terminal.fontFamily / terminal.fontSize）；QML 版渲染时切换应用主题会经
 * UiThemeStore::applyToTerminalScheme() 覆盖终端有效背景/前景/光标/选区色（与 QWidget 版
 * 独立渲染的设计有意区分），但不改写已保存的终端配色方案名与字体配置。
 * 复用既有 ConfigManager、TerminalSchemeStore 与 LanguageManager，不改变 JSON 配置格式。
 */
#pragma once

#include "PromptService.h"
#include "renderer/TerminalColorScheme.h"

#include <QColor>
#include <QFont>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QVariantList>
#include <QVariantMap>
#include <memory>

class QTemporaryDir;

namespace NovaTerm::Ui {

class AppController : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QString uiTheme READ uiTheme NOTIFY uiThemeChanged)
    Q_PROPERTY(bool uiDark READ uiDark NOTIFY uiThemeChanged)
    Q_PROPERTY(QString lightUiThemeId READ lightUiThemeId NOTIFY uiThemeChanged)
    Q_PROPERTY(QString darkUiThemeId READ darkUiThemeId NOTIFY uiThemeChanged)
    Q_PROPERTY(QString activeUiThemeId READ activeUiThemeId NOTIFY uiThemeChanged)
    Q_PROPERTY(QString activeUiThemeName READ activeUiThemeName NOTIFY uiThemeChanged)
    Q_PROPERTY(QString accentMode READ accentMode NOTIFY uiThemeChanged)
    Q_PROPERTY(QString customAccent READ customAccent NOTIFY uiThemeChanged)
    Q_PROPERTY(QVariantList lightUiThemes READ lightUiThemes CONSTANT)
    Q_PROPERTY(QVariantList darkUiThemes READ darkUiThemes CONSTANT)
    Q_PROPERTY(QVariantList accentPresets READ accentPresets CONSTANT)
    Q_PROPERTY(QVariantMap uiPalette READ uiPalette NOTIFY uiThemeChanged)
    Q_PROPERTY(QString language READ language NOTIFY languageChanged)

    Q_PROPERTY(QString terminalAppearance READ terminalAppearance NOTIFY terminalAppearanceChanged)
    Q_PROPERTY(QString terminalSchemeName READ terminalSchemeName NOTIFY terminalAppearanceChanged)
    Q_PROPERTY(QStringList availableSchemeNames READ availableSchemeNames NOTIFY schemesChanged)
    Q_PROPERTY(QString terminalFontFamily READ terminalFontFamily NOTIFY terminalAppearanceChanged)
    Q_PROPERTY(int terminalFontSize READ terminalFontSize NOTIFY terminalAppearanceChanged)
    Q_PROPERTY(QColor terminalBackgroundColor READ terminalBackgroundColor NOTIFY terminalAppearanceChanged)
    Q_PROPERTY(QColor terminalForegroundColor READ terminalForegroundColor NOTIFY terminalAppearanceChanged)
    Q_PROPERTY(QVariantList terminalPalettePreview READ terminalPalettePreview NOTIFY terminalAppearanceChanged)

    Q_PROPERTY(int windowWidth READ windowWidth NOTIFY windowStateChanged)
    Q_PROPERTY(int windowHeight READ windowHeight NOTIFY windowStateChanged)
    Q_PROPERTY(bool windowMaximized READ windowMaximized NOTIFY windowStateChanged)
    Q_PROPERTY(bool sidebarCollapsed READ sidebarCollapsed NOTIFY windowStateChanged)
    Q_PROPERTY(int sidebarExpandedWidth READ sidebarExpandedWidth NOTIFY windowStateChanged)
    Q_PROPERTY(bool sftpPanelVisible READ sftpPanelVisible WRITE setSftpPanelVisible NOTIFY windowStateChanged)
    Q_PROPERTY(bool systemMonitorPanelVisible READ systemMonitorPanelVisible WRITE setSystemMonitorPanelVisible NOTIFY windowStateChanged)
    Q_PROPERTY(bool sftpPanelCollapsed READ sftpPanelCollapsed WRITE setSftpPanelCollapsed NOTIFY windowStateChanged)
    Q_PROPERTY(bool systemMonitorPanelCollapsed READ systemMonitorPanelCollapsed WRITE setSystemMonitorPanelCollapsed NOTIFY windowStateChanged)
    Q_PROPERTY(QString sftpDockArea READ sftpDockArea WRITE setSftpDockArea NOTIFY windowStateChanged)
    Q_PROPERTY(QString systemMonitorDockArea READ systemMonitorDockArea WRITE setSystemMonitorDockArea NOTIFY windowStateChanged)
    Q_PROPERTY(int leftDockExpandedWidth READ leftDockExpandedWidth WRITE setLeftDockExpandedWidth NOTIFY windowStateChanged)
    Q_PROPERTY(int rightDockExpandedWidth READ rightDockExpandedWidth WRITE setRightDockExpandedWidth NOTIFY windowStateChanged)
    Q_PROPERTY(int topDockExpandedHeight READ topDockExpandedHeight WRITE setTopDockExpandedHeight NOTIFY windowStateChanged)
    Q_PROPERTY(int bottomDockExpandedHeight READ bottomDockExpandedHeight WRITE setBottomDockExpandedHeight NOTIFY windowStateChanged)
    Q_PROPERTY(bool historyCompressionEnabled READ historyCompressionEnabled WRITE setHistoryCompressionEnabled NOTIFY historyCompressionChanged)
    Q_PROPERTY(bool copyOnDoubleClick READ copyOnDoubleClick WRITE setCopyOnDoubleClick NOTIFY copyOnDoubleClickChanged)
    Q_PROPERTY(bool confirmExit READ confirmExit WRITE setConfirmExit NOTIFY confirmExitChanged)
    Q_PROPERTY(QString homePath READ homePath CONSTANT)
    Q_PROPERTY(QString defaultShellDisplay READ defaultShellDisplay CONSTANT)
    Q_PROPERTY(QString appVersion READ appVersion CONSTANT)
    Q_PROPERTY(QString qtVersion READ qtVersion CONSTANT)

public:
    explicit AppController(QObject* parent = nullptr);
    ~AppController() override;

    /** @brief 从 ConfigManager 同步当前内存状态并安装翻译。 */
    void initialize(const QString& configFilePath = {});

    [[nodiscard]] QString uiTheme() const { return _uiTheme; }
    [[nodiscard]] bool uiDark() const;
    [[nodiscard]] QString lightUiThemeId() const { return _lightUiThemeId; }
    [[nodiscard]] QString darkUiThemeId() const { return _darkUiThemeId; }
    [[nodiscard]] QString activeUiThemeId() const;
    [[nodiscard]] QString activeUiThemeName() const;
    [[nodiscard]] QString accentMode() const { return _accentMode; }
    [[nodiscard]] QString customAccent() const { return _customAccent; }
    [[nodiscard]] QVariantList lightUiThemes() const;
    [[nodiscard]] QVariantList darkUiThemes() const;
    [[nodiscard]] QVariantList accentPresets() const;
    [[nodiscard]] QVariantMap uiPalette() const;
    [[nodiscard]] QString language() const { return _language; }

    [[nodiscard]] QString terminalAppearance() const { return _terminalAppearance; }
    [[nodiscard]] QString terminalSchemeName() const { return _terminalScheme.name; }
    [[nodiscard]] QStringList availableSchemeNames() const { return _schemeNames; }
    [[nodiscard]] QString terminalFontFamily() const { return _fontFamily; }
    [[nodiscard]] int terminalFontSize() const noexcept { return _fontSize; }
    [[nodiscard]] TerminalColorScheme currentTerminalScheme() const { return _terminalScheme; }
    /** @brief 返回与当前程序 UI 主题统一管理后的有效终端配色方案（背景/前景/光标/对比度校正）。 */
    [[nodiscard]] TerminalColorScheme effectiveTerminalScheme() const;
    [[nodiscard]] QFont currentTerminalFont() const;
    [[nodiscard]] QColor terminalBackgroundColor() const;
    [[nodiscard]] QColor terminalForegroundColor() const;
    [[nodiscard]] QVariantList terminalPalettePreview() const;

    [[nodiscard]] int windowWidth() const noexcept { return _windowWidth; }
    [[nodiscard]] int windowHeight() const noexcept { return _windowHeight; }
    [[nodiscard]] bool windowMaximized() const noexcept { return _windowMaximized; }
    [[nodiscard]] bool sidebarCollapsed() const noexcept { return _sidebarCollapsed; }
    [[nodiscard]] int sidebarExpandedWidth() const noexcept { return _sidebarExpandedWidth; }
    [[nodiscard]] bool sftpPanelVisible() const noexcept { return _sftpPanelVisible; }
    void setSftpPanelVisible(bool visible);
    [[nodiscard]] bool systemMonitorPanelVisible() const noexcept { return _systemMonitorPanelVisible; }
    void setSystemMonitorPanelVisible(bool visible);
    [[nodiscard]] bool sftpPanelCollapsed() const noexcept { return _sftpPanelCollapsed; }
    void setSftpPanelCollapsed(bool collapsed);
    [[nodiscard]] bool systemMonitorPanelCollapsed() const noexcept { return _systemMonitorPanelCollapsed; }
    void setSystemMonitorPanelCollapsed(bool collapsed);
    [[nodiscard]] QString sftpDockArea() const { return _sftpDockArea; }
    void setSftpDockArea(const QString& area);
    [[nodiscard]] QString systemMonitorDockArea() const { return _systemMonitorDockArea; }
    void setSystemMonitorDockArea(const QString& area);
    [[nodiscard]] int leftDockExpandedWidth() const noexcept { return _leftDockExpandedWidth; }
    void setLeftDockExpandedWidth(int width);
    [[nodiscard]] int rightDockExpandedWidth() const noexcept { return _rightDockExpandedWidth; }
    void setRightDockExpandedWidth(int width);
    [[nodiscard]] int topDockExpandedHeight() const noexcept { return _topDockExpandedHeight; }
    void setTopDockExpandedHeight(int height);
    [[nodiscard]] int bottomDockExpandedHeight() const noexcept { return _bottomDockExpandedHeight; }
    void setBottomDockExpandedHeight(int height);
    [[nodiscard]] bool historyCompressionEnabled() const noexcept { return _historyCompressionEnabled; }
    Q_INVOKABLE bool setHistoryCompressionEnabled(bool enabled);
    [[nodiscard]] bool copyOnDoubleClick() const noexcept { return _copyOnDoubleClick; }
    void setCopyOnDoubleClick(bool enabled);
    [[nodiscard]] bool confirmExit() const noexcept { return _confirmExit; }
    Q_INVOKABLE void setConfirmExit(bool enabled);
    [[nodiscard]] QString homePath() const;
    [[nodiscard]] QString defaultShellDisplay() const;
    [[nodiscard]] QString appVersion() const;
    [[nodiscard]] QString qtVersion() const;

    /** @brief 修改应用 UI 主题（"auto" | "dark" | "light"）；不改写已保存终端方案名，并按当前 UI 主题刷新终端有效配色。 */
    Q_INVOKABLE void setUiTheme(const QString& theme);
    Q_INVOKABLE void toggleUiTheme();
    Q_INVOKABLE void setLightUiThemeId(const QString& themeId);
    Q_INVOKABLE void setDarkUiThemeId(const QString& themeId);
    Q_INVOKABLE void setAccentMode(const QString& mode);
    /** @brief 设置自定义强调色（接受 Netcatty HSL 字符串或 #RRGGBB 十六进制色值）。 */
    Q_INVOKABLE void setCustomAccent(const QString& value);
    /** @brief 生成当前 UI 主题对应的 HuskarUI Index JSON 文件路径（交替文件名以确保原子重载）。 */
    Q_INVOKABLE QString writeHusThemeFile();

    /** @brief 切换应用语言（"zh_CN" | "en"）。 */
    Q_INVOKABLE void setLanguage(const QString& locale);

    /**
     * @brief 原子保存并应用终端配色与字体，不影响应用主题，不重建已有会话。
     */
    Q_INVOKABLE bool applyTerminalAppearance(const QString& appearance,
                                             const QString& schemeName,
                                             const QString& fontFamily,
                                             int fontSize);

    /** @brief 按配色名预览 16 色（供设置页选中方案时即时预览，不写盘）。 */
    Q_INVOKABLE QVariantMap previewScheme(const QString& schemeName) const;

    /** @brief 复制当前配色方案为新用户方案。 */
    Q_INVOKABLE QString duplicateScheme(const QString& sourceName, const QString& newName);

    /** @brief 删除用户自定义配色方案（内置方案返回 false）。 */
    Q_INVOKABLE bool deleteScheme(const QString& schemeName);

    /** @brief 经危险确认后删除自定义配色方案；删除成功发出 schemeDeleted。 */
    Q_INVOKABLE void confirmDeleteScheme(const QString& schemeName);

    /** @brief 注入确认宿主；未注入时 confirmDeleteScheme 不执行删除。 */
    void setPromptService(PromptService* promptService) { _promptService = promptService; }

    /** @brief 持久化窗口尺寸、最大化状态与手动侧栏折叠偏好（自动折叠不调用此接口）。 */
    Q_INVOKABLE void saveWindowState(int width, int height, bool sidebarCollapsed,
                                     bool maximized = false, int sidebarExpandedWidth = -1);

    /** @brief 枚举当前可用串口名（纯 QtSerialPort，无 QWidget 依赖）。 */
    Q_INVOKABLE QStringList availableSerialPorts() const;

    /** @brief 将 QML FileDialog/FolderDialog 返回的 file:// URL 转为本地规范路径。 */
    Q_INVOKABLE QString urlToLocalPath(const QUrl& url) const;

signals:
    void uiThemeChanged();
    void languageChanged();
    void schemesChanged();
    void terminalAppearanceChanged();
    void terminalConfigApplied(const TerminalColorScheme& scheme, const QFont& font);
    void windowStateChanged();
    void historyCompressionChanged();
    void copyOnDoubleClickChanged();
    void confirmExitChanged();
    void schemeDeleted(const QString& schemeName);

private:
    void reloadFromConfig();
    void notifyUnifiedThemeChanged();

    QString _uiTheme{QStringLiteral("dark")};
    QString _lightUiThemeId{QStringLiteral("snow")};
    QString _darkUiThemeId{QStringLiteral("midnight")};
    QString _accentMode{QStringLiteral("theme")};
    QString _customAccent{QStringLiteral("221.2 83.2% 53.3%")};
    QPointer<PromptService> _promptService;
    std::unique_ptr<QTemporaryDir> _husThemeDir;
    bool _husThemeSlotFlip{false};
    QString _language{QStringLiteral("zh_CN")};
    QString _terminalAppearance{QStringLiteral("dark")};
    QString _fontFamily{QStringLiteral("Cascadia Code")};
    int _fontSize{12};
    TerminalColorScheme _terminalScheme{TerminalColorScheme::defaultDark()};
    QStringList _schemeNames;

    int _windowWidth{1280};
    int _windowHeight{800};
    bool _windowMaximized{false};
    bool _sidebarCollapsed{false};
    int _sidebarExpandedWidth{260};
    bool _sftpPanelVisible{true};
    bool _systemMonitorPanelVisible{true};
    bool _sftpPanelCollapsed{false};
    bool _systemMonitorPanelCollapsed{false};
    QString _sftpDockArea{QStringLiteral("left")};
    QString _systemMonitorDockArea{QStringLiteral("right")};
    int _leftDockExpandedWidth{260};
    int _rightDockExpandedWidth{290};
    int _topDockExpandedHeight{220};
    int _bottomDockExpandedHeight{220};
    bool _historyCompressionEnabled{false};
    bool _copyOnDoubleClick{true};
    bool _confirmExit{true};
};

} // namespace NovaTerm::Ui
