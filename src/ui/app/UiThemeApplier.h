/**
 * @file   UiThemeApplier.h
 * @brief  将 UiThemeStore 的 19 令牌 Netcatty 程序 UI 主题映射到 ElaTheme 与 QPalette。
 *
 * 严格遵循 UI Theme 与 Terminal Scheme 分离原则：本模块仅管理程序界面的
 * 124 套预设与强调色，不读取或修改终端配色方案。
 */
#pragma once

#include "ElaDef.h"
#include "service/UiThemeStore.h"

#include <QColor>
#include <QObject>
#include <QPalette>
#include <QString>

namespace NovaTerm::Ui {

/** @brief 经当前主题预设与强调色模式解析后的完整程序界面语义色。 */
struct ResolvedUiTheme
{
    bool isDark{true};
    QString presetId;
    QString presetName;
    QColor background;
    QColor foreground;
    QColor card;
    QColor cardForeground;
    QColor popover;
    QColor popoverForeground;
    QColor secondary;
    QColor secondaryForeground;
    QColor muted;
    QColor mutedForeground;
    QColor accent;
    QColor accentHover;
    QColor accentPress;
    QColor accentForeground;
    QColor destructive;
    QColor destructiveForeground;
    QColor border;
    QColor input;
    QColor success;
    QColor warning;
};

/**
 * @brief 程序 UI 主题应用器（单例）。
 *
 * 统一从 ConfigManager 读取 `ui.theme`、`ui.lightUiThemeId`、`ui.darkUiThemeId`、
 * `ui.accentMode`、`ui.customAccent`，将解析结果同步写入 ElaTheme 与 QApplication
 * 调色板，并广播 themeChanged() 以便自定义标题栏、面板等立即重绘。
 */
class UiThemeApplier final : public QObject
{
    Q_OBJECT
public:
    static UiThemeApplier& instance();

    /** @brief 从持久化配置读取主题并应用（可用于启动期与保存后同步）。 */
    void applyFromConfig(bool emitThemeMode = true);

    /**
     * @brief 立即应用指定主题参数（供设置页实时预览或保存时使用）。
     * @param themeMode     "auto" / "light" / "dark"
     * @param lightThemeId  浅色预设 ID
     * @param darkThemeId   深色预设 ID
     * @param accentMode    "theme" / "custom"
     * @param customAccent  Netcatty HSL 字符串（如 "221.2 83.2% 53.3%"）
     * @param emitThemeMode 是否触发 eTheme->setThemeMode（启动期 eApp->init() 前已处理可为 true）
     */
    void applyTheme(const QString& themeMode,
                    const QString& lightThemeId,
                    const QString& darkThemeId,
                    const QString& accentMode,
                    const QString& customAccent,
                    bool emitThemeMode = true);

    /** @brief 安装跨平台 Qt 6 系统深浅色监听（仅在 "auto" 模式下生效）。 */
    void installSystemThemeWatcher();

    /** @brief 当前有效解析主题。 */
    [[nodiscard]] const ResolvedUiTheme& current() const noexcept { return _current; }

    /** @brief 解析指定深浅极性与参数对应的语义色（不修改全局状态）。 */
    [[nodiscard]] static ResolvedUiTheme resolve(bool dark,
                                                 const QString& themeId,
                                                 const QString& accentMode,
                                                 const QString& customAccent);

    /** @brief 按解析后的主题构建完整的 16 角色 QPalette。 */
    [[nodiscard]] static QPalette makePalette(const ResolvedUiTheme& theme);

    /** @brief 按当前配置构建指定深浅极性的 16 角色 QPalette。 */
    [[nodiscard]] static QPalette makePaletteForMode(bool dark);

    /** @brief 检测当前操作系统是否处于深色外观。 */
    [[nodiscard]] static bool isSystemDark();

signals:
    void themeChanged(const NovaTerm::Ui::ResolvedUiTheme& theme);

private:
    UiThemeApplier();
    void applyModeColorsToEla(ElaThemeType::ThemeMode mode, const ResolvedUiTheme& theme);

    ResolvedUiTheme _current;
    bool _watcherInstalled{false};
};

} // namespace NovaTerm::Ui
