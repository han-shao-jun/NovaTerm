pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import HuskarUI.Basic
import NovaTerm.App

// 1:1 复刻原 SystemMonitorPanel：停靠标题栏 + 状态行 + CPU/内存/交换分区 28px 占用条 + 详情按钮 + 分隔线 + 网络图例/网卡选择 + 88px 双序列柱状图。
Rectangle {
    id: monitorRoot
    objectName: "systemMonitorPane"

    property var controller: null
    property string dockArea: "right"
    property bool collapsed: false
    signal dragStarted(real sceneX, real sceneY)
    signal dragMoved(real sceneX, real sceneY)
    signal dragFinished(real sceneX, real sceneY)
    signal toggleCollapseRequested()
    signal closeRequested()
    signal systemInfoRequested()

    color: HusTheme.Primary.colorBgContainer
    border.width: 1
    border.color: HusTheme.Primary.colorBorderSecondary

    Connections {
        target: monitorRoot.controller
        function onMetricsChanged() {
            trafficCanvas.requestPaint();
        }
    }

    Connections {
        target: HusTheme
        function onIsDarkChanged() {
            trafficCanvas.requestPaint();
        }
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        // 停靠面板标题栏（抓手 + 标题拖动停靠 + 折叠 + 关闭）
        DockPanelHeader {
            Layout.fillWidth: true
            Layout.preferredHeight: 32
            title: monitorRoot.controller && monitorRoot.controller.sessionLabel.length > 0
                ? (qsTr("System resources") + " — " + monitorRoot.controller.sessionLabel)
                : qsTr("System resources")
            dockArea: monitorRoot.dockArea
            collapsed: monitorRoot.collapsed
            dragHandleObjectName: "monitorDragHandle"
            collapseButtonObjectName: "monitorCollapseButton"
            closeButtonObjectName: "monitorCloseButton"
            onDragStarted: function(sx, sy) { monitorRoot.dragStarted(sx, sy); }
            onDragMoved: function(sx, sy) { monitorRoot.dragMoved(sx, sy); }
            onDragFinished: function(sx, sy) { monitorRoot.dragFinished(sx, sy); }
            onToggleCollapseRequested: monitorRoot.toggleCollapseRequested()
            onCloseRequested: monitorRoot.closeRequested()
        }

        Rectangle {
            visible: !monitorRoot.collapsed
            Layout.fillWidth: true
            Layout.preferredHeight: 1
            color: HusTheme.Primary.colorBorderSecondary
        }

        Flickable {
            id: monitorFlick
            visible: !monitorRoot.collapsed
            Layout.fillWidth: true
            Layout.fillHeight: true
            contentWidth: width
            contentHeight: monitorCol.implicitHeight + 20
            boundsBehavior: Flickable.StopAtBounds
            clip: true
            ScrollBar.vertical: HusScrollBar { policy: ScrollBar.AsNeeded }

            ColumnLayout {
                id: monitorCol
                width: monitorFlick.width - 20
                x: 10
                y: 10
                spacing: 10

                // 状态行
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 6
                    HusIconText {
                        iconSource: HusIcon.DashboardOutlined
                        iconSize: 13
                        colorIcon: monitorRoot.controller && monitorRoot.controller.connected
                            ? HusTheme.Primary.colorPrimary
                            : HusTheme.Primary.colorTextSecondary
                    }
                    HusText {
                        Layout.fillWidth: true
                        text: monitorRoot.controller
                            ? monitorRoot.controller.statusMessage
                            : qsTr("Select an SSH session to monitor system resources.")
                        wrapMode: Text.WordWrap
                        font.pixelSize: Tokens.fontBody
                        color: HusTheme.Primary.colorTextSecondary
                    }
                }

                // CPU / 内存 / 交换分区 3 行网格（每条 28px 高）
                GridLayout {
                    Layout.fillWidth: true
                    columns: 3
                    columnSpacing: 8
                    rowSpacing: 4

                    // CPU
                    HusText { text: qsTr("CPU"); font.pixelSize: Tokens.fontEmphasis }
                    Rectangle {
                        Layout.fillWidth: true
                        Layout.minimumWidth: 72
                        Layout.preferredHeight: 28
                        radius: Tokens.radiusControl
                        color: HusTheme.Primary.colorFillSecondary
                        clip: true

                        Rectangle {
                            height: parent.height
                            width: monitorRoot.controller && monitorRoot.controller.connected
                                ? parent.width * (monitorRoot.controller.cpuPercent / 100.0)
                                : 0
                            radius: Tokens.radiusControl
                            color: Qt.alpha(HusTheme.Primary.colorPrimary, HusTheme.isDark ? 0.36 : 0.24)
                            border.width: width > 0 ? 1 : 0
                            border.color: Qt.alpha(HusTheme.Primary.colorPrimary, 0.72)
                        }
                        HusText {
                            anchors.verticalCenter: parent.verticalCenter
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.leftMargin: 10
                            anchors.rightMargin: 6
                            elide: Text.ElideRight
                            text: monitorRoot.controller ? monitorRoot.controller.cpuText : "—"
                            font.pixelSize: Tokens.fontCaption
                            font.weight: Font.DemiBold
                        }
                    }
                    HusIconButton {
                        id: sysInfoBtn
                        objectName: "systemInfoButton"
                        Layout.preferredWidth: 28
                        Layout.preferredHeight: 28
                        iconSource: HusIcon.InfoCircleOutlined
                        iconSize: 14
                        type: HusButton.Type_Text
                        enabled: monitorRoot.controller !== null && monitorRoot.controller.connected
                        Accessible.name: qsTr("System Information")
                        onClicked: monitorRoot.systemInfoRequested()
                        HusToolTip {
                            visible: sysInfoBtn.hovered
                            text: qsTr("System Information")
                            position: HusToolTip.Position_Left
                        }
                    }

                    // Memory
                    HusText { text: qsTr("Memory"); font.pixelSize: Tokens.fontEmphasis }
                    Rectangle {
                        Layout.fillWidth: true
                        Layout.minimumWidth: 72
                        Layout.preferredHeight: 28
                        radius: Tokens.radiusControl
                        color: HusTheme.Primary.colorFillSecondary
                        clip: true

                        Rectangle {
                            height: parent.height
                            width: monitorRoot.controller && monitorRoot.controller.connected
                                ? parent.width * (monitorRoot.controller.memoryPercent / 100.0)
                                : 0
                            radius: Tokens.radiusControl
                            color: Qt.alpha(HusTheme.Primary.colorPrimaryHover, HusTheme.isDark ? 0.36 : 0.24)
                            border.width: width > 0 ? 1 : 0
                            border.color: Qt.alpha(HusTheme.Primary.colorPrimaryHover, 0.72)
                        }
                        HusText {
                            anchors.verticalCenter: parent.verticalCenter
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.leftMargin: 10
                            anchors.rightMargin: 6
                            elide: Text.ElideRight
                            text: monitorRoot.controller ? monitorRoot.controller.memoryText : "—"
                            font.pixelSize: Tokens.fontCaption
                            font.weight: Font.DemiBold
                        }
                    }
                    HusText {
                        Layout.alignment: Qt.AlignRight | Qt.AlignVCenter
                        Layout.maximumWidth: 96
                        elide: Text.ElideRight
                        text: monitorRoot.controller ? monitorRoot.controller.memoryDetail : "—"
                        font.pixelSize: Tokens.fontCaption
                        color: HusTheme.Primary.colorTextSecondary
                    }

                    // Swap
                    HusText { text: qsTr("Swap"); font.pixelSize: Tokens.fontEmphasis }
                    Rectangle {
                        Layout.fillWidth: true
                        Layout.minimumWidth: 72
                        Layout.preferredHeight: 28
                        radius: Tokens.radiusControl
                        color: HusTheme.Primary.colorFillSecondary
                        clip: true

                        Rectangle {
                            height: parent.height
                            width: monitorRoot.controller && monitorRoot.controller.connected
                                ? parent.width * (monitorRoot.controller.swapPercent / 100.0)
                                : 0
                            radius: Tokens.radiusControl
                            color: Qt.alpha(HusTheme.Primary.colorPrimaryActive, HusTheme.isDark ? 0.36 : 0.24)
                            border.width: width > 0 ? 1 : 0
                            border.color: Qt.alpha(HusTheme.Primary.colorPrimaryActive, 0.72)
                        }
                        HusText {
                            anchors.verticalCenter: parent.verticalCenter
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.leftMargin: 10
                            anchors.rightMargin: 6
                            elide: Text.ElideRight
                            text: monitorRoot.controller ? monitorRoot.controller.swapText : "—"
                            font.pixelSize: Tokens.fontCaption
                            font.weight: Font.DemiBold
                        }
                    }
                    HusText {
                        Layout.alignment: Qt.AlignRight | Qt.AlignVCenter
                        Layout.maximumWidth: 96
                        elide: Text.ElideRight
                        text: monitorRoot.controller ? monitorRoot.controller.swapDetail : "—"
                        font.pixelSize: Tokens.fontCaption
                        color: HusTheme.Primary.colorTextSecondary
                    }
                }

                Rectangle {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 1
                    color: HusTheme.Primary.colorBorderSecondary
                }

                // 网络图例与网卡选择器（窄面板下自动省略速率文案，不挤压网卡下拉框）
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 6

                    Flow {
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        spacing: 6

                        Repeater {
                            // 下行 / 上行速率：方向用图标表示，避免 Unicode 箭头随字体回退走样
                            model: [
                                { icon: HusIcon.ArrowDownOutlined, rate: monitorRoot.controller ? monitorRoot.controller.rxRateText : "—", color: HusTheme.Primary.colorPrimary, name: qsTr("Download") },
                                { icon: HusIcon.ArrowUpOutlined, rate: monitorRoot.controller ? monitorRoot.controller.txRateText : "—", color: HusTheme.Primary.colorPrimaryActive, name: qsTr("Upload") }
                            ]
                            delegate: Row {
                                id: rateRow
                                required property var modelData
                                spacing: 2
                                Accessible.name: rateRow.modelData.name + " " + rateRow.modelData.rate
                                HusIconText {
                                    anchors.verticalCenter: parent.verticalCenter
                                    iconSource: rateRow.modelData.icon
                                    iconSize: 10
                                    colorIcon: rateRow.modelData.color
                                }
                                HusText {
                                    text: rateRow.modelData.rate
                                    font.pixelSize: Tokens.fontCaption
                                    color: rateRow.modelData.color
                                }
                            }
                        }
                    }

                    HusSelect {
                        id: ifaceSelect
                        Layout.preferredWidth: 96
                        Layout.preferredHeight: 28
                        clearEnabled: false
                        placeholderText: "—"
                        enabled: monitorRoot.controller !== null && monitorRoot.controller.interfaces.length > 0
                        model: {
                            if (!monitorRoot.controller) return [];
                            const list = monitorRoot.controller.interfaces;
                            const out = [];
                            for (let i = 0; i < list.length; ++i)
                                out.push({ label: list[i], value: list[i] });
                            return out;
                        }
                        function syncSelectedIndex() {
                            if (!monitorRoot.controller) {
                                currentIndex = -1;
                                return;
                            }
                            currentIndex = monitorRoot.controller.interfaces.indexOf(monitorRoot.controller.selectedInterface);
                        }
                        onModelChanged: syncSelectedIndex()
                        Binding on currentIndex {
                            value: {
                                if (!monitorRoot.controller) return -1;
                                return monitorRoot.controller.interfaces.indexOf(monitorRoot.controller.selectedInterface);
                            }
                        }
                        onActivated: function(idx) {
                            if (monitorRoot.controller && idx >= 0)
                                monitorRoot.controller.selectedInterface = monitorRoot.controller.interfaces[idx];
                        }
                    }
                }

                // 88px 双序列网络速率柱状图
                Rectangle {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 88
                    radius: Tokens.radiusControl
                    color: HusTheme.Primary.colorFillQuaternary
                    border.width: 1
                    border.color: HusTheme.Primary.colorBorderSecondary

                    Canvas {
                        id: trafficCanvas
                        anchors.fill: parent
                        anchors.margins: 4
                        onPaint: {
                            const ctx = getContext("2d");
                            ctx.clearRect(0, 0, width, height);
                            const samples = monitorRoot.controller ? monitorRoot.controller.trafficSamples : [];
                            if (!samples || samples.length === 0)
                                return;
                            let maxVal = 1024.0;
                            for (let i = 0; i < samples.length; ++i) {
                                maxVal = Math.max(maxVal, samples[i].rx, samples[i].tx);
                            }
                            const n = samples.length;
                            const step = width / Math.max(1, Math.min(64, n));
                            const rxColor = HusTheme.Primary.colorPrimary;
                            const txColor = HusTheme.Primary.colorPrimaryActive;
                            for (let i = 0; i < n; ++i) {
                                const x = width - (n - i) * step;
                                const rxH = (samples[i].rx / maxVal) * (height - 4);
                                const txH = (samples[i].tx / maxVal) * (height - 4);
                                ctx.fillStyle = rxColor;
                                ctx.fillRect(x, height - rxH, Math.max(1.5, step * 0.45), rxH);
                                ctx.fillStyle = txColor;
                                ctx.fillRect(x + step * 0.48, height - txH, Math.max(1.5, step * 0.45), txH);
                            }
                        }
                    }

                    HusText {
                        anchors.centerIn: parent
                        visible: !monitorRoot.controller || monitorRoot.controller.trafficSamples.length === 0
                        text: "—"
                        font.pixelSize: Tokens.fontBody
                        color: HusTheme.Primary.colorTextSecondary
                    }
                }

                Item { Layout.fillHeight: true }
            }
        }

        Item {
            visible: monitorRoot.collapsed
            Layout.fillWidth: true
            Layout.fillHeight: true
        }
    }
}
