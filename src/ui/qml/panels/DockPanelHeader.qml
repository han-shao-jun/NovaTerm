pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import HuskarUI.Basic
import NovaTerm.App

// 1:1 复刻原 DraggableDockWidget 标题栏：
// 左侧抓手图标 + 标题文字（拖动锚点，SizeAllCursor，启动四边停靠拖动）+ 折叠/展开按钮 + 关闭按钮。
Rectangle {
    id: headerRoot

    property string title: ""
    property string dockArea: "left" // "left" | "right" | "top" | "bottom"
    property bool collapsed: false
    property bool dockable: true
    property string dragHandleObjectName: ""
    property string collapseButtonObjectName: ""
    property string closeButtonObjectName: ""

    signal dragStarted(real sceneX, real sceneY)
    signal dragMoved(real sceneX, real sceneY)
    signal dragFinished(real sceneX, real sceneY)
    signal toggleCollapseRequested()
    signal closeRequested()

    readonly property bool narrowCollapsed: collapsed
        && (dockArea === "left" || dockArea === "right")
        && width > 0 && width <= 60

    function collapseIconSource(): int {
        if (collapsed && !narrowCollapsed)
            return dockArea === "bottom" ? HusIcon.UpOutlined : HusIcon.DownOutlined;
        if (dockArea === "right")
            return collapsed ? HusIcon.LeftOutlined : HusIcon.RightOutlined;
        if (dockArea === "top")
            return collapsed ? HusIcon.DownOutlined : HusIcon.UpOutlined;
        if (dockArea === "bottom")
            return collapsed ? HusIcon.UpOutlined : HusIcon.DownOutlined;
        return collapsed ? HusIcon.RightOutlined : HusIcon.LeftOutlined;
    }

    implicitHeight: 32
    color: HusTheme.Primary.colorFillQuaternary

    RowLayout {
        anchors.fill: parent
        anchors.leftMargin: headerRoot.narrowCollapsed ? 0 : 8
        anchors.rightMargin: headerRoot.narrowCollapsed ? 0 : 4
        spacing: 4

        // 拖动锚点区（仅覆盖抓手图标和标题文本，不覆盖右侧折叠与关闭按钮）
        Item {
            id: dragAnchor
            objectName: headerRoot.dragHandleObjectName
            visible: !headerRoot.narrowCollapsed
            Layout.fillWidth: true
            Layout.fillHeight: true

            RowLayout {
                anchors.fill: parent
                spacing: 6

                HusIconText {
                    visible: headerRoot.dockable
                    iconSource: HusIcon.HolderOutlined
                    iconSize: 13
                    opacity: 0.68
                    colorIcon: HusTheme.Primary.colorTextSecondary
                }

                HusText {
                    Layout.fillWidth: true
                    text: headerRoot.title
                    elide: Text.ElideRight
                    font.pixelSize: Tokens.fontBody
                    font.weight: Font.DemiBold
                }
            }

            MouseArea {
                id: dragArea
                anchors.fill: parent
                enabled: headerRoot.dockable
                acceptedButtons: Qt.LeftButton
                hoverEnabled: headerRoot.dockable
                preventStealing: true
                cursorShape: headerRoot.dockable ? (pressed ? Qt.ClosedHandCursor : Qt.SizeAllCursor) : Qt.ArrowCursor

                property bool dragActive: false
                property real pressLocalX: 0
                property real pressLocalY: 0

                onPressed: function(mouse) {
                    dragActive = false;
                    pressLocalX = mouse.x;
                    pressLocalY = mouse.y;
                }

                onPositionChanged: function(mouse) {
                    if (!pressed)
                        return;
                    const dx = mouse.x - pressLocalX;
                    const dy = mouse.y - pressLocalY;
                    const pt = dragAnchor.mapToItem(null, mouse.x, mouse.y);
                    if (!dragActive) {
                        if (Math.hypot(dx, dy) < 4)
                            return;
                        dragActive = true;
                        headerRoot.dragStarted(pt.x, pt.y);
                    } else {
                        headerRoot.dragMoved(pt.x, pt.y);
                    }
                }

                onReleased: function(mouse) {
                    if (dragActive) {
                        const pt = dragAnchor.mapToItem(null, mouse.x, mouse.y);
                        dragActive = false;
                        headerRoot.dragFinished(pt.x, pt.y);
                    }
                }

                onCanceled: {
                    if (dragActive) {
                        dragActive = false;
                        headerRoot.dragFinished(-1, -1);
                    }
                }
            }
        }

        // 窄折叠态左右弹性占位，使展开按钮在 40px 竖条中水平居中
        Item {
            visible: headerRoot.narrowCollapsed
            Layout.fillWidth: true
        }

        // 折叠 / 展开按钮（位于关闭按钮左侧，与原 DraggableDockWidget 一致）
        HusIconButton {
            id: collapseBtn
            objectName: headerRoot.collapseButtonObjectName
            visible: headerRoot.dockable
            Layout.preferredWidth: 24
            Layout.preferredHeight: 24
            Layout.alignment: Qt.AlignVCenter
            iconSource: headerRoot.collapseIconSource()
            iconSize: 11
            type: HusButton.Type_Text
            Accessible.name: headerRoot.collapsed ? qsTr("Expand") : qsTr("Collapse")
            onClicked: headerRoot.toggleCollapseRequested()
            HusToolTip {
                visible: collapseBtn.hovered
                text: headerRoot.collapsed ? qsTr("Expand") : qsTr("Collapse")
                position: HusToolTip.Position_Bottom
            }
        }

        Item {
            visible: headerRoot.narrowCollapsed
            Layout.fillWidth: true
        }

        // 关闭按钮
        HusIconButton {
            id: closeBtn
            objectName: headerRoot.closeButtonObjectName
            visible: !headerRoot.narrowCollapsed
            Layout.preferredWidth: 24
            Layout.preferredHeight: 24
            iconSource: HusIcon.CloseOutlined
            iconSize: 11
            type: HusButton.Type_Text
            Accessible.name: qsTr("Close")
            onClicked: headerRoot.closeRequested()
            HusToolTip {
                visible: closeBtn.hovered
                text: qsTr("Close")
                position: HusToolTip.Position_Bottom
            }
        }
    }
}
