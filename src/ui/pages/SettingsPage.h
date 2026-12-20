/**
 * @file   SettingsPage.h
 * @brief  双栏设置视图（对齐 QML SettingsDialog 布局，保留 QWidget 20 色终端配色编辑器与窗口特效）。
 *
 * 左侧分类导航（含关键词搜索与 AI MCP / 关于快捷入口），右侧分主题展示：
 * 常规 / 外观与主题（124 套 Netcatty UI 预设 + 18 套/自定义强调色）/
 * 终端配色与字体（字体配置 + 独立 20 色编辑器）/ 历史与录制；底部吸底操作栏。
 */
#pragma once

#include "ElaTheme.h"

#include <QPointer>
#include <QVector>
#include <QWidget>

class ElaComboBox;
class ElaDrawerArea;
class ElaLineEdit;
class ElaPushButton;
class ElaRadioButton;
class ElaSpinBox;
class ElaText;
class ElaToggleSwitch;
class ElaWindow;
class QGridLayout;
class QScrollArea;
class QStackedWidget;
class TerminalSchemeSettings;

class SettingsPage : public QWidget
{
    Q_OBJECT
public:
    Q_INVOKABLE explicit SettingsPage(QWidget* parent = nullptr);
    ~SettingsPage() override;

    /** @brief 兼容旧 ElaScrollPage 调用接口（弹窗标题由 ElaDialog AppBar 提供）。 */
    void setTitleVisible(bool) {}

    /** @brief 应用"跟随系统"主题。 */
    void applyAutoTheme();

    /** @brief 检测当前系统是否为深色主题。 */
    static bool isSystemDarkTheme();

    /** @brief 由程序化主题变更置位，防止覆盖配置里的 "auto"。 */
    static bool s_themeProgrammaticChange;

signals:
    void closeRequested();
    void openMcpSettingsRequested();
    void openAboutRequested();

private:
    enum Category {
        General = 0,
        Appearance = 1,
        Terminal = 2,
        History = 3
    };

    void buildUi(ElaWindow* hostWindow);
    QWidget* buildGeneralPane(ElaWindow* hostWindow);
    QWidget* buildAppearancePane();
    QWidget* buildTerminalPane();
    QWidget* buildHistoryPane();
    void selectCategory(int index);
    void applySearchFilter(const QString& query);
    void rebuildThemeSwatches();
    void syncAppearanceControls();
    void applyUiThemeChoice(const QString& mode,
                            const QString& lightId,
                            const QString& darkId,
                            const QString& accentMode,
                            const QString& customAccent);
    void restoreCurrentCategoryDefaults();
    void refreshDynamicThemeStyles();
    void retranslateUi();

    QPointer<ElaWindow> _hostWindow;
    int _activeCategory{Appearance};

    // ── 左侧导航栏 ──
    QWidget* _navRail{nullptr};
    ElaLineEdit* _searchEdit{nullptr};
    QVector<QWidget*> _navButtons;
    ElaPushButton* _mcpLinkButton{nullptr};
    ElaPushButton* _aboutLinkButton{nullptr};

    // ── 右侧内容区 ──
    ElaText* _categoryTitle{nullptr};
    ElaText* _categorySubtitle{nullptr};
    QScrollArea* _scrollArea{nullptr};
    QStackedWidget* _categoryStack{nullptr};

    // 常规
    ElaText* _langLabel{nullptr};
    ElaComboBox* _languageComboBox{nullptr};
    ElaText* _confirmExitTitle{nullptr};
    ElaText* _confirmExitDesc{nullptr};
    ElaToggleSwitch* _confirmExitSwitch{nullptr};
    ElaDrawerArea* _windowAppearanceDrawer{nullptr};
    ElaText* _windowDrawerTitle{nullptr};
    ElaText* _windowDrawerSubtitle{nullptr};
    ElaText* _windowPaintText{nullptr};
    ElaRadioButton* _windowNormalButton{nullptr};
    ElaRadioButton* _windowPixmapButton{nullptr};
    ElaRadioButton* _windowMovieButton{nullptr};
    ElaText* _micaText{nullptr};
    ElaRadioButton* _normalButton{nullptr};
    ElaRadioButton* _elaMicaButton{nullptr};
#ifdef Q_OS_WIN
    ElaRadioButton* _micaButton{nullptr};
    ElaRadioButton* _micaAltButton{nullptr};
    ElaRadioButton* _acrylicButton{nullptr};
    ElaRadioButton* _dwmBlurButton{nullptr};
#endif
    ElaText* _stackText{nullptr};
    ElaRadioButton* _noneButton{nullptr};
    ElaRadioButton* _popupButton{nullptr};
    ElaRadioButton* _scaleButton{nullptr};
    ElaRadioButton* _flipButton{nullptr};
    ElaRadioButton* _blurButton{nullptr};

    // 外观与主题
    ElaText* _themeModeTitle{nullptr};
    QVector<QWidget*> _modeSegmentButtons;
    ElaText* _coreThemesTitle{nullptr};
    ElaText* _activeThemeBadge{nullptr};
    QWidget* _coreGridHost{nullptr};
    QGridLayout* _coreGridLayout{nullptr};
    ElaPushButton* _extendedToggleButton{nullptr};
    QWidget* _extendedGridHost{nullptr};
    QGridLayout* _extendedGridLayout{nullptr};
    bool _extendedExpanded{false};
    ElaText* _accentTitle{nullptr};
    ElaText* _customAccentLabel{nullptr};
    ElaToggleSwitch* _customAccentSwitch{nullptr};
    QWidget* _accentRowHost{nullptr};
    QGridLayout* _accentGridLayout{nullptr};
    ElaPushButton* _customColorButton{nullptr};
    ElaText* _customColorValue{nullptr};

    // 终端与字体
    ElaText* _fontSectionTitle{nullptr};
    ElaText* _fontFamilyLabel{nullptr};
    ElaComboBox* _fontFamilyCombo{nullptr};
    ElaText* _fontSizeLabel{nullptr};
    ElaSpinBox* _fontSizeSpin{nullptr};
    TerminalSchemeSettings* _schemeSettings{nullptr};

    // 历史与录制
    ElaText* _historyCompressionTitle{nullptr};
    ElaText* _historyCompressionDesc{nullptr};
    ElaToggleSwitch* _historyCompression{nullptr};

    // 底部吸底栏
    QWidget* _footerBar{nullptr};
    ElaText* _footerHint{nullptr};
    ElaPushButton* _restoreDefaultsButton{nullptr};
    ElaPushButton* _doneButton{nullptr};
};

// Windows 原生事件过滤器 — 监听 WM_SETTINGCHANGE（ImmersiveColorSet）
#ifdef Q_OS_WIN
#include <QAbstractNativeEventFilter>
class ThemeChangeWatcher : public QAbstractNativeEventFilter
{
public:
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    bool nativeEventFilter(const QByteArray& eventType, void* message, qintptr* result) override;
#else
    bool nativeEventFilter(const QByteArray& eventType, void* message, long* result) override;
#endif
};
#endif
