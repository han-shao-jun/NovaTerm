pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts
import HuskarUI.Basic
import NovaTerm.App

// 1:1 复刻原 SerialTransferPanel：串口标签激活时自动替换 SFTP 停靠面板。
// 严格保持 §2.1：“在设备上执行 rz”默认关闭，仅 ZMODEM 发送时可选。
Rectangle {
    id: serialPaneRoot
    objectName: "serialTransferPane"

    property var bridge: null
    property string dockArea: "left"
    property bool collapsed: false
    property bool dockable: true
    signal dragStarted(real sceneX, real sceneY)
    signal dragMoved(real sceneX, real sceneY)
    signal dragFinished(real sceneX, real sceneY)
    signal toggleCollapseRequested()
    signal closeRequested()
    signal openWindowRequested()

    color: serialPaneRoot.dockable ? HusTheme.Primary.colorBgContainer : "transparent"
    border.width: serialPaneRoot.dockable ? 1 : 0
    border.color: HusTheme.Primary.colorBorderSecondary

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        // 停靠面板标题栏（抓手 + 标题拖动停靠 + 折叠 + 关闭）
        DockPanelHeader {
            Layout.fillWidth: true
            Layout.preferredHeight: 32
            title: serialPaneRoot.bridge && serialPaneRoot.bridge.sessionLabel.length > 0
                ? (qsTr("Serial file transfer") + " — " + serialPaneRoot.bridge.sessionLabel)
                : qsTr("Serial file transfer")
            dockArea: serialPaneRoot.dockArea
            collapsed: serialPaneRoot.collapsed
            dockable: serialPaneRoot.dockable
            dragHandleObjectName: "serialDragHandle"
            collapseButtonObjectName: "serialCollapseButton"
            closeButtonObjectName: "serialCloseButton"
            onDragStarted: function(sx, sy) { serialPaneRoot.dragStarted(sx, sy); }
            onDragMoved: function(sx, sy) { serialPaneRoot.dragMoved(sx, sy); }
            onDragFinished: function(sx, sy) { serialPaneRoot.dragFinished(sx, sy); }
            onToggleCollapseRequested: serialPaneRoot.toggleCollapseRequested()
            onCloseRequested: serialPaneRoot.closeRequested()
        }

        Rectangle {
            visible: !serialPaneRoot.collapsed
            Layout.fillWidth: true
            Layout.preferredHeight: 1
            color: HusTheme.Primary.colorBorderSecondary
        }

        Flickable {
            id: serialFlick
            visible: !serialPaneRoot.collapsed
            Layout.fillWidth: true
            Layout.fillHeight: true
            contentWidth: width
            contentHeight: cardBox.implicitHeight + 20
            boundsBehavior: Flickable.StopAtBounds
            clip: true
            ScrollBar.vertical: HusScrollBar { policy: ScrollBar.AsNeeded }

            Rectangle {
                id: cardBox
                width: serialFlick.width - 20
                x: 10
                y: 10
                implicitHeight: cardColumn.implicitHeight + 24
                radius: Tokens.radiusCard
                color: HusTheme.Primary.colorBgElevated
                border.width: 1
                border.color: HusTheme.Primary.colorBorderSecondary

                ColumnLayout {
                    id: cardColumn
                    anchors.fill: parent
                    anchors.margins: 12
                    spacing: 10

                    // 协议选择
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        HusText { text: qsTr("Protocol"); Layout.preferredWidth: 64; font.pixelSize: Tokens.fontBody }
                        HusSelect {
                            id: protocolSelect
                            objectName: "serialTransferProtocol"
                            Layout.fillWidth: true
                            clearEnabled: false
                            enabled: serialPaneRoot.bridge !== null && !serialPaneRoot.bridge.active
                            model: {
                                if (!serialPaneRoot.bridge) return [];
                                const list = serialPaneRoot.bridge.protocolNames;
                                const out = [];
                                for (let i = 0; i < list.length; ++i)
                                    out.push({ label: list[i], value: i });
                                return out;
                            }
                            onModelChanged: {
                                currentIndex = serialPaneRoot.bridge ? serialPaneRoot.bridge.protocolIndex : 4;
                            }
                            Binding on currentIndex {
                                value: serialPaneRoot.bridge ? serialPaneRoot.bridge.protocolIndex : 4
                            }
                            onActivated: function(idx) {
                                if (serialPaneRoot.bridge)
                                    serialPaneRoot.bridge.protocolIndex = idx;
                            }
                        }
                    }

                    // 方向单选（发送 / 接收）
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8
                        HusText { text: qsTr("Direction"); Layout.preferredWidth: 64; font.pixelSize: Tokens.fontBody }
                        HusRadio {
                            objectName: "serialSendRadio"
                            text: qsTr("Send")
                            Binding on checked { value: serialPaneRoot.bridge ? serialPaneRoot.bridge.isSend : true }
                            enabled: serialPaneRoot.bridge !== null && !serialPaneRoot.bridge.active
                            onClicked: if (serialPaneRoot.bridge) serialPaneRoot.bridge.isSend = true
                        }
                        HusRadio {
                            objectName: "serialReceiveRadio"
                            text: qsTr("Receive")
                            Binding on checked { value: serialPaneRoot.bridge ? !serialPaneRoot.bridge.isSend : false }
                            enabled: serialPaneRoot.bridge !== null && !serialPaneRoot.bridge.active
                            onClicked: if (serialPaneRoot.bridge) serialPaneRoot.bridge.isSend = false
                        }
                    }

                    // 文件/目标路径 + 浏览按钮
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 6
                        HusText {
                            text: (serialPaneRoot.bridge && serialPaneRoot.bridge.isSend) ? qsTr("File") : qsTr("Save to")
                            Layout.preferredWidth: 64
                            font.pixelSize: Tokens.fontBody
                        }
                        HusInput {
                            Layout.fillWidth: true
                            Layout.preferredHeight: 30
                            enabled: serialPaneRoot.bridge !== null && !serialPaneRoot.bridge.active
                            Binding on text { value: serialPaneRoot.bridge ? serialPaneRoot.bridge.pathDisplay : "" }
                            onTextEdited: if (serialPaneRoot.bridge) serialPaneRoot.bridge.pathDisplay = text
                        }
                        HusIconButton {
                            id: serialBrowseBtn
                            Layout.preferredWidth: 30
                            Layout.preferredHeight: 30
                            iconSource: HusIcon.FolderOpenOutlined
                            iconSize: 14
                            enabled: serialPaneRoot.bridge !== null && !serialPaneRoot.bridge.active
                            Accessible.name: qsTr("Browse...")
                            onClicked: {
                                if (!serialPaneRoot.bridge)
                                    return;
                                if (serialPaneRoot.bridge.isSend) {
                                    sendFileDialog.fileMode = serialPaneRoot.bridge.isXmodem
                                        ? FileDialog.OpenFile : FileDialog.OpenFiles;
                                    sendFileDialog.open();
                                } else if (serialPaneRoot.bridge.isXmodem) {
                                    receiveFileDialog.open();
                                } else {
                                    receiveFolderDialog.open();
                                }
                            }
                            HusToolTip {
                                visible: serialBrowseBtn.hovered
                                text: qsTr("Browse...")
                                position: HusToolTip.Position_Top
                            }
                        }
                    }

                    // XMODEM 接收已知长度（仅 XMODEM 接收时可见）
                    RowLayout {
                        visible: serialPaneRoot.bridge !== null && !serialPaneRoot.bridge.isSend && serialPaneRoot.bridge.isXmodem
                        Layout.fillWidth: true
                        spacing: 8
                        HusText { text: qsTr("Exact size"); Layout.preferredWidth: 64; font.pixelSize: Tokens.fontBody }
                        HusInput {
                            Layout.fillWidth: true
                            Layout.preferredHeight: 30
                            placeholderText: qsTr("Optional bytes")
                            enabled: serialPaneRoot.bridge !== null && !serialPaneRoot.bridge.active
                            Binding on text { value: serialPaneRoot.bridge ? serialPaneRoot.bridge.expectedSize : "" }
                            onTextEdited: if (serialPaneRoot.bridge) serialPaneRoot.bridge.expectedSize = text
                        }
                    }

                    // 在设备上执行 rz（§2.1 硬约束：默认未勾选，仅 ZMODEM 发送时显示）
                    HusCheckBox {
                        objectName: "serialStartRemoteRzCheck"
                        visible: serialPaneRoot.bridge !== null && serialPaneRoot.bridge.canStartRemoteRz
                        text: qsTr("Execute rz on device")
                        Binding on checked { value: serialPaneRoot.bridge ? serialPaneRoot.bridge.startRemoteRz : false }
                        enabled: serialPaneRoot.bridge !== null && !serialPaneRoot.bridge.active
                        onToggled: if (serialPaneRoot.bridge) serialPaneRoot.bridge.startRemoteRz = checked
                    }

                    HusText {
                        visible: serialPaneRoot.bridge !== null && serialPaneRoot.bridge.hintText.length > 0
                        Layout.fillWidth: true
                        text: serialPaneRoot.bridge ? serialPaneRoot.bridge.hintText : ""
                        wrapMode: Text.WordWrap
                        font.pixelSize: Tokens.fontCaption
                        color: HusTheme.Primary.colorWarning
                    }

                    // 操作按钮行：开始 / 取消 + 独立窗口按钮
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 6

                        HusButton {
                            visible: !serialPaneRoot.bridge || !serialPaneRoot.bridge.active
                            Layout.fillWidth: true
                            type: HusButton.Type_Primary
                            text: qsTr("Start")
                            enabled: serialPaneRoot.bridge !== null && serialPaneRoot.bridge.available
                            onClicked: if (serialPaneRoot.bridge) serialPaneRoot.bridge.startTransfer()
                        }

                        HusButton {
                            visible: serialPaneRoot.bridge !== null && serialPaneRoot.bridge.active
                            Layout.fillWidth: true
                            text: qsTr("Cancel")
                            onClicked: if (serialPaneRoot.bridge) serialPaneRoot.bridge.cancelTransfer()
                        }

                        HusIconButton {
                            id: openWindowBtn
                            visible: serialPaneRoot.dockable
                            Layout.preferredWidth: 32
                            Layout.preferredHeight: 32
                            iconSource: HusIcon.ExportOutlined
                            iconSize: 13
                            Accessible.name: qsTr("Open in window")
                            onClicked: serialPaneRoot.openWindowRequested()
                            HusToolTip {
                                visible: openWindowBtn.hovered
                                text: qsTr("Open in window")
                                position: HusToolTip.Position_Top
                            }
                        }
                    }

                    HusText {
                        Layout.fillWidth: true
                        text: serialPaneRoot.bridge ? serialPaneRoot.bridge.statusText : ""
                        wrapMode: Text.WordWrap
                        font.pixelSize: Tokens.fontBody
                    }

                    // 8px 进度条（不定进度时平滑往复动画）
                    Rectangle {
                        id: serialProgressTrack
                        visible: serialPaneRoot.bridge !== null && (serialPaneRoot.bridge.active || serialPaneRoot.bridge.progress > 0)
                        Layout.fillWidth: true
                        Layout.preferredHeight: 8
                        radius: Tokens.radiusSmall
                        color: HusTheme.Primary.colorFillSecondary
                        clip: true

                        readonly property bool isIndeterminate: serialPaneRoot.bridge !== null && serialPaneRoot.bridge.indeterminate
                        onIsIndeterminateChanged: {
                            if (!isIndeterminate)
                                serialProgressBar.x = 0;
                        }

                        Rectangle {
                            id: serialProgressBar
                            height: parent.height
                            width: serialProgressTrack.isIndeterminate
                                ? parent.width * 0.35
                                : parent.width * (serialPaneRoot.bridge ? serialPaneRoot.bridge.progress : 0)
                            radius: Tokens.radiusSmall
                            color: HusTheme.Primary.colorPrimary

                            SequentialAnimation on x {
                                running: serialProgressTrack.visible && serialProgressTrack.isIndeterminate && !serialPaneRoot.collapsed
                                loops: Animation.Infinite
                                onRunningChanged: {
                                    if (!running)
                                        serialProgressBar.x = 0;
                                }
                                NumberAnimation {
                                    from: 0
                                    to: Math.max(0, serialProgressTrack.width - serialProgressBar.width)
                                    duration: 900
                                    easing.type: Easing.InOutQuad
                                }
                                NumberAnimation {
                                    from: Math.max(0, serialProgressTrack.width - serialProgressBar.width)
                                    to: 0
                                    duration: 900
                                    easing.type: Easing.InOutQuad
                                }
                            }
                        }
                    }

                    HusText {
                        visible: serialPaneRoot.bridge !== null && serialPaneRoot.bridge.detailsText.length > 0
                        Layout.fillWidth: true
                        text: serialPaneRoot.bridge ? serialPaneRoot.bridge.detailsText : ""
                        wrapMode: Text.WordWrap
                        font.pixelSize: Tokens.fontCaption
                        color: HusTheme.Primary.colorTextSecondary
                    }
                }
            }
        }

        Item {
            visible: serialPaneRoot.collapsed
            Layout.fillWidth: true
            Layout.fillHeight: true
        }
    }

    FileDialog {
        id: sendFileDialog
        title: qsTr("Choose file(s) to send")
        onAccepted: if (serialPaneRoot.bridge) serialPaneRoot.bridge.setSelectedFileUrls(selectedFiles)
    }

    FileDialog {
        id: receiveFileDialog
        title: qsTr("Choose destination file")
        fileMode: FileDialog.SaveFile
        onAccepted: if (serialPaneRoot.bridge) serialPaneRoot.bridge.setDestinationUrl(selectedFile)
    }

    FolderDialog {
        id: receiveFolderDialog
        title: qsTr("Choose destination directory")
        onAccepted: if (serialPaneRoot.bridge) serialPaneRoot.bridge.setDestinationUrl(selectedFolder)
    }
}
