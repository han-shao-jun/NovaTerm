pragma Singleton

import QtQuick
import HuskarUI.Basic

// 界面设计令牌：字号、圆角、间距、动效与语义色的唯一来源。
// 颜色全部从 HusTheme 派生（HusTheme 由 UiThemeStore 按所选 UI 主题生成），随主题切换；
// 终端配色方案不在此处管理。
QtObject {
    // 字号阶梯：辅助 / 正文 / 强调 / 标题 / 大标题
    readonly property int fontCaption: 11
    readonly property int fontBody: 12
    readonly property int fontEmphasis: 13
    readonly property int fontTitle: 15
    readonly property int fontDisplay: 20

    // 圆角：小控件 / 输入框与按钮 / 卡片 / 对话框
    readonly property int radiusSmall: 4
    readonly property int radiusControl: 6
    readonly property int radiusCard: 8
    readonly property int radiusDialog: 12

    // 动效：悬停反馈 / 展开与切换 / 面板进出
    readonly property int durationFast: 80
    readonly property int durationMid: 150
    readonly property int durationSlow: 250
    readonly property int easing: Easing.OutCubic

    // 语义色
    readonly property color colorSuccess: HusTheme.Primary.colorSuccess
    readonly property color colorWarning: HusTheme.Primary.colorWarning
    readonly property color colorDanger: HusTheme.Primary.colorError
    readonly property color colorInfo: HusTheme.Primary.colorInfo
    readonly property color colorFocusRing: HusTheme.Primary.colorPrimary
    // 主色、危险色底上的文字色；由 UiThemeStore 写入主题，未安装 NovaTerm 主题时与 HuskarUI 主按钮一致用白色。
    readonly property color colorOnPrimary: HusTheme.Primary.colorPrimaryForeground || "#ffffff"
    readonly property color colorOnDanger: HusTheme.Primary.colorErrorForeground || "#ffffff"

    // 浮层：遮罩与阴影（深色主题阴影更重，浅色主题带冷灰调）
    readonly property color colorBackdrop: HusTheme.isDark ? Qt.rgba(0, 0, 0, 0.5) : Qt.rgba(0.06, 0.09, 0.16, 0.28)
    readonly property color colorShadow: HusTheme.isDark ? Qt.rgba(0, 0, 0, 0.6) : Qt.rgba(0.06, 0.09, 0.16, 0.22)

    // 协议识别色（本地 / SSH / 串口 / Telnet，下标同 TransportKind）：只用于区分协议，
    // 刻意避开成功、警告等状态色含义；中等明度，深浅主题下均可读。
    readonly property var protocolColors: ["#14b8a6", "#3b82f6", "#f59e0b", "#8b5cf6"]

    function protocolColor(kind) {
        return protocolColors[kind] !== undefined ? protocolColors[kind] : HusTheme.Primary.colorTextSecondary;
    }

    /** @brief 以 color 的 RGB 与给定不透明度生成颜色，用于悬停底色等。 */
    function alpha(color, opacity) {
        return Qt.rgba(color.r, color.g, color.b, opacity);
    }
}
