pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import HuskarUI.Basic
import NovaTerm.App

// Netcatty 风格顶部标题栏标签条：
// - 底部对齐、顶部圆角（bottom flush），选中标签使用与终端/主体容器协调的深色表面，无底边指示条；
// - 标签内容顺序：[协议图标] [标题(ElideRight)] [状态圆点] ... [断连时重连] [× 关闭]；
// - 紧跟最后一个标签显示“+”新建按钮；仅对实际标签条与“+”按钮注册 QWK 命中测试，
//   顶部留白与右侧空白均保留原生窗口拖拽与双击最大化能力。
Item {
    id: tabsRoot
    objectName: "titleBarTabs"

    property WorkspaceController workspaceController: null
    property var captionBar: null
    property bool actionsEnabled: true
    property int tabHeight: 28

    // 默认值与 AppShell 标题栏一致，均派生自当前 UI 主题。
    property color barColor: HusTheme.Primary.colorFillQuaternary
    property color activeTabColor: HusTheme.Primary.colorBgContainer
    property color inactiveHoverColor: Tokens.alpha(activeTabColor, 0.5)
    property color activeTextColor: HusTheme.Primary.colorTextPrimary
    property color mutedTextColor: HusTheme.Primary.colorTextSecondary
    property color connectedActiveColor: Tokens.colorSuccess
    property color connectedInactiveColor: Tokens.alpha(connectedActiveColor, 0.68)
    property color connectingColor: Tokens.colorWarning
    property color failedColor: Tokens.colorDanger
    property color idleColor: Tokens.alpha(mutedTextColor, 0.6)
    property color toolHoverColor: Tokens.alpha(activeTextColor, 0.10)
    property color closeHoverBg: Tokens.alpha(Tokens.colorDanger, 0.16)
    property color closeHoverIcon: Tokens.colorDanger

    readonly property alias newSessionButton: newSessionBtn
    readonly property int tabCount: workspaceController ? workspaceController.count : 0
    readonly property real maxTabsWidth: Math.max(0, width - newSessionBtn.width - (tabCount > 0 ? 4 : 0))

    signal newSessionClicked(Item anchorItem)
    signal tabActivated()
    signal tabContextMenuRequested(string paneId, bool connected, bool canReconnect, real sceneX, real sceneY)

    function registerInteractionItems() {
        if (!captionBar)
            return;
        captionBar.addInteractionItem(tabStripHost);
        captionBar.addInteractionItem(newSessionBtn);
    }

    function iconForTransport(kind: int): int {
        if (kind === 1)
            return HusIcon.CloudServerOutlined;
        if (kind === 2)
            return HusIcon.UsbOutlined;
        if (kind === 3)
            return HusIcon.GlobalOutlined;
        return HusIcon.CodeOutlined;
    }

    function positionActiveTab() {
        if (workspaceController && workspaceController.activeIndex >= 0)
            tabListView.positionViewAtIndex(workspaceController.activeIndex, ListView.Contain);
    }

    Component.onCompleted: registerInteractionItems()
    onCaptionBarChanged: registerInteractionItems()

    Connections {
        target: tabsRoot.captionBar
        function onWindowAgentChanged() {
            tabsRoot.registerInteractionItems();
        }
    }

    // 仅包裹实际可见标签宽度，避免右侧空白吞掉窗口拖拽与双击最大化。
    Item {
        id: tabStripHost
        anchors.left: parent.left
        anchors.bottom: parent.bottom
        width: tabsRoot.tabCount > 0
            ? Math.max(0, Math.min(tabsRoot.maxTabsWidth, tabListView.contentWidth))
            : 0
        height: tabsRoot.tabHeight
        visible: tabsRoot.tabCount > 0
        clip: true

        ListView {
            id: tabListView
            objectName: "workspaceTabBar"
            anchors.left: parent.left
            anchors.top: parent.top
            anchors.bottom: parent.bottom
            // 保持列表视口始终为最大可用宽度，确保所有标签即时布局并避免 contentWidth 与裁剪宽度的循环依赖。
            width: tabsRoot.maxTabsWidth
            orientation: ListView.Horizontal
            spacing: 2
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            model: tabsRoot.workspaceController

            readonly property bool canScrollLeft: contentX > 1
            readonly property bool canScrollRight: contentWidth > tabStripHost.width + 1 && contentX < contentWidth - tabStripHost.width - 1

            // 只预览视觉位置，目标判断始终使用 ListView 未变换的布局坐标。
            readonly property real dragVerticalTolerance: 36
            property Item dragSource: null
            property int dropIndex: -1
            property real dragX: 0
            property bool settling: false
            property int dragRevision: 0

            function isWithinDropZone(pt: point): bool {
                return pt.x >= -24 && pt.x <= tabStripHost.width + 24
                    && pt.y >= -dragVerticalTolerance
                    && pt.y <= tabStripHost.height + dragVerticalTolerance;
            }

            function preview(source: Item, left: real, inZone: bool) {
                dragX = Math.max(contentX, Math.min(left, contentX + tabStripHost.width - source.width));
                let target = source.index;
                if (inZone) {
                    const step = dragX >= source.x ? 1 : -1;
                    const edge = step > 0 ? dragX + source.width : dragX;
                    while (target + step >= 0 && target + step < count) {
                        const next = itemAtIndex(target + step);
                        if (!next || step * (edge - next.x - next.width / 2) <= 0)
                            break;
                        target += step;
                    }
                }
                dropIndex = target;
                dragSource = source;
            }

            function finishDrag(commit: bool) {
                if (!dragSource) {
                    if (!commit && dropIndex !== -1) {
                        dropIndex = -1;
                        ++dragRevision;
                    }
                    return;
                }
                const from = dragSource.index;
                const to = dropIndex;
                settling = true;
                dragSource = null;
                dropIndex = -1;
                if (!commit)
                    ++dragRevision;
                if (commit && from !== to && tabsRoot.workspaceController) {
                    tabsRoot.workspaceController.movePane(from, to);
                    forceLayout();
                }
                settling = false;
            }

            WheelHandler {
                enabled: !tabListView.dragSource
                acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
                onWheel: function(event) {
                    if (tabListView.contentWidth <= tabStripHost.width)
                        return;
                    const delta = event.angleDelta.y !== 0 ? event.angleDelta.y : event.angleDelta.x;
                    const maxX = Math.max(0, tabListView.contentWidth - tabStripHost.width);
                    tabListView.contentX = Math.max(0, Math.min(maxX, tabListView.contentX - delta * 0.5));
                    event.accepted = true;
                }
            }

            Connections {
                target: tabsRoot.workspaceController
                function onActivePaneChanged() {
                    tabsRoot.positionActiveTab();
                }
                function onRowsAboutToBeInserted() {
                    tabListView.finishDrag(false);
                }
                function onRowsAboutToBeRemoved() {
                    tabListView.finishDrag(false);
                }
                function onRowsAboutToBeMoved() {
                    tabListView.finishDrag(false);
                }
                function onModelAboutToBeReset() {
                    tabListView.finishDrag(false);
                }
                function onCountChanged() {
                    tabListView.finishDrag(false);
                    Qt.callLater(tabsRoot.positionActiveTab);
                }
            }

            delegate: Rectangle {
                id: tabChip
                required property int index
                required property string paneId
                required property string title
                required property bool connected
                required property bool connecting
                required property bool canReconnect
                required property int transportKind
                required property bool hasActivity
                required property string lastError

                readonly property bool active: tabsRoot.workspaceController !== null
                    && tabsRoot.workspaceController.activeIndex === index
                readonly property bool showReconnectBtn: !connected && canReconnect
                readonly property bool held: tabListView.dragSource === this
                readonly property bool highlighted: active || held || tabHoverHandler.hovered
                // 对绝对位置做动画，避免提交排序时布局 x 改变造成二次跳动。
                property real visualX: {
                    const source = tabListView.dragSource;
                    if (!source)
                        return x;
                    if (source === tabChip)
                        return tabListView.dragX;
                    if (index > source.index && index <= tabListView.dropIndex)
                        return x - source.width - tabListView.spacing;
                    if (index < source.index && index >= tabListView.dropIndex)
                        return x + source.width + tabListView.spacing;
                    return x;
                }
                transform: Translate { x: tabChip.visualX - tabChip.x }
                z: held ? 3 : (slide.running ? 2 : 1)
                Behavior on visualX {
                    enabled: tabListView.settling || (tabListView.dragSource !== null && !tabChip.held)
                    NumberAnimation {
                        id: slide
                        duration: Tokens.durationMid
                        easing.type: Easing.OutCubic
                    }
                }
                readonly property color fgColor: highlighted ? tabsRoot.activeTextColor : tabsRoot.mutedTextColor
                readonly property real maxTitleWidth: Math.max(
                    24,
                    width - 16 - tabIcon.width - statusDot.width - tabCloseBtn.width
                        - (showReconnectBtn ? (tabConnBtn.width + 6) : 0) - 24
                )

                width: Math.max(136, Math.min(240, tabLabel.implicitWidth + (showReconnectBtn ? 107 : 81)))
                height: tabListView.height
                topLeftRadius: 7
                topRightRadius: 7
                bottomLeftRadius: 0
                bottomRightRadius: 0
                color: active || held
                    ? tabsRoot.activeTabColor
                    : (tabHoverHandler.hovered ? tabsRoot.inactiveHoverColor : "transparent")

                Behavior on color {
                    ColorAnimation { duration: Tokens.durationFast }
                }

                HoverHandler {
                    id: tabHoverHandler
                }

                MouseArea {
                    id: tabMouseArea
                    anchors.fill: parent
                    acceptedButtons: Qt.LeftButton | Qt.RightButton | Qt.MiddleButton
                    cursorShape: tabChip.held ? Qt.ClosedHandCursor : Qt.PointingHandCursor
                    preventStealing: true
                    property real pressX: 0
                    property bool dragging: false
                    property int pressDragRevision: 0
                    onPressed: function(mouse) {
                        pressX = mouse.x;
                        dragging = false;
                        pressDragRevision = tabListView.dragRevision;
                    }
                    onPositionChanged: function(mouse) {
                        if (!(mouse.buttons & Qt.LeftButton) || tabListView.count < 2
                            || pressDragRevision !== tabListView.dragRevision)
                            return;
                        const pt = mapToItem(tabListView.contentItem, mouse.x, mouse.y);
                        const left = pt.x - pressX;
                        if (!dragging && Math.abs(left - tabChip.x) < Qt.styleHints.startDragDistance)
                            return;
                        dragging = true;
                        const stripPt = mapToItem(tabStripHost, mouse.x, mouse.y);
                        tabListView.preview(tabChip, left, tabListView.isWithinDropZone(stripPt));
                    }
                    onReleased: function(mouse) {
                        if (!tabChip.held || mouse.button !== Qt.LeftButton)
                            return;
                        const stripPt = mapToItem(tabStripHost, mouse.x, mouse.y);
                        tabListView.finishDrag(tabListView.isWithinDropZone(stripPt));
                    }
                    onCanceled: {
                        if (tabChip.held)
                            tabListView.finishDrag(false);
                    }
                    onClicked: function(mouse) {
                        if (dragging)
                            return;
                        if (mouse.button === Qt.MiddleButton) {
                            if (tabsRoot.workspaceController)
                                tabsRoot.workspaceController.closePane(tabChip.paneId);
                            return;
                        }
                        if (mouse.button === Qt.RightButton) {
                            const pt = tabChip.mapToItem(null, mouse.x, mouse.y);
                            tabsRoot.tabContextMenuRequested(
                                tabChip.paneId, tabChip.connected, tabChip.canReconnect, pt.x, pt.y);
                            return;
                        }
                        if (tabChip.active)
                            tabsRoot.tabActivated();
                        else if (tabsRoot.workspaceController)
                            tabsRoot.workspaceController.activatePane(tabChip.paneId);
                    }
                }

                RowLayout {
                    id: tabContentRow
                    anchors.fill: parent
                    anchors.leftMargin: 10
                    anchors.rightMargin: 6
                    spacing: 6

                    HusIconText {
                        id: tabIcon
                        Layout.alignment: Qt.AlignVCenter
                        iconSource: tabsRoot.iconForTransport(tabChip.transportKind)
                        iconSize: 13
                        colorIcon: tabChip.fgColor
                    }

                    HusText {
                        id: tabLabel
                        Layout.alignment: Qt.AlignVCenter
                        Layout.maximumWidth: tabChip.maxTitleWidth
                        text: tabChip.title
                        elide: Text.ElideRight
                        font.pixelSize: Tokens.fontBody
                        font.weight: tabChip.active ? Font.DemiBold : Font.Medium
                        color: tabChip.fgColor
                    }

                    // 状态圆点紧随标题文本右侧；连接中，或非当前标签有新输出时呼吸闪烁。
                    // 绿 = 已连接，黄 = 连接中，红 = 出错断开，灰 = 主动断开或正常退出。
                    Rectangle {
                        id: statusDot
                        objectName: "tabStatusDot"
                        Layout.alignment: Qt.AlignVCenter
                        Layout.preferredWidth: 8
                        Layout.preferredHeight: 8
                        radius: Tokens.radiusSmall
                        color: tabChip.connected
                            ? ((tabChip.active || tabChip.hasActivity)
                                ? tabsRoot.connectedActiveColor
                                : tabsRoot.connectedInactiveColor)
                            : (tabChip.connecting
                                ? tabsRoot.connectingColor
                                : (tabChip.lastError.length > 0 ? tabsRoot.failedColor : tabsRoot.idleColor))

                        ParallelAnimation {
                            running: (tabChip.connecting || (!tabChip.active && tabChip.hasActivity && tabChip.connected))
                                && statusDot.visible && tabsRoot.Window.window !== null
                                && tabsRoot.Window.visibility !== Window.Minimized
                                && tabsRoot.Window.visibility !== Window.Hidden
                                && tabChip.x + tabContentRow.x + statusDot.x + statusDot.width > tabListView.contentX
                                && tabChip.x + tabContentRow.x + statusDot.x < tabListView.contentX + tabListView.width
                            loops: Animation.Infinite
                            onRunningChanged: {
                                if (!running) {
                                    statusDot.opacity = 1.0;
                                    statusDot.scale = 1.0;
                                }
                            }

                            SequentialAnimation {
                                loops: Animation.Infinite
                                NumberAnimation {
                                    target: statusDot
                                    property: "opacity"
                                    from: 1.0
                                    to: 0.18
                                    duration: 700
                                    easing.type: Easing.InOutSine
                                }
                                NumberAnimation {
                                    target: statusDot
                                    property: "opacity"
                                    from: 0.18
                                    to: 1.0
                                    duration: 700
                                    easing.type: Easing.InOutSine
                                }
                            }

                            SequentialAnimation {
                                loops: Animation.Infinite
                                NumberAnimation {
                                    target: statusDot
                                    property: "scale"
                                    from: 1.0
                                    to: 1.1
                                    duration: 700
                                    easing.type: Easing.InOutSine
                                }
                                NumberAnimation {
                                    target: statusDot
                                    property: "scale"
                                    from: 1.1
                                    to: 1.0
                                    duration: 700
                                    easing.type: Easing.InOutSine
                                }
                            }
                        }
                    }

                    Item {
                        Layout.fillWidth: true
                    }

                    HusIconButton {
                        id: tabConnBtn
                        visible: tabChip.showReconnectBtn
                        Layout.alignment: Qt.AlignVCenter
                        Layout.preferredWidth: 20
                        Layout.preferredHeight: 20
                        leftPadding: 0
                        rightPadding: 0
                        topPadding: 0
                        bottomPadding: 0
                        focusPolicy: Qt.TabFocus
                        iconSource: HusIcon.ReloadOutlined
                        iconSize: 11
                        radiusBg.all: 10
                        type: HusButton.Type_Text
                        colorIcon: hovered ? tabsRoot.activeTextColor : tabChip.fgColor
                        colorBg: hovered ? tabsRoot.toolHoverColor : "transparent"
                        Accessible.name: qsTr("Reconnect")
                        onClicked: {
                            if (tabsRoot.workspaceController)
                                tabsRoot.workspaceController.reconnectPane(tabChip.paneId);
                        }
                        HusToolTip {
                            visible: tabConnBtn.hovered
                            text: qsTr("Reconnect")
                            position: HusToolTip.Position_Bottom
                        }
                    }

                    HusIconButton {
                        id: tabCloseBtn
                        Layout.alignment: Qt.AlignVCenter
                        Layout.preferredWidth: 20
                        Layout.preferredHeight: 20
                        leftPadding: 0
                        rightPadding: 0
                        topPadding: 0
                        bottomPadding: 0
                        // 关闭后台标签时活动窗格不变，鼠标点击不应抢走终端焦点。
                        focusPolicy: Qt.TabFocus
                        iconSource: HusIcon.CloseOutlined
                        iconSize: 10
                        radiusBg.all: 10
                        type: HusButton.Type_Text
                        colorIcon: hovered ? tabsRoot.closeHoverIcon : tabChip.fgColor
                        colorBg: hovered ? tabsRoot.closeHoverBg : "transparent"
                        Accessible.name: qsTr("Close")
                        onClicked: {
                            if (tabsRoot.workspaceController)
                                tabsRoot.workspaceController.closePane(tabChip.paneId);
                        }
                        HusToolTip {
                            visible: tabCloseBtn.hovered
                            text: qsTr("Close")
                            position: HusToolTip.Position_Bottom
                        }
                    }
                }
            }
        }

        // 左右滚动渐隐遮罩
        Rectangle {
            visible: tabListView.canScrollLeft
            anchors.left: parent.left
            anchors.top: parent.top
            anchors.bottom: parent.bottom
            width: 24
            gradient: Gradient {
                orientation: Gradient.Horizontal
                GradientStop { position: 0.0; color: tabsRoot.barColor }
                GradientStop { position: 1.0; color: "transparent" }
            }
        }

        Rectangle {
            visible: tabListView.canScrollRight
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.bottom: parent.bottom
            width: 24
            gradient: Gradient {
                orientation: Gradient.Horizontal
                GradientStop { position: 0.0; color: "transparent" }
                GradientStop { position: 1.0; color: tabsRoot.barColor }
            }
        }
    }

    // 紧随标签末尾的新建会话“+”按钮（溢出时固定在裁剪区域右缘）
    HusIconButton {
        id: newSessionBtn
        objectName: "titleBarNewSessionButton"
        anchors.left: tabStripHost.visible ? tabStripHost.right : parent.left
        anchors.leftMargin: tabStripHost.visible ? 4 : 0
        anchors.bottom: parent.bottom
        width: tabsRoot.tabHeight
        height: tabsRoot.tabHeight
        leftPadding: 0
        rightPadding: 0
        topPadding: 0
        bottomPadding: 0
        iconSource: HusIcon.PlusOutlined
        iconSize: 14
        radiusBg.all: Tokens.radiusSmall
        type: HusButton.Type_Text
        enabled: tabsRoot.actionsEnabled
        colorIcon: hovered ? tabsRoot.activeTextColor : tabsRoot.mutedTextColor
        colorBg: hovered ? tabsRoot.toolHoverColor : "transparent"
        Accessible.name: qsTr("New Session")
        onClicked: tabsRoot.newSessionClicked(newSessionBtn)
        HusToolTip {
            visible: newSessionBtn.hovered
            text: qsTr("New Session")
            position: HusToolTip.Position_Bottom
        }
    }
}
