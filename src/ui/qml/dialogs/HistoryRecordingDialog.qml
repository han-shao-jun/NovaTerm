pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts
import HuskarUI.Basic
import NovaTerm.App
import ".."

// 1:1 复刻原 HistoryRecordingPanel：隐私与共享提示卡片 + 当前终端与录制操作栏 + 录制目录表格 + 保留策略卡片 + AI 本地日志导入卡片。
Item {
    id: historyOverlay
    objectName: "historyRecordingDialog"

    property bool open: false
    property bool escapeShortcutEnabled: true
    property var controller: null
    // 按不可变 captureId 记住选中项；目录刷新会重置模型并可能重排，行号不可靠。
    property string selectedCaptureId: ""
    property bool selectedIsRecording: false

    signal closed()

    anchors.fill: parent
    visible: open
    focus: open
    z: 960

    onOpenChanged: {
        if (open) {
            forceActiveFocus();
            if (controller) {
                selectedCaptureId = "";
                selectedIsRecording = false;
                globalSpin.value = controller.globalLimitMiB;
                captureSpin.value = controller.captureLimitMiB;
                daysSpin.value = controller.retentionDays;
            }
        } else {
            closed();
        }
    }

    Shortcut {
        sequences: [StandardKey.Cancel]
        enabled: historyOverlay.escapeShortcutEnabled && historyOverlay.open
        onActivated: historyOverlay.open = false
    }

    ModalFrame {
        cardWidth: Math.min(920, parent.width - 40)
        cardHeight: Math.min(640, parent.height - 40)
        onDismissRequested: historyOverlay.open = false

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
                    text: qsTr("History recording")
                    font.pixelSize: Tokens.fontTitle
                    font.weight: Font.DemiBold
                }

                HusIconButton {
                    id: historyCloseBtn
                    objectName: "historyCloseButton"
                    iconSource: HusIcon.CloseOutlined
                    iconSize: 13
                    type: HusButton.Type_Text
                    Accessible.name: qsTr("Close")
                    onClicked: historyOverlay.open = false
                    HusToolTip {
                        visible: historyCloseBtn.hovered
                        text: qsTr("Close")
                        position: HusToolTip.Position_Bottom
                    }
                }
            }

            Rectangle { Layout.fillWidth: true; Layout.preferredHeight: 1; color: HusTheme.Primary.colorBorderSecondary }

            Flickable {
                id: historyFlick
                Layout.fillWidth: true
                Layout.fillHeight: true
                contentWidth: width
                contentHeight: Math.max(height, historyBodyCol.implicitHeight + 32)
                boundsBehavior: Flickable.StopAtBounds
                clip: true
                ScrollBar.vertical: HusScrollBar { policy: ScrollBar.AsNeeded }

                ColumnLayout {
                    id: historyBodyCol
                    width: historyFlick.width - 32
                    height: Math.max(historyFlick.height - 32, implicitHeight)
                    x: 16
                    y: 16
                    spacing: 12

                // 顶部隐私提示横幅
                Rectangle {
                    Layout.fillWidth: true
                    implicitHeight: bannerRow.implicitHeight + 18
                    radius: Tokens.radiusCard
                    color: HusTheme.Primary.colorInfoBg
                    border.width: 1
                    border.color: HusTheme.Primary.colorInfoBorder

                    RowLayout {
                        id: bannerRow
                        anchors.fill: parent
                        anchors.margins: 8
                        spacing: 8
                        HusIconText { iconSource: HusIcon.InfoCircleOutlined; iconSize: 15; colorIcon: HusTheme.Primary.colorInfo }
                        HusText {
                            Layout.fillWidth: true
                            wrapMode: Text.WordWrap
                            font.pixelSize: Tokens.fontBody
                            text: qsTr("Recording starts only when you choose Start. Enabling MCP access makes existing recordings readable and searchable by all AI connections. Remote output may contain passwords or other secrets; file transfers are omitted and marked as gaps.")
                        }
                    }
                }

                // 当前终端目标 + 4 操作按钮（窄窗自动折行，不裁剪按钮）
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 8

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8

                        HusIconText { iconSource: HusIcon.CodeOutlined; iconSize: 15; colorIcon: HusTheme.Primary.colorPrimary }
                        HusText {
                            Layout.fillWidth: true
                            text: historyOverlay.controller ? historyOverlay.controller.targetLabel : qsTr("Current terminal: none")
                            elide: Text.ElideRight
                            font.weight: Font.DemiBold
                            font.pixelSize: Tokens.fontEmphasis
                        }
                    }

                    Flow {
                        Layout.fillWidth: true
                        spacing: 8

                        HusButton {
                            type: HusButton.Type_Primary
                            text: qsTr("Start for current terminal")
                            enabled: historyOverlay.controller !== null && historyOverlay.controller.canStart
                            onClicked: if (historyOverlay.controller) historyOverlay.controller.startForCurrentTerminal()
                        }
                        HusButton {
                            text: qsTr("Stop selected")
                            enabled: historyOverlay.selectedCaptureId.length > 0 && historyOverlay.selectedIsRecording
                            onClicked: if (historyOverlay.controller) historyOverlay.controller.stopCapture(historyOverlay.selectedCaptureId)
                        }
                        HusButton {
                            text: qsTr("Keep / release selected")
                            enabled: historyOverlay.selectedCaptureId.length > 0
                            onClicked: if (historyOverlay.controller) historyOverlay.controller.toggleKeepCapture(historyOverlay.selectedCaptureId)
                        }
                        DangerButton {
                            text: qsTr("Delete selected")
                            enabled: historyOverlay.selectedCaptureId.length > 0 && !historyOverlay.selectedIsRecording
                            // 删除需经确认；确认结果到达后目录刷新会按 id 清理选中项。
                            onClicked: if (historyOverlay.controller) historyOverlay.controller.deleteCapture(historyOverlay.selectedCaptureId)
                        }
                    }
                }

                // 表头
                Rectangle {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 28
                    radius: Tokens.radiusSmall
                    color: HusTheme.Primary.colorFillQuaternary

                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 10
                        anchors.rightMargin: 10
                        spacing: 8
                        HusText { Layout.fillWidth: true; text: qsTr("Session"); font.pixelSize: Tokens.fontCaption; font.weight: Font.DemiBold }
                        HusText { Layout.preferredWidth: 110; text: qsTr("Status"); font.pixelSize: Tokens.fontCaption; font.weight: Font.DemiBold }
                        HusText { Layout.preferredWidth: 150; text: qsTr("Started"); font.pixelSize: Tokens.fontCaption; font.weight: Font.DemiBold }
                        HusText { Layout.preferredWidth: 90; text: qsTr("Size"); font.pixelSize: Tokens.fontCaption; font.weight: Font.DemiBold }
                        HusText { Layout.preferredWidth: 70; text: qsTr("Kept"); font.pixelSize: Tokens.fontCaption; font.weight: Font.DemiBold }
                    }
                }

                // 录制目录列表 + 空状态
                Item {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    Layout.minimumHeight: 120

                    ListView {
                        id: captureList
                        anchors.fill: parent
                        clip: true
                        spacing: 2
                        boundsBehavior: Flickable.StopAtBounds
                        ScrollBar.vertical: HusScrollBar { policy: ScrollBar.AsNeeded }
                        model: historyOverlay.controller ? historyOverlay.controller.capturesModel : null

                        Connections {
                            target: historyOverlay.controller ? historyOverlay.controller.capturesModel : null
                            function onModelReset() {
                                if (!historyOverlay.controller || historyOverlay.selectedCaptureId.length === 0)
                                    return;
                                if (!historyOverlay.controller.hasCapture(historyOverlay.selectedCaptureId)) {
                                    historyOverlay.selectedCaptureId = "";
                                    historyOverlay.selectedIsRecording = false;
                                }
                            }
                        }

                        delegate: Rectangle {
                            id: capRow
                            required property int index
                            required property string sessionName
                            required property string statusText
                            required property string startedText
                            required property string sizeText
                            required property string keptText
                            required property bool isRecording
                            required property string captureId

                            // 模型重置会重建委托，创建时同步选中行的录制状态。
                            Component.onCompleted: {
                                if (historyOverlay.selectedCaptureId === capRow.captureId)
                                    historyOverlay.selectedIsRecording = capRow.isRecording;
                            }
                            onIsRecordingChanged: {
                                if (historyOverlay.selectedCaptureId === capRow.captureId)
                                    historyOverlay.selectedIsRecording = capRow.isRecording;
                            }

                            width: captureList.width
                            height: 36
                            radius: Tokens.radiusSmall
                            color: historyOverlay.selectedCaptureId === capRow.captureId
                                ? HusTheme.Primary.colorPrimaryBg
                                : (capRow.index % 2 === 1 ? HusTheme.Primary.colorFillQuaternary : "transparent")
                            Behavior on color { ColorAnimation { duration: Tokens.durationFast } }

                            RowLayout {
                                anchors.fill: parent
                                anchors.leftMargin: 10
                                anchors.rightMargin: 10
                                spacing: 8
                                HusText { Layout.fillWidth: true; text: capRow.sessionName; elide: Text.ElideRight; font.pixelSize: Tokens.fontBody }
                                HusText { Layout.preferredWidth: 110; text: capRow.statusText; elide: Text.ElideRight; font.pixelSize: Tokens.fontBody }
                                HusText { Layout.preferredWidth: 150; text: capRow.startedText; elide: Text.ElideRight; font.pixelSize: Tokens.fontCaption; color: HusTheme.Primary.colorTextSecondary }
                                HusText { Layout.preferredWidth: 90; text: capRow.sizeText; font.pixelSize: Tokens.fontCaption }
                                HusText { Layout.preferredWidth: 70; text: capRow.keptText; font.pixelSize: Tokens.fontCaption }
                            }

                            MouseArea {
                                anchors.fill: parent
                                onClicked: {
                                    historyOverlay.selectedCaptureId = capRow.captureId;
                                    historyOverlay.selectedIsRecording = capRow.isRecording;
                                }
                            }
                        }
                    }

                    EmptyState {
                        anchors.centerIn: parent
                        visible: captureList.count === 0
                        iconSource: HusIcon.VideoCameraOutlined
                        title: qsTr("No recordings yet")
                        description: qsTr("Choose \"Start for current terminal\" to record its output for later search.")
                    }
                }

                HusText {
                    visible: historyOverlay.controller !== null && historyOverlay.controller.statusMessage.length > 0
                    Layout.fillWidth: true
                    text: historyOverlay.controller ? historyOverlay.controller.statusMessage : ""
                    font.pixelSize: Tokens.fontBody
                    color: HusTheme.Primary.colorTextSecondary
                }

                // 保留策略卡片
                Rectangle {
                    Layout.fillWidth: true
                    implicitHeight: retentionCol.implicitHeight + 22
                    radius: Tokens.radiusCard
                    color: HusTheme.Primary.colorBgElevated
                    border.width: 1
                    border.color: HusTheme.Primary.colorBorderSecondary

                    ColumnLayout {
                        id: retentionCol
                        anchors.fill: parent
                        anchors.margins: 12
                        spacing: 8

                        RowLayout {
                            spacing: 8
                            HusIconText { iconSource: HusIcon.DatabaseOutlined; iconSize: 14; colorIcon: HusTheme.Primary.colorPrimary }
                            HusText { text: qsTr("Retention limits"); font.pixelSize: Tokens.fontEmphasis; font.weight: Font.DemiBold }
                        }

                        Flow {
                            Layout.fillWidth: true
                            spacing: 10

                            Row {
                                spacing: 6
                                HusText { anchors.verticalCenter: parent.verticalCenter; text: qsTr("Total (MiB)"); font.pixelSize: Tokens.fontBody }
                                HusInputInteger { id: globalSpin; width: 104; min: 1; max: 65536; value: 512 }
                            }
                            Row {
                                spacing: 6
                                HusText { anchors.verticalCenter: parent.verticalCenter; text: qsTr("Per capture (MiB)"); font.pixelSize: Tokens.fontBody }
                                HusInputInteger { id: captureSpin; width: 96; min: 1; max: 16384; value: 64 }
                            }
                            Row {
                                spacing: 6
                                HusText { anchors.verticalCenter: parent.verticalCenter; text: qsTr("Days"); font.pixelSize: Tokens.fontBody }
                                HusInputInteger { id: daysSpin; width: 82; min: 1; max: 365; value: 7 }
                            }
                            HusButton {
                                text: qsTr("Apply retention limits")
                                onClicked: if (historyOverlay.controller) historyOverlay.controller.applyRetentionLimits(globalSpin.value, captureSpin.value, daysSpin.value)
                            }
                        }
                    }
                }

                // AI 共享与本地日志导入卡片（MCP 开启时可见）
                Rectangle {
                    visible: historyOverlay.controller !== null && historyOverlay.controller.sharingVisible
                    Layout.fillWidth: true
                    implicitHeight: shareCol.implicitHeight + 20
                    radius: Tokens.radiusCard
                    color: HusTheme.Primary.colorBgElevated
                    border.width: 1
                    border.color: HusTheme.Primary.colorBorderSecondary

                    ColumnLayout {
                        id: shareCol
                        anchors.fill: parent
                        anchors.margins: 10
                        spacing: 6

                        RowLayout {
                            spacing: 8
                            HusIconText { iconSource: HusIcon.RobotOutlined; iconSize: 14; colorIcon: HusTheme.Primary.colorPrimary }
                            HusText { text: qsTr("AI access & local log import"); font.pixelSize: Tokens.fontEmphasis; font.weight: Font.DemiBold }
                        }

                        Flow {
                            Layout.fillWidth: true
                            spacing: 8
                            HusButton {
                                text: qsTr("Import local log file…")
                                onClicked: if (historyOverlay.controller && historyOverlay.controller.beginLogImport())
                                    importLogDialog.open()
                            }
                            HusButton { text: qsTr("Clear imported files"); onClicked: if (historyOverlay.controller) historyOverlay.controller.clearImportedFiles() }
                        }
                        HusText {
                            visible: historyOverlay.controller !== null && historyOverlay.controller.shareStatus.length > 0
                            Layout.fillWidth: true
                            text: historyOverlay.controller ? historyOverlay.controller.shareStatus : ""
                            wrapMode: Text.WordWrap
                            font.pixelSize: Tokens.fontBody
                            color: HusTheme.Primary.colorTextSecondary
                        }
                    }
                }
            }
            }
        }
    }

    FileDialog {
        id: importLogDialog
        title: qsTr("Import a local log (up to 16 MiB)")
        onAccepted: if (historyOverlay.controller) historyOverlay.controller.importLocalLogUrl(selectedFile)
        onRejected: if (historyOverlay.controller) historyOverlay.controller.importLocalLogUrl("")
    }
}
