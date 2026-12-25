import QtQuick
import HuskarUI.Basic
import NovaTerm.App

// 面板、弹窗与工具栏的次要图标按钮：图标用中性文字色，悬停加深；
// 禁用时只淡化图标、不铺底色，避免整排不可用按钮比可用内容更抢眼。
HusIconButton {
    type: HusButton.Type_Text
    implicitWidth: 28
    implicitHeight: 28
    padding: 0
    topPadding: 0
    bottomPadding: 0
    radiusBg.all: Tokens.radiusSmall
    colorIcon: !enabled ? HusTheme.Primary.colorTextDisabled
        : (hovered || down ? HusTheme.Primary.colorTextPrimary : HusTheme.Primary.colorTextSecondary)
    colorBg: Tokens.alpha(HusTheme.Primary.colorTextPrimary, !enabled ? 0 : (down ? 0.14 : (hovered ? 0.08 : 0)))
}
