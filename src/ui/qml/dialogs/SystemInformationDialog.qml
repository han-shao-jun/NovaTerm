pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import HuskarUI.Basic
import NovaTerm.App

// 1:1 复刻原 SystemInformationDialog：远端 Linux 详情卡片（Overview / CPU / GPU / CPU Usage / Memory / Swap / Network / Filesystems）。
Item {
    id: sysInfoOverlay
    objectName: "systemInformationDialog"

    property bool open: false
    property bool escapeShortcutEnabled: true
    property var controller: null

    signal closed()

    anchors.fill: parent
    visible: open
    focus: open
    z: 960

    onOpenChanged: {
        if (controller)
            controller.setSystemInfoVisible(open);
        if (open)
            forceActiveFocus();
        else
            closed();
    }

    Shortcut {
        sequences: [StandardKey.Cancel]
        enabled: sysInfoOverlay.escapeShortcutEnabled && sysInfoOverlay.open
        onActivated: sysInfoOverlay.open = false
    }

    readonly property var info: controller ? controller.systemInfo : ({})

    ModalFrame {
        cardWidth: Math.min(760, parent.width - 48)
        cardHeight: Math.min(600, parent.height - 48)
        onDismissRequested: sysInfoOverlay.open = false

        ColumnLayout {
            anchors.fill: parent
            spacing: 0

            RowLayout {
                Layout.fillWidth: true
                Layout.preferredHeight: 44
                Layout.leftMargin: 20
                Layout.rightMargin: 10

                HusText {
                    Layout.fillWidth: true
                    text: sysInfoOverlay.controller && sysInfoOverlay.controller.sessionLabel.length > 0
                        ? qsTr("System Information — %1").arg(sysInfoOverlay.controller.sessionLabel)
                        : qsTr("System Information")
                    elide: Text.ElideRight
                    font.pixelSize: Tokens.fontTitle
                    font.weight: Font.DemiBold
                }

                HusIconButton {
                    id: sysInfoCloseBtn
                    iconSource: HusIcon.CloseOutlined
                    iconSize: 13
                    type: HusButton.Type_Text
                    Accessible.name: qsTr("Close")
                    onClicked: sysInfoOverlay.open = false
                    HusToolTip {
                        visible: sysInfoCloseBtn.hovered
                        text: qsTr("Close")
                        position: HusToolTip.Position_Bottom
                    }
                }
            }

            Rectangle { Layout.fillWidth: true; Layout.preferredHeight: 1; color: HusTheme.Primary.colorBorderSecondary }

            Flickable {
                id: sysInfoFlick
                Layout.fillWidth: true
                Layout.fillHeight: true
                contentWidth: width
                contentHeight: cardsCol.implicitHeight + 28
                boundsBehavior: Flickable.StopAtBounds
                clip: true
                ScrollBar.vertical: HusScrollBar { policy: ScrollBar.AsNeeded }

                ColumnLayout {
                    id: cardsCol
                    width: sysInfoFlick.width - 28
                    x: 14
                    y: 14
                    spacing: 10

                    // Overview 卡片
                    Rectangle {
                        Layout.fillWidth: true
                        implicitHeight: ovCol.implicitHeight + 24
                        radius: Tokens.radiusCard
                        color: HusTheme.Primary.colorBgElevated
                        border.width: 1
                        border.color: HusTheme.Primary.colorBorderSecondary

                        ColumnLayout {
                            id: ovCol
                            anchors.fill: parent
                            anchors.margins: 12
                            spacing: 6

                            HusText { text: qsTr("Overview"); font.pixelSize: Tokens.fontEmphasis; font.weight: Font.DemiBold }
                            GridLayout {
                                Layout.fillWidth: true
                                columns: 2
                                columnSpacing: 12
                                rowSpacing: 4
                                readonly property var ov: sysInfoOverlay.info.overview || ({})

                                HusText { text: qsTr("OS"); color: HusTheme.Primary.colorTextSecondary }
                                HusText { Layout.fillWidth: true; text: parent.ov.os || "—"; wrapMode: Text.WordWrap }
                                HusText { text: qsTr("Kernel"); color: HusTheme.Primary.colorTextSecondary }
                                HusText { Layout.fillWidth: true; text: parent.ov.kernel || "—"; wrapMode: Text.WordWrap }
                                HusText { text: qsTr("Host"); color: HusTheme.Primary.colorTextSecondary }
                                HusText { Layout.fillWidth: true; text: parent.ov.host || "—" }
                                HusText { text: qsTr("IP"); color: HusTheme.Primary.colorTextSecondary }
                                HusText { Layout.fillWidth: true; text: parent.ov.ip || "—" }
                                HusText { text: qsTr("Architecture"); color: HusTheme.Primary.colorTextSecondary }
                                HusText { Layout.fillWidth: true; text: parent.ov.arch || "—" }
                                HusText { text: qsTr("Load Average"); color: HusTheme.Primary.colorTextSecondary }
                                HusText { Layout.fillWidth: true; text: parent.ov.load || "—" }
                                HusText { text: qsTr("Uptime"); color: HusTheme.Primary.colorTextSecondary }
                                HusText { Layout.fillWidth: true; text: parent.ov.uptime || "—" }
                            }
                        }
                    }

                    // CPU 卡片
                    Rectangle {
                        Layout.fillWidth: true
                        implicitHeight: cpuCol.implicitHeight + 24
                        radius: Tokens.radiusCard
                        color: HusTheme.Primary.colorBgElevated
                        border.width: 1
                        border.color: HusTheme.Primary.colorBorderSecondary

                        ColumnLayout {
                            id: cpuCol
                            anchors.fill: parent
                            anchors.margins: 12
                            spacing: 6
                            HusText { text: qsTr("CPU"); font.pixelSize: Tokens.fontEmphasis; font.weight: Font.DemiBold }
                            Repeater {
                                model: sysInfoOverlay.info.cpu || []
                                delegate: HusText {
                                    required property var modelData
                                    Layout.fillWidth: true
                                    wrapMode: Text.WordWrap
                                    font.pixelSize: Tokens.fontBody
                                    text: modelData.model + "  |  " + modelData.cores + " cores  |  " + modelData.frequency + "  |  Cache: " + modelData.cache
                                }
                            }
                            HusText {
                                visible: !(sysInfoOverlay.info.cpu && sysInfoOverlay.info.cpu.length > 0)
                                text: "—"
                                color: HusTheme.Primary.colorTextSecondary
                            }
                        }
                    }

                    // GPU 卡片
                    Rectangle {
                        Layout.fillWidth: true
                        implicitHeight: gpuCol.implicitHeight + 24
                        radius: Tokens.radiusCard
                        color: HusTheme.Primary.colorBgElevated
                        border.width: 1
                        border.color: HusTheme.Primary.colorBorderSecondary

                        ColumnLayout {
                            id: gpuCol
                            anchors.fill: parent
                            anchors.margins: 12
                            spacing: 6
                            HusText { text: qsTr("GPU"); font.pixelSize: Tokens.fontEmphasis; font.weight: Font.DemiBold }
                            Repeater {
                                model: sysInfoOverlay.info.gpu || []
                                delegate: HusText {
                                    required property var modelData
                                    Layout.fillWidth: true
                                    wrapMode: Text.WordWrap
                                    font.pixelSize: Tokens.fontBody
                                    text: modelData.name || "—"
                                }
                            }
                            HusText {
                                visible: !(sysInfoOverlay.info.gpu && sysInfoOverlay.info.gpu.length > 0)
                                text: "—"
                                color: HusTheme.Primary.colorTextSecondary
                            }
                        }
                    }

                    // CPU Usage 卡片
                    Rectangle {
                        Layout.fillWidth: true
                        implicitHeight: cpuUseCol.implicitHeight + 24
                        radius: Tokens.radiusCard
                        color: HusTheme.Primary.colorBgElevated
                        border.width: 1
                        border.color: HusTheme.Primary.colorBorderSecondary

                        ColumnLayout {
                            id: cpuUseCol
                            anchors.fill: parent
                            anchors.margins: 12
                            spacing: 6
                            HusText { text: qsTr("CPU Usage"); font.pixelSize: Tokens.fontEmphasis; font.weight: Font.DemiBold }
                            Repeater {
                                model: sysInfoOverlay.info.cpuUsage || []
                                delegate: HusText {
                                    required property var modelData
                                    Layout.fillWidth: true
                                    wrapMode: Text.WordWrap
                                    font.pixelSize: Tokens.fontBody
                                    text: qsTr("User %1  |  System %2  |  Nice %3  |  Idle %4  |  IOWait %5  |  IRQ %6")
                                        .arg(modelData.user).arg(modelData.system).arg(modelData.nice)
                                        .arg(modelData.idle).arg(modelData.iowait).arg(modelData.irq)
                                }
                            }
                            HusText {
                                visible: !(sysInfoOverlay.info.cpuUsage && sysInfoOverlay.info.cpuUsage.length > 0)
                                text: "—"
                                color: HusTheme.Primary.colorTextSecondary
                            }
                        }
                    }

                    // Memory & Swap 卡片
                    Rectangle {
                        Layout.fillWidth: true
                        implicitHeight: memCol.implicitHeight + 24
                        radius: Tokens.radiusCard
                        color: HusTheme.Primary.colorBgElevated
                        border.width: 1
                        border.color: HusTheme.Primary.colorBorderSecondary

                        ColumnLayout {
                            id: memCol
                            anchors.fill: parent
                            anchors.margins: 12
                            spacing: 6
                            HusText { text: qsTr("Memory & Swap"); font.pixelSize: Tokens.fontEmphasis; font.weight: Font.DemiBold }
                            Repeater {
                                model: sysInfoOverlay.info.memory || []
                                delegate: HusText {
                                    required property var modelData
                                    Layout.fillWidth: true
                                    wrapMode: Text.WordWrap
                                    font.pixelSize: Tokens.fontBody
                                    text: qsTr("Memory: Total %1  |  Used %2 (%3)  |  Available %4  |  Cache %5")
                                        .arg(modelData.total).arg(modelData.used).arg(modelData.percent)
                                        .arg(modelData.available).arg(modelData.cache)
                                }
                            }
                            Repeater {
                                model: sysInfoOverlay.info.swap || []
                                delegate: HusText {
                                    required property var modelData
                                    Layout.fillWidth: true
                                    wrapMode: Text.WordWrap
                                    font.pixelSize: Tokens.fontBody
                                    text: qsTr("Swap: Total %1  |  Used %2 (%3)  |  Free %4")
                                        .arg(modelData.total).arg(modelData.used).arg(modelData.percent)
                                        .arg(modelData.free)
                                }
                            }
                            HusText {
                                visible: !(sysInfoOverlay.info.memory && sysInfoOverlay.info.memory.length > 0)
                                    && !(sysInfoOverlay.info.swap && sysInfoOverlay.info.swap.length > 0)
                                text: "—"
                                color: HusTheme.Primary.colorTextSecondary
                            }
                        }
                    }

                    // Network 卡片
                    Rectangle {
                        Layout.fillWidth: true
                        implicitHeight: netCol.implicitHeight + 24
                        radius: Tokens.radiusCard
                        color: HusTheme.Primary.colorBgElevated
                        border.width: 1
                        border.color: HusTheme.Primary.colorBorderSecondary

                        ColumnLayout {
                            id: netCol
                            anchors.fill: parent
                            anchors.margins: 12
                            spacing: 6
                            HusText { text: qsTr("Network"); font.pixelSize: Tokens.fontEmphasis; font.weight: Font.DemiBold }
                            Repeater {
                                model: sysInfoOverlay.info.networks || []
                                delegate: RowLayout {
                                    id: netRow
                                    required property var modelData
                                    Layout.fillWidth: true
                                    spacing: 8
                                    HusText { Layout.fillWidth: true; text: netRow.modelData.name; elide: Text.ElideRight; font.pixelSize: Tokens.fontBody }
                                    HusIconText { iconSource: HusIcon.ArrowDownOutlined; iconSize: 11; colorIcon: HusTheme.Primary.colorTextSecondary }
                                    HusText { text: netRow.modelData.rx; font.pixelSize: Tokens.fontBody; color: HusTheme.Primary.colorTextSecondary }
                                    HusIconText { Layout.leftMargin: 4; iconSource: HusIcon.ArrowUpOutlined; iconSize: 11; colorIcon: HusTheme.Primary.colorTextSecondary }
                                    HusText { text: netRow.modelData.tx; font.pixelSize: Tokens.fontBody; color: HusTheme.Primary.colorTextSecondary }
                                }
                            }
                            HusText {
                                visible: !(sysInfoOverlay.info.networks && sysInfoOverlay.info.networks.length > 0)
                                text: "—"
                                color: HusTheme.Primary.colorTextSecondary
                            }
                        }
                    }

                    // Filesystems 卡片
                    Rectangle {
                        Layout.fillWidth: true
                        implicitHeight: fsCol.implicitHeight + 24
                        radius: Tokens.radiusCard
                        color: HusTheme.Primary.colorBgElevated
                        border.width: 1
                        border.color: HusTheme.Primary.colorBorderSecondary

                        ColumnLayout {
                            id: fsCol
                            anchors.fill: parent
                            anchors.margins: 12
                            spacing: 6
                            HusText { text: qsTr("Filesystems"); font.pixelSize: Tokens.fontEmphasis; font.weight: Font.DemiBold }
                            Repeater {
                                model: sysInfoOverlay.info.fileSystems || []
                                delegate: RowLayout {
                                    id: fsRow
                                    required property var modelData
                                    Layout.fillWidth: true
                                    spacing: 8
                                    HusText { Layout.fillWidth: true; text: fsRow.modelData.mount + " (" + fsRow.modelData.device + ")"; elide: Text.ElideRight; font.pixelSize: Tokens.fontBody }
                                    HusText { text: fsRow.modelData.usedPercent + "  (" + fsRow.modelData.available + " free / " + fsRow.modelData.size + ")"; font.pixelSize: Tokens.fontBody; color: HusTheme.Primary.colorTextSecondary }
                                }
                            }
                            HusText {
                                visible: !(sysInfoOverlay.info.fileSystems && sysInfoOverlay.info.fileSystems.length > 0)
                                text: "—"
                                color: HusTheme.Primary.colorTextSecondary
                            }
                        }
                    }
                }
            }
        }
    }
}
