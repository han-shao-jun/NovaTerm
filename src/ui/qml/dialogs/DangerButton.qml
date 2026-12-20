import QtQuick
import HuskarUI.Basic
import NovaTerm.App

// 危险操作按钮（退出、删除凭据或配色方案等）：
// filled 为主操作形态（危险色底），否则为次要形态（危险色文字与边框）；禁用态沿用 HusButton 默认外观。
HusButton {
    id: control

    property bool filled: false
    readonly property color dangerShade: active ? Qt.darker(Tokens.colorDanger, 1.12)
        : (hovered ? Qt.lighter(Tokens.colorDanger, 1.08) : Tokens.colorDanger)

    type: filled ? HusButton.Type_Primary : HusButton.Type_Default
    colorText: !enabled ? themeSource.colorTextDisabled : (filled ? Tokens.colorOnDanger : dangerShade)
    colorBg: !enabled ? themeSource.colorBgDisabled
        : (filled ? dangerShade : (hovered ? Tokens.alpha(Tokens.colorDanger, 0.08) : themeSource.colorBg))
    borderBg.color: !enabled ? themeSource.colorBorderDisabled
        : (filled ? dangerShade : Tokens.alpha(Tokens.colorDanger, hovered ? 0.9 : 0.6))
}
