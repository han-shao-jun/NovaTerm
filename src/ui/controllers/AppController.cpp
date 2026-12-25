#include "AppController.h"

#include "service/ConfigManager.h"
#include "service/LanguageManager.h"
#include "service/TerminalSchemeStore.h"
#include "service/UiThemeStore.h"
#include "session/LocalShellProfile.h"

#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QSerialPortInfo>
#include <QStyleHints>
#include <QTemporaryDir>
#include <algorithm>
#include <iterator>

namespace NovaTerm::Ui {

namespace {

bool sameScheme(const TerminalColorScheme& a, const TerminalColorScheme& b)
{
    if (a.name != b.name || a.foreground != b.foreground || a.background != b.background
        || a.cursorColor != b.cursorColor || a.selectionColor != b.selectionColor)
        return false;
    return std::equal(std::begin(a.palette), std::end(a.palette), std::begin(b.palette));
}

} // namespace

AppController::AppController(QObject* parent)
    : QObject(parent)
{
    if (auto* hints = QGuiApplication::styleHints()) {
        connect(hints, &QStyleHints::colorSchemeChanged, this, [this]() {
            if (_uiTheme == QStringLiteral("auto"))
                notifyUnifiedThemeChanged();
        });
    }
}

AppController::~AppController() = default;

void AppController::initialize(const QString& configFilePath)
{
    ConfigManager::instance().load(configFilePath);
    reloadFromConfig();
    LanguageManager::instance().install(_language);
}

void AppController::reloadFromConfig()
{
    const QJsonObject root = ConfigManager::instance().root();

    // 记录旧值，仅对实际变化的属性发通知：languageChanged 会触发整引擎 retranslate，
    // terminalConfigApplied 会刷新所有终端外观，均不应无条件重放。
    const QString oldUiTheme = _uiTheme;
    const QString oldLightUiThemeId = _lightUiThemeId;
    const QString oldDarkUiThemeId = _darkUiThemeId;
    const QString oldAccentMode = _accentMode;
    const QString oldCustomAccent = _customAccent;
    const QString oldLanguage = _language;
    const QString oldAppearance = _terminalAppearance;
    const QString oldFontFamily = _fontFamily;
    const int oldFontSize = _fontSize;
    const TerminalColorScheme oldScheme = _terminalScheme;
    const QStringList oldSchemeNames = _schemeNames;
    const int oldWidth = _windowWidth;
    const int oldHeight = _windowHeight;
    const bool oldMaximized = _windowMaximized;
    const bool oldSidebarCollapsed = _sidebarCollapsed;
    const int oldSidebarExpandedWidth = _sidebarExpandedWidth;
    const bool oldSftpVisible = _sftpPanelVisible;
    const bool oldMonitorVisible = _systemMonitorPanelVisible;
    const bool oldSftpCollapsed = _sftpPanelCollapsed;
    const bool oldMonitorCollapsed = _systemMonitorPanelCollapsed;
    const QString oldSftpDockArea = _sftpDockArea;
    const QString oldMonitorDockArea = _systemMonitorDockArea;
    const int oldLeftDockWidth = _leftDockExpandedWidth;
    const int oldRightDockWidth = _rightDockExpandedWidth;
    const int oldTopDockHeight = _topDockExpandedHeight;
    const int oldBottomDockHeight = _bottomDockExpandedHeight;
    const bool oldHistoryCompression = _historyCompressionEnabled;
    const bool oldCopyOnDoubleClick = _copyOnDoubleClick;
    const bool oldConfirmExit = _confirmExit;

    _uiTheme = ConfigManager::get<QString>(QStringLiteral("ui.theme"), QStringLiteral("auto"));
    _lightUiThemeId = UiThemeStore::resolvePreset(
        false, ConfigManager::get<QString>(
            QStringLiteral("ui.lightUiThemeId"), QString::fromLatin1(UiThemeStore::DefaultLightThemeId))).id;
    _darkUiThemeId = UiThemeStore::resolvePreset(
        true, ConfigManager::get<QString>(
            QStringLiteral("ui.darkUiThemeId"), QString::fromLatin1(UiThemeStore::DefaultDarkThemeId))).id;
    const QString rawAccentMode = ConfigManager::get<QString>(
        QStringLiteral("ui.accentMode"), QString::fromLatin1(UiThemeStore::DefaultAccentMode));
    _accentMode = (rawAccentMode == QStringLiteral("custom"))
        ? QStringLiteral("custom") : QStringLiteral("theme");
    const QString rawCustomAccent = ConfigManager::get<QString>(
        QStringLiteral("ui.customAccent"), QString::fromLatin1(UiThemeStore::DefaultCustomAccent));
    _customAccent = UiThemeStore::isValidHslToken(rawCustomAccent)
        ? rawCustomAccent.trimmed() : QString::fromLatin1(UiThemeStore::DefaultCustomAccent);
    _language = ConfigManager::get<QString>(QStringLiteral("ui.language"), QStringLiteral("zh_CN"));
    _terminalAppearance = ConfigManager::get<QString>(
        QStringLiteral("terminal.appearance"), QStringLiteral("dark"));
    _fontFamily = ConfigManager::get<QString>(
        QStringLiteral("terminal.fontFamily"), QStringLiteral("Cascadia Code"));
    _fontSize = std::clamp(ConfigManager::get<int>(QStringLiteral("terminal.fontSize"), 12), 6, 96);

    const bool termDark = (_terminalAppearance != QStringLiteral("light"));
    _terminalScheme = TerminalSchemeStore::resolve(root, termDark);

    _schemeNames.clear();
    const auto allSchemes = TerminalSchemeStore::schemes(root);
    for (const auto& s : allSchemes)
        _schemeNames.push_back(s.name);

    const auto normalizeDockArea = [](const QString& raw, const QString& fallback) {
        if (raw == QStringLiteral("left") || raw == QStringLiteral("right")
            || raw == QStringLiteral("top") || raw == QStringLiteral("bottom")) {
            return raw;
        }
        return fallback;
    };

    _windowWidth = std::clamp(ConfigManager::get<int>(QStringLiteral("window.width"), 1280), 800, 16384);
    _windowHeight = std::clamp(ConfigManager::get<int>(QStringLiteral("window.height"), 800), 520, 16384);
    _windowMaximized = ConfigManager::get<bool>(QStringLiteral("window.maximized"), false);
    _sidebarCollapsed = ConfigManager::get<bool>(QStringLiteral("window.sessionPanelCollapsed"), false);
    _sidebarExpandedWidth = std::clamp(
        ConfigManager::get<int>(QStringLiteral("window.sessionPanelExpandedWidth"), 260), 190, 4096);
    _sftpPanelVisible = ConfigManager::get<bool>(QStringLiteral("window.sftpPanelVisible"), true);
    _systemMonitorPanelVisible = ConfigManager::get<bool>(QStringLiteral("window.systemMonitorPanelVisible"), true);
    _sftpPanelCollapsed = ConfigManager::get<bool>(QStringLiteral("window.sftpPanelCollapsed"), false);
    _systemMonitorPanelCollapsed = ConfigManager::get<bool>(QStringLiteral("window.systemMonitorPanelCollapsed"), false);
    _sftpDockArea = normalizeDockArea(
        ConfigManager::get<QString>(QStringLiteral("window.sftpDockArea"), QStringLiteral("left")),
        QStringLiteral("left"));
    _systemMonitorDockArea = normalizeDockArea(
        ConfigManager::get<QString>(QStringLiteral("window.systemMonitorDockArea"), QStringLiteral("right")),
        QStringLiteral("right"));
    _leftDockExpandedWidth = std::clamp(
        ConfigManager::get<int>(QStringLiteral("window.leftDockExpandedWidth"), 260), 200, 560);
    _rightDockExpandedWidth = std::clamp(
        ConfigManager::get<int>(QStringLiteral("window.rightDockExpandedWidth"), 290), 200, 560);
    _topDockExpandedHeight = std::clamp(
        ConfigManager::get<int>(QStringLiteral("window.topDockExpandedHeight"), 220), 140, 420);
    _bottomDockExpandedHeight = std::clamp(
        ConfigManager::get<int>(QStringLiteral("window.bottomDockExpandedHeight"), 220), 140, 420);
    _historyCompressionEnabled = ConfigManager::get<bool>(QStringLiteral("terminal.historyCompression.enabled"), false);
    _copyOnDoubleClick = ConfigManager::get<bool>(QStringLiteral("terminal.copyOnDoubleClick"), true);
    _confirmExit = ConfigManager::get<bool>(QStringLiteral("window.confirmExit"), true);

    const bool uiThemeDidChange = (_uiTheme != oldUiTheme
        || _lightUiThemeId != oldLightUiThemeId
        || _darkUiThemeId != oldDarkUiThemeId
        || _accentMode != oldAccentMode
        || _customAccent != oldCustomAccent);
    if (uiThemeDidChange)
        emit uiThemeChanged();
    if (_language != oldLanguage)
        emit languageChanged();
    if (_schemeNames != oldSchemeNames)
        emit schemesChanged();
    const bool schemeChanged = !sameScheme(_terminalScheme, oldScheme);
    const bool fontChanged = _fontFamily != oldFontFamily || _fontSize != oldFontSize;
    if (schemeChanged || fontChanged || _terminalAppearance != oldAppearance || uiThemeDidChange)
        emit terminalAppearanceChanged();
    // 主题、配色方案或字体变化时，已打开终端立即按统一后的有效配色重绘。
    if (schemeChanged || fontChanged || uiThemeDidChange)
        emit terminalConfigApplied(effectiveTerminalScheme(), currentTerminalFont());
    if (_windowWidth != oldWidth || _windowHeight != oldHeight
        || _windowMaximized != oldMaximized
        || _sidebarCollapsed != oldSidebarCollapsed
        || _sidebarExpandedWidth != oldSidebarExpandedWidth
        || _sftpPanelVisible != oldSftpVisible
        || _systemMonitorPanelVisible != oldMonitorVisible
        || _sftpPanelCollapsed != oldSftpCollapsed
        || _systemMonitorPanelCollapsed != oldMonitorCollapsed
        || _sftpDockArea != oldSftpDockArea
        || _systemMonitorDockArea != oldMonitorDockArea
        || _leftDockExpandedWidth != oldLeftDockWidth
        || _rightDockExpandedWidth != oldRightDockWidth
        || _topDockExpandedHeight != oldTopDockHeight
        || _bottomDockExpandedHeight != oldBottomDockHeight) {
        emit windowStateChanged();
    }
    if (_historyCompressionEnabled != oldHistoryCompression)
        emit historyCompressionChanged();
    if (_copyOnDoubleClick != oldCopyOnDoubleClick)
        emit copyOnDoubleClickChanged();
    if (_confirmExit != oldConfirmExit)
        emit confirmExitChanged();
}

bool AppController::uiDark() const
{
    if (_uiTheme == QStringLiteral("dark"))
        return true;
    if (_uiTheme == QStringLiteral("light"))
        return false;
    if (const auto* hints = QGuiApplication::styleHints())
        return hints->colorScheme() == Qt::ColorScheme::Dark;
    return true;
}

QString AppController::activeUiThemeId() const
{
    const bool dark = uiDark();
    return UiThemeStore::resolvePreset(dark, dark ? _darkUiThemeId : _lightUiThemeId).id;
}

QString AppController::activeUiThemeName() const
{
    const bool dark = uiDark();
    return UiThemeStore::resolvePreset(dark, dark ? _darkUiThemeId : _lightUiThemeId).name;
}

QVariantList AppController::lightUiThemes() const
{
    return UiThemeStore::themeListForQml(false);
}

QVariantList AppController::darkUiThemes() const
{
    return UiThemeStore::themeListForQml(true);
}

QVariantList AppController::accentPresets() const
{
    return UiThemeStore::accentPresetsForQml();
}

QVariantMap AppController::uiPalette() const
{
    const bool dark = uiDark();
    const UiThemePreset& preset = UiThemeStore::resolvePreset(dark, dark ? _darkUiThemeId : _lightUiThemeId);
    return UiThemeStore::resolvedPaletteMap(preset, dark, _accentMode, _customAccent);
}

QFont AppController::currentTerminalFont() const
{
    QFont f(_fontFamily);
    f.setStyleHint(QFont::Monospace);
    f.setPointSize(_fontSize);
    return f;
}

void AppController::notifyUnifiedThemeChanged()
{
    emit uiThemeChanged();
    emit terminalAppearanceChanged();
    emit terminalConfigApplied(effectiveTerminalScheme(), currentTerminalFont());
}

TerminalColorScheme AppController::effectiveTerminalScheme() const
{
    const bool dark = uiDark();
    const UiThemePreset& preset = UiThemeStore::resolvePreset(dark, dark ? _darkUiThemeId : _lightUiThemeId);
    return UiThemeStore::applyToTerminalScheme(_terminalScheme, preset, dark, _accentMode, _customAccent);
}

QColor AppController::terminalBackgroundColor() const
{
    const bool dark = uiDark();
    return UiThemeStore::resolvePreset(dark, dark ? _darkUiThemeId : _lightUiThemeId).tokens.background;
}

QColor AppController::terminalForegroundColor() const
{
    const bool dark = uiDark();
    return UiThemeStore::resolvePreset(dark, dark ? _darkUiThemeId : _lightUiThemeId).tokens.foreground;
}

QVariantList AppController::terminalPalettePreview() const
{
    const TerminalColorScheme effective = effectiveTerminalScheme();
    QVariantList list;
    list.reserve(16);
    for (int i = 0; i < 16; ++i)
        list.push_back(effective.palette[i].name());
    return list;
}

QString AppController::appVersion() const
{
#ifdef NOVATERM_VERSION
    return QStringLiteral(NOVATERM_VERSION);
#else
    return QStringLiteral("0.2.233");
#endif
}

QString AppController::qtVersion() const
{
    return QString::fromLatin1(qVersion());
}

void AppController::setUiTheme(const QString& theme)
{
    QString normalized = theme.trimmed().toLower();
    if (normalized != QStringLiteral("dark")
        && normalized != QStringLiteral("light")
        && normalized != QStringLiteral("auto")) {
        return;
    }
    if (_uiTheme == normalized)
        return;
    _uiTheme = normalized;
    ConfigManager::set(QStringLiteral("ui.theme"), _uiTheme);
    notifyUnifiedThemeChanged();
}

void AppController::toggleUiTheme()
{
    setUiTheme(uiDark() ? QStringLiteral("light") : QStringLiteral("dark"));
}

void AppController::setLightUiThemeId(const QString& themeId)
{
    const QString resolved = UiThemeStore::resolvePreset(false, themeId).id;
    if (_lightUiThemeId == resolved)
        return;
    _lightUiThemeId = resolved;
    ConfigManager::set(QStringLiteral("ui.lightUiThemeId"), _lightUiThemeId);
    notifyUnifiedThemeChanged();
}

void AppController::setDarkUiThemeId(const QString& themeId)
{
    const QString resolved = UiThemeStore::resolvePreset(true, themeId).id;
    if (_darkUiThemeId == resolved)
        return;
    _darkUiThemeId = resolved;
    ConfigManager::set(QStringLiteral("ui.darkUiThemeId"), _darkUiThemeId);
    notifyUnifiedThemeChanged();
}

void AppController::setAccentMode(const QString& mode)
{
    const QString normalized = (mode.trimmed().toLower() == QStringLiteral("custom"))
        ? QStringLiteral("custom") : QStringLiteral("theme");
    if (_accentMode == normalized)
        return;
    _accentMode = normalized;
    ConfigManager::set(QStringLiteral("ui.accentMode"), _accentMode);
    notifyUnifiedThemeChanged();
}

void AppController::setCustomAccent(const QString& value)
{
    const QString trimmed = value.trimmed();
    QString normalized;
    if (UiThemeStore::isValidHslToken(trimmed)) {
        normalized = trimmed;
    } else {
        const QColor hex(trimmed);
        if (!hex.isValid())
            return;
        normalized = UiThemeStore::toHslToken(hex);
    }
    if (_customAccent == normalized)
        return;
    _customAccent = normalized;
    ConfigManager::set(QStringLiteral("ui.customAccent"), _customAccent);
    notifyUnifiedThemeChanged();
}

QString AppController::writeHusThemeFile()
{
    if (!_husThemeDir) {
        _husThemeDir = std::make_unique<QTemporaryDir>();
        if (!_husThemeDir->isValid())
            return {};
    }
    const UiThemePreset& lightPreset = UiThemeStore::resolvePreset(false, _lightUiThemeId);
    const UiThemePreset& darkPreset = UiThemeStore::resolvePreset(true, _darkUiThemeId);
    const QByteArray payload = UiThemeStore::buildHusThemeJson(
        lightPreset, darkPreset, uiDark(), _accentMode, _customAccent);

    _husThemeSlotFlip = !_husThemeSlotFlip;
    const QString filePath = _husThemeDir->filePath(
        _husThemeSlotFlip ? QStringLiteral("index_a.json") : QStringLiteral("index_b.json"));
    QFile out(filePath);
    if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return {};
    if (out.write(payload) != payload.size())
        return {};
    out.close();
    return filePath;
}

void AppController::setLanguage(const QString& locale)
{
    if (locale != QStringLiteral("zh_CN") && locale != QStringLiteral("en"))
        return;
    if (_language == locale)
        return;
    _language = locale;
    ConfigManager::set(QStringLiteral("ui.language"), _language);
    LanguageManager::instance().switchLanguage(_language);
    emit languageChanged();
}

bool AppController::applyTerminalAppearance(const QString& appearance,
                                            const QString& schemeName,
                                            const QString& fontFamily,
                                            int fontSize)
{
    const QString normAppearance = (appearance == QStringLiteral("light"))
        ? QStringLiteral("light") : QStringLiteral("dark");
    const int clampedSize = std::clamp(fontSize, 6, 96);
    const QString trimmedFamily = fontFamily.trimmed().isEmpty()
        ? _fontFamily : fontFamily.trimmed();

    const QJsonObject root = ConfigManager::instance().root();
    auto found = TerminalSchemeStore::find(root, schemeName);
    const TerminalColorScheme resolved = found
        ? *found
        : TerminalSchemeStore::resolve(root, normAppearance == QStringLiteral("dark"));

    // 兼容旧版 { "light": "...", "dark": "..." } 双配色对：若原配置为对象则按深浅键局部更新，不扁平化覆盖另一套配色。
    QVariant schemeValue = resolved.name;
    const QJsonValue existingRef = root.value(QStringLiteral("terminal")).toObject()
        .value(QStringLiteral("colorScheme"));
    if (existingRef.isObject()) {
        QVariantMap pair = existingRef.toObject().toVariantMap();
        pair.insert(normAppearance, resolved.name);
        schemeValue = pair;
    }

    const bool ok = ConfigManager::setValues({
        {QStringLiteral("terminal.appearance"), normAppearance},
        {QStringLiteral("terminal.colorScheme"), schemeValue},
        {QStringLiteral("terminal.fontFamily"), trimmedFamily},
        {QStringLiteral("terminal.fontSize"), clampedSize},
    });
    if (!ok)
        return false;

    _terminalAppearance = normAppearance;
    _terminalScheme = resolved;
    _fontFamily = trimmedFamily;
    _fontSize = clampedSize;

    emit terminalAppearanceChanged();
    emit terminalConfigApplied(effectiveTerminalScheme(), currentTerminalFont());
    return true;
}

QVariantMap AppController::previewScheme(const QString& schemeName) const
{
    const QJsonObject root = ConfigManager::instance().root();
    auto found = TerminalSchemeStore::find(root, schemeName);
    const TerminalColorScheme base = found ? *found : _terminalScheme;
    const bool dark = uiDark();
    const UiThemePreset& preset = UiThemeStore::resolvePreset(dark, dark ? _darkUiThemeId : _lightUiThemeId);
    const TerminalColorScheme s = UiThemeStore::applyToTerminalScheme(base, preset, dark, _accentMode, _customAccent);
    QVariantList pal;
    pal.reserve(16);
    for (int i = 0; i < 16; ++i)
        pal.push_back(s.palette[i].name());
    return {
        {QStringLiteral("name"), s.name},
        {QStringLiteral("background"), s.background.name()},
        {QStringLiteral("foreground"), s.foreground.name()},
        {QStringLiteral("cursorColor"), s.cursorColor.name()},
        {QStringLiteral("selectionColor"), s.selectionColor.name(QColor::HexArgb)},
        {QStringLiteral("selectionInk"), TerminalColorScheme::selectionInkFor(s.selectionColor, s.background).name()},
        {QStringLiteral("isDark"), dark},
        {QStringLiteral("schemeIsDark"), TerminalSchemeStore::isDark(base)},
        {QStringLiteral("isBuiltin"), TerminalSchemeStore::isBuiltin(s.name)},
        {QStringLiteral("palette"), pal},
    };
}

QString AppController::duplicateScheme(const QString& sourceName, const QString& newName)
{
    QJsonObject root = ConfigManager::instance().root();
    auto found = TerminalSchemeStore::find(root, sourceName);
    TerminalColorScheme copy = found ? *found : _terminalScheme;
    const QString candidate = newName.trimmed().isEmpty()
        ? QStringLiteral("%1 Copy").arg(copy.name) : newName.trimmed();
    copy.name = candidate;
    if (!TerminalSchemeStore::save(root, copy))
        return {};
    if (!ConfigManager::setValues({{QStringLiteral("schemes"), root.value(QStringLiteral("schemes")).toVariant()}}))
        return {};
    reloadFromConfig();
    return copy.name;
}

bool AppController::deleteScheme(const QString& schemeName)
{
    if (TerminalSchemeStore::isBuiltin(schemeName))
        return false;
    QJsonObject root = ConfigManager::instance().root();
    if (!TerminalSchemeStore::remove(root, schemeName))
        return false;
    if (!ConfigManager::setValues({{QStringLiteral("schemes"), root.value(QStringLiteral("schemes")).toVariant()}}))
        return false;
    reloadFromConfig();
    return true;
}

void AppController::confirmDeleteScheme(const QString& schemeName)
{
    // 删除直接写入配置且不可撤销；无确认宿主时 fail-closed。
    if (!_promptService || TerminalSchemeStore::isBuiltin(schemeName))
        return;
    const QPointer<AppController> self(this);
    _promptService->requestConfirm(
        tr("Delete color scheme"),
        tr("Delete the color scheme \"%1\"? This cannot be undone.").arg(schemeName),
        tr("Delete"), tr("Cancel"), /*danger=*/true,
        [self, schemeName](bool accepted) {
            if (accepted && self && self->deleteScheme(schemeName))
                emit self->schemeDeleted(schemeName);
        });
}

void AppController::setSftpPanelVisible(bool visible)
{
    if (_sftpPanelVisible == visible)
        return;
    _sftpPanelVisible = visible;
    ConfigManager::set(QStringLiteral("window.sftpPanelVisible"), _sftpPanelVisible);
    emit windowStateChanged();
}

void AppController::setSystemMonitorPanelVisible(bool visible)
{
    if (_systemMonitorPanelVisible == visible)
        return;
    _systemMonitorPanelVisible = visible;
    ConfigManager::set(QStringLiteral("window.systemMonitorPanelVisible"), _systemMonitorPanelVisible);
    emit windowStateChanged();
}

void AppController::setSftpPanelCollapsed(bool collapsed)
{
    if (_sftpPanelCollapsed == collapsed)
        return;
    _sftpPanelCollapsed = collapsed;
    ConfigManager::set(QStringLiteral("window.sftpPanelCollapsed"), _sftpPanelCollapsed);
    emit windowStateChanged();
}

void AppController::setSystemMonitorPanelCollapsed(bool collapsed)
{
    if (_systemMonitorPanelCollapsed == collapsed)
        return;
    _systemMonitorPanelCollapsed = collapsed;
    ConfigManager::set(QStringLiteral("window.systemMonitorPanelCollapsed"), _systemMonitorPanelCollapsed);
    emit windowStateChanged();
}

void AppController::setSftpDockArea(const QString& area)
{
    if (area != QStringLiteral("left") && area != QStringLiteral("right")
        && area != QStringLiteral("top") && area != QStringLiteral("bottom")) {
        return;
    }
    if (_sftpDockArea == area)
        return;
    _sftpDockArea = area;
    ConfigManager::set(QStringLiteral("window.sftpDockArea"), _sftpDockArea);
    emit windowStateChanged();
}

void AppController::setSystemMonitorDockArea(const QString& area)
{
    if (area != QStringLiteral("left") && area != QStringLiteral("right")
        && area != QStringLiteral("top") && area != QStringLiteral("bottom")) {
        return;
    }
    if (_systemMonitorDockArea == area)
        return;
    _systemMonitorDockArea = area;
    ConfigManager::set(QStringLiteral("window.systemMonitorDockArea"), _systemMonitorDockArea);
    emit windowStateChanged();
}

void AppController::setLeftDockExpandedWidth(int width)
{
    const int clamped = std::clamp(width, 200, 560);
    if (_leftDockExpandedWidth == clamped)
        return;
    _leftDockExpandedWidth = clamped;
    ConfigManager::set(QStringLiteral("window.leftDockExpandedWidth"), _leftDockExpandedWidth);
    emit windowStateChanged();
}

void AppController::setRightDockExpandedWidth(int width)
{
    const int clamped = std::clamp(width, 200, 560);
    if (_rightDockExpandedWidth == clamped)
        return;
    _rightDockExpandedWidth = clamped;
    ConfigManager::set(QStringLiteral("window.rightDockExpandedWidth"), _rightDockExpandedWidth);
    emit windowStateChanged();
}

void AppController::setTopDockExpandedHeight(int height)
{
    const int clamped = std::clamp(height, 140, 420);
    if (_topDockExpandedHeight == clamped)
        return;
    _topDockExpandedHeight = clamped;
    ConfigManager::set(QStringLiteral("window.topDockExpandedHeight"), _topDockExpandedHeight);
    emit windowStateChanged();
}

void AppController::setBottomDockExpandedHeight(int height)
{
    const int clamped = std::clamp(height, 140, 420);
    if (_bottomDockExpandedHeight == clamped)
        return;
    _bottomDockExpandedHeight = clamped;
    ConfigManager::set(QStringLiteral("window.bottomDockExpandedHeight"), _bottomDockExpandedHeight);
    emit windowStateChanged();
}

bool AppController::setHistoryCompressionEnabled(bool enabled)
{
    if (_historyCompressionEnabled == enabled)
        return true;
    if (!ConfigManager::setValues({{QStringLiteral("terminal.historyCompression.enabled"), enabled}}))
        return false;
    _historyCompressionEnabled = enabled;
    emit historyCompressionChanged();
    return true;
}

void AppController::setCopyOnDoubleClick(bool enabled)
{
    if (_copyOnDoubleClick == enabled)
        return;
    _copyOnDoubleClick = enabled;
    ConfigManager::set(QStringLiteral("terminal.copyOnDoubleClick"), enabled);
    emit copyOnDoubleClickChanged();
}

void AppController::setConfirmExit(bool enabled)
{
    if (_confirmExit == enabled)
        return;
    _confirmExit = enabled;
    ConfigManager::set(QStringLiteral("window.confirmExit"), _confirmExit);
    emit confirmExitChanged();
}

QString AppController::homePath() const
{
    return QDir::homePath();
}

QString AppController::defaultShellDisplay() const
{
    const auto def = LocalShellProfiles::platformDefault();
    return QStringLiteral("%1 (%2)").arg(def.name, def.executable);
}

void AppController::saveWindowState(int width, int height, bool sidebarCollapsed,
                                    bool maximized, int sidebarExpandedWidth)
{
    const int w = std::clamp(width, 800, 16384);
    const int h = std::clamp(height, 520, 16384);
    const int expandedW = sidebarExpandedWidth > 0
        ? std::clamp(sidebarExpandedWidth, 190, 4096) : _sidebarExpandedWidth;
    if (_windowWidth == w && _windowHeight == h && _sidebarCollapsed == sidebarCollapsed
        && _windowMaximized == maximized && _sidebarExpandedWidth == expandedW) {
        return;
    }
    _windowWidth = w;
    _windowHeight = h;
    _sidebarCollapsed = sidebarCollapsed;
    _windowMaximized = maximized;
    _sidebarExpandedWidth = expandedW;
    ConfigManager::setValues({
        {QStringLiteral("window.width"), _windowWidth},
        {QStringLiteral("window.height"), _windowHeight},
        {QStringLiteral("window.maximized"), _windowMaximized},
        {QStringLiteral("window.sessionPanelCollapsed"), _sidebarCollapsed},
        {QStringLiteral("window.sessionPanelExpandedWidth"), _sidebarExpandedWidth},
    });
    emit windowStateChanged();
}

QStringList AppController::availableSerialPorts() const
{
    QStringList ports;
    const auto infos = QSerialPortInfo::availablePorts();
    for (const auto& info : infos) {
#ifdef Q_OS_WIN
        ports.push_back(info.portName());
#else
        ports.push_back(info.systemLocation().isEmpty() ? info.portName() : info.systemLocation());
#endif
    }
    ports.sort();
    return ports;
}

QString AppController::urlToLocalPath(const QUrl& url) const
{
    return url.isLocalFile() ? url.toLocalFile() : url.toString();
}

} // namespace NovaTerm::Ui
