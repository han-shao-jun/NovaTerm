/**
 * @file   TerminalColorScheme.h
 * @brief  终端配色方案。
 *
 * 定义前景/背景、ANSI 16 色调色板、光标与选区颜色。独立于
 * UI 主题与配置格式。服务层 TerminalSchemeStore 负责命名预置、JSON
 * 解析和配置迁移；渲染器仅消费本结构的值。
 */
#pragma once
#include <QColor>
#include <QString>

// 终端配色方案。不可变值类型，供渲染层查表得到 Cell 实际显示色。
struct TerminalColorScheme {
    QString name;

    QColor foreground;
    QColor background;

    // ANSI 标准 16 色调色板: 0=Black, 1=Red, 2=Green, 3=Yellow,
    // 4=Blue, 5=Magenta, 6=Cyan, 7=White, 8-15=亮色变体
    QColor palette[16];

    QColor cursorColor;
    QColor selectionColor;

    // ── 预置配色方案 ──

    /**
     * @brief 深色主题（对应原 DarkPastels.colorscheme）。
     */
    static TerminalColorScheme darkPastels();

    /**
     * @brief Windows Terminal 的默认 Campbell 配色。
     * @return 包含完整 ANSI 16 色调色板的配色方案对象。
     */
    static TerminalColorScheme windowsTerminalCampbell();

    /**
     * @brief 浅色主题（对应原 BlackOnWhite.colorscheme）。
     */
    static TerminalColorScheme blackOnWhite();

    // 根据明暗选择默认方案
    static TerminalColorScheme defaultDark()  { return windowsTerminalCampbell(); }
    static TerminalColorScheme defaultLight() { return blackOnWhite(); }

    // ── 选区着色 ──────────────────────────────────────────────

    /**
     * @brief 相对亮度（WCAG 2.x 定义，已做 sRGB 线性化）。
     * @param color 任意颜色；alpha 不参与。
     * @return 0.0（黑）到 1.0（白）。
     */
    [[nodiscard]] static qreal relativeLuminance(const QColor& color);

    /**
     * @brief 两种颜色的对比度（WCAG 2.x 定义）。
     * @return 1.0（相同）到 21.0（黑对白）。
     */
    [[nodiscard]] static qreal contrastRatio(const QColor& a, const QColor& b);

    /**
     * @brief 选区色按其 alpha 叠在某个底色上之后的结果。
     * @param selection 选区色。
     * @param base      底色（单元格背景）。
     * @return 合成后的颜色；alpha 无效或已是不透明色时返回 selection。
     */
    [[nodiscard]] static QColor blendOver(const QColor& selection,
                                          const QColor& base);

    /**
     * @brief 选区内文字应使用的颜色。
     *
     * 选区是叠在文字之上的半透明覆盖层，原文字色会被一起冲淡，彩色文字
     * 在选区内普遍只剩 2–3:1。这里按「选区叠在该单元格底色之后的实际颜色」
     * 选黑或白，保证选中文字始终有可读的对比度；选区内不再保留原文字色。
     *
     * @param selection 选区色。
     * @param cellBase  该单元格的背景色。
     * @return 黑或白，取与合成后选区底色对比度更高者。
     */
    [[nodiscard]] static QColor selectionInkFor(const QColor& selection,
                                                const QColor& cellBase);

    /**
     * @brief 选区块相对未选中背景的可见度下限。
     *
     * 选区块与未选中背景的对比度低于该值时，用户几乎看不出选中了哪里。
     * 内置方案按此下限生成选区色；自定义方案不受约束。
     */
    static constexpr qreal MinimumSelectionBlockContrast = 1.5;
};
