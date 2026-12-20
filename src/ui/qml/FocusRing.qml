import QtQuick
import NovaTerm.App

// 键盘焦点环：作为自绘可点击项的子项，在父项获得键盘焦点时于外侧描边。
// 只随 activeFocus 显示；鼠标点击不会让 MouseArea 的宿主获得焦点，因此不会出现多余描边。
Rectangle {
    property real baseRadius: Tokens.radiusControl

    anchors.fill: parent
    anchors.margins: -2
    radius: baseRadius + 2
    color: "transparent"
    border.width: 2
    border.color: Tokens.colorFocusRing
    visible: parent.activeFocus
}
