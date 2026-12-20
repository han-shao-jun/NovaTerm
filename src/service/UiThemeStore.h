/**
 * @file UiThemeStore.h
 * @brief Netcatty 程序 UI 主题目录、HSL 解析、对比度计算与 HuskarUI Index 主题生成。
 *
 * 与 TerminalSchemeStore 严格分离：本模块仅管理应用界面配色（19 个语义令牌、
 * 62 浅色 + 62 深色预设、18 个强调色预设），不读取或修改终端配色方案。
 */
#pragma once

#include "renderer/TerminalColorScheme.h"

#include <QByteArray>
#include <QColor>
#include <QString>
#include <QVariantList>
#include <QVariantMap>
#include <QVector>

namespace NovaTerm {

/** @brief 对应 Netcatty UiThemeTokens 的 19 个语义颜色令牌。 */
struct UiThemeTokens
{
    QColor background;
    QColor foreground;
    QColor card;
    QColor cardForeground;
    QColor popover;
    QColor popoverForeground;
    QColor primary;
    QColor primaryForeground;
    QColor secondary;
    QColor secondaryForeground;
    QColor muted;
    QColor mutedForeground;
    QColor accent;
    QColor accentForeground;
    QColor destructive;
    QColor destructiveForeground;
    QColor border;
    QColor input;
    QColor ring;
};

struct UiThemePreset
{
    QString id;
    QString name;
    bool core{false};
    UiThemeTokens tokens;
};

struct AccentPreset
{
    QString name;
    QString hsl;
    QColor color;
};

class UiThemeStore final
{
public:
    static constexpr const char* DefaultLightThemeId = "snow";
    static constexpr const char* DefaultDarkThemeId = "midnight";
    static constexpr const char* DefaultAccentMode = "theme";
    static constexpr const char* DefaultCustomAccent = "221.2 83.2% 53.3%";

    [[nodiscard]] static const QVector<UiThemePreset>& lightThemes();
    [[nodiscard]] static const QVector<UiThemePreset>& darkThemes();
    [[nodiscard]] static const QVector<AccentPreset>& accentPresets();

    [[nodiscard]] static bool isValidThemeId(bool dark, const QString& id);
    [[nodiscard]] static const UiThemePreset& resolvePreset(bool dark, const QString& id);

    /** @brief 解析 `"H S% L%"`（如 `"221.2 83.2% 53.3%"`），失败返回无效 QColor。 */
    [[nodiscard]] static QColor parseHslToken(const QString& token);
    [[nodiscard]] static bool isValidHslToken(const QString& token);
    /** @brief 将 QColor 格式化为 Netcatty HSL 字符串 `"H S% L%"`。 */
    [[nodiscard]] static QString toHslToken(const QColor& color);
    /** @brief 按 WCAG 相对亮度选择白字或黑字前景色。 */
    [[nodiscard]] static QColor readableForeground(const QColor& background);

    /** @brief 解析有效强调色（accentMode == "custom" 时优先使用 customAccent）。 */
    [[nodiscard]] static QColor effectiveAccent(const UiThemePreset& preset,
                                                const QString& accentMode,
                                                const QString& customAccent);

    /**
     * @brief 将程序 UI 主题统一应用到终端配色方案：
     *        背景、前景色与光标/选区随程序主题与强调色统一管理，
     *        并保证 ANSI 16 色在当前深浅极性下的可读对比度。
     */
    [[nodiscard]] static TerminalColorScheme applyToTerminalScheme(const TerminalColorScheme& base,
                                                                   const UiThemePreset& preset,
                                                                   bool dark,
                                                                   const QString& accentMode,
                                                                   const QString& customAccent);

    /** @brief 构建供 QML 使用的完整 19 令牌调色板映射。 */
    [[nodiscard]] static QVariantMap resolvedPaletteMap(const UiThemePreset& preset,
                                                        bool dark,
                                                        const QString& accentMode,
                                                        const QString& customAccent);

    /** @brief 生成供 HusTheme::installIndexTheme 使用的 Index JSON。 */
    [[nodiscard]] static QByteArray buildHusThemeJson(const UiThemePreset& lightPreset,
                                                      const UiThemePreset& darkPreset,
                                                      bool dark,
                                                      const QString& accentMode,
                                                      const QString& customAccent);

    [[nodiscard]] static QVariantList themeListForQml(bool dark);
    [[nodiscard]] static QVariantList accentPresetsForQml();
};

} // namespace NovaTerm
