pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import HuskarUI.Basic
import NovaTerm.App

// 1:1 复刻原 DraggableDockWidget 的 DockDropOverlay：
// 拖动停靠面板标题栏时，在工作区四周显示左/右/上/下四个停靠投放区域与方向箭头预览。
Item {
    id: overlayRoot
    objectName: "dockDropOverlay"

    visible: active
    z: 1000

    property bool active: false
    property string activeArea: "" // "" | "left" | "right" | "top" | "bottom"
    property string draggingTitle: ""
    property real pointerX: 0
    property real pointerY: 0

    readonly property real horizontalZoneWidth: Math.max(96, Math.min(360, Math.round(width / 4)))
    readonly property real verticalZoneHeight: Math.max(72, Math.min(240, Math.round(height / 4)))

    function areaForLocalPos(lx: real, ly: real): string {
        if (lx < 0 || ly < 0 || lx > width || ly > height)
            return "";
        // 与原 DockDropOverlay::areaForPos 一致：边角处左右区域优先于上下区域。
        if (lx <= horizontalZoneWidth)
            return "left";
        if (lx >= width - horizontalZoneWidth)
            return "right";
        if (ly <= verticalZoneHeight)
            return "top";
        if (ly >= height - verticalZoneHeight)
            return "bottom";
        return "";
    }

    function begin(title: string, sceneX: real, sceneY: real) {
        draggingTitle = title;
        active = true;
        updatePointer(sceneX, sceneY);
    }

    function updatePointer(sceneX: real, sceneY: real) {
        if (!active)
            return;
        const pt = mapFromItem(null, sceneX, sceneY);
        pointerX = pt.x;
        pointerY = pt.y;
        activeArea = areaForLocalPos(pt.x, pt.y);
    }

    function finish(): string {
        const result = active ? activeArea : "";
        active = false;
        activeArea = "";
        draggingTitle = "";
        return result;
    }

    function cancel() {
        active = false;
        activeArea = "";
        draggingTitle = "";
    }

    // 半透明遮罩（与原 rgba(0,0,0,40/255) 一致）
    Rectangle {
        anchors.fill: parent
        color: Qt.rgba(0, 0, 0, 0.16)
    }

    // 左侧停靠区
    Rectangle {
        id: leftZone
        objectName: "dockDropZoneLeft"
        readonly property bool highlighted: overlayRoot.activeArea === "left"
        x: 8
        y: 8
        width: Math.max(48, overlayRoot.horizontalZoneWidth - 16)
        height: Math.max(48, overlayRoot.height - 16)
        radius: Tokens.radiusCard
        color: Qt.alpha(HusTheme.Primary.colorPrimary, highlighted ? 0.36 : 0.13)
        Behavior on color { ColorAnimation { duration: Tokens.durationFast } }
        border.width: highlighted ? 2 : 1
        border.color: Qt.alpha(HusTheme.Primary.colorPrimary, highlighted ? 0.86 : 0.35)

        ColumnLayout {
            anchors.centerIn: parent
            spacing: 4
            HusIconText {
                Layout.alignment: Qt.AlignHCenter
                iconSource: HusIcon.LeftOutlined
                iconSize: 22
                colorIcon: Qt.alpha(HusTheme.Primary.colorPrimary, leftZone.highlighted ? 1.0 : 0.72)
            }
            HusText {
                Layout.alignment: Qt.AlignHCenter
                text: qsTr("Left")
                font.pixelSize: Tokens.fontBody
                font.weight: leftZone.highlighted ? Font.DemiBold : Font.Normal
                color: HusTheme.Primary.colorTextBase
                opacity: leftZone.highlighted ? 1.0 : 0.75
            }
        }
    }

    // 右侧停靠区
    Rectangle {
        id: rightZone
        objectName: "dockDropZoneRight"
        readonly property bool highlighted: overlayRoot.activeArea === "right"
        x: overlayRoot.width - overlayRoot.horizontalZoneWidth + 8
        y: 8
        width: Math.max(48, overlayRoot.horizontalZoneWidth - 16)
        height: Math.max(48, overlayRoot.height - 16)
        radius: Tokens.radiusCard
        color: Qt.alpha(HusTheme.Primary.colorPrimary, highlighted ? 0.36 : 0.13)
        Behavior on color { ColorAnimation { duration: Tokens.durationFast } }
        border.width: highlighted ? 2 : 1
        border.color: Qt.alpha(HusTheme.Primary.colorPrimary, highlighted ? 0.86 : 0.35)

        ColumnLayout {
            anchors.centerIn: parent
            spacing: 4
            HusIconText {
                Layout.alignment: Qt.AlignHCenter
                iconSource: HusIcon.RightOutlined
                iconSize: 22
                colorIcon: Qt.alpha(HusTheme.Primary.colorPrimary, rightZone.highlighted ? 1.0 : 0.72)
            }
            HusText {
                Layout.alignment: Qt.AlignHCenter
                text: qsTr("Right")
                font.pixelSize: Tokens.fontBody
                font.weight: rightZone.highlighted ? Font.DemiBold : Font.Normal
                color: HusTheme.Primary.colorTextBase
                opacity: rightZone.highlighted ? 1.0 : 0.75
            }
        }
    }

    // 顶部停靠区
    Rectangle {
        id: topZone
        objectName: "dockDropZoneTop"
        readonly property bool highlighted: overlayRoot.activeArea === "top"
        x: overlayRoot.horizontalZoneWidth + 8
        y: 8
        width: Math.max(64, overlayRoot.width - overlayRoot.horizontalZoneWidth * 2 - 16)
        height: Math.max(48, overlayRoot.verticalZoneHeight - 16)
        radius: Tokens.radiusCard
        color: Qt.alpha(HusTheme.Primary.colorPrimary, highlighted ? 0.36 : 0.13)
        Behavior on color { ColorAnimation { duration: Tokens.durationFast } }
        border.width: highlighted ? 2 : 1
        border.color: Qt.alpha(HusTheme.Primary.colorPrimary, highlighted ? 0.86 : 0.35)

        RowLayout {
            anchors.centerIn: parent
            spacing: 6
            HusIconText {
                iconSource: HusIcon.UpOutlined
                iconSize: 20
                colorIcon: Qt.alpha(HusTheme.Primary.colorPrimary, topZone.highlighted ? 1.0 : 0.72)
            }
            HusText {
                text: qsTr("Top")
                font.pixelSize: Tokens.fontBody
                font.weight: topZone.highlighted ? Font.DemiBold : Font.Normal
                color: HusTheme.Primary.colorTextBase
                opacity: topZone.highlighted ? 1.0 : 0.75
            }
        }
    }

    // 底部停靠区
    Rectangle {
        id: bottomZone
        objectName: "dockDropZoneBottom"
        readonly property bool highlighted: overlayRoot.activeArea === "bottom"
        x: overlayRoot.horizontalZoneWidth + 8
        y: overlayRoot.height - overlayRoot.verticalZoneHeight + 8
        width: Math.max(64, overlayRoot.width - overlayRoot.horizontalZoneWidth * 2 - 16)
        height: Math.max(48, overlayRoot.verticalZoneHeight - 16)
        radius: Tokens.radiusCard
        color: Qt.alpha(HusTheme.Primary.colorPrimary, highlighted ? 0.36 : 0.13)
        Behavior on color { ColorAnimation { duration: Tokens.durationFast } }
        border.width: highlighted ? 2 : 1
        border.color: Qt.alpha(HusTheme.Primary.colorPrimary, highlighted ? 0.86 : 0.35)

        RowLayout {
            anchors.centerIn: parent
            spacing: 6
            HusIconText {
                iconSource: HusIcon.DownOutlined
                iconSize: 20
                colorIcon: Qt.alpha(HusTheme.Primary.colorPrimary, bottomZone.highlighted ? 1.0 : 0.72)
            }
            HusText {
                text: qsTr("Bottom")
                font.pixelSize: Tokens.fontBody
                font.weight: bottomZone.highlighted ? Font.DemiBold : Font.Normal
                color: HusTheme.Primary.colorTextBase
                opacity: bottomZone.highlighted ? 1.0 : 0.75
            }
        }
    }

    // 跟随鼠标的拖动面板幽灵标签
    Rectangle {
        id: dragGhost
        visible: overlayRoot.active && overlayRoot.draggingTitle.length > 0
        x: Math.max(8, Math.min(overlayRoot.width - width - 8, overlayRoot.pointerX + 14))
        y: Math.max(8, Math.min(overlayRoot.height - height - 8, overlayRoot.pointerY + 14))
        width: ghostRow.implicitWidth + 20
        height: 30
        radius: Tokens.radiusControl
        color: HusTheme.Primary.colorBgElevated
        border.width: 1
        border.color: HusTheme.Primary.colorPrimary
        opacity: 0.94

        RowLayout {
            id: ghostRow
            anchors.centerIn: parent
            spacing: 6
            HusIconText {
                iconSource: HusIcon.HolderOutlined
                iconSize: 12
                colorIcon: HusTheme.Primary.colorPrimary
            }
            HusText {
                text: overlayRoot.draggingTitle
                font.pixelSize: Tokens.fontBody
                font.weight: Font.DemiBold
            }
        }
    }
}
