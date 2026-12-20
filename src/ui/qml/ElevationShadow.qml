import QtQuick
import QtQuick.Effects
import NovaTerm.App

// 浮层阴影：作为浮层的前一个同级项，与目标同几何放置。
// 只采样一个与目标同色同圆角的纯色形状，浮层内容变化不会触发阴影重绘。
Item {
    id: shadow

    property real radius: Tokens.radiusCard
    property color fill: "transparent"
    property real offsetY: 8
    property real blurMax: 32

    Rectangle {
        id: shape
        anchors.fill: parent
        radius: shadow.radius
        color: shadow.fill
        visible: false
    }

    MultiEffect {
        anchors.fill: shape
        source: shape
        shadowEnabled: true
        shadowColor: Tokens.colorShadow
        shadowBlur: 1.0
        blurMax: shadow.blurMax
        shadowVerticalOffset: shadow.offsetY
    }
}
