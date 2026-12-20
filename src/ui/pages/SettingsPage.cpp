/**
 * @file   SettingsPage.cpp
 * @brief  双栏设置页面实现（对齐 QML SettingsDialog 布局与 124 套 Netcatty UI 主题选择）。
 */
#include "SettingsPage.h"

#include "ElaApplication.h"
#include "ElaColorDialog.h"
#include "ElaComboBox.h"
#include "ElaDef.h"
#include "ElaDrawerArea.h"
#include "ElaLineEdit.h"
#include "ElaPushButton.h"
#include "ElaRadioButton.h"
#include "ElaScrollBar.h"
#include "ElaScrollPageArea.h"
#include "ElaSpinBox.h"
#include "ElaText.h"
#include "ElaTheme.h"
#include "ElaToggleSwitch.h"
#include "ElaWindow.h"
#include "service/ConfigManager.h"
#include "service/LanguageManager.h"
#include "service/UiThemeStore.h"
#include "ui/app/UiThemeApplier.h"
#include "ui/widgets/DialogThemeHelper.h"
#include "ui/widgets/MessagePrompts.h"
#include "ui/widgets/TerminalSchemeSettings.h"

#include <QAbstractButton>
#include <QButtonGroup>
#include <QFontDatabase>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QProcess>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QVBoxLayout>

#include <algorithm>

bool SettingsPage::s_themeProgrammaticChange = false;

namespace {

QFont iconFont(int pixelSize)
{
    QFont f(QStringLiteral("ElaAwesome"));
    f.setPixelSize(pixelSize);
    return f;
}

/** @brief 左侧导航项按钮（图标 + 文本，选中带强调色底）。 */
class SettingsNavButton final : public QAbstractButton
{
public:
    SettingsNavButton(ElaIconType::IconName icon, const QString& label, QWidget* parent = nullptr)
        : QAbstractButton(parent), _icon(icon)
    {
        setText(label);
        setCheckable(true);
        setFixedHeight(34);
        setCursor(Qt::PointingHandCursor);
        setAttribute(Qt::WA_Hover, true);
    }

protected:
    void paintEvent(QPaintEvent* event) override
    {
        Q_UNUSED(event);
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        const auto mode = eTheme->getThemeMode();
        const bool dark = (mode == ElaThemeType::Dark);
        const QColor primary = ElaThemeColor(mode, PrimaryNormal);
        const QColor textPrimary = ElaThemeColor(mode, BasicText);
        const QColor textMuted = ElaThemeColor(mode, BasicDetailsText);

        const QRect r = rect().adjusted(0, 1, 0, -1);
        if (isChecked()) {
            painter.setPen(Qt::NoPen);
            painter.setBrush(NovaTerm::Ui::withAlpha(primary, dark ? 0.18 : 0.14));
            painter.drawRoundedRect(r, 6, 6);
            // 左侧 3px 指示条
            painter.setBrush(primary);
            painter.drawRoundedRect(QRect(r.left() + 2, r.top() + 7, 3, r.height() - 14), 1.5, 1.5);
        } else if (underMouse()) {
            painter.setPen(Qt::NoPen);
            painter.setBrush(NovaTerm::Ui::withAlpha(textPrimary, dark ? 0.07 : 0.05));
            painter.drawRoundedRect(r, 6, 6);
        }

        const QColor fg = isChecked() ? primary : (underMouse() ? textPrimary : textMuted);
        painter.setFont(iconFont(14));
        painter.setPen(fg);
        painter.drawText(QRect(12, r.top(), 18, r.height()), Qt::AlignCenter,
                         QChar(static_cast<ushort>(_icon)));

        QFont tf = font();
        tf.setPixelSize(12);
        tf.setWeight(isChecked() ? QFont::DemiBold : QFont::Medium);
        painter.setFont(tf);
        painter.setPen(isChecked() ? textPrimary : fg);
        const QRect textRect(36, r.top(), r.width() - 44, r.height());
        painter.drawText(textRect, Qt::AlignLeft | Qt::AlignVCenter,
                         QFontMetrics(tf).elidedText(text(), Qt::ElideRight, textRect.width()));
    }

private:
    ElaIconType::IconName _icon;
};

/** @brief 三段式主题模式切换段按钮（浅色 / 跟随系统 / 深色）。 */
class ModeSegmentButton final : public QAbstractButton
{
public:
    ModeSegmentButton(ElaIconType::IconName icon, const QString& label, QWidget* parent = nullptr)
        : QAbstractButton(parent), _icon(icon)
    {
        setText(label);
        setCheckable(true);
        setFixedHeight(32);
        setCursor(Qt::PointingHandCursor);
        setAttribute(Qt::WA_Hover, true);
    }

protected:
    void paintEvent(QPaintEvent* event) override
    {
        Q_UNUSED(event);
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        const auto mode = eTheme->getThemeMode();
        const QColor primary = ElaThemeColor(mode, PrimaryNormal);
        const QColor card = ElaThemeColor(mode, BasicBase);
        const QColor border = ElaThemeColor(mode, BasicBorder);
        const QColor textPrimary = ElaThemeColor(mode, BasicText);
        const QColor textMuted = ElaThemeColor(mode, BasicDetailsText);

        const QRectF r = QRectF(rect()).adjusted(1, 1, -1, -1);
        if (isChecked()) {
            painter.setPen(QPen(primary, 1.5));
            painter.setBrush(card);
            painter.drawRoundedRect(r, 6, 6);
        } else if (underMouse()) {
            painter.setPen(Qt::NoPen);
            painter.setBrush(NovaTerm::Ui::withAlpha(textPrimary, 0.06));
            painter.drawRoundedRect(r, 6, 6);
        } else {
            painter.setPen(QPen(NovaTerm::Ui::withAlpha(border, 0.5), 1.0));
            painter.setBrush(Qt::NoBrush);
            painter.drawRoundedRect(r, 6, 6);
        }

        const QColor fg = isChecked() ? primary : (underMouse() ? textPrimary : textMuted);
        QFont tf = font();
        tf.setPixelSize(12);
        tf.setWeight(isChecked() ? QFont::DemiBold : QFont::Medium);
        const int textW = QFontMetrics(tf).horizontalAdvance(text());
        const int totalW = 16 + 6 + textW;
        const int startX = (width() - totalW) / 2;

        painter.setFont(iconFont(13));
        painter.setPen(fg);
        painter.drawText(QRect(startX, 0, 16, height()), Qt::AlignCenter,
                         QChar(static_cast<ushort>(_icon)));

        painter.setFont(tf);
        painter.setPen(isChecked() ? textPrimary : fg);
        painter.drawText(QRect(startX + 22, 0, textW + 4, height()),
                         Qt::AlignLeft | Qt::AlignVCenter, text());
    }

private:
    ElaIconType::IconName _icon;
};

/** @brief Core UI 主题迷你窗口预览卡（对齐 QML SettingsDialog 的 7 套 Core 卡片）。 */
class CoreThemeCard final : public QAbstractButton
{
public:
    CoreThemeCard(const NovaTerm::UiThemePreset& preset, QWidget* parent = nullptr)
        : QAbstractButton(parent), _preset(preset)
    {
        setCheckable(true);
        setMinimumSize(132, 86);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        setFixedHeight(86);
        setCursor(Qt::PointingHandCursor);
        setToolTip(preset.name);
        setAttribute(Qt::WA_Hover, true);
    }

    [[nodiscard]] const QString& themeId() const noexcept { return _preset.id; }

protected:
    void paintEvent(QPaintEvent* event) override
    {
        Q_UNUSED(event);
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);

        const auto mode = eTheme->getThemeMode();
        const QColor accent = ElaThemeColor(mode, PrimaryNormal);
        const QColor border = isChecked()
            ? accent
            : (underMouse() ? ElaThemeColor(mode, BasicBorderHover)
                            : ElaThemeColor(mode, BasicBorder));

        const QRectF cardRect = QRectF(rect()).adjusted(1, 1, -1, -1);
        painter.setPen(QPen(border, isChecked() ? 2.0 : 1.0));
        painter.setBrush(ElaThemeColor(mode, BasicBase));
        painter.drawRoundedRect(cardRect, 8, 8);

        // 顶部 54px 迷你窗口预览区
        const QRectF previewRect(cardRect.left() + 6, cardRect.top() + 6,
                                 cardRect.width() - 12, 48);
        QPainterPath clip;
        clip.addRoundedRect(previewRect, 5, 5);
        painter.save();
        painter.setClipPath(clip);

        const auto& t = _preset.tokens;
        // 背景
        painter.fillRect(previewRect, t.background);
        // 顶栏（secondary）
        const QRectF topBar(previewRect.left(), previewRect.top(), previewRect.width(), 12);
        painter.fillRect(topBar, t.secondary);
        // 活动标签页小块
        painter.setPen(Qt::NoPen);
        painter.setBrush(t.background);
        painter.drawRoundedRect(QRectF(topBar.left() + 14, topBar.top() + 3, 28, 10), 2, 2);
        // 左侧边栏预览
        const QRectF sideBar(previewRect.left(), topBar.bottom(), 24, previewRect.height() - 12);
        painter.fillRect(sideBar, t.card);
        // 模拟文本行与强调色点
        painter.setBrush(t.accent);
        painter.drawRoundedRect(QRectF(sideBar.right() + 6, topBar.bottom() + 7, 16, 4), 2, 2);
        painter.setBrush(NovaTerm::Ui::withAlpha(t.foreground, 0.72));
        painter.drawRoundedRect(QRectF(sideBar.right() + 26, topBar.bottom() + 7, 34, 4), 2, 2);
        painter.setBrush(NovaTerm::Ui::withAlpha(t.mutedForeground, 0.55));
        painter.drawRoundedRect(QRectF(sideBar.right() + 6, topBar.bottom() + 16, 46, 3), 1.5, 1.5);
        painter.drawRoundedRect(QRectF(sideBar.right() + 6, topBar.bottom() + 23, 30, 3), 1.5, 1.5);
        painter.restore();

        // 预览框细边框
        painter.setPen(QPen(t.border, 1.0));
        painter.setBrush(Qt::NoBrush);
        painter.drawRoundedRect(previewRect, 5, 5);

        // 选中徽标
        if (isChecked()) {
            const QRectF badge(previewRect.right() - 18, previewRect.top() + 4, 14, 14);
            painter.setPen(Qt::NoPen);
            painter.setBrush(accent);
            painter.drawEllipse(badge);
            painter.setFont(iconFont(9));
            painter.setPen(NovaTerm::Ui::readableTextOn(accent));
            painter.drawText(badge, Qt::AlignCenter, QChar(static_cast<ushort>(ElaIconType::Check)));
        }

        // 底部预设名称
        QFont tf = font();
        tf.setPixelSize(11);
        tf.setWeight(isChecked() ? QFont::DemiBold : QFont::Medium);
        painter.setFont(tf);
        painter.setPen(isChecked() ? ElaThemeColor(mode, BasicText)
                                   : ElaThemeColor(mode, BasicDetailsText));
        const QRect labelRect(static_cast<int>(cardRect.left()) + 8,
                              static_cast<int>(previewRect.bottom()) + 4,
                              static_cast<int>(cardRect.width()) - 16, 22);
        painter.drawText(labelRect, Qt::AlignLeft | Qt::AlignVCenter,
                         QFontMetrics(tf).elidedText(_preset.name, Qt::ElideRight, labelRect.width()));
    }

private:
    NovaTerm::UiThemePreset _preset;
};

/** @brief 扩展 UI 主题双色圆形色块（左半背景色 + 右半强调色，对齐 QML 55 套扩展色块）。 */
class DualToneSwatch final : public QAbstractButton
{
public:
    DualToneSwatch(const QString& id, const QString& name,
                   const QColor& bg, const QColor& accent,
                   QWidget* parent = nullptr)
        : QAbstractButton(parent), _id(id), _bg(bg), _accent(accent)
    {
        setCheckable(true);
        setFixedSize(30, 30);
        setCursor(Qt::PointingHandCursor);
        setToolTip(name);
        setAttribute(Qt::WA_Hover, true);
    }

    [[nodiscard]] const QString& id() const noexcept { return _id; }

protected:
    void paintEvent(QPaintEvent* event) override
    {
        Q_UNUSED(event);
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        const auto mode = eTheme->getThemeMode();
        const QColor ring = ElaThemeColor(mode, PrimaryNormal);

        if (isChecked() || underMouse()) {
            painter.setPen(QPen(isChecked() ? ring : ElaThemeColor(mode, BasicBorderHover),
                                isChecked() ? 2.0 : 1.0));
            painter.setBrush(Qt::NoBrush);
            painter.drawEllipse(QRectF(rect()).adjusted(1.5, 1.5, -1.5, -1.5));
        }

        const QRectF circle(4.5, 4.5, width() - 9.0, height() - 9.0);
        QPainterPath clip;
        clip.addEllipse(circle);
        painter.save();
        painter.setClipPath(clip);
        painter.fillRect(QRectF(circle.left(), circle.top(), circle.width() / 2.0, circle.height()), _bg);
        painter.fillRect(QRectF(circle.center().x(), circle.top(), circle.width() / 2.0 + 1.0, circle.height()), _accent);
        painter.restore();

        painter.setPen(QPen(ElaThemeColor(mode, BasicBorder), 1.0));
        painter.setBrush(Qt::NoBrush);
        painter.drawEllipse(circle);

        if (isChecked()) {
            painter.setFont(iconFont(10));
            painter.setPen(NovaTerm::Ui::readableTextOn(_bg));
            painter.drawText(circle, Qt::AlignCenter, QChar(static_cast<ushort>(ElaIconType::Check)));
        }
    }

private:
    QString _id;
    QColor _bg;
    QColor _accent;
};

/** @brief 单色强调色圆形色块（18 套强调色预设）。 */
class AccentSwatch final : public QAbstractButton
{
public:
    AccentSwatch(const QString& hsl, const QString& name, const QColor& color, QWidget* parent = nullptr)
        : QAbstractButton(parent), _hsl(hsl), _color(color)
    {
        setCheckable(true);
        setFixedSize(26, 26);
        setCursor(Qt::PointingHandCursor);
        setToolTip(name);
        setAttribute(Qt::WA_Hover, true);
    }

    [[nodiscard]] const QString& hsl() const noexcept { return _hsl; }

protected:
    void paintEvent(QPaintEvent* event) override
    {
        Q_UNUSED(event);
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        const auto mode = eTheme->getThemeMode();

        if (isChecked() || underMouse()) {
            painter.setPen(QPen(isChecked() ? _color : ElaThemeColor(mode, BasicBorderHover),
                                isChecked() ? 2.0 : 1.0));
            painter.setBrush(Qt::NoBrush);
            painter.drawEllipse(QRectF(rect()).adjusted(1.5, 1.5, -1.5, -1.5));
        }

        const QRectF circle(4.0, 4.0, width() - 8.0, height() - 8.0);
        painter.setPen(Qt::NoPen);
        painter.setBrush(_color);
        painter.drawEllipse(circle);

        if (isChecked()) {
            painter.setFont(iconFont(10));
            painter.setPen(NovaTerm::Ui::readableTextOn(_color));
            painter.drawText(circle, Qt::AlignCenter, QChar(static_cast<ushort>(ElaIconType::Check)));
        }
    }

private:
    QString _hsl;
    QColor _color;
};

void clearLayout(QLayout* layout)
{
    if (!layout)
        return;
    while (QLayoutItem* item = layout->takeAt(0)) {
        if (QWidget* w = item->widget())
            w->deleteLater();
        delete item;
    }
}

} // namespace

// ── 系统主题检测 ──────────────────────────────────────

bool SettingsPage::isSystemDarkTheme()
{
#ifdef Q_OS_WIN
    QSettings reg(
        "HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
        QSettings::NativeFormat);
    return reg.value("AppsUseLightTheme", 1).toInt() == 0;
#elif defined(Q_OS_MACOS)
    QSettings macSettings("Apple Global Domain", QSettings::NativeFormat);
    return macSettings.value("AppleInterfaceStyle").toString() == "Dark";
#else
    QProcess proc;
    proc.start("gsettings", {"get", "org.gnome.desktop.interface", "color-scheme"});
    proc.waitForFinished(2000);
    const QString output = QString::fromUtf8(proc.readAllStandardOutput()).trimmed();
    return output.contains("dark") || output.contains("prefer-dark");
#endif
}

void SettingsPage::applyAutoTheme()
{
    NovaTerm::Ui::UiThemeApplier::instance().applyFromConfig(true);
}

#ifdef Q_OS_WIN
#include <windows.h>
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
        if (msg->message == WM_SETTINGCHANGE
            && msg->lParam
            && std::wcscmp(reinterpret_cast<const wchar_t*>(msg->lParam),
                           L"ImmersiveColorSet") == 0) {
            const QString saved = ConfigManager::get<QString>("ui.theme");
            if (saved == QStringLiteral("auto") || saved.isEmpty()) {
                NovaTerm::Ui::UiThemeApplier::instance().applyFromConfig(true);
            }
        }
    }
    return false;
}
#endif

// ── 构造与析构 ────────────────────────────────────────

SettingsPage::SettingsPage(QWidget* parent)
    : QWidget(parent)
    , _hostWindow(dynamic_cast<ElaWindow*>(parent))
{
    setWindowTitle(tr("Settings"));
    buildUi(_hostWindow.data());
    syncAppearanceControls();
    selectCategory(Appearance);
    retranslateUi();

    connect(&LanguageManager::instance(), &LanguageManager::languageChanged,
            this, [this](const QString&) { retranslateUi(); });
    connect(eTheme, &ElaTheme::themeModeChanged, this, [this](ElaThemeType::ThemeMode) {
        refreshDynamicThemeStyles();
    });
    connect(&NovaTerm::Ui::UiThemeApplier::instance(),
            &NovaTerm::Ui::UiThemeApplier::themeChanged,
            this, [this](const NovaTerm::Ui::ResolvedUiTheme&) {
                refreshDynamicThemeStyles();
            });
}

SettingsPage::~SettingsPage() = default;

void SettingsPage::buildUi(ElaWindow* hostWindow)
{
    auto* rootRow = new QHBoxLayout(this);
    rootRow->setContentsMargins(0, 0, 0, 0);
    rootRow->setSpacing(0);

    // ── 左侧导航栏（196px）──
    _navRail = new QWidget(this);
    _navRail->setFixedWidth(196);
    _navRail->setAutoFillBackground(true);
    auto* navCol = new QVBoxLayout(_navRail);
    navCol->setContentsMargins(12, 14, 12, 12);
    navCol->setSpacing(6);

    _searchEdit = new ElaLineEdit(_navRail);
    _searchEdit->setFixedHeight(32);
    _searchEdit->setTextMargins(20, 0, 0, 0);
    _searchEdit->setIsClearButtonEnable(true);
    auto* searchIcon = new ElaText(_searchEdit);
    searchIcon->setElaIcon(ElaIconType::MagnifyingGlass);
    searchIcon->setTextPixelSize(12);
    searchIcon->setGeometry(10, 0, 16, 32);
    searchIcon->setAttribute(Qt::WA_TransparentForMouseEvents);
    connect(_searchEdit, &QLineEdit::textChanged, this, &SettingsPage::applySearchFilter);
    navCol->addWidget(_searchEdit);
    navCol->addSpacing(4);

    const std::array<ElaIconType::IconName, 4> navIcons = {
        ElaIconType::Sliders,
        ElaIconType::Palette,
        ElaIconType::Code,
        ElaIconType::ClockRotateLeft
    };
    auto* navGroup = new QButtonGroup(this);
    navGroup->setExclusive(true);
    for (int i = 0; i < 4; ++i) {
        auto* btn = new SettingsNavButton(navIcons[i], QString{}, _navRail);
        navGroup->addButton(btn, i);
        navCol->addWidget(btn);
        _navButtons.append(btn);
    }
    connect(navGroup, &QButtonGroup::idClicked, this, &SettingsPage::selectCategory);

    navCol->addStretch(1);

    auto* navSep = new QFrame(_navRail);
    navSep->setObjectName(QStringLiteral("settingsDivider"));
    navSep->setFrameShape(QFrame::NoFrame);
    navSep->setFixedHeight(1);
    navSep->setAutoFillBackground(true);
    navCol->addWidget(navSep);
    navCol->addSpacing(4);

    _mcpLinkButton = new ElaPushButton(_navRail);
    NovaTerm::Ui::styleSecondaryButton(_mcpLinkButton, 30);
    connect(_mcpLinkButton, &ElaPushButton::clicked, this, &SettingsPage::openMcpSettingsRequested);
    navCol->addWidget(_mcpLinkButton);

    _aboutLinkButton = new ElaPushButton(_navRail);
    NovaTerm::Ui::styleSecondaryButton(_aboutLinkButton, 30);
    connect(_aboutLinkButton, &ElaPushButton::clicked, this, &SettingsPage::openAboutRequested);
    navCol->addWidget(_aboutLinkButton);

    rootRow->addWidget(_navRail);

    // 竖向分隔线（1px 扁平主题边框）
    auto* vSep = new QFrame(this);
    vSep->setObjectName(QStringLiteral("settingsDivider"));
    vSep->setFrameShape(QFrame::NoFrame);
    vSep->setFixedWidth(1);
    vSep->setAutoFillBackground(true);
    rootRow->addWidget(vSep);

    // ── 右侧主体（分类标题 + 滚动内容区 + 吸底操作栏）──
    auto* rightColWidget = new QWidget(this);
    auto* rightCol = new QVBoxLayout(rightColWidget);
    rightCol->setContentsMargins(0, 0, 0, 0);
    rightCol->setSpacing(0);

    auto* headerWrap = new QWidget(rightColWidget);
    auto* headerCol = new QVBoxLayout(headerWrap);
    headerCol->setContentsMargins(24, 16, 24, 10);
    headerCol->setSpacing(2);
    _categoryTitle = new ElaText(headerWrap);
    _categoryTitle->setTextStyle(ElaTextType::Title);
    _categoryTitle->setTextPixelSize(18);
    headerCol->addWidget(_categoryTitle);
    _categorySubtitle = NovaTerm::Ui::createCaptionText({}, headerWrap, 12);
    headerCol->addWidget(_categorySubtitle);
    rightCol->addWidget(headerWrap);

    _scrollArea = new QScrollArea(rightColWidget);
    _scrollArea->setWidgetResizable(true);
    _scrollArea->setFrameShape(QFrame::NoFrame);
    _scrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    _scrollArea->setVerticalScrollBar(new ElaScrollBar(_scrollArea));

    _categoryStack = new QStackedWidget(_scrollArea);
    _categoryStack->addWidget(buildGeneralPane(hostWindow));
    _categoryStack->addWidget(buildAppearancePane());
    _categoryStack->addWidget(buildTerminalPane());
    _categoryStack->addWidget(buildHistoryPane());
    _scrollArea->setWidget(_categoryStack);
    rightCol->addWidget(_scrollArea, 1);

    // 吸底操作栏
    auto* footerSep = new QFrame(rightColWidget);
    footerSep->setObjectName(QStringLiteral("settingsDivider"));
    footerSep->setFrameShape(QFrame::NoFrame);
    footerSep->setFixedHeight(1);
    footerSep->setAutoFillBackground(true);
    rightCol->addWidget(footerSep);

    _footerBar = new QWidget(rightColWidget);
    _footerBar->setFixedHeight(54);
    auto* footerRow = new QHBoxLayout(_footerBar);
    footerRow->setContentsMargins(24, 10, 24, 10);
    footerRow->setSpacing(10);
    _footerHint = NovaTerm::Ui::createCaptionText({}, _footerBar, 11);
    footerRow->addWidget(_footerHint, 1, Qt::AlignVCenter);

    _restoreDefaultsButton = new ElaPushButton(_footerBar);
    NovaTerm::Ui::styleSecondaryButton(_restoreDefaultsButton, 32);
    connect(_restoreDefaultsButton, &ElaPushButton::clicked,
            this, &SettingsPage::restoreCurrentCategoryDefaults);
    footerRow->addWidget(_restoreDefaultsButton);

    _doneButton = new ElaPushButton(_footerBar);
    NovaTerm::Ui::stylePrimaryButton(_doneButton, 32);
    connect(_doneButton, &ElaPushButton::clicked, this, &SettingsPage::closeRequested);
    footerRow->addWidget(_doneButton);

    rightCol->addWidget(_footerBar);
    rootRow->addWidget(rightColWidget, 1);
    refreshDynamicThemeStyles();
}

QWidget* SettingsPage::buildGeneralPane(ElaWindow* hostWindow)
{
    auto* pane = new QWidget;
    auto* col = new QVBoxLayout(pane);
    col->setContentsMargins(24, 6, 24, 20);
    col->setSpacing(12);

    // 语言卡片
    auto* langCard = NovaTerm::Ui::createCardArea(pane);
    auto* langRow = new QHBoxLayout(langCard);
    langRow->setContentsMargins(16, 12, 16, 12);
    langRow->setSpacing(12);
    langRow->addWidget(NovaTerm::Ui::createIconText(ElaIconType::Language, 16, langCard));
    _langLabel = new ElaText(langCard);
    _langLabel->setTextPixelSize(NovaTerm::Ui::Metrics::Section);
    langRow->addWidget(_langLabel);
    langRow->addStretch(1);
    _languageComboBox = new ElaComboBox(langCard);
    _languageComboBox->setMinimumWidth(180);
    _languageComboBox->addItem(tr("English"), QStringLiteral("en"));
    _languageComboBox->addItem(tr("简体中文"), QStringLiteral("zh_CN"));
    const QString curLang = LanguageManager::instance().currentLocale();
    for (int i = 0; i < _languageComboBox->count(); ++i) {
        if (_languageComboBox->itemData(i).toString() == curLang) {
            _languageComboBox->setCurrentIndex(i);
            break;
        }
    }
    connect(_languageComboBox, QOverload<int>::of(&ElaComboBox::currentIndexChanged),
            this, [this](int index) {
        const QString locale = _languageComboBox->itemData(index).toString();
        LanguageManager::instance().switchLanguage(locale);
        ConfigManager::set(QStringLiteral("ui.language"), locale);
    });
    langRow->addWidget(_languageComboBox);
    col->addWidget(langCard);

    // 退出确认卡片（对齐 QML SettingsDialog 常规页）
    auto* exitCard = NovaTerm::Ui::createCardArea(pane);
    auto* exitRow = new QHBoxLayout(exitCard);
    exitRow->setContentsMargins(16, 12, 16, 12);
    exitRow->setSpacing(12);
    auto* exitTextCol = new QVBoxLayout;
    exitTextCol->setSpacing(2);
    _confirmExitTitle = NovaTerm::Ui::createSectionTitle({}, exitCard);
    _confirmExitDesc = NovaTerm::Ui::createCaptionText({}, exitCard, 12);
    exitTextCol->addWidget(_confirmExitTitle);
    exitTextCol->addWidget(_confirmExitDesc);
    exitRow->addLayout(exitTextCol, 1);
    _confirmExitSwitch = new ElaToggleSwitch(exitCard);
    _confirmExitSwitch->setIsToggled(
        ConfigManager::get<bool>(QStringLiteral("window.confirmExit"), true));
    connect(_confirmExitSwitch, &ElaToggleSwitch::toggled, this, [](bool checked) {
        ConfigManager::set(QStringLiteral("window.confirmExit"), checked);
    });
    exitRow->addWidget(_confirmExitSwitch, 0, Qt::AlignVCenter);
    col->addWidget(exitCard);

    // QWidget 独有窗口绘制/特效/切换动画，折叠收纳入 ElaDrawerArea
    _windowAppearanceDrawer = NovaTerm::Ui::createDrawerCard(
        ElaIconType::Desktop, {}, {}, pane, &_windowDrawerTitle, &_windowDrawerSubtitle);

    // 窗口绘制模式
    auto* paintRowWidget = new QWidget(_windowAppearanceDrawer);
    auto* paintRow = new QHBoxLayout(paintRowWidget);
    paintRow->setContentsMargins(16, 10, 16, 10);
    _windowPaintText = new ElaText(paintRowWidget);
    _windowPaintText->setTextPixelSize(13);
    _windowNormalButton = new ElaRadioButton(paintRowWidget);
    _windowPixmapButton = new ElaRadioButton(paintRowWidget);
    _windowMovieButton = new ElaRadioButton(paintRowWidget);
    _windowNormalButton->setChecked(true);
    auto* paintGroup = new QButtonGroup(this);
    paintGroup->addButton(_windowNormalButton, 0);
    paintGroup->addButton(_windowPixmapButton, 1);
    paintGroup->addButton(_windowMovieButton, 2);
    if (hostWindow) {
        if (auto* cur = paintGroup->button(static_cast<int>(hostWindow->getWindowPaintMode())))
            cur->setChecked(true);
    }
    QPointer<ElaWindow> winGuard(hostWindow);
    connect(paintGroup, QOverload<QAbstractButton*, bool>::of(&QButtonGroup::buttonToggled),
            this, [winGuard, paintGroup](QAbstractButton* btn, bool on) {
        if (on && winGuard)
            winGuard->setWindowPaintMode(
                static_cast<ElaWindowType::PaintMode>(paintGroup->id(btn)));
    });
    paintRow->addWidget(_windowPaintText);
    paintRow->addStretch(1);
    paintRow->addWidget(_windowNormalButton);
    paintRow->addWidget(_windowPixmapButton);
    paintRow->addWidget(_windowMovieButton);
    _windowAppearanceDrawer->addDrawer(paintRowWidget);

    // 窗口特效
    auto* micaRowWidget = new QWidget(_windowAppearanceDrawer);
    auto* micaRow = new QHBoxLayout(micaRowWidget);
    micaRow->setContentsMargins(16, 10, 16, 10);
    _micaText = new ElaText(micaRowWidget);
    _micaText->setTextPixelSize(13);
    _normalButton = new ElaRadioButton(micaRowWidget);
    _elaMicaButton = new ElaRadioButton(micaRowWidget);
#ifdef Q_OS_WIN
    _micaButton = new ElaRadioButton(micaRowWidget);
    _micaAltButton = new ElaRadioButton(micaRowWidget);
    _acrylicButton = new ElaRadioButton(micaRowWidget);
    _dwmBlurButton = new ElaRadioButton(micaRowWidget);
#endif
    _normalButton->setChecked(true);
    auto* displayGroup = new QButtonGroup(this);
    displayGroup->addButton(_normalButton, 0);
    displayGroup->addButton(_elaMicaButton, 1);
#ifdef Q_OS_WIN
    displayGroup->addButton(_micaButton, 2);
    displayGroup->addButton(_micaAltButton, 3);
    displayGroup->addButton(_acrylicButton, 4);
    displayGroup->addButton(_dwmBlurButton, 5);
#endif
    if (auto* cur = displayGroup->button(static_cast<int>(eApp->getWindowDisplayMode())))
        cur->setChecked(true);
    connect(displayGroup, QOverload<QAbstractButton*, bool>::of(&QButtonGroup::buttonToggled),
            this, [displayGroup](QAbstractButton* btn, bool on) {
        if (on)
            eApp->setWindowDisplayMode(
                static_cast<ElaApplicationType::WindowDisplayMode>(displayGroup->id(btn)));
    });
    micaRow->addWidget(_micaText);
    micaRow->addStretch(1);
    micaRow->addWidget(_normalButton);
    micaRow->addWidget(_elaMicaButton);
#ifdef Q_OS_WIN
    micaRow->addWidget(_micaButton);
    micaRow->addWidget(_micaAltButton);
    micaRow->addWidget(_acrylicButton);
    micaRow->addWidget(_dwmBlurButton);
#endif
    _windowAppearanceDrawer->addDrawer(micaRowWidget);

    // 页面切换模式
    auto* stackRowWidget = new QWidget(_windowAppearanceDrawer);
    auto* stackRow = new QHBoxLayout(stackRowWidget);
    stackRow->setContentsMargins(16, 10, 16, 10);
    _stackText = new ElaText(stackRowWidget);
    _stackText->setTextPixelSize(13);
    _noneButton = new ElaRadioButton(stackRowWidget);
    _popupButton = new ElaRadioButton(stackRowWidget);
    _scaleButton = new ElaRadioButton(stackRowWidget);
    _flipButton = new ElaRadioButton(stackRowWidget);
    _blurButton = new ElaRadioButton(stackRowWidget);
    _popupButton->setChecked(true);
    auto* stackGroup = new QButtonGroup(this);
    stackGroup->addButton(_noneButton, 0);
    stackGroup->addButton(_popupButton, 1);
    stackGroup->addButton(_scaleButton, 2);
    stackGroup->addButton(_flipButton, 3);
    stackGroup->addButton(_blurButton, 4);
    if (hostWindow) {
        if (auto* cur = stackGroup->button(static_cast<int>(hostWindow->getStackSwitchMode())))
            cur->setChecked(true);
    }
    connect(stackGroup, QOverload<QAbstractButton*, bool>::of(&QButtonGroup::buttonToggled),
            this, [winGuard, stackGroup](QAbstractButton* btn, bool on) {
        if (on && winGuard)
            winGuard->setStackSwitchMode(
                static_cast<ElaWindowType::StackSwitchMode>(stackGroup->id(btn)));
    });
    stackRow->addWidget(_stackText);
    stackRow->addStretch(1);
    stackRow->addWidget(_noneButton);
    stackRow->addWidget(_popupButton);
    stackRow->addWidget(_scaleButton);
    stackRow->addWidget(_flipButton);
    stackRow->addWidget(_blurButton);
    _windowAppearanceDrawer->addDrawer(stackRowWidget);

    col->addWidget(_windowAppearanceDrawer);
    col->addStretch(1);
    return pane;
}

QWidget* SettingsPage::buildAppearancePane()
{
    auto* pane = new QWidget;
    auto* col = new QVBoxLayout(pane);
    col->setContentsMargins(24, 6, 24, 20);
    col->setSpacing(14);

    // 1. 主题模式三段式切换（浅色 / 跟随系统 / 深色）
    auto* modeCard = NovaTerm::Ui::createCardArea(pane);
    auto* modeCol = new QVBoxLayout(modeCard);
    modeCol->setContentsMargins(16, 12, 16, 14);
    modeCol->setSpacing(10);
    _themeModeTitle = NovaTerm::Ui::createSectionTitle({}, modeCard);
    modeCol->addWidget(_themeModeTitle);

    auto* segRow = new QHBoxLayout;
    segRow->setSpacing(8);
    auto* segGroup = new QButtonGroup(this);
    segGroup->setExclusive(true);
    const std::array<ElaIconType::IconName, 3> modeIcons = {
        ElaIconType::Sun, ElaIconType::Desktop, ElaIconType::Moon
    };
    const std::array<QString, 3> modeValues = {
        QStringLiteral("light"), QStringLiteral("auto"), QStringLiteral("dark")
    };
    for (int i = 0; i < 3; ++i) {
        auto* btn = new ModeSegmentButton(modeIcons[i], QString{}, modeCard);
        segGroup->addButton(btn, i);
        segRow->addWidget(btn, 1);
        _modeSegmentButtons.append(btn);
    }
    connect(segGroup, &QButtonGroup::idClicked, this, [this, modeValues](int id) {
        if (id < 0 || id >= 3)
            return;
        applyUiThemeChoice(
            modeValues[id],
            ConfigManager::get<QString>(QStringLiteral("ui.lightUiThemeId"),
                                        QString::fromLatin1(NovaTerm::UiThemeStore::DefaultLightThemeId)),
            ConfigManager::get<QString>(QStringLiteral("ui.darkUiThemeId"),
                                        QString::fromLatin1(NovaTerm::UiThemeStore::DefaultDarkThemeId)),
            ConfigManager::get<QString>(QStringLiteral("ui.accentMode"),
                                        QString::fromLatin1(NovaTerm::UiThemeStore::DefaultAccentMode)),
            ConfigManager::get<QString>(QStringLiteral("ui.customAccent"),
                                        QString::fromLatin1(NovaTerm::UiThemeStore::DefaultCustomAccent)));
        rebuildThemeSwatches();
    });
    modeCol->addLayout(segRow);
    col->addWidget(modeCard);

    // 2. UI 主题预设卡片（7 套 Core 迷你预览卡 + 55 套可折叠双色色块）
    auto* presetCard = NovaTerm::Ui::createCardArea(pane);
    auto* presetCol = new QVBoxLayout(presetCard);
    presetCol->setContentsMargins(16, 12, 16, 14);
    presetCol->setSpacing(10);

    auto* presetHeader = new QHBoxLayout;
    _coreThemesTitle = NovaTerm::Ui::createSectionTitle({}, presetCard);
    _activeThemeBadge = NovaTerm::Ui::createCaptionText({}, presetCard, 12);
    presetHeader->addWidget(_coreThemesTitle);
    presetHeader->addStretch(1);
    presetHeader->addWidget(_activeThemeBadge);
    presetCol->addLayout(presetHeader);

    _coreGridHost = new QWidget(presetCard);
    _coreGridLayout = new QGridLayout(_coreGridHost);
    _coreGridLayout->setContentsMargins(0, 0, 0, 0);
    _coreGridLayout->setSpacing(8);
    presetCol->addWidget(_coreGridHost);

    _extendedToggleButton = new ElaPushButton(presetCard);
    NovaTerm::Ui::styleSecondaryButton(_extendedToggleButton, 28);
    connect(_extendedToggleButton, &ElaPushButton::clicked, this, [this]() {
        _extendedExpanded = !_extendedExpanded;
        if (_extendedGridHost)
            _extendedGridHost->setVisible(_extendedExpanded);
        retranslateUi();
    });
    presetCol->addWidget(_extendedToggleButton, 0, Qt::AlignLeft);

    _extendedGridHost = new QWidget(presetCard);
    _extendedGridLayout = new QGridLayout(_extendedGridHost);
    _extendedGridLayout->setContentsMargins(0, 4, 0, 0);
    _extendedGridLayout->setSpacing(6);
    _extendedGridHost->setVisible(_extendedExpanded);
    presetCol->addWidget(_extendedGridHost);

    col->addWidget(presetCard);

    // 3. 强调色卡片（开关 + 18 套预设色块 + 自定义取色器）
    auto* accentCard = NovaTerm::Ui::createCardArea(pane);
    auto* accentCol = new QVBoxLayout(accentCard);
    accentCol->setContentsMargins(16, 12, 16, 14);
    accentCol->setSpacing(10);

    auto* accentTopRow = new QHBoxLayout;
    _accentTitle = NovaTerm::Ui::createSectionTitle({}, accentCard);
    _customAccentLabel = NovaTerm::Ui::createCaptionText({}, accentCard, 12);
    _customAccentSwitch = new ElaToggleSwitch(accentCard);
    accentTopRow->addWidget(_accentTitle);
    accentTopRow->addStretch(1);
    accentTopRow->addWidget(_customAccentLabel);
    accentTopRow->addSpacing(6);
    accentTopRow->addWidget(_customAccentSwitch);
    accentCol->addLayout(accentTopRow);

    connect(_customAccentSwitch, &ElaToggleSwitch::toggled, this, [this](bool enabled) {
        const QString mode = ConfigManager::get<QString>(QStringLiteral("ui.theme"), QStringLiteral("auto"));
        const QString lightId = ConfigManager::get<QString>(
            QStringLiteral("ui.lightUiThemeId"),
            QString::fromLatin1(NovaTerm::UiThemeStore::DefaultLightThemeId));
        const QString darkId = ConfigManager::get<QString>(
            QStringLiteral("ui.darkUiThemeId"),
            QString::fromLatin1(NovaTerm::UiThemeStore::DefaultDarkThemeId));
        const QString customAccent = ConfigManager::get<QString>(
            QStringLiteral("ui.customAccent"),
            QString::fromLatin1(NovaTerm::UiThemeStore::DefaultCustomAccent));
        applyUiThemeChoice(mode, lightId, darkId,
                           enabled ? QStringLiteral("custom") : QStringLiteral("theme"),
                           customAccent);
        syncAppearanceControls();
    });

    _accentRowHost = new QWidget(accentCard);
    _accentGridLayout = new QGridLayout(_accentRowHost);
    _accentGridLayout->setContentsMargins(0, 2, 0, 2);
    _accentGridLayout->setSpacing(6);
    accentCol->addWidget(_accentRowHost);

    auto* customPickRow = new QHBoxLayout;
    customPickRow->setSpacing(10);
    _customColorButton = new ElaPushButton(accentCard);
    NovaTerm::Ui::styleSecondaryButton(_customColorButton, 30);
    connect(_customColorButton, &ElaPushButton::clicked, this, [this]() {
        ElaColorDialog picker(this);
        picker.setWindowTitle(tr("Custom accent"));
        picker.setCurrentColor(NovaTerm::Ui::UiThemeApplier::instance().current().accent);
        if (picker.exec() == QDialog::Accepted) {
            const QColor chosen = picker.getCurrentColor();
            if (chosen.isValid()) {
                const QString hsl = NovaTerm::UiThemeStore::toHslToken(chosen);
                applyUiThemeChoice(
                    ConfigManager::get<QString>(QStringLiteral("ui.theme"), QStringLiteral("auto")),
                    ConfigManager::get<QString>(QStringLiteral("ui.lightUiThemeId"),
                                                QString::fromLatin1(NovaTerm::UiThemeStore::DefaultLightThemeId)),
                    ConfigManager::get<QString>(QStringLiteral("ui.darkUiThemeId"),
                                                QString::fromLatin1(NovaTerm::UiThemeStore::DefaultDarkThemeId)),
                    QStringLiteral("custom"),
                    hsl);
                syncAppearanceControls();
            }
        }
    });
    _customColorValue = NovaTerm::Ui::createCaptionText({}, accentCard, 12);
    customPickRow->addWidget(_customColorButton);
    customPickRow->addWidget(_customColorValue, 1, Qt::AlignVCenter);
    accentCol->addLayout(customPickRow);

    col->addWidget(accentCard);
    col->addStretch(1);

    rebuildThemeSwatches();
    return pane;
}

QWidget* SettingsPage::buildTerminalPane()
{
    auto* pane = new QWidget;
    auto* col = new QVBoxLayout(pane);
    col->setContentsMargins(24, 6, 24, 20);
    col->setSpacing(14);

    // 1. 终端字体设置卡片（补齐 QML 字体族与字号配置，保存即广播生效）
    auto* fontCard = NovaTerm::Ui::createCardArea(pane);
    auto* fontCol = new QVBoxLayout(fontCard);
    fontCol->setContentsMargins(16, 12, 16, 14);
    fontCol->setSpacing(10);

    _fontSectionTitle = NovaTerm::Ui::createSectionTitle({}, fontCard);
    fontCol->addWidget(_fontSectionTitle);

    auto* fontRow = new QHBoxLayout;
    fontRow->setSpacing(12);
    _fontFamilyLabel = new ElaText(fontCard);
    _fontFamilyLabel->setTextPixelSize(13);
    fontRow->addWidget(_fontFamilyLabel);

    _fontFamilyCombo = new ElaComboBox(fontCard);
    _fontFamilyCombo->setEditable(true);
    _fontFamilyCombo->setMinimumWidth(220);
    QStringList families = QFontDatabase::families();
    QStringList monoFamilies;
    for (const QString& fam : families) {
        if (QFontDatabase::isFixedPitch(fam))
            monoFamilies.append(fam);
    }
    if (monoFamilies.isEmpty())
        monoFamilies = {QStringLiteral("Cascadia Code"), QStringLiteral("JetBrains Mono"),
                        QStringLiteral("DejaVu Sans Mono"), QStringLiteral("Consolas"),
                        QStringLiteral("Monospace")};
    const QString savedFamily = ConfigManager::get<QString>(
        QStringLiteral("terminal.fontFamily"), QStringLiteral("Cascadia Code"));
    if (!savedFamily.isEmpty() && !monoFamilies.contains(savedFamily))
        monoFamilies.prepend(savedFamily);
    _fontFamilyCombo->addItems(monoFamilies);
    _fontFamilyCombo->setCurrentText(savedFamily);
    connect(_fontFamilyCombo, &ElaComboBox::currentTextChanged, this, [](const QString& fam) {
        if (!fam.trimmed().isEmpty())
            ConfigManager::set(QStringLiteral("terminal.fontFamily"), fam.trimmed());
    });
    fontRow->addWidget(_fontFamilyCombo, 1);

    _fontSizeLabel = new ElaText(fontCard);
    _fontSizeLabel->setTextPixelSize(13);
    fontRow->addWidget(_fontSizeLabel);

    _fontSizeSpin = new ElaSpinBox(fontCard);
    _fontSizeSpin->setRange(8, 32);
    _fontSizeSpin->setSuffix(QStringLiteral(" pt"));
    _fontSizeSpin->setValue(std::clamp(
        ConfigManager::get<int>(QStringLiteral("terminal.fontSize"), 12), 8, 32));
    connect(_fontSizeSpin, QOverload<int>::of(&ElaSpinBox::valueChanged), this, [](int size) {
        ConfigManager::set(QStringLiteral("terminal.fontSize"), size);
    });
    fontRow->addWidget(_fontSizeSpin);
    fontCol->addLayout(fontRow);
    col->addWidget(fontCard);

    // 2. 独立 20 色终端配色方案编辑器（严格独立于程序 UI 主题）
    _schemeSettings = new TerminalSchemeSettings(pane);
    col->addWidget(_schemeSettings);
    col->addStretch(1);
    return pane;
}

QWidget* SettingsPage::buildHistoryPane()
{
    auto* pane = new QWidget;
    auto* col = new QVBoxLayout(pane);
    col->setContentsMargins(24, 6, 24, 20);
    col->setSpacing(12);

    auto* compCard = NovaTerm::Ui::createCardArea(pane);
    auto* compRow = new QHBoxLayout(compCard);
    compRow->setContentsMargins(16, 12, 16, 12);
    compRow->setSpacing(12);
    auto* textCol = new QVBoxLayout;
    textCol->setSpacing(3);
    _historyCompressionTitle = NovaTerm::Ui::createSectionTitle({}, compCard);
    _historyCompressionDesc = NovaTerm::Ui::createCaptionText({}, compCard, 12);
    textCol->addWidget(_historyCompressionTitle);
    textCol->addWidget(_historyCompressionDesc);
    compRow->addLayout(textCol, 1);

    _historyCompression = new ElaToggleSwitch(compCard);
    _historyCompression->setIsToggled(
        ConfigManager::get<bool>(QStringLiteral("terminal.historyCompression.enabled"), false));
    connect(_historyCompression, &ElaToggleSwitch::toggled, this, [this](bool enabled) {
        const bool current = ConfigManager::get<bool>(
            QStringLiteral("terminal.historyCompression.enabled"), false);
        if (enabled && !current) {
            if (!NovaTerm::Ui::confirm(
                    this,
                    tr("Enable terminal history compression"),
                    tr("Terminal history compression is experimental and may affect long-running output or search behavior. Enable it?"))) {
                QSignalBlocker guard(_historyCompression);
                _historyCompression->setIsToggled(false);
                return;
            }
        }
        ConfigManager::set(QStringLiteral("terminal.historyCompression.enabled"), enabled);
    });
    compRow->addWidget(_historyCompression, 0, Qt::AlignVCenter);
    col->addWidget(compCard);

    col->addStretch(1);
    return pane;
}

void SettingsPage::selectCategory(int index)
{
    if (index < 0 || index >= _categoryStack->count())
        return;
    _activeCategory = index;
    _categoryStack->setCurrentIndex(index);
    if (_scrollArea && _scrollArea->verticalScrollBar())
        _scrollArea->verticalScrollBar()->setValue(0);

    for (int i = 0; i < _navButtons.size(); ++i) {
        if (auto* btn = qobject_cast<QAbstractButton*>(_navButtons.at(i)))
            btn->setChecked(i == index);
    }

    const QString titles[4] = {
        tr("General"),
        tr("Appearance & Theme"),
        tr("Terminal & Font"),
        tr("History & Recording")
    };
    const QString subtitles[4] = {
        tr("Language, exit prompt, and desktop window behavior."),
        tr("Customize application UI theme presets and accent color."),
        tr("Terminal font and independent 20-color palette schemes."),
        tr("Experimental scrollback history compression.")
    };
    if (_categoryTitle)
        _categoryTitle->setText(titles[index]);
    if (_categorySubtitle)
        _categorySubtitle->setText(subtitles[index]);
}

void SettingsPage::applySearchFilter(const QString& query)
{
    const QString q = query.trimmed().toLower();
    const QString keywords[4] = {
        QStringLiteral("general language locale english chinese exit confirm window mica effect 语言 常规 退出 确认 窗口 特效"),
        QStringLiteral("appearance theme mode dark light auto system color accent custom preset 外观 主题 深色 浅色 跟随 强调色 配色 预设"),
        QStringLiteral("terminal font scheme color size palette preview duplicate delete 终端 字体 配色 方案 字号 预览"),
        QStringLiteral("history recording compress experimental 历史 录制 压缩 实验")
    };

    int firstVisible = -1;
    for (int i = 0; i < _navButtons.size() && i < 4; ++i) {
        const bool match = q.isEmpty() || keywords[i].contains(q);
        _navButtons[i]->setVisible(match);
        if (match && firstVisible < 0)
            firstVisible = i;
    }
    if (!q.isEmpty() && firstVisible >= 0 && !_navButtons[_activeCategory]->isVisible()) {
        selectCategory(firstVisible);
    }
}

void SettingsPage::rebuildThemeSwatches()
{
    if (!_coreGridLayout || !_extendedGridLayout || !_accentGridLayout)
        return;

    const auto& current = NovaTerm::Ui::UiThemeApplier::instance().current();
    const bool isDark = current.isDark;
    const auto& themes = isDark
        ? NovaTerm::UiThemeStore::darkThemes()
        : NovaTerm::UiThemeStore::lightThemes();
    const QString activeId = current.presetId;

    // 1. 7 套 Core 卡片（每行 4 列）
    clearLayout(_coreGridLayout);
    int coreIndex = 0;
    int extIndex = 0;
    clearLayout(_extendedGridLayout);
    for (const auto& preset : themes) {
        if (preset.core) {
            auto* card = new CoreThemeCard(preset, _coreGridHost);
            card->setChecked(preset.id == activeId);
            connect(card, &QAbstractButton::clicked, this, [this, id = preset.id, isDark]() {
                const QString mode = ConfigManager::get<QString>(QStringLiteral("ui.theme"), QStringLiteral("auto"));
                const QString lightId = isDark
                    ? ConfigManager::get<QString>(QStringLiteral("ui.lightUiThemeId"),
                                                  QString::fromLatin1(NovaTerm::UiThemeStore::DefaultLightThemeId))
                    : id;
                const QString darkId = isDark
                    ? id
                    : ConfigManager::get<QString>(QStringLiteral("ui.darkUiThemeId"),
                                                  QString::fromLatin1(NovaTerm::UiThemeStore::DefaultDarkThemeId));
                applyUiThemeChoice(
                    mode, lightId, darkId,
                    ConfigManager::get<QString>(QStringLiteral("ui.accentMode"),
                                                QString::fromLatin1(NovaTerm::UiThemeStore::DefaultAccentMode)),
                    ConfigManager::get<QString>(QStringLiteral("ui.customAccent"),
                                                QString::fromLatin1(NovaTerm::UiThemeStore::DefaultCustomAccent)));
                syncAppearanceControls();
            });
            _coreGridLayout->addWidget(card, coreIndex / 4, coreIndex % 4);
            ++coreIndex;
        } else {
            auto* swatch = new DualToneSwatch(
                preset.id, preset.name, preset.tokens.background, preset.tokens.accent, _extendedGridHost);
            swatch->setChecked(preset.id == activeId);
            if (preset.id == activeId && !_extendedExpanded) {
                _extendedExpanded = true;
                if (_extendedGridHost)
                    _extendedGridHost->setVisible(true);
                if (_extendedToggleButton) {
                    _extendedToggleButton->setText(tr("Hide extended themes (55)"));
                    NovaTerm::Ui::fitButtonToText(_extendedToggleButton);
                }
            }
            connect(swatch, &QAbstractButton::clicked, this, [this, id = preset.id, isDark]() {
                const QString mode = ConfigManager::get<QString>(QStringLiteral("ui.theme"), QStringLiteral("auto"));
                const QString lightId = isDark
                    ? ConfigManager::get<QString>(QStringLiteral("ui.lightUiThemeId"),
                                                  QString::fromLatin1(NovaTerm::UiThemeStore::DefaultLightThemeId))
                    : id;
                const QString darkId = isDark
                    ? id
                    : ConfigManager::get<QString>(QStringLiteral("ui.darkUiThemeId"),
                                                  QString::fromLatin1(NovaTerm::UiThemeStore::DefaultDarkThemeId));
                applyUiThemeChoice(
                    mode, lightId, darkId,
                    ConfigManager::get<QString>(QStringLiteral("ui.accentMode"),
                                                QString::fromLatin1(NovaTerm::UiThemeStore::DefaultAccentMode)),
                    ConfigManager::get<QString>(QStringLiteral("ui.customAccent"),
                                                QString::fromLatin1(NovaTerm::UiThemeStore::DefaultCustomAccent)));
                syncAppearanceControls();
            });
            _extendedGridLayout->addWidget(swatch, extIndex / 14, extIndex % 14);
            ++extIndex;
        }
    }

    // 2. 18 套强调色预设圆点（每行 9 个）
    clearLayout(_accentGridLayout);
    const QString accentMode = ConfigManager::get<QString>(
        QStringLiteral("ui.accentMode"),
        QString::fromLatin1(NovaTerm::UiThemeStore::DefaultAccentMode));
    const QString customAccent = ConfigManager::get<QString>(
        QStringLiteral("ui.customAccent"),
        QString::fromLatin1(NovaTerm::UiThemeStore::DefaultCustomAccent));
    const auto& accents = NovaTerm::UiThemeStore::accentPresets();
    for (int i = 0; i < accents.size(); ++i) {
        const auto& a = accents.at(i);
        auto* dot = new AccentSwatch(a.hsl, a.name, a.color, _accentRowHost);
        dot->setChecked(accentMode == QStringLiteral("custom") && a.hsl == customAccent);
        connect(dot, &QAbstractButton::clicked, this, [this, hsl = a.hsl]() {
            applyUiThemeChoice(
                ConfigManager::get<QString>(QStringLiteral("ui.theme"), QStringLiteral("auto")),
                ConfigManager::get<QString>(QStringLiteral("ui.lightUiThemeId"),
                                            QString::fromLatin1(NovaTerm::UiThemeStore::DefaultLightThemeId)),
                ConfigManager::get<QString>(QStringLiteral("ui.darkUiThemeId"),
                                            QString::fromLatin1(NovaTerm::UiThemeStore::DefaultDarkThemeId)),
                QStringLiteral("custom"),
                hsl);
            syncAppearanceControls();
        });
        _accentGridLayout->addWidget(dot, i / 9, i % 9);
    }
}

void SettingsPage::syncAppearanceControls()
{
    const QString savedMode = ConfigManager::get<QString>(QStringLiteral("ui.theme"), QStringLiteral("auto"));
    const int modeIdx = (savedMode == QStringLiteral("light")) ? 0
        : (savedMode == QStringLiteral("dark") ? 2 : 1);
    for (int i = 0; i < _modeSegmentButtons.size(); ++i) {
        if (auto* btn = qobject_cast<QAbstractButton*>(_modeSegmentButtons.at(i))) {
            btn->setChecked(i == modeIdx);
            btn->update();
        }
    }

    const auto& current = NovaTerm::Ui::UiThemeApplier::instance().current();
    if (_activeThemeBadge)
        _activeThemeBadge->setText(current.presetName);

    const QString accentMode = ConfigManager::get<QString>(
        QStringLiteral("ui.accentMode"),
        QString::fromLatin1(NovaTerm::UiThemeStore::DefaultAccentMode));
    const QString customAccent = ConfigManager::get<QString>(
        QStringLiteral("ui.customAccent"),
        QString::fromLatin1(NovaTerm::UiThemeStore::DefaultCustomAccent));
    const bool isCustom = (accentMode == QStringLiteral("custom"));
    if (_customAccentSwitch) {
        QSignalBlocker guard(_customAccentSwitch);
        _customAccentSwitch->setIsToggled(isCustom);
    }
    if (_customColorValue)
        _customColorValue->setText(current.accent.name().toUpper());

    // 更新选中状态
    for (auto* btn : _coreGridHost->findChildren<QAbstractButton*>()) {
        if (auto* card = dynamic_cast<CoreThemeCard*>(btn)) {
            card->setChecked(card->themeId() == current.presetId);
            card->update();
        }
    }
    for (auto* btn : _extendedGridHost->findChildren<QAbstractButton*>()) {
        if (auto* swatch = dynamic_cast<DualToneSwatch*>(btn)) {
            swatch->setChecked(swatch->id() == current.presetId);
            swatch->update();
        }
    }
    for (auto* btn : _accentRowHost->findChildren<QAbstractButton*>()) {
        if (auto* dot = dynamic_cast<AccentSwatch*>(btn)) {
            dot->setChecked(isCustom && dot->hsl() == customAccent);
            dot->update();
        }
    }
}

void SettingsPage::applyUiThemeChoice(const QString& mode,
                                      const QString& lightId,
                                      const QString& darkId,
                                      const QString& accentMode,
                                      const QString& customAccent)
{
    ConfigManager::setValues({
        {QStringLiteral("ui.theme"), mode},
        {QStringLiteral("ui.lightUiThemeId"), lightId},
        {QStringLiteral("ui.darkUiThemeId"), darkId},
        {QStringLiteral("ui.accentMode"), accentMode},
        {QStringLiteral("ui.customAccent"), customAccent},
    });
    NovaTerm::Ui::UiThemeApplier::instance().applyTheme(
        mode, lightId, darkId, accentMode, customAccent, true);
}

void SettingsPage::restoreCurrentCategoryDefaults()
{
    if (_activeCategory == General) {
        ConfigManager::set(QStringLiteral("window.confirmExit"), true);
        if (_confirmExitSwitch) {
            QSignalBlocker guard(_confirmExitSwitch);
            _confirmExitSwitch->setIsToggled(true);
        }
    } else if (_activeCategory == Appearance) {
        const auto& cur = NovaTerm::Ui::UiThemeApplier::instance().current();
        const QString mode = ConfigManager::get<QString>(QStringLiteral("ui.theme"), QStringLiteral("auto"));
        const QString lightId = cur.isDark
            ? ConfigManager::get<QString>(QStringLiteral("ui.lightUiThemeId"),
                                          QString::fromLatin1(NovaTerm::UiThemeStore::DefaultLightThemeId))
            : QString::fromLatin1(NovaTerm::UiThemeStore::DefaultLightThemeId);
        const QString darkId = cur.isDark
            ? QString::fromLatin1(NovaTerm::UiThemeStore::DefaultDarkThemeId)
            : ConfigManager::get<QString>(QStringLiteral("ui.darkUiThemeId"),
                                          QString::fromLatin1(NovaTerm::UiThemeStore::DefaultDarkThemeId));
        applyUiThemeChoice(
            mode, lightId, darkId,
            QString::fromLatin1(NovaTerm::UiThemeStore::DefaultAccentMode),
            QString::fromLatin1(NovaTerm::UiThemeStore::DefaultCustomAccent));
        rebuildThemeSwatches();
        syncAppearanceControls();
    } else if (_activeCategory == Terminal) {
        ConfigManager::setValues({
            {QStringLiteral("terminal.fontFamily"), QStringLiteral("Cascadia Code")},
            {QStringLiteral("terminal.fontSize"), 12},
        });
        if (_fontFamilyCombo)
            _fontFamilyCombo->setCurrentText(QStringLiteral("Cascadia Code"));
        if (_fontSizeSpin)
            _fontSizeSpin->setValue(12);
    } else if (_activeCategory == History) {
        ConfigManager::set(QStringLiteral("terminal.historyCompression.enabled"), false);
        if (_historyCompression) {
            QSignalBlocker guard(_historyCompression);
            _historyCompression->setIsToggled(false);
        }
    }
}

void SettingsPage::refreshDynamicThemeStyles()
{
    const auto mode = eTheme->getThemeMode();
    if (_navRail) {
        QPalette p = _navRail->palette();
        p.setColor(QPalette::Window, ElaThemeColor(mode, DialogLayoutArea));
        _navRail->setPalette(p);
    }
    const QColor borderColor = ElaThemeColor(mode, BasicBorder);
    for (auto* div : findChildren<QFrame*>(QStringLiteral("settingsDivider"))) {
        QPalette p = div->palette();
        p.setColor(QPalette::Window, borderColor);
        div->setPalette(p);
    }
    if (_doneButton)
        NovaTerm::Ui::stylePrimaryButton(_doneButton, 32);
    if (_restoreDefaultsButton)
        NovaTerm::Ui::styleSecondaryButton(_restoreDefaultsButton, 32);
    if (_mcpLinkButton)
        NovaTerm::Ui::styleSecondaryButton(_mcpLinkButton, 30);
    if (_aboutLinkButton)
        NovaTerm::Ui::styleSecondaryButton(_aboutLinkButton, 30);
    if (_extendedToggleButton)
        NovaTerm::Ui::styleSecondaryButton(_extendedToggleButton, 28);
    if (_customColorButton)
        NovaTerm::Ui::styleSecondaryButton(_customColorButton, 30);
    for (auto* w : _navButtons)
        w->update();
    for (auto* w : _modeSegmentButtons)
        w->update();
    update();
}

void SettingsPage::retranslateUi()
{
    setWindowTitle(tr("Settings"));
    if (_searchEdit)
        _searchEdit->setPlaceholderText(tr("Search settings..."));

    const QString navLabels[4] = {
        tr("General"),
        tr("Appearance & Theme"),
        tr("Terminal & Font"),
        tr("History & Recording")
    };
    for (int i = 0; i < _navButtons.size() && i < 4; ++i) {
        if (auto* btn = qobject_cast<QAbstractButton*>(_navButtons.at(i))) {
            btn->setText(navLabels[i]);
            btn->update();
        }
    }
    if (_mcpLinkButton) _mcpLinkButton->setText(tr("AI MCP access"));
    if (_aboutLinkButton) _aboutLinkButton->setText(tr("About"));

    // 常规
    if (_langLabel) _langLabel->setText(tr("Language"));
    if (_languageComboBox && _languageComboBox->count() >= 2) {
        _languageComboBox->setItemText(0, tr("English"));
        _languageComboBox->setItemText(1, tr("简体中文"));
    }
    if (_confirmExitTitle) _confirmExitTitle->setText(tr("Confirm before exiting"));
    if (_confirmExitDesc) _confirmExitDesc->setText(tr("Ask for confirmation when closing the main window."));
    if (_windowDrawerTitle) _windowDrawerTitle->setText(tr("Window appearance & effects"));
    if (_windowDrawerSubtitle) _windowDrawerSubtitle->setText(tr("Paint mode, backdrop effects, and transition style."));
    if (_windowPaintText) _windowPaintText->setText(tr("Window Paint Mode"));
    if (_windowNormalButton) _windowNormalButton->setText(tr("Normal"));
    if (_windowPixmapButton) _windowPixmapButton->setText(tr("Pixmap"));
    if (_windowMovieButton) _windowMovieButton->setText(tr("Movie"));
    if (_micaText) _micaText->setText(tr("Window Effect"));
    if (_normalButton) _normalButton->setText(tr("Normal"));
    if (_elaMicaButton) _elaMicaButton->setText(tr("ElaMica"));
#ifdef Q_OS_WIN
    if (_micaButton) _micaButton->setText(tr("Mica"));
    if (_micaAltButton) _micaAltButton->setText(tr("Mica-Alt"));
    if (_acrylicButton) _acrylicButton->setText(tr("Acrylic"));
    if (_dwmBlurButton) _dwmBlurButton->setText(tr("Dwm-Blur"));
#endif
    if (_stackText) _stackText->setText(tr("Stack Switch Mode"));
    if (_noneButton) _noneButton->setText(tr("None"));
    if (_popupButton) _popupButton->setText(tr("Popup"));
    if (_scaleButton) _scaleButton->setText(tr("Scale"));
    if (_flipButton) _flipButton->setText(tr("Flip"));
    if (_blurButton) _blurButton->setText(tr("Blur"));

    // 外观与主题
    if (_themeModeTitle) _themeModeTitle->setText(tr("Color Mode"));
    const QString modeLabels[3] = {tr("Light"), tr("Follow System"), tr("Dark")};
    for (int i = 0; i < _modeSegmentButtons.size() && i < 3; ++i) {
        if (auto* btn = qobject_cast<QAbstractButton*>(_modeSegmentButtons.at(i))) {
            btn->setText(modeLabels[i]);
            btn->update();
        }
    }
    if (_coreThemesTitle) _coreThemesTitle->setText(tr("UI Theme Presets"));
    if (_extendedToggleButton) {
        _extendedToggleButton->setText(
            _extendedExpanded ? tr("Hide extended themes (55)") : tr("More themes (55)"));
        NovaTerm::Ui::fitButtonToText(_extendedToggleButton);
    }
    if (_accentTitle) _accentTitle->setText(tr("Accent Color"));
    if (_customAccentLabel) _customAccentLabel->setText(tr("Custom accent"));
    if (_customColorButton) {
        _customColorButton->setText(tr("Pick custom color..."));
        NovaTerm::Ui::fitButtonToText(_customColorButton);
    }

    // 终端与字体
    if (_fontSectionTitle) _fontSectionTitle->setText(tr("Terminal Font"));
    if (_fontFamilyLabel) _fontFamilyLabel->setText(tr("Font family"));
    if (_fontSizeLabel) _fontSizeLabel->setText(tr("Size"));

    // 历史与录制
    if (_historyCompressionTitle) _historyCompressionTitle->setText(tr("History compression (experimental)"));
    if (_historyCompressionDesc) _historyCompressionDesc->setText(
        tr("Compress older scrollback chunks in memory using LZ4. Takes effect for new or reopened terminals."));

    // 吸底栏
    if (_footerHint) _footerHint->setText(tr("UI theme and terminal color scheme are managed independently."));
    if (_restoreDefaultsButton) {
        _restoreDefaultsButton->setText(tr("Restore defaults"));
        NovaTerm::Ui::fitButtonToText(_restoreDefaultsButton);
    }
    if (_doneButton) {
        _doneButton->setText(tr("Done"));
        NovaTerm::Ui::fitButtonToText(_doneButton);
    }

    selectCategory(_activeCategory);
}
