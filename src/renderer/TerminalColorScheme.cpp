/**
 * @file   TerminalColorScheme.cpp
 * @brief  终端配色方案预置实现。
 *
 * 详见 TerminalColorScheme.h。本文件提供渲染器初始化所需的基础回退值；
 * 完整命名方案库由服务层读取 JSON 模板并通过 ConfigManager 持久化。
 */
#include "TerminalColorScheme.h"

#include <QtGlobal>

#include <algorithm>
#include <cmath>

TerminalColorScheme TerminalColorScheme::windowsTerminalCampbell()
{
    TerminalColorScheme s;
    s.name        = QStringLiteral("Windows Terminal Campbell");
    s.foreground  = QColor(204, 204, 204); // #CCCCCC
    s.background  = QColor( 12,  12,  12); // #0C0C0C
    s.cursorColor = QColor(255, 255, 255);
    s.selectionColor = QColor(255, 255, 255, 64);

    // Windows Terminal 内置 Campbell ANSI 调色板。
    s.palette[0]  = QColor( 12,  12,  12); // #0C0C0C
    s.palette[1]  = QColor(197,  15,  31); // #C50F1F
    s.palette[2]  = QColor( 19, 161,  14); // #13A10E
    s.palette[3]  = QColor(193, 156,   0); // #C19C00
    s.palette[4]  = QColor(  0,  55, 218); // #0037DA
    s.palette[5]  = QColor(136,  23, 152); // #881798
    s.palette[6]  = QColor( 58, 150, 221); // #3A96DD
    s.palette[7]  = QColor(204, 204, 204); // #CCCCCC
    s.palette[8]  = QColor(118, 118, 118); // #767676
    s.palette[9]  = QColor(231,  72,  86); // #E74856
    s.palette[10] = QColor( 22, 198,  12); // #16C60C
    s.palette[11] = QColor(249, 241, 165); // #F9F1A5
    s.palette[12] = QColor( 59, 120, 255); // #3B78FF
    s.palette[13] = QColor(180,   0, 158); // #B4009E
    s.palette[14] = QColor( 97, 214, 214); // #61D6D6
    s.palette[15] = QColor(242, 242, 242); // #F2F2F2

    return s;
}

namespace {

/** @brief sRGB 通道值（0–255）线性化为 0.0–1.0。 */
qreal linearizeChannel(int channel)
{
    const qreal value = channel / 255.0;
    return value <= 0.04045 ? value / 12.92
                            : std::pow((value + 0.055) / 1.055, 2.4);
}

} // namespace

qreal TerminalColorScheme::relativeLuminance(const QColor& color)
{
    return 0.2126 * linearizeChannel(color.red())
        + 0.7152 * linearizeChannel(color.green())
        + 0.0722 * linearizeChannel(color.blue());
}

qreal TerminalColorScheme::contrastRatio(const QColor& a, const QColor& b)
{
    const qreal la = relativeLuminance(a);
    const qreal lb = relativeLuminance(b);
    const qreal lighter = std::max(la, lb);
    const qreal darker = std::min(la, lb);
    return (lighter + 0.05) / (darker + 0.05);
}

QColor TerminalColorScheme::blendOver(const QColor& selection,
                                      const QColor& base)
{
    if (!selection.isValid() || !base.isValid())
        return selection;
    const qreal alpha = selection.alphaF();
    if (alpha <= 0.0)
        return base;
    if (alpha >= 1.0)
        return selection;
    const auto mix = [alpha](int foreground, int background) {
        return qRound(foreground * alpha + background * (1.0 - alpha));
    };
    return QColor(mix(selection.red(), base.red()),
                  mix(selection.green(), base.green()),
                  mix(selection.blue(), base.blue()));
}

QColor TerminalColorScheme::selectionInkFor(const QColor& selection,
                                            const QColor& cellBase)
{
    const QColor block = blendOver(selection, cellBase);
    const QColor black(Qt::black);
    const QColor white(Qt::white);
    return contrastRatio(block, black) >= contrastRatio(block, white)
        ? black : white;
}

TerminalColorScheme TerminalColorScheme::darkPastels()
{
    TerminalColorScheme s;
    s.name        = QStringLiteral("Dark Pastels");
    s.foreground  = QColor(220, 220, 204);
    s.background  = QColor( 44,  44,  44);
    s.cursorColor = QColor(220, 220, 204);
    s.selectionColor = QColor(84, 107, 138);

    // 标准色
    s.palette[0]  = QColor( 63,  63,  63);   // Black
    s.palette[1]  = QColor(112,  80,  80);   // Red
    s.palette[2]  = QColor( 96, 180, 138);   // Green
    s.palette[3]  = QColor(223, 175, 143);   // Yellow
    s.palette[4]  = QColor(154, 184, 215);   // Blue
    s.palette[5]  = QColor(220, 140, 195);   // Magenta
    s.palette[6]  = QColor(140, 208, 211);   // Cyan
    s.palette[7]  = QColor(220, 220, 204);   // White

    // 亮色
    s.palette[8]  = QColor(112, 144, 128);   // Bright Black
    s.palette[9]  = QColor(220, 163, 163);   // Bright Red
    s.palette[10] = QColor(114, 213, 163);   // Bright Green
    s.palette[11] = QColor(240, 223, 175);   // Bright Yellow
    s.palette[12] = QColor(148, 191, 243);   // Bright Blue
    s.palette[13] = QColor(236, 147, 211);   // Bright Magenta
    s.palette[14] = QColor(147, 224, 227);   // Bright Cyan
    s.palette[15] = QColor(255, 255, 255);   // Bright White

    return s;
}

TerminalColorScheme TerminalColorScheme::blackOnWhite()
{
    TerminalColorScheme s;
    s.name        = QStringLiteral("Black on White");
    s.foreground  = QColor(  0,   0,   0);
    s.background  = QColor(255, 255, 255);
    s.cursorColor = QColor(  0,   0,   0);
    s.selectionColor = QColor(84, 107, 138);

    // 标准色
    s.palette[0]  = QColor(  0,   0,   0);   // Black
    s.palette[1]  = QColor(178,  24,  24);   // Red
    s.palette[2]  = QColor( 24, 178,  24);   // Green
    s.palette[3]  = QColor(178, 104,  24);   // Yellow
    s.palette[4]  = QColor( 24,  24, 178);   // Blue
    s.palette[5]  = QColor(178,  24, 178);   // Magenta
    s.palette[6]  = QColor( 24, 178, 178);   // Cyan
    s.palette[7]  = QColor(178, 178, 178);   // White

    // 亮色
    s.palette[8]  = QColor(104, 104, 104);   // Bright Black
    s.palette[9]  = QColor(255,  84,  84);   // Bright Red
    s.palette[10] = QColor( 84, 255,  84);   // Bright Green
    s.palette[11] = QColor(255, 255,  84);   // Bright Yellow
    s.palette[12] = QColor( 84,  84, 255);   // Bright Blue
    s.palette[13] = QColor(255,  84, 255);   // Bright Magenta
    s.palette[14] = QColor( 84, 255, 255);   // Bright Cyan
    s.palette[15] = QColor(255, 255, 255);   // Bright White

    return s;
}
