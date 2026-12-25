#include "UiThemeStore.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <algorithm>
#include <cmath>

namespace NovaTerm {

namespace {

qreal linearizeChannel(qreal channel)
{
    return channel <= 0.03928 ? channel / 12.92 : std::pow((channel + 0.055) / 1.055, 2.4);
}

qreal relativeLuminance(const QColor& color)
{
    return 0.2126 * linearizeChannel(color.redF())
        + 0.7152 * linearizeChannel(color.greenF())
        + 0.0722 * linearizeChannel(color.blueF());
}

qreal contrastRatio(qreal lumA, qreal lumB)
{
    const qreal lighter = std::max(lumA, lumB);
    const qreal darker = std::min(lumA, lumB);
    return (lighter + 0.05) / (darker + 0.05);
}

QString argbHex(const QColor& base, qreal alpha)
{
    QColor c = base;
    c.setAlphaF(std::clamp(alpha, 0.0, 1.0));
    return c.name(QColor::HexArgb);
}

QColor adjustedLightness(const QColor& color, float delta)
{
    float h = 0.0f;
    float s = 0.0f;
    float l = 0.0f;
    float a = 1.0f;
    color.getHslF(&h, &s, &l, &a);
    l = std::clamp(l + delta, 0.0f, 1.0f);
    return QColor::fromHslF(h < 0.0f ? 0.0f : h, std::clamp(s, 0.0f, 1.0f), l, a).toRgb();
}

QColor ensureContrast(const QColor& candidate, const QColor& bg, qreal minRatio, bool darkBg)
{
    if (!candidate.isValid() || !bg.isValid())
        return candidate;
    const qreal bgLum = relativeLuminance(bg);
    if (contrastRatio(relativeLuminance(candidate), bgLum) >= minRatio)
        return candidate;

    float h = 0.0f;
    float s = 0.0f;
    float l = 0.0f;
    float a = 1.0f;
    candidate.toRgb().getHslF(&h, &s, &l, &a);
    const float hue = h < 0.0f ? 0.0f : h;
    const float sat = std::clamp(s, 0.0f, 1.0f);
    const float step = darkBg ? 0.04f : -0.04f;
    QColor cur = candidate;
    for (int i = 0; i < 25; ++i) {
        l = std::clamp(l + step, 0.0f, 1.0f);
        cur = QColor::fromHslF(hue, sat, l, a).toRgb();
        if (contrastRatio(relativeLuminance(cur), bgLum) >= minRatio || l <= 0.0f || l >= 1.0f)
            break;
    }
    return cur;
}

const QRegularExpression& hslRegex()
{
    static const QRegularExpression re(
        QStringLiteral("^\\s*(\\d+(?:\\.\\d+)?)\\s+(\\d+(?:\\.\\d+)?)%\\s+(\\d+(?:\\.\\d+)?)%\\s*$"));
    return re;
}

UiThemePreset makeFallbackLight()
{
    UiThemePreset p;
    p.id = QString::fromLatin1(UiThemeStore::DefaultLightThemeId);
    p.name = QStringLiteral("Snow");
    p.core = true;
    p.tokens = {
        UiThemeStore::parseHslToken(QStringLiteral("216 33% 96%")),
        UiThemeStore::parseHslToken(QStringLiteral("222 47% 12%")),
        UiThemeStore::parseHslToken(QStringLiteral("0 0% 100%")),
        UiThemeStore::parseHslToken(QStringLiteral("222 47% 12%")),
        UiThemeStore::parseHslToken(QStringLiteral("0 0% 100%")),
        UiThemeStore::parseHslToken(QStringLiteral("222 47% 12%")),
        UiThemeStore::parseHslToken(QStringLiteral("208 100% 50%")),
        UiThemeStore::parseHslToken(QStringLiteral("0 0% 100%")),
        UiThemeStore::parseHslToken(QStringLiteral("220 16% 90%")),
        UiThemeStore::parseHslToken(QStringLiteral("222 47% 12%")),
        UiThemeStore::parseHslToken(QStringLiteral("220 16% 90%")),
        UiThemeStore::parseHslToken(QStringLiteral("220 10% 45%")),
        UiThemeStore::parseHslToken(QStringLiteral("208 100% 50%")),
        UiThemeStore::parseHslToken(QStringLiteral("222 47% 12%")),
        UiThemeStore::parseHslToken(QStringLiteral("0 70% 50%")),
        UiThemeStore::parseHslToken(QStringLiteral("0 0% 100%")),
        UiThemeStore::parseHslToken(QStringLiteral("220 16% 82%")),
        UiThemeStore::parseHslToken(QStringLiteral("220 16% 82%")),
        UiThemeStore::parseHslToken(QStringLiteral("208 100% 50%")),
    };
    return p;
}

UiThemePreset makeFallbackDark()
{
    UiThemePreset p;
    p.id = QString::fromLatin1(UiThemeStore::DefaultDarkThemeId);
    p.name = QStringLiteral("Midnight");
    p.core = true;
    p.tokens = {
        UiThemeStore::parseHslToken(QStringLiteral("220 28% 10%")),
        UiThemeStore::parseHslToken(QStringLiteral("210 40% 95%")),
        UiThemeStore::parseHslToken(QStringLiteral("220 22% 12%")),
        UiThemeStore::parseHslToken(QStringLiteral("210 40% 95%")),
        UiThemeStore::parseHslToken(QStringLiteral("220 22% 12%")),
        UiThemeStore::parseHslToken(QStringLiteral("210 40% 95%")),
        UiThemeStore::parseHslToken(QStringLiteral("200 100% 61%")),
        UiThemeStore::parseHslToken(QStringLiteral("220 40% 96%")),
        UiThemeStore::parseHslToken(QStringLiteral("220 16% 16%")),
        UiThemeStore::parseHslToken(QStringLiteral("210 40% 90%")),
        UiThemeStore::parseHslToken(QStringLiteral("220 16% 16%")),
        UiThemeStore::parseHslToken(QStringLiteral("220 10% 70%")),
        UiThemeStore::parseHslToken(QStringLiteral("200 100% 61%")),
        UiThemeStore::parseHslToken(QStringLiteral("220 40% 96%")),
        UiThemeStore::parseHslToken(QStringLiteral("0 70% 50%")),
        UiThemeStore::parseHslToken(QStringLiteral("210 40% 96%")),
        UiThemeStore::parseHslToken(QStringLiteral("220 22% 18%")),
        UiThemeStore::parseHslToken(QStringLiteral("220 22% 18%")),
        UiThemeStore::parseHslToken(QStringLiteral("200 100% 61%")),
    };
    return p;
}

bool readColor(const QJsonObject& obj, const QString& key, QColor& out)
{
    const QColor c = UiThemeStore::parseHslToken(obj.value(key).toString());
    if (!c.isValid())
        return false;
    out = c;
    return true;
}

QVector<UiThemePreset> parseThemeArray(const QJsonArray& arr)
{
    QVector<UiThemePreset> list;
    list.reserve(arr.size());
    for (const auto& entry : arr) {
        const QJsonObject o = entry.toObject();
        const QString id = o.value(QStringLiteral("id")).toString();
        const QString name = o.value(QStringLiteral("name")).toString();
        const QJsonObject t = o.value(QStringLiteral("tokens")).toObject();
        if (id.isEmpty() || name.isEmpty() || t.isEmpty())
            continue;

        UiThemePreset p;
        p.id = id;
        p.name = name;
        p.core = o.value(QStringLiteral("core")).toBool(false);
        const bool ok = readColor(t, QStringLiteral("background"), p.tokens.background)
            && readColor(t, QStringLiteral("foreground"), p.tokens.foreground)
            && readColor(t, QStringLiteral("card"), p.tokens.card)
            && readColor(t, QStringLiteral("cardForeground"), p.tokens.cardForeground)
            && readColor(t, QStringLiteral("popover"), p.tokens.popover)
            && readColor(t, QStringLiteral("popoverForeground"), p.tokens.popoverForeground)
            && readColor(t, QStringLiteral("primary"), p.tokens.primary)
            && readColor(t, QStringLiteral("primaryForeground"), p.tokens.primaryForeground)
            && readColor(t, QStringLiteral("secondary"), p.tokens.secondary)
            && readColor(t, QStringLiteral("secondaryForeground"), p.tokens.secondaryForeground)
            && readColor(t, QStringLiteral("muted"), p.tokens.muted)
            && readColor(t, QStringLiteral("mutedForeground"), p.tokens.mutedForeground)
            && readColor(t, QStringLiteral("accent"), p.tokens.accent)
            && readColor(t, QStringLiteral("accentForeground"), p.tokens.accentForeground)
            && readColor(t, QStringLiteral("destructive"), p.tokens.destructive)
            && readColor(t, QStringLiteral("destructiveForeground"), p.tokens.destructiveForeground)
            && readColor(t, QStringLiteral("border"), p.tokens.border)
            && readColor(t, QStringLiteral("input"), p.tokens.input)
            && readColor(t, QStringLiteral("ring"), p.tokens.ring);
        if (ok)
            list.push_back(std::move(p));
    }
    return list;
}

struct ThemeCatalog
{
    QVector<UiThemePreset> light;
    QVector<UiThemePreset> dark;
    QVector<AccentPreset> accents;
};

const ThemeCatalog& catalog()
{
    static const ThemeCatalog instance = []() {
        ThemeCatalog cat;
        QFile file(QStringLiteral(":/novaterm/ui-themes.json"));
        if (file.open(QIODevice::ReadOnly)) {
            const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
            const QJsonObject root = doc.object();
            cat.light = parseThemeArray(root.value(QStringLiteral("lightThemes")).toArray());
            cat.dark = parseThemeArray(root.value(QStringLiteral("darkThemes")).toArray());
            const QJsonArray accentArr = root.value(QStringLiteral("accentPresets")).toArray();
            cat.accents.reserve(accentArr.size());
            for (const auto& entry : accentArr) {
                const QJsonObject o = entry.toObject();
                const QString name = o.value(QStringLiteral("name")).toString();
                const QString hsl = o.value(QStringLiteral("value")).toString();
                const QColor color = UiThemeStore::parseHslToken(hsl);
                if (!name.isEmpty() && color.isValid())
                    cat.accents.push_back({name, hsl, color});
            }
        }
        if (cat.light.isEmpty())
            cat.light.push_back(makeFallbackLight());
        if (cat.dark.isEmpty())
            cat.dark.push_back(makeFallbackDark());
        return cat;
    }();
    return instance;
}

} // namespace

const QVector<UiThemePreset>& UiThemeStore::lightThemes()
{
    return catalog().light;
}

const QVector<UiThemePreset>& UiThemeStore::darkThemes()
{
    return catalog().dark;
}

const QVector<AccentPreset>& UiThemeStore::accentPresets()
{
    return catalog().accents;
}

bool UiThemeStore::isValidThemeId(bool dark, const QString& id)
{
    const auto& list = dark ? darkThemes() : lightThemes();
    return std::any_of(list.cbegin(), list.cend(), [&](const UiThemePreset& p) { return p.id == id; });
}

const UiThemePreset& UiThemeStore::resolvePreset(bool dark, const QString& id)
{
    const auto& list = dark ? darkThemes() : lightThemes();
    for (const auto& p : list) {
        if (p.id == id)
            return p;
    }
    const QString fallbackId = QString::fromLatin1(dark ? DefaultDarkThemeId : DefaultLightThemeId);
    for (const auto& p : list) {
        if (p.id == fallbackId)
            return p;
    }
    return list.first();
}

QColor UiThemeStore::parseHslToken(const QString& token)
{
    const QRegularExpressionMatch m = hslRegex().match(token);
    if (!m.hasMatch())
        return {};
    bool okH = false, okS = false, okL = false;
    const qreal h = m.captured(1).toDouble(&okH);
    const qreal s = m.captured(2).toDouble(&okS);
    const qreal l = m.captured(3).toDouble(&okL);
    if (!okH || !okS || !okL)
        return {};
    const qreal normH = std::fmod(std::fmod(h, 360.0) + 360.0, 360.0) / 360.0;
    const qreal normS = std::clamp(s, 0.0, 100.0) / 100.0;
    const qreal normL = std::clamp(l, 0.0, 100.0) / 100.0;
    return QColor::fromHslF(normH >= 1.0 ? 0.0 : normH, normS, normL, 1.0).toRgb();
}

bool UiThemeStore::isValidHslToken(const QString& token)
{
    return hslRegex().match(token).hasMatch();
}

QString UiThemeStore::toHslToken(const QColor& color)
{
    if (!color.isValid())
        return QString::fromLatin1(DefaultCustomAccent);
    float h = 0.0f;
    float s = 0.0f;
    float l = 0.0f;
    color.toRgb().getHslF(&h, &s, &l);
    const int deg = qRound((h < 0.0f ? 0.0f : h) * 360.0f) % 360;
    const int sat = std::clamp(qRound(s * 100.0f), 0, 100);
    const int lit = std::clamp(qRound(l * 100.0f), 0, 100);
    return QStringLiteral("%1 %2% %3%").arg(deg).arg(sat).arg(lit);
}

QColor UiThemeStore::readableForeground(const QColor& background)
{
    if (!background.isValid())
        return QColor(Qt::white);
    const qreal lum = relativeLuminance(background);
    return contrastRatio(1.0, lum) >= contrastRatio(0.0, lum)
        ? QColor(255, 255, 255)
        : QColor(0, 0, 0);
}

QColor UiThemeStore::effectiveAccent(const UiThemePreset& preset,
                                     const QString& accentMode,
                                     const QString& customAccent)
{
    if (accentMode == QStringLiteral("custom")) {
        const QColor parsed = parseHslToken(customAccent);
        if (parsed.isValid())
            return parsed;
    }
    return preset.tokens.accent;
}

TerminalColorScheme UiThemeStore::applyToTerminalScheme(const TerminalColorScheme& base,
                                                        const UiThemePreset& preset,
                                                        bool dark,
                                                        const QString& accentMode,
                                                        const QString& customAccent)
{
    TerminalColorScheme out = base;
    const auto& t = preset.tokens;
    const QColor accent = effectiveAccent(preset, accentMode, customAccent);

    out.background = t.background;
    out.foreground = t.foreground;
    out.cursorColor = accent;
    out.selectionColor = accent;
    out.selectionColor.setAlphaF(dark ? 0.30 : 0.22);

    const bool baseIsDark = base.background.isValid() ? (relativeLuminance(base.background) < 0.5) : dark;
    if (baseIsDark != dark) {
        out.palette[0] = adjustedLightness(t.background, dark ? 0.04f : -0.05f);
        out.palette[7] = ensureContrast(t.mutedForeground, t.background, 3.5, dark);
        out.palette[8] = ensureContrast(t.mutedForeground, t.background, 2.5, dark);
        out.palette[15] = t.foreground;
    } else {
        out.palette[8] = ensureContrast(out.palette[8], t.background, 2.5, dark);
    }

    for (int i = 1; i < 15; ++i) {
        if (i == 7 || i == 8)
            continue;
        out.palette[i] = ensureContrast(out.palette[i], t.background, 3.5, dark);
    }
    return out;
}

QVariantMap UiThemeStore::resolvedPaletteMap(const UiThemePreset& preset,
                                             bool dark,
                                             const QString& accentMode,
                                             const QString& customAccent)
{
    const auto& t = preset.tokens;
    const QColor accent = effectiveAccent(preset, accentMode, customAccent);
    const QColor accentFg = readableForeground(accent);
    const QString accentHsl = (accentMode == QStringLiteral("custom") && isValidHslToken(customAccent))
        ? customAccent.trimmed()
        : toHslToken(accent);

    return {
        {QStringLiteral("id"), preset.id},
        {QStringLiteral("name"), preset.name},
        {QStringLiteral("isDark"), dark},
        {QStringLiteral("background"), t.background.name()},
        {QStringLiteral("foreground"), t.foreground.name()},
        {QStringLiteral("card"), t.card.name()},
        {QStringLiteral("cardForeground"), t.cardForeground.name()},
        {QStringLiteral("popover"), t.popover.name()},
        {QStringLiteral("popoverForeground"), t.popoverForeground.name()},
        {QStringLiteral("primary"), accent.name()},
        {QStringLiteral("primaryForeground"), accentFg.name()},
        {QStringLiteral("secondary"), t.secondary.name()},
        {QStringLiteral("secondaryForeground"), t.secondaryForeground.name()},
        {QStringLiteral("muted"), t.muted.name()},
        {QStringLiteral("mutedForeground"), t.mutedForeground.name()},
        {QStringLiteral("accent"), accent.name()},
        {QStringLiteral("accentForeground"), accentFg.name()},
        {QStringLiteral("accentHsl"), accentHsl},
        {QStringLiteral("destructive"), t.destructive.name()},
        {QStringLiteral("destructiveForeground"), t.destructiveForeground.name()},
        {QStringLiteral("border"), t.border.name()},
        {QStringLiteral("input"), t.input.name()},
        {QStringLiteral("ring"), accent.name()},
    };
}

QByteArray UiThemeStore::buildHusThemeJson(const UiThemePreset& lightPreset,
                                           const UiThemePreset& darkPreset,
                                           bool dark,
                                           const QString& accentMode,
                                           const QString& customAccent)
{
    QJsonObject doc;
    QFile baseFile(QStringLiteral(":/HuskarUI/resources/theme/Index.json"));
    if (baseFile.open(QIODevice::ReadOnly))
        doc = QJsonDocument::fromJson(baseFile.readAll()).object();

    const UiThemePreset& active = dark ? darkPreset : lightPreset;
    const auto& t = active.tokens;
    const QColor accent = effectiveAccent(active, accentMode, customAccent);
    const QColor accentHover = adjustedLightness(accent, dark ? 0.08f : -0.06f);
    const QColor accentActive = adjustedLightness(accent, dark ? -0.08f : -0.12f);

    QJsonObject initObj = doc.value(QStringLiteral("__init__")).toObject();
    QJsonObject baseObj = initObj.value(QStringLiteral("__base__")).toObject();
    baseObj[QStringLiteral("colorTextBase")] = QStringLiteral("%1|%2")
        .arg(lightPreset.tokens.foreground.name(), darkPreset.tokens.foreground.name());
    baseObj[QStringLiteral("colorBgBase")] = QStringLiteral("%1|%2")
        .arg(lightPreset.tokens.background.name(), darkPreset.tokens.background.name());
    initObj[QStringLiteral("__base__")] = baseObj;

    QJsonObject varsObj = initObj.value(QStringLiteral("__vars__")).toObject();
    varsObj[QStringLiteral("colorPrimaryBase")] = QStringLiteral("$genColor(%1)").arg(accent.name());
    varsObj[QStringLiteral("colorErrorBase")] = QStringLiteral("$genColor(%1)").arg(t.destructive.name());
    // 终端会话"已连接"等成功状态使用翡翠绿，与旧版标签状态点一致。
    varsObj[QStringLiteral("colorSuccessBase")] = QStringLiteral("$genColor(%1)")
        .arg(dark ? QStringLiteral("#34d399") : QStringLiteral("#10b981"));
    initObj[QStringLiteral("__vars__")] = varsObj;
    doc[QStringLiteral("__init__")] = initObj;

    QJsonObject styleObj = doc.value(QStringLiteral("__style__")).toObject();
    styleObj[QStringLiteral("colorBgLayout")] = t.background.name();
    styleObj[QStringLiteral("colorBgContainer")] = t.background.name();
    styleObj[QStringLiteral("colorBgElevated")] = t.card.name();
    // HuskarUI 深色浮层（菜单、下拉框、消息）底色固定取 colorMain-11，改为跟随主题。
    if (dark)
        styleObj[QStringLiteral("colorMain-11")] = t.popover.name();
    styleObj[QStringLiteral("colorTextPrimary")] = t.foreground.name();
    styleObj[QStringLiteral("colorTextSecondary")] = t.mutedForeground.name();
    styleObj[QStringLiteral("colorTextTertiary")] = argbHex(t.mutedForeground, 0.72);
    styleObj[QStringLiteral("colorBorder")] = t.border.name();
    styleObj[QStringLiteral("colorBorderSecondary")] = t.border.name();
    styleObj[QStringLiteral("colorSplit")] = t.border.name();
    styleObj[QStringLiteral("colorFillQuaternary")] = t.secondary.name();
    styleObj[QStringLiteral("colorFillTertiary")] = argbHex(t.muted, dark ? 0.55 : 0.65);
    styleObj[QStringLiteral("colorFillSecondary")] = t.muted.name();
    styleObj[QStringLiteral("colorPrimary")] = accent.name();
    styleObj[QStringLiteral("colorPrimaryHover")] = accentHover.name();
    styleObj[QStringLiteral("colorPrimaryActive")] = accentActive.name();
    styleObj[QStringLiteral("colorPrimaryBg")] = argbHex(accent, dark ? 0.16 : 0.12);
    styleObj[QStringLiteral("colorPrimaryContainerBg")] = accent.name();
    styleObj[QStringLiteral("colorPrimaryContainerBgHover")] = accentHover.name();
    styleObj[QStringLiteral("colorPrimaryContainerBgActive")] = accentActive.name();
    styleObj[QStringLiteral("colorPrimaryText")] = accent.name();
    styleObj[QStringLiteral("colorPrimaryTextHover")] = accentHover.name();
    styleObj[QStringLiteral("colorPrimaryTextActive")] = accentActive.name();
    styleObj[QStringLiteral("colorError")] = t.destructive.name();
    // 主色与危险色底上的文字色，与 resolvedPaletteMap 的 *Foreground 一致。
    styleObj[QStringLiteral("colorPrimaryForeground")] = readableForeground(accent).name();
    styleObj[QStringLiteral("colorErrorForeground")] = t.destructiveForeground.name();
    doc[QStringLiteral("__style__")] = styleObj;

    return QJsonDocument(doc).toJson(QJsonDocument::Compact);
}

QVariantList UiThemeStore::themeListForQml(bool dark)
{
    const auto& list = dark ? darkThemes() : lightThemes();
    QVariantList out;
    out.reserve(list.size());
    for (const auto& p : list) {
        out.push_back(QVariantMap{
            {QStringLiteral("id"), p.id},
            {QStringLiteral("name"), p.name},
            {QStringLiteral("core"), p.core},
            {QStringLiteral("background"), p.tokens.background.name()},
            {QStringLiteral("foreground"), p.tokens.foreground.name()},
            {QStringLiteral("secondary"), p.tokens.secondary.name()},
            {QStringLiteral("primary"), p.tokens.accent.name()},
            {QStringLiteral("checkColor"), readableForeground(p.tokens.background).name()},
        });
    }
    return out;
}

QVariantList UiThemeStore::accentPresetsForQml()
{
    const auto& list = accentPresets();
    QVariantList out;
    out.reserve(list.size());
    for (const auto& a : list) {
        out.push_back(QVariantMap{
            {QStringLiteral("name"), a.name},
            {QStringLiteral("value"), a.hsl},
            {QStringLiteral("color"), a.color.name()},
            {QStringLiteral("checkColor"), readableForeground(a.color).name()},
        });
    }
    return out;
}

} // namespace NovaTerm
