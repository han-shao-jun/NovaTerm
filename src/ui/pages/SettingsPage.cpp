/**
 * @file   SettingsPage.cpp
 * @brief  设置页面实现：主题/语言/窗口外观控件构建与信号路由。
 *
 * 控件变更即时写入 ConfigManager 并应用到宿主 ElaWindow。ThemeChangeWatcher
 * 在 Windows 上监听 WM_SETTINGCHANGE 实现跟随系统主题。
 */
#include "SettingsPage.h"

#include <QButtonGroup>
#include <QHBoxLayout>
#include <QProcess>
#include <QSettings>
#include <QVBoxLayout>

#include "ElaApplication.h"
#include "ElaComboBox.h"
#include "ElaRadioButton.h"
#include "ElaToggleSwitch.h"
#include "ElaScrollPageArea.h"
#include "ElaText.h"
#include "ElaTheme.h"
#include "ElaWindow.h"
#include "service/LanguageManager.h"
#include "service/ConfigManager.h"
#include "ui/widgets/DialogThemeHelper.h"
#include "ui/widgets/MessagePrompts.h"
#include "ui/widgets/TerminalSchemeSettings.h"
#include <QPointer>
#include "ElaCheckBox.h"
#include <QSignalBlocker>

bool SettingsPage::s_themeProgrammaticChange = false;

// ── 系统主题检测 ──────────────────────────────────────

bool SettingsPage::isSystemDarkTheme()
{
#ifdef Q_OS_WIN
    QSettings reg(
        "HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
        QSettings::NativeFormat);
    // AppsUseLightTheme: 1 = 浅色, 0 = 深色
    return reg.value("AppsUseLightTheme", 1).toInt() == 0;
#elif defined(Q_OS_MACOS)
    // macOS 深色模式 — CFPreferences
    //   "AppleInterfaceStyle" == "Dark" → 深色
    QSettings macSettings(
        "Apple Global Domain",
        QSettings::NativeFormat);
    return macSettings.value("AppleInterfaceStyle").toString() == "Dark";
#else
    // Linux — 尝试 gsettings 或 xdg-desktop-portal
    // 最可靠的方式：检查环境变量或 gsettings
    QProcess proc;
    proc.start("gsettings", {"get", "org.gnome.desktop.interface", "color-scheme"});
    proc.waitForFinished(2000);
    QString output = QString::fromUtf8(proc.readAllStandardOutput()).trimmed();
    if (output.contains("dark") || output.contains("prefer-dark"))
        return true;
    // 回退：检查 GTK_THEME 或 QT_QUICK_CONTROLS_STYLE 环境变量
    return false;
#endif
}

void SettingsPage::applyAutoTheme()
{
    s_themeProgrammaticChange = true;
    eTheme->setThemeMode(isSystemDarkTheme() ? ElaThemeType::Dark : ElaThemeType::Light);
    s_themeProgrammaticChange = false;
}

void SettingsPage::onThemeComboChanged(int index)
{
    // 将主题选择持久化到配置
    if (index == _themeAutoComboIndex) {
        ConfigManager::set("ui.theme", "auto");
    } else {
        ConfigManager::set("ui.theme", index == 0 ? "light" : "dark");
    }

    if (index == _themeAutoComboIndex) {
        _themeAutoMode = true;
        applyAutoTheme();
    } else {
        _themeAutoMode = false;
        eTheme->setThemeMode(index == 0 ? ElaThemeType::Light : ElaThemeType::Dark);
    }
}

// ── Windows 主题变更监听器（全局，不依赖 SettingsPage）────

#ifdef Q_OS_WIN
#include <windows.h>
#include <QAbstractNativeEventFilter>
#include <QApplication>
#include <QPalette>

bool ThemeChangeWatcher::nativeEventFilter(const QByteArray& eventType, void* message,
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
                                           qintptr* result)
#else
                                           long* result)
#endif
{
    Q_UNUSED(result);
    if (eventType == "windows_generic_MSG" || eventType == "windows_dispatcher_MSG") {
        MSG* msg = static_cast<MSG*>(message);

        if (msg->message == WM_SETTINGCHANGE) {
            if (msg->lParam
                && std::wcscmp(reinterpret_cast<const wchar_t*>(msg->lParam),
                               L"ImmersiveColorSet") == 0) {
                // 仅当配置为 "auto" 时跟随系统主题
                QString saved = ConfigManager::get<QString>("ui.theme");
                if (saved == QStringLiteral("auto") || saved.isEmpty()) {
                    bool isDark = SettingsPage::isSystemDarkTheme();
                    SettingsPage::s_themeProgrammaticChange = true;
                    eTheme->setThemeMode(isDark ? ElaThemeType::Dark : ElaThemeType::Light);
                    SettingsPage::s_themeProgrammaticChange = false;

                    // QApplication 调色板的同步由 MainWindow 的 themeModeChanged
                    // 处理器统一完成（setThemeMode 时同步触发并覆盖全部角色），
                    // 此处不再重复设置 —— 之前这里的调色板缺少 Mid/Dark/Shadow
                    // 等 QScrollBar 角色，是右侧滚动条不跟随主题的根因之一。
                }
            }
        }
    }
    return false;
}
#endif

// ── 构造函数 ─────────────────────────────────────────────

SettingsPage::SettingsPage(QWidget* parent)
    : ElaScrollPage(parent)
{
    setWindowTitle(tr("Settings"));
    // 弹窗已为标题栏留出空间，页面左右对称留白并为右侧滚动条预留安全距离。
    setContentsMargins(20, 8, 20, 12);

    QPointer<ElaWindow> window = dynamic_cast<ElaWindow*>(parent);

    // ── 语言 ───────────────────────────────────────────
    _langSectionText = new ElaText(tr("Language"), this);
    _langSectionText->setWordWrap(false);
    _langSectionText->setTextPixelSize(NovaTerm::Ui::Metrics::PageTitle);

    _languageComboBox = new ElaComboBox(this);
    _languageComboBox->setMinimumWidth(180);
    _languageComboBox->addItem(tr("English"), "en");
    _languageComboBox->addItem(tr("简体中文"), "zh_CN");
    // 选择当前语言
    QString curLang = LanguageManager::instance().currentLocale();
    for (int i = 0; i < _languageComboBox->count(); ++i) {
        if (_languageComboBox->itemData(i).toString() == curLang) {
            _languageComboBox->setCurrentIndex(i);
            break;
        }
    }
    ElaScrollPageArea* langArea = new ElaScrollPageArea(this);
    QHBoxLayout* langLayout = new QHBoxLayout(langArea);
    langLayout->setContentsMargins(16, 0, 16, 0);
    langLayout->setSpacing(12);
    langLayout->addWidget(NovaTerm::Ui::createIconText(ElaIconType::Language, 16, langArea));
    _langLabel = new ElaText(tr("Language"), langArea);
    _langLabel->setWordWrap(false);
    _langLabel->setTextPixelSize(NovaTerm::Ui::Metrics::Section);
    langLayout->addWidget(_langLabel);
    langLayout->addStretch();
    langLayout->addWidget(_languageComboBox);
    connect(_languageComboBox, QOverload<int>::of(&ElaComboBox::currentIndexChanged),
            this, [=](int index) {
        QString locale = _languageComboBox->itemData(index).toString();
        LanguageManager::instance().switchLanguage(locale);
        ConfigManager::set("ui.language", locale);
    });

    // ── 动态语言切换 ─────────────────────────
    connect(&LanguageManager::instance(), &LanguageManager::languageChanged,
            this, [this](const QString&) { retranslateUi(); });

    // ── 主题 ──────────────────────────────────────────────
    _themeSectionText = new ElaText(tr("Theme"), this);
    _themeSectionText->setWordWrap(false);
    _themeSectionText->setTextPixelSize(NovaTerm::Ui::Metrics::PageTitle);

    _themeComboBox = new ElaComboBox(this);
    _themeComboBox->setMinimumWidth(180);
    _themeComboBox->addItem(tr("Light"));
    _themeComboBox->addItem(tr("Dark"));
    _themeComboBox->addItem(tr("Auto (System)"));
    _themeAutoComboIndex = 2;

    // 从配置文件读取已保存的主题，使下拉框与 Application::init() 当前状态保持一致，
    // 构造期不重复触发全局主题变更或阻塞系统探测。
    QString savedTheme = ConfigManager::get<QString>("ui.theme");
    if (savedTheme == QStringLiteral("auto")) {
        _themeAutoMode = true;
        _themeComboBox->setCurrentIndex(_themeAutoComboIndex);
    } else if (savedTheme == QStringLiteral("dark")) {
        _themeAutoMode = false;
        _themeComboBox->setCurrentIndex(1);
    } else {
        _themeAutoMode = false;
        _themeComboBox->setCurrentIndex(0);
    }

    ElaScrollPageArea* themeSwitchArea = new ElaScrollPageArea(this);
    QHBoxLayout* themeSwitchLayout = new QHBoxLayout(themeSwitchArea);
    themeSwitchLayout->setContentsMargins(16, 0, 16, 0);
    themeSwitchLayout->setSpacing(12);
    themeSwitchLayout->addWidget(NovaTerm::Ui::createIconText(ElaIconType::Palette, 16, themeSwitchArea));
    _themeSwitchText = new ElaText(tr("Theme Mode"), themeSwitchArea);
    _themeSwitchText->setWordWrap(false);
    _themeSwitchText->setTextPixelSize(NovaTerm::Ui::Metrics::Section);
    themeSwitchLayout->addWidget(_themeSwitchText);
    themeSwitchLayout->addStretch();
    themeSwitchLayout->addWidget(_themeComboBox);

    connect(_themeComboBox, QOverload<int>::of(&ElaComboBox::currentIndexChanged),
            this, &SettingsPage::onThemeComboChanged);

    // 当标题栏主题按钮等外部来源改变主题时，同步下拉框
    connect(eTheme, &ElaTheme::themeModeChanged, this, [this](ElaThemeType::ThemeMode mode) {
        if (s_themeProgrammaticChange)
            return;

        int expectedIndex = (mode == ElaThemeType::Dark) ? 1 : 0;
        if (_themeComboBox->currentIndex() == expectedIndex)
            return;

        _themeComboBox->blockSignals(true);
        _themeComboBox->setCurrentIndex(expectedIndex);
        _themeAutoMode = false;
        _themeComboBox->blockSignals(false);
    });

    // ── 窗口绘制模式 ────────────────────────────────
    _windowPaintText = new ElaText(tr("Window Paint Mode"), this);
    _windowPaintText->setWordWrap(false);
    _windowPaintText->setTextPixelSize(NovaTerm::Ui::Metrics::Section);

    _windowNormalButton = new ElaRadioButton(tr("Normal"), this);
    _windowNormalButton->setChecked(true);
    _windowPixmapButton = new ElaRadioButton(tr("Pixmap"), this);
    _windowMovieButton  = new ElaRadioButton(tr("Movie"), this);

    QButtonGroup* windowPaintGroup = new QButtonGroup(this);
    windowPaintGroup->addButton(_windowNormalButton, 0);
    windowPaintGroup->addButton(_windowPixmapButton, 1);
    windowPaintGroup->addButton(_windowMovieButton, 2);
    if (window) {
        if (auto* current = windowPaintGroup->button(static_cast<int>(window->getWindowPaintMode())))
            current->setChecked(true);
    }
    connect(windowPaintGroup, QOverload<QAbstractButton*, bool>::of(&QButtonGroup::buttonToggled),
            this, [window, windowPaintGroup](QAbstractButton* button, bool isToggled) {
        if (isToggled && window)
            window->setWindowPaintMode(
                static_cast<ElaWindowType::PaintMode>(windowPaintGroup->id(button)));
    });
    ElaScrollPageArea* windowPaintArea = new ElaScrollPageArea(this);
    QHBoxLayout* windowPaintLayout = new QHBoxLayout(windowPaintArea);
    windowPaintLayout->addWidget(_windowPaintText);
    windowPaintLayout->addStretch();
    windowPaintLayout->addWidget(_windowNormalButton);
    windowPaintLayout->addWidget(_windowPixmapButton);
    windowPaintLayout->addWidget(_windowMovieButton);

    // ── 应用程序设置 ──────────────────────────────
    _appSectionText = new ElaText(tr("Application"), this);
    _appSectionText->setWordWrap(false);
    _appSectionText->setTextPixelSize(NovaTerm::Ui::Metrics::PageTitle);

    // 窗口特效
    _micaText = new ElaText(tr("Window Effect"), this);
    _micaText->setWordWrap(false);
    _micaText->setTextPixelSize(NovaTerm::Ui::Metrics::Section);
    _normalButton = new ElaRadioButton(tr("Normal"), this);
    _elaMicaButton = new ElaRadioButton(tr("ElaMica"), this);
#ifdef Q_OS_WIN
    _micaButton    = new ElaRadioButton(tr("Mica"), this);
    _micaAltButton = new ElaRadioButton(tr("Mica-Alt"), this);
    _acrylicButton = new ElaRadioButton(tr("Acrylic"), this);
    _dwmBlurButton = new ElaRadioButton(tr("Dwm-Blur"), this);
#endif
    _normalButton->setChecked(true);
    QButtonGroup* displayGroup = new QButtonGroup(this);
    displayGroup->addButton(_normalButton, 0);
    displayGroup->addButton(_elaMicaButton, 1);
#ifdef Q_OS_WIN
    displayGroup->addButton(_micaButton, 2);
    displayGroup->addButton(_micaAltButton, 3);
    displayGroup->addButton(_acrylicButton, 4);
    displayGroup->addButton(_dwmBlurButton, 5);
#endif
    if (auto* current = displayGroup->button(static_cast<int>(eApp->getWindowDisplayMode())))
        current->setChecked(true);
    connect(displayGroup, QOverload<QAbstractButton*, bool>::of(&QButtonGroup::buttonToggled),
            this, [displayGroup](QAbstractButton* button, bool isToggled) {
        if (isToggled)
            eApp->setWindowDisplayMode(
                static_cast<ElaApplicationType::WindowDisplayMode>(displayGroup->id(button)));
    });
    ElaScrollPageArea* micaArea = new ElaScrollPageArea(this);
    QHBoxLayout* micaLayout = new QHBoxLayout(micaArea);
    micaLayout->addWidget(_micaText);
    micaLayout->addStretch();
    micaLayout->addWidget(_normalButton);
    micaLayout->addWidget(_elaMicaButton);
#ifdef Q_OS_WIN
    micaLayout->addWidget(_micaButton);
    micaLayout->addWidget(_micaAltButton);
    micaLayout->addWidget(_acrylicButton);
    micaLayout->addWidget(_dwmBlurButton);
#endif


    // ── 页面切换模式 ────────────────────────────────
    _noneButton   = new ElaRadioButton(tr("None"), this);
    _popupButton  = new ElaRadioButton(tr("Popup"), this);
    _popupButton->setChecked(true);
    _scaleButton  = new ElaRadioButton(tr("Scale"), this);
    _flipButton   = new ElaRadioButton(tr("Flip"), this);
    _blurButton   = new ElaRadioButton(tr("Blur"), this);
    ElaScrollPageArea* stackArea = new ElaScrollPageArea(this);
    QHBoxLayout* stackLayout = new QHBoxLayout(stackArea);
    _stackText = new ElaText(tr("Stack Switch Mode"), this);
    _stackText->setWordWrap(false);
    _stackText->setTextPixelSize(NovaTerm::Ui::Metrics::Section);
    stackLayout->addWidget(_stackText);
    stackLayout->addStretch();
    stackLayout->addWidget(_noneButton);
    stackLayout->addWidget(_popupButton);
    stackLayout->addWidget(_scaleButton);
    stackLayout->addWidget(_flipButton);
    stackLayout->addWidget(_blurButton);

    QButtonGroup* stackGroup = new QButtonGroup(this);
    stackGroup->addButton(_noneButton,  0);
    stackGroup->addButton(_popupButton, 1);
    stackGroup->addButton(_scaleButton, 2);
    stackGroup->addButton(_flipButton,  3);
    stackGroup->addButton(_blurButton,  4);
    if (window) {
        if (auto* current = stackGroup->button(static_cast<int>(window->getStackSwitchMode())))
            current->setChecked(true);
    }
    connect(stackGroup, QOverload<QAbstractButton*, bool>::of(&QButtonGroup::buttonToggled),
            this, [window, stackGroup](QAbstractButton* button, bool isToggled) {
        if (isToggled && window)
            window->setStackSwitchMode(
                static_cast<ElaWindowType::StackSwitchMode>(stackGroup->id(button)));
    });

    // ── 布局 ───────────────────────────────────────────
    _centralWidget = new QWidget(this);
    _centralWidget->setWindowTitle(tr("Settings"));
    QVBoxLayout* centerLayout = new QVBoxLayout(_centralWidget);
    centerLayout->setContentsMargins(0, 0, 10, 16);
    centerLayout->setSpacing(10);
    centerLayout->addWidget(_langSectionText);
    centerLayout->addWidget(langArea);
    centerLayout->addSpacing(6);
    centerLayout->addWidget(_themeSectionText);
    centerLayout->addWidget(themeSwitchArea);
    centerLayout->addSpacing(6);
    centerLayout->addWidget(new TerminalSchemeSettings(_centralWidget));
    centerLayout->addSpacing(6);

    auto* historyCard = NovaTerm::Ui::createCardArea(_centralWidget);
    auto* historyLayout = new QHBoxLayout(historyCard);
    historyLayout->setContentsMargins(NovaTerm::Ui::Metrics::CardInsets);
    historyLayout->setSpacing(12);
    historyLayout->addWidget(NovaTerm::Ui::createIconText(ElaIconType::BoxArchive, 16, historyCard));
    _historyCompressionLabel = new ElaText(
        tr("Compress terminal history (all terminal types, experimental)"), historyCard);
    _historyCompressionLabel->setTextPixelSize(14);
    _historyCompressionLabel->setWordWrap(true);
    historyLayout->addWidget(_historyCompressionLabel, 1);

    _historyCompression = new ElaToggleSwitch(historyCard);
    _historyCompression->setObjectName(QStringLiteral("historyCompressionEnabled"));
    _historyCompression->setIsToggled(
        ConfigManager::get<bool>(QStringLiteral("terminal.historyCompression.enabled")));
    connect(_historyCompression, &ElaToggleSwitch::toggled, this, [this](bool checked) {
        if (!ConfigManager::setValues({{QStringLiteral("terminal.historyCompression.enabled"), checked}})) {
            const QSignalBlocker blocker(_historyCompression);
            _historyCompression->setIsToggled(!checked);
            NovaTerm::Ui::warn(this, tr("Settings"), tr("Failed to save terminal history compression setting."));
        }
    });
    historyLayout->addWidget(_historyCompression, 0, Qt::AlignVCenter);
    centerLayout->addWidget(historyCard);

    centerLayout->addSpacing(6);
    centerLayout->addWidget(_appSectionText);
    centerLayout->addWidget(windowPaintArea);
    centerLayout->addWidget(micaArea);
    centerLayout->addWidget(stackArea);
    centerLayout->addStretch();
    addCentralWidget(_centralWidget, true, true, 0);
}

void SettingsPage::retranslateUi()
{
    setWindowTitle(tr("Settings"));
    if (_centralWidget) _centralWidget->setWindowTitle(tr("Settings"));

    if (_historyCompressionLabel)
        _historyCompressionLabel->setText(tr("Compress terminal history (all terminal types, experimental)"));
    // 段落标题
    if (_langSectionText) _langSectionText->setText(tr("Language"));
    if (_themeSectionText) _themeSectionText->setText(tr("Theme"));
    if (_appSectionText) _appSectionText->setText(tr("Application"));

    // 标签
    if (_langLabel) _langLabel->setText(tr("Language"));
    if (_themeSwitchText) _themeSwitchText->setText(tr("Theme Mode"));
    if (_windowPaintText) _windowPaintText->setText(tr("Window Paint Mode"));
    if (_micaText) _micaText->setText(tr("Window Effect"));
    if (_stackText) _stackText->setText(tr("Stack Switch Mode"));

    // 语言下拉框 — 保留选中项，阻塞信号避免重复触发
    if (_languageComboBox) {
        _languageComboBox->blockSignals(true);
        QString curData = _languageComboBox->currentData().toString();
        _languageComboBox->setItemText(0, tr("English"));
        _languageComboBox->setItemText(1, tr("简体中文"));
        // 恢复选中项
        for (int i = 0; i < _languageComboBox->count(); ++i) {
            if (_languageComboBox->itemData(i).toString() == curData) {
                _languageComboBox->setCurrentIndex(i);
                break;
            }
        }
        _languageComboBox->blockSignals(false);
    }

    // 主题下拉框
    if (_themeComboBox) {
        _themeComboBox->blockSignals(true);
        int curThemeIdx = _themeComboBox->currentIndex();
        _themeComboBox->setItemText(0, tr("Light"));
        _themeComboBox->setItemText(1, tr("Dark"));
        _themeComboBox->setItemText(2, tr("Auto (System)"));
        _themeComboBox->setCurrentIndex(curThemeIdx);
        _themeComboBox->blockSignals(false);
    }

    // 窗口绘制模式单选按钮
    if (_windowNormalButton) _windowNormalButton->setText(tr("Normal"));
    if (_windowPixmapButton) _windowPixmapButton->setText(tr("Pixmap"));
    if (_windowMovieButton)  _windowMovieButton->setText(tr("Movie"));

    // 窗口特效单选按钮
    if (_normalButton)   _normalButton->setText(tr("Normal"));
    if (_elaMicaButton)  _elaMicaButton->setText(tr("ElaMica"));
#ifdef Q_OS_WIN
    if (_micaButton)     _micaButton->setText(tr("Mica"));
    if (_micaAltButton)  _micaAltButton->setText(tr("Mica-Alt"));
    if (_acrylicButton)  _acrylicButton->setText(tr("Acrylic"));
    if (_dwmBlurButton)  _dwmBlurButton->setText(tr("Dwm-Blur"));
#endif


    // 页面切换模式单选按钮
    if (_noneButton)   _noneButton->setText(tr("None"));
    if (_popupButton)  _popupButton->setText(tr("Popup"));
    if (_scaleButton)  _scaleButton->setText(tr("Scale"));
    if (_flipButton)   _flipButton->setText(tr("Flip"));
    if (_blurButton)   _blurButton->setText(tr("Blur"));
}

SettingsPage::~SettingsPage() = default;
