/**
 * @file   DialogThemeHelper.h
 * @brief  基于仓库内 ElaWidgetTools 原生控件的弹窗布局与 Fluent 样式工具（纯头文件）。
 *
 * 所有界面元素均直接使用 ElaWidgetTools 提供的标准控件（ElaScrollPageArea、
 * ElaDrawerArea、ElaText、ElaPushButton 等）与 ElaTheme 主题色，不定义业务层
 * 自绘控件子类，也不覆盖 Ela 自带 QSS。
 */
#pragma once

#include "ElaDef.h"
#include "ElaDrawerArea.h"
#include "ElaPushButton.h"
#include "ElaScrollPageArea.h"
#include "ElaText.h"
#include "ElaTheme.h"

#include "ElaIconButton.h"

#include <QColor>
#include <QFontMetrics>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QRect>
#include <QScreen>
#include <QSize>
#include <QStringList>
#include <QVBoxLayout>
#include <QWidget>
#include <algorithm>
#include <cmath>

namespace NovaTerm::Ui {

/** @brief 按 WCAG 相对亮度选择在给定底色上清晰可读的前景色（白或黑）。 */
inline QColor readableTextOn(const QColor& background)
{
    if (!background.isValid())
        return Qt::white;
    auto lin = [](qreal c) {
        return c <= 0.03928 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
    };
    const qreal lum = 0.2126 * lin(background.redF())
        + 0.7152 * lin(background.greenF())
        + 0.0722 * lin(background.blueF());
    const qreal whiteContrast = (1.0 + 0.05) / (lum + 0.05);
    const qreal blackContrast = (lum + 0.05) / 0.05;
    return whiteContrast >= blackContrast ? QColor(255, 255, 255) : QColor(0, 0, 0);
}

/** @brief 按给定不透明度生成半透明颜色，对齐 QML Tokens.alpha。 */
inline QColor withAlpha(QColor color, qreal opacity)
{
    color.setAlphaF(std::clamp(opacity, 0.0, 1.0));
    return color;
}

/** @brief 成功语义色（翡翠绿），对齐 QML Tokens.colorSuccess。 */
inline QColor successColor(ElaThemeType::ThemeMode mode)
{
    return mode == ElaThemeType::Dark ? QColor(0x34, 0xD3, 0x99) : QColor(0x10, 0xB9, 0x81);
}

/** @brief 协议识别色（0:Local 蓝绿, 1:SSH 蓝, 2:Serial 琥珀, 3:Telnet 紫），对齐 QML Tokens.protocolColors。 */
inline QColor protocolColor(int transportKindIndex)
{
    switch (transportKindIndex) {
    case 0: return QColor(0x14, 0xB8, 0xA6);
    case 1: return QColor(0x3B, 0x82, 0xF6);
    case 2: return QColor(0xF5, 0x9E, 0x0B);
    case 3: return QColor(0x8B, 0x5C, 0xF6);
    default: return QColor(0x94, 0xA3, 0xB8);
    }
}

/** @brief 协议对应的 ElaIcon 图标（0:Local, 1:SSH, 2:Serial, 3:Telnet）。 */
inline ElaIconType::IconName protocolIcon(int transportKindIndex, bool tabStyle = false)
{
    switch (transportKindIndex) {
    case 0: return tabStyle ? ElaIconType::Code : ElaIconType::Laptop;
    case 1: return ElaIconType::Server;
    case 2: return ElaIconType::Plug;
    case 3: return ElaIconType::Globe;
    default: return ElaIconType::Terminal;
    }
}

// 桌面界面使用逻辑像素，终端网格与用户字体独立计算。
namespace Metrics {
inline constexpr int Caption = 12;
inline constexpr int Body = 13;
inline constexpr int Section = 14;
inline constexpr int PageTitle = 18;
inline constexpr int ButtonHeight = 34;
inline constexpr int DialogBarHeight = 36;
inline constexpr int Gutter = 8;
inline constexpr QMargins CardInsets{16, 14, 16, 14};
} // namespace Metrics

enum class Status { Info, Busy, Success, Error };

/** @brief 状态图标只提供补充提示，保留相邻文字的完整语义与可选性。 */
inline void setStatusIcon(ElaIconButton* icon, Status state)
{
    ElaIconType::IconName glyph = ElaIconType::CircleInfo;
    QColor light(0x00, 0x5A, 0x9E);
    QColor dark(0x80, 0xCE, 0xFF);
    switch (state) {
    case Status::Info:
        break;
    case Status::Busy:
        glyph = ElaIconType::Clock;
        light = QColor(0x67, 0x40, 0xA0);
        dark = QColor(0xCA, 0xB3, 0xFF);
        break;
    case Status::Success:
        glyph = ElaIconType::CircleCheck;
        light = QColor(0x10, 0x68, 0x3B);
        dark = QColor(0x3D, 0xDC, 0x97);
        break;
    case Status::Error:
        glyph = ElaIconType::CircleXmark;
        light = QColor(0xB4, 0x1D, 0x32);
        dark = QColor(0xFF, 0x99, 0xA4);
        break;
    }
    icon->setAwesome(glyph);
    icon->setLightIconColor(light);
    icon->setLightHoverIconColor(light);
    icon->setDarkIconColor(dark);
    icon->setDarkHoverIconColor(dark);
}

inline ElaIconButton* addStatusRow(QVBoxLayout* layout, ElaText* label)
{
    auto* row = new QHBoxLayout;
    row->setSpacing(Metrics::Gutter);
    auto* icon = new ElaIconButton(ElaIconType::CircleInfo, 14, 18, 18, label->parentWidget());
    icon->setAttribute(Qt::WA_TransparentForMouseEvents);
    icon->setFocusPolicy(Qt::NoFocus);
    setStatusIcon(icon, Status::Info);
    row->addWidget(icon, 0, Qt::AlignTop);
    row->addWidget(label, 1);
    layout->addLayout(row);
    return icon;
}

/** @brief 按钮文字与左右边缘的留白（不含 ElaPushButton 的阴影边）。 */
inline constexpr int ButtonHorizontalPadding = 16;

/**
 * @brief 按文字宽度设定按钮最小宽度，补足 ElaPushButton 自绘时缺少的左右内边距。
 *
 * ElaPushButton 在四周各保留 3px 阴影边并把文字居中绘制在剩余区域，
 * QPushButton::sizeHint() 给出的宽度几乎没有留白，文字会贴住边框。
 * 只增不减，保留调用方已设定的更大下限。
 * @param button     目标按钮。
 * @param extraTexts 运行期会切换到的其他文案；按最长者计算，避免切换时布局跳动。
 */
inline void fitButtonToText(QPushButton* button, const QStringList& extraTexts = {})
{
    if (!button)
        return;
    constexpr int ShadowBorder = 3;
    const QFontMetrics metrics(button->font());
    int widest = metrics.horizontalAdvance(button->text());
    for (const QString& text : extraTexts)
        widest = std::max(widest, metrics.horizontalAdvance(text));
    const int needed = widest + 2 * (ButtonHorizontalPadding + ShadowBorder);
    if (button->minimumWidth() < needed)
        button->setMinimumWidth(needed);
}

/** @brief 为主按钮应用 Ela 主题强调色与统一圆角。 */
inline void stylePrimaryButton(ElaPushButton* button, int minHeight = Metrics::ButtonHeight)
{
    if (!button)
        return;
    button->setBorderRadius(6);
    if (minHeight > 0)
        button->setMinimumHeight(minHeight);
    fitButtonToText(button);
    const QColor lightBg = ElaThemeColor(ElaThemeType::Light, PrimaryNormal);
    const QColor darkBg = ElaThemeColor(ElaThemeType::Dark, PrimaryNormal);
    button->setLightDefaultColor(lightBg);
    button->setLightHoverColor(ElaThemeColor(ElaThemeType::Light, PrimaryHover));
    button->setLightPressColor(ElaThemeColor(ElaThemeType::Light, PrimaryPress));
    button->setLightTextColor(readableTextOn(lightBg));
    button->setDarkDefaultColor(darkBg);
    button->setDarkHoverColor(ElaThemeColor(ElaThemeType::Dark, PrimaryHover));
    button->setDarkPressColor(ElaThemeColor(ElaThemeType::Dark, PrimaryPress));
    button->setDarkTextColor(readableTextOn(darkBg));
}

/** @brief 为高危/删除按钮应用 Ela 语义危险色样式。 */
inline void styleDangerButton(ElaPushButton* button, int minHeight = Metrics::ButtonHeight)
{
    if (!button)
        return;
    button->setBorderRadius(6);
    if (minHeight > 0)
        button->setMinimumHeight(minHeight);
    fitButtonToText(button);
    const QColor lightBase = ElaThemeColor(ElaThemeType::Light, StatusDanger);
    const QColor darkBase = ElaThemeColor(ElaThemeType::Dark, StatusDanger);
    button->setLightDefaultColor(lightBase);
    button->setLightHoverColor(lightBase.darker(112));
    button->setLightPressColor(lightBase.darker(125));
    button->setLightTextColor(Qt::white);
    button->setDarkDefaultColor(darkBase);
    button->setDarkHoverColor(darkBase.lighter(112));
    button->setDarkPressColor(darkBase.darker(115));
    button->setDarkTextColor(Qt::white);
}

/** @brief 为次级按钮统一圆角与高度，保留 Ela 原生外观。 */
inline void styleSecondaryButton(ElaPushButton* button, int minHeight = Metrics::ButtonHeight)
{
    if (!button)
        return;
    button->setBorderRadius(6);
    if (minHeight > 0)
        button->setMinimumHeight(minHeight);
    fitButtonToText(button);
}

/** @brief 创建原装 ElaScrollPageArea 自适应高度卡片（解除默认 75px 固定高度）。 */
inline ElaScrollPageArea* createCardArea(QWidget* parent = nullptr)
{
    auto* card = new ElaScrollPageArea(parent);
    card->setMinimumHeight(0);
    card->setMaximumHeight(QWIDGETSIZE_MAX);
    card->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
    return card;
}

/** @brief 创建原装 ElaText 图标控件。 */
inline ElaText* createIconText(ElaIconType::IconName icon, int pixelSize = 16,
                               QWidget* parent = nullptr)
{
    auto* iconLabel = new ElaText(parent);
    iconLabel->setElaIcon(icon);
    iconLabel->setTextPixelSize(pixelSize);
    iconLabel->setAlignment(Qt::AlignCenter);
    const int box = std::max(20, pixelSize + 4);
    iconLabel->setFixedSize(box, box);
    iconLabel->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    return iconLabel;
}

/** @brief 创建统一的分节标题（ElaText BodyStrong）。 */
inline ElaText* createSectionTitle(const QString& text, QWidget* parent = nullptr)
{
    auto* title = new ElaText(text, parent);
    title->setTextStyle(ElaTextType::BodyStrong);
    title->setTextPixelSize(Metrics::Section);
    title->setWordWrap(false);
    return title;
}

/** @brief 创建带 Ela 图标的分节标题行。 */
inline QHBoxLayout* createSectionHeader(ElaIconType::IconName icon,
                                        const QString& text,
                                        QWidget* parent,
                                        ElaText** outTitle = nullptr)
{
    auto* row = new QHBoxLayout;
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(8);
    row->addWidget(createIconText(icon, 15, parent), 0, Qt::AlignVCenter);
    auto* title = createSectionTitle(text, parent);
    if (outTitle)
        *outTitle = title;
    row->addWidget(title, 1, Qt::AlignVCenter);
    return row;
}

/** @brief 创建统一的次级说明文本（ElaText Caption）。 */
inline ElaText* createCaptionText(const QString& text, QWidget* parent = nullptr,
                                  int pixelSize = Metrics::Caption)
{
    auto* label = new ElaText(text, parent);
    label->setTextStyle(ElaTextType::Caption);
    label->setTextPixelSize(pixelSize);
    label->setWordWrap(true);
    return label;
}

/** @brief 使用原装 ElaScrollPageArea + ElaText 构建带图标的提示横幅卡片。 */
inline ElaScrollPageArea* createInfoBannerCard(ElaIconType::IconName icon,
                                               const QString& text,
                                               QWidget* parent = nullptr,
                                               ElaText** outText = nullptr)
{
    auto* card = createCardArea(parent);
    auto* row = new QHBoxLayout(card);
    row->setContentsMargins(Metrics::CardInsets);
    row->setSpacing(10);
    row->addWidget(createIconText(icon, 16, card), 0, Qt::AlignTop);
    auto* label = createCaptionText(text, card, 12);
    if (outText)
        *outText = label;
    row->addWidget(label, 1, Qt::AlignVCenter);
    return card;
}

/** @brief Fluent 警示色（Caution）：浅色 #9D5D00，深色 #FCE100。Ela 主题未提供该语义色。 */
inline QColor cautionColor(ElaThemeType::ThemeMode mode)
{
    return mode == ElaThemeType::Dark ? QColor(0xFC, 0xE1, 0x00) : QColor(0x9D, 0x5D, 0x00);
}

/**
 * @brief 构建警告级提示横幅：图标使用 Fluent 警示色，正文使用正文字号，与普通说明横幅区分。
 *
 * ElaText 图标固定使用 BasicText 颜色，警示图标改用原装 ElaIconButton 仅作显示，
 * 不接收鼠标与焦点。
 */
inline ElaScrollPageArea* createWarningBannerCard(ElaIconType::IconName icon,
                                                  const QString& text,
                                                  QWidget* parent = nullptr,
                                                  ElaText** outText = nullptr)
{
    auto* card = createCardArea(parent);
    auto* row = new QHBoxLayout(card);
    row->setContentsMargins(Metrics::CardInsets);
    row->setSpacing(10);
    auto* iconButton = new ElaIconButton(icon, 16, 20, 20, card);
    iconButton->setAttribute(Qt::WA_TransparentForMouseEvents);
    iconButton->setFocusPolicy(Qt::NoFocus);
    const QColor lightCaution = cautionColor(ElaThemeType::Light);
    const QColor darkCaution = cautionColor(ElaThemeType::Dark);
    iconButton->setLightIconColor(lightCaution);
    iconButton->setLightHoverIconColor(lightCaution);
    iconButton->setDarkIconColor(darkCaution);
    iconButton->setDarkHoverIconColor(darkCaution);
    iconButton->setLightHoverColor(Qt::transparent);
    iconButton->setDarkHoverColor(Qt::transparent);
    row->addWidget(iconButton, 0, Qt::AlignTop);
    auto* label = new ElaText(text, card);
    label->setTextStyle(ElaTextType::Body);
    label->setTextPixelSize(Metrics::Body);
    label->setWordWrap(true);
    if (outText)
        *outText = label;
    row->addWidget(label, 1, Qt::AlignVCenter);
    return card;
}

/**
 * @brief 使用原装 ElaDrawerArea 构建 Fluent 可折叠设置卡片（Expander）。
 *
 * 标题栏内文本设为鼠标穿透，保证点击标题任意区域均可触发展开/折叠动画。
 */
inline ElaDrawerArea* createDrawerCard(ElaIconType::IconName icon,
                                       const QString& title,
                                       const QString& subtitle,
                                       QWidget* parent = nullptr,
                                       ElaText** outTitle = nullptr,
                                       ElaText** outSubtitle = nullptr)
{
    auto* drawer = new ElaDrawerArea(parent);
    drawer->setBorderRadius(6);
    drawer->setHeaderHeight(subtitle.isEmpty() ? 46 : 56);

    auto* header = new QWidget(drawer);
    header->setAttribute(Qt::WA_TransparentForMouseEvents);
    auto* headerLayout = new QHBoxLayout(header);
    headerLayout->setContentsMargins(16, 8, 12, 8);
    headerLayout->setSpacing(12);

    auto* iconWidget = createIconText(icon, 16, header);
    iconWidget->setAttribute(Qt::WA_TransparentForMouseEvents);
    headerLayout->addWidget(iconWidget, 0, Qt::AlignVCenter);

    auto* textCol = new QVBoxLayout;
    textCol->setContentsMargins(0, 0, 0, 0);
    textCol->setSpacing(2);

    auto* titleLabel = createSectionTitle(title, header);
    titleLabel->setAttribute(Qt::WA_TransparentForMouseEvents);
    if (outTitle)
        *outTitle = titleLabel;
    textCol->addWidget(titleLabel);

    if (!subtitle.isEmpty() || outSubtitle) {
        auto* subLabel = createCaptionText(subtitle, header, 12);
        subLabel->setWordWrap(false);
        subLabel->setAttribute(Qt::WA_TransparentForMouseEvents);
        if (outSubtitle)
            *outSubtitle = subLabel;
        textCol->addWidget(subLabel);
    }

    headerLayout->addLayout(textCol, 1);
    drawer->setDrawerHeader(header);
    return drawer;
}

/** @brief 按当前屏幕可用工作区钳制弹窗初始尺寸，避免高 DPI / 小屏溢出。 */
inline void clampDialogToScreen(QWidget* dialog, const QSize& preferredSize)
{
    if (!dialog)
        return;
    QScreen* screen = nullptr;
    if (dialog->parentWidget())
        screen = dialog->parentWidget()->screen();
    if (!screen)
        screen = QGuiApplication::primaryScreen();
    QSize target = preferredSize;
    if (screen) {
        const QRect avail = screen->availableGeometry();
        if (avail.isValid()) {
            const int maxW = std::max(dialog->minimumWidth(), static_cast<int>(avail.width() * 0.92));
            const int maxH = std::max(dialog->minimumHeight(), static_cast<int>(avail.height() * 0.94));
            target.setWidth(std::min(target.width(), maxW));
            target.setHeight(std::min(target.height(), maxH));
        }
    }
    dialog->resize(target);
}

} // namespace NovaTerm::Ui
