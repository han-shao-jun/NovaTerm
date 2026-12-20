#include "UiThemeApplier.h"

#include "ElaTheme.h"
#include "service/ConfigManager.h"
#include "ui/pages/SettingsPage.h"

#include <QApplication>
#include <QGuiApplication>
#include <QStyleHints>

#include <algorithm>

namespace NovaTerm::Ui {

namespace {

QColor adjustedLightness(const QColor& color, float delta)
{
    if (!color.isValid())
        return color;
    float h = 0.0f;
    float s = 0.0f;
    float l = 0.0f;
    float a = 1.0f;
    color.toRgb().getHslF(&h, &s, &l, &a);
    l = std::clamp(l + delta, 0.0f, 1.0f);
    return QColor::fromHslF(h < 0.0f ? 0.0f : h, std::clamp(s, 0.0f, 1.0f), l, a).toRgb();
}

QColor blend(const QColor& base, const QColor& overlay, qreal alpha)
{
    const qreal a = std::clamp(alpha, 0.0, 1.0);
    return QColor::fromRgbF(
        base.redF() * (1.0 - a) + overlay.redF() * a,
        base.greenF() * (1.0 - a) + overlay.greenF() * a,
        base.blueF() * (1.0 - a) + overlay.blueF() * a,
        1.0);
}

QColor withAlpha(QColor color, int alpha)
{
    color.setAlpha(std::clamp(alpha, 0, 255));
    return color;
}

} // namespace

UiThemeApplier::UiThemeApplier()
{
    _current = resolve(true,
                       QString::fromLatin1(UiThemeStore::DefaultDarkThemeId),
                       QString::fromLatin1(UiThemeStore::DefaultAccentMode),
                       QString::fromLatin1(UiThemeStore::DefaultCustomAccent));
}

UiThemeApplier& UiThemeApplier::instance()
{
    static UiThemeApplier applier;
    return applier;
}

bool UiThemeApplier::isSystemDark()
{
    if (const auto* hints = QGuiApplication::styleHints()) {
        const auto scheme = hints->colorScheme();
        if (scheme == Qt::ColorScheme::Dark)
            return true;
        if (scheme == Qt::ColorScheme::Light)
            return false;
    }
    return SettingsPage::isSystemDarkTheme();
}

ResolvedUiTheme UiThemeApplier::resolve(bool dark,
                                        const QString& themeId,
                                        const QString& accentMode,
                                        const QString& customAccent)
{
    const UiThemePreset& preset = UiThemeStore::resolvePreset(dark, themeId);
    const UiThemeTokens& t = preset.tokens;
    const QColor accent = UiThemeStore::effectiveAccent(preset, accentMode, customAccent);

    ResolvedUiTheme out;
    out.isDark = dark;
    out.presetId = preset.id;
    out.presetName = preset.name;
    out.background = t.background;
    out.foreground = t.foreground;
    out.card = t.card;
    out.cardForeground = t.cardForeground;
    out.popover = t.popover;
    out.popoverForeground = t.popoverForeground;
    out.secondary = t.secondary;
    out.secondaryForeground = t.secondaryForeground;
    out.muted = t.muted;
    out.mutedForeground = t.mutedForeground;
    out.accent = accent;
    out.accentHover = adjustedLightness(accent, dark ? 0.08f : -0.06f);
    out.accentPress = adjustedLightness(accent, dark ? -0.08f : -0.12f);
    out.accentForeground = UiThemeStore::readableForeground(accent);
    out.destructive = t.destructive;
    out.destructiveForeground = t.destructiveForeground.isValid()
        ? t.destructiveForeground
        : UiThemeStore::readableForeground(t.destructive);
    out.border = t.border;
    out.input = t.input.isValid() ? t.input : t.border;
    // 与 QML UiThemeStore::buildHusThemeJson 保持一致：成功态使用翡翠绿，警告态使用琥珀色。
    out.success = dark ? QColor(0x34, 0xD3, 0x99) : QColor(0x10, 0xB9, 0x81);
    out.warning = dark ? QColor(0xF5, 0x9E, 0x0B) : QColor(0xD9, 0x77, 0x06);
    return out;
}

QPalette UiThemeApplier::makePalette(const ResolvedUiTheme& theme)
{
    // 两个极性必须设置完全一致的 16 个角色，避免切换主题后原生控件残留旧调色板。
    QPalette palette;
    const QColor windowBg = theme.background;
    const QColor baseBg = theme.card;
    const QColor altBg = blend(theme.card, theme.muted, theme.isDark ? 0.35 : 0.45);
    const QColor buttonBg = theme.card;
    const QColor midColor = theme.border;
    const QColor darkColor = adjustedLightness(theme.background, theme.isDark ? -0.04f : -0.18f);
    const QColor shadowColor = adjustedLightness(theme.background, theme.isDark ? -0.08f : -0.32f);
    const QColor lightColor = adjustedLightness(theme.card, theme.isDark ? 0.08f : 0.04f);
    const QColor midlightColor = blend(theme.card, theme.secondary, 0.5);

    palette.setColor(QPalette::Window,          windowBg);
    palette.setColor(QPalette::Base,            baseBg);
    palette.setColor(QPalette::AlternateBase,   altBg);
    palette.setColor(QPalette::WindowText,      theme.foreground);
    palette.setColor(QPalette::Text,            theme.foreground);
    palette.setColor(QPalette::Button,          buttonBg);
    palette.setColor(QPalette::ButtonText,      theme.foreground);
    palette.setColor(QPalette::Mid,             midColor);
    palette.setColor(QPalette::Dark,            darkColor);
    palette.setColor(QPalette::Shadow,          shadowColor);
    palette.setColor(QPalette::Light,           lightColor);
    palette.setColor(QPalette::Midlight,        midlightColor);
    palette.setColor(QPalette::Highlight,       theme.accent);
    palette.setColor(QPalette::HighlightedText, theme.accentForeground);
    palette.setColor(QPalette::BrightText,      theme.destructive);
    palette.setColor(QPalette::Link,            theme.accent);
    palette.setColor(QPalette::PlaceholderText, theme.mutedForeground);
    return palette;
}

QPalette UiThemeApplier::makePaletteForMode(bool dark)
{
    const QString lightId = ConfigManager::get<QString>(
        QStringLiteral("ui.lightUiThemeId"),
        QString::fromLatin1(UiThemeStore::DefaultLightThemeId));
    const QString darkId = ConfigManager::get<QString>(
        QStringLiteral("ui.darkUiThemeId"),
        QString::fromLatin1(UiThemeStore::DefaultDarkThemeId));
    const QString accentMode = ConfigManager::get<QString>(
        QStringLiteral("ui.accentMode"),
        QString::fromLatin1(UiThemeStore::DefaultAccentMode));
    const QString customAccent = ConfigManager::get<QString>(
        QStringLiteral("ui.customAccent"),
        QString::fromLatin1(UiThemeStore::DefaultCustomAccent));
    return makePalette(resolve(dark, dark ? darkId : lightId, accentMode, customAccent));
}

void UiThemeApplier::applyModeColorsToEla(ElaThemeType::ThemeMode mode, const ResolvedUiTheme& t)
{
    const bool dark = (mode == ElaThemeType::Dark);
    const QColor hoverBg = blend(t.card, t.foreground, dark ? 0.08 : 0.05);
    const QColor pressBg = blend(t.card, t.foreground, dark ? 0.05 : 0.03);
    const QColor selectedHoverBg = blend(t.card, t.foreground, dark ? 0.11 : 0.07);
    const QColor borderHover = blend(t.border, t.foreground, dark ? 0.14 : 0.10);
    const QColor borderDeep = blend(t.border, t.foreground, dark ? 0.22 : 0.20);
    const QColor disableBg = blend(t.background, t.muted, 0.5);
    const QColor disableText = blend(t.mutedForeground, t.background, 0.35);

    eTheme->setThemeColor(mode, ElaThemeType::PrimaryNormal, t.accent);
    eTheme->setThemeColor(mode, ElaThemeType::PrimaryHover, t.accentHover);
    eTheme->setThemeColor(mode, ElaThemeType::PrimaryPress, t.accentPress);

    eTheme->setThemeColor(mode, ElaThemeType::WindowBase, t.background);
    eTheme->setThemeColor(mode, ElaThemeType::WindowCentralStackBase, withAlpha(t.card, dark ? 70 : 110));

    eTheme->setThemeColor(mode, ElaThemeType::PopupBorder, t.border);
    eTheme->setThemeColor(mode, ElaThemeType::PopupBorderHover, borderHover);
    eTheme->setThemeColor(mode, ElaThemeType::PopupBase, t.popover);
    eTheme->setThemeColor(mode, ElaThemeType::PopupHover, hoverBg);

    eTheme->setThemeColor(mode, ElaThemeType::DialogBase, t.background);
    eTheme->setThemeColor(mode, ElaThemeType::DialogLayoutArea, t.secondary);

    eTheme->setThemeColor(mode, ElaThemeType::BasicText, t.foreground);
    eTheme->setThemeColor(mode, ElaThemeType::BasicTextInvert, t.accentForeground);
    eTheme->setThemeColor(mode, ElaThemeType::BasicDetailsText, t.mutedForeground);
    eTheme->setThemeColor(mode, ElaThemeType::BasicTextNoFocus, t.mutedForeground);
    eTheme->setThemeColor(mode, ElaThemeType::BasicTextDisable, disableText);
    eTheme->setThemeColor(mode, ElaThemeType::BasicTextPress, blend(t.foreground, t.mutedForeground, 0.4));
    eTheme->setThemeColor(mode, ElaThemeType::BasicTextCategory, blend(t.foreground, t.mutedForeground, 0.35));

    eTheme->setThemeColor(mode, ElaThemeType::BasicBorder, t.border);
    eTheme->setThemeColor(mode, ElaThemeType::BasicBorderDeep, borderDeep);
    eTheme->setThemeColor(mode, ElaThemeType::BasicBorderHover, borderHover);

    eTheme->setThemeColor(mode, ElaThemeType::BasicBase, t.card);
    eTheme->setThemeColor(mode, ElaThemeType::BasicBaseDeep, t.secondary);
    eTheme->setThemeColor(mode, ElaThemeType::BasicDisable, disableBg);
    eTheme->setThemeColor(mode, ElaThemeType::BasicHover, hoverBg);
    eTheme->setThemeColor(mode, ElaThemeType::BasicPress, pressBg);
    eTheme->setThemeColor(mode, ElaThemeType::BasicSelectedHover, selectedHoverBg);
    eTheme->setThemeColor(mode, ElaThemeType::BasicBaseLine, t.border);
    eTheme->setThemeColor(mode, ElaThemeType::BasicHemline, borderDeep);
    eTheme->setThemeColor(mode, ElaThemeType::BasicIndicator, t.mutedForeground);
    eTheme->setThemeColor(mode, ElaThemeType::BasicChute, borderDeep);

    eTheme->setThemeColor(mode, ElaThemeType::BasicAlternating, withAlpha(t.muted, dark ? 110 : 140));
    eTheme->setThemeColor(mode, ElaThemeType::BasicBaseAlpha, withAlpha(t.card, dark ? 120 : 185));
    eTheme->setThemeColor(mode, ElaThemeType::BasicBaseDeepAlpha, withAlpha(t.secondary, dark ? 140 : 185));
    eTheme->setThemeColor(mode, ElaThemeType::BasicHoverAlpha, withAlpha(t.muted, dark ? 110 : 130));
    eTheme->setThemeColor(mode, ElaThemeType::BasicPressAlpha, withAlpha(t.muted, dark ? 80 : 100));
    eTheme->setThemeColor(mode, ElaThemeType::BasicSelectedAlpha, withAlpha(t.muted, dark ? 120 : 140));
    eTheme->setThemeColor(mode, ElaThemeType::BasicSelectedHoverAlpha, withAlpha(t.muted, dark ? 95 : 115));

    eTheme->setThemeColor(mode, ElaThemeType::ScrollBarHandle, t.mutedForeground);
    eTheme->setThemeColor(mode, ElaThemeType::ToggleSwitchNoToggledCenter, t.mutedForeground);
    eTheme->setThemeColor(mode, ElaThemeType::StatusDanger, t.destructive);
    eTheme->setThemeColor(mode, ElaThemeType::Win10BorderActive, borderDeep);
    eTheme->setThemeColor(mode, ElaThemeType::Win10BorderInactive, t.border);
}

void UiThemeApplier::applyFromConfig(bool emitThemeMode)
{
    const QString themeMode = ConfigManager::get<QString>(
        QStringLiteral("ui.theme"), QStringLiteral("auto"));
    const QString lightId = ConfigManager::get<QString>(
        QStringLiteral("ui.lightUiThemeId"),
        QString::fromLatin1(UiThemeStore::DefaultLightThemeId));
    const QString darkId = ConfigManager::get<QString>(
        QStringLiteral("ui.darkUiThemeId"),
        QString::fromLatin1(UiThemeStore::DefaultDarkThemeId));
    const QString accentMode = ConfigManager::get<QString>(
        QStringLiteral("ui.accentMode"),
        QString::fromLatin1(UiThemeStore::DefaultAccentMode));
    const QString customAccent = ConfigManager::get<QString>(
        QStringLiteral("ui.customAccent"),
        QString::fromLatin1(UiThemeStore::DefaultCustomAccent));

    applyTheme(themeMode, lightId, darkId, accentMode, customAccent, emitThemeMode);
}

void UiThemeApplier::applyTheme(const QString& themeMode,
                                const QString& lightThemeId,
                                const QString& darkThemeId,
                                const QString& accentMode,
                                const QString& customAccent,
                                bool emitThemeMode)
{
    const bool useDark = (themeMode == QStringLiteral("dark"))
        || (themeMode == QStringLiteral("auto") && isSystemDark());

    const ResolvedUiTheme lightTheme = resolve(false, lightThemeId, accentMode, customAccent);
    const ResolvedUiTheme darkTheme = resolve(true, darkThemeId, accentMode, customAccent);

    applyModeColorsToEla(ElaThemeType::Light, lightTheme);
    applyModeColorsToEla(ElaThemeType::Dark, darkTheme);

    _current = useDark ? darkTheme : lightTheme;

    if (auto* app = qobject_cast<QApplication*>(QCoreApplication::instance())) {
        app->setPalette(makePalette(_current));
    }

    if (emitThemeMode) {
        // 使用程序化守卫避免 MainWindow 的旧主题回调把 "auto" 覆盖为具体 "light"/"dark"。
        const bool prevGuard = SettingsPage::s_themeProgrammaticChange;
        SettingsPage::s_themeProgrammaticChange = true;
        eTheme->setThemeMode(useDark ? ElaThemeType::Dark : ElaThemeType::Light);
        SettingsPage::s_themeProgrammaticChange = prevGuard;
    }

    emit themeChanged(_current);
}

void UiThemeApplier::installSystemThemeWatcher()
{
    if (_watcherInstalled)
        return;
    _watcherInstalled = true;

    if (auto* hints = QGuiApplication::styleHints()) {
        connect(hints, &QStyleHints::colorSchemeChanged, this, [this](Qt::ColorScheme) {
            if (ConfigManager::get<QString>(QStringLiteral("ui.theme"), QStringLiteral("auto"))
                == QStringLiteral("auto")) {
                applyFromConfig(true);
            }
        });
    }
}

} // namespace NovaTerm::Ui
