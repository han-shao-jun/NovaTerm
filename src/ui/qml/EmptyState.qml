import QtQuick
import QtQuick.Layouts
import HuskarUI.Basic
import NovaTerm.App

// 空状态：图标 + 可选标题 + 可选说明 + 可选引导按钮，由宿主决定放置位置与显隐。
// 宿主给出 availableHeight 时，放不下完整内容就先隐藏图标，保证文字可见。
ColumnLayout {
    id: emptyState

    property int iconSource: HusIcon.InboxOutlined
    property string title: ""
    property string description: ""
    property string actionText: ""
    property real maximumTextWidth: 240
    property real availableHeight: Infinity

    // 文字与按钮部分的高度，不依赖图标显隐，避免绑定环。
    readonly property real _textBlockHeight: (titleText.visible ? titleText.implicitHeight : 0)
        + (descriptionText.visible ? descriptionText.implicitHeight : 0)
        + (actionButton.visible ? actionButton.implicitHeight + actionButton.Layout.topMargin : 0)
        + spacing * Math.max(0, (titleText.visible ? 1 : 0) + (descriptionText.visible ? 1 : 0) + (actionButton.visible ? 1 : 0) - 1)

    signal actionTriggered()

    spacing: 8

    Rectangle {
        visible: emptyState.availableHeight >= emptyState._textBlockHeight + implicitHeight + Layout.bottomMargin + emptyState.spacing
        Layout.alignment: Qt.AlignHCenter
        Layout.bottomMargin: 4
        implicitWidth: 48
        implicitHeight: 48
        radius: width / 2
        color: HusTheme.Primary.colorFillQuaternary
        border.width: 1
        border.color: HusTheme.Primary.colorBorderSecondary

        HusIconText {
            anchors.centerIn: parent
            iconSource: emptyState.iconSource
            iconSize: 22
            colorIcon: HusTheme.Primary.colorTextSecondary
        }
    }

    HusText {
        id: titleText
        visible: emptyState.title.length > 0
        Layout.alignment: Qt.AlignHCenter
        Layout.maximumWidth: emptyState.maximumTextWidth
        horizontalAlignment: Text.AlignHCenter
        wrapMode: Text.WordWrap
        text: emptyState.title
        font.pixelSize: Tokens.fontEmphasis
        font.weight: Font.DemiBold
    }

    HusText {
        id: descriptionText
        visible: emptyState.description.length > 0
        Layout.alignment: Qt.AlignHCenter
        Layout.maximumWidth: emptyState.maximumTextWidth
        horizontalAlignment: Text.AlignHCenter
        wrapMode: Text.WordWrap
        text: emptyState.description
        font.pixelSize: emptyState.title.length > 0 ? Tokens.fontCaption : Tokens.fontBody
        color: HusTheme.Primary.colorTextSecondary
    }

    HusButton {
        id: actionButton
        visible: emptyState.actionText.length > 0
        Layout.alignment: Qt.AlignHCenter
        Layout.topMargin: 4
        text: emptyState.actionText
        onClicked: emptyState.actionTriggered()
    }
}
