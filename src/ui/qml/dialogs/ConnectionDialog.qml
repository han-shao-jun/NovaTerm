pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import HuskarUI.Basic
import NovaTerm.App
import ".."

// 1:1 复刻原 SessionPage：左侧竖向 4 协议选项卡（Local Shell / SSH / Serial Port / Telnet）+
// 右侧分组卡片表单（含 SSH 显隐密码、Serial 可折叠 MCP 抽屉、Telnet 明文警告）+ 底部固定 Cancel / Confirm。
Item {
    id: dialogOverlay
    objectName: "connectionDialog"

    property bool open: false
    property bool escapeShortcutEnabled: true
    property int protocolIndex: 0 // 0=LocalShell, 1=SSH, 2=Serial, 3=Telnet
    property string editingSessionId: ""
    property string editingPaneId: ""
    readonly property bool editing: editingSessionId.length > 0 || editingPaneId.length > 0
    property AppController appController: null
    property WorkspaceController workspaceController: null
    property SessionHistoryModel historyModel: null
    property bool reconnecting: false
    property string validationError: ""

    signal closed()

    focus: open
    onOpenChanged: {
        if (open) {
            forceActiveFocus();
        } else {
            sshForm.clearSecrets();
            closed();
        }
    }

    onProtocolIndexChanged: formFlick.contentY = 0

    function dismissActivePopup(): bool {
        if (protocolIndex === 1) return sshForm.dismissActivePopup();
        if (protocolIndex === 2) return serialForm.dismissActivePopup();
        if (protocolIndex === 3) return telnetForm.dismissActivePopup();
        return false;
    }

    Shortcut {
        sequences: [StandardKey.Cancel]
        enabled: dialogOverlay.escapeShortcutEnabled && dialogOverlay.open
        onActivated: {
            if (!dialogOverlay.dismissActivePopup())
                dialogOverlay.open = false;
        }
    }

    // Enter/Return（含小键盘）默认触发确认，Esc 触发取消；AfterItem 保证不抢占输入框/下拉框自身按键处理。
    Keys.priority: Keys.AfterItem
    Keys.onPressed: function(event) {
        if (!dialogOverlay.open || event.isAutoRepeat)
            return;
        const mods = event.modifiers & ~Qt.KeypadModifier;
        if (mods !== Qt.NoModifier)
            return;
        if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
            if (cancelBtn.activeFocus || connCloseBtn.activeFocus) {
                dialogOverlay.open = false;
            } else {
                // 先转移焦点以提交 HusInputInteger 等控件尚未失焦的编辑值。
                confirmBtn.forceActiveFocus();
                dialogOverlay.submitForm();
            }
            event.accepted = true;
        } else if (event.key === Qt.Key_Escape) {
            if (!dialogOverlay.dismissActivePopup())
                dialogOverlay.open = false;
            event.accepted = true;
        }
    }

    Connections {
        target: dialogOverlay.workspaceController
        function onSshAuthenticationRequired(sessionId) {
            if (!dialogOverlay.historyModel)
                return;
            dialogOverlay.openEdit(dialogOverlay.historyModel.sessionDataForEdit(sessionId));
            dialogOverlay.reconnecting = true;
            dialogOverlay.validationError = qsTr("Enter the SSH password or key passphrase to reconnect.");
        }
    }

    anchors.fill: parent
    visible: open
    z: 950

    function openNew(initialProtocolIndex) {
        editingSessionId = "";
        editingPaneId = "";
        reconnecting = false;
        protocolIndex = initialProtocolIndex ?? 0;
        validationError = "";
        localForm.initialize({});
        sshForm.initialize({});
        serialForm.initialize({});
        telnetForm.initialize({});
        open = true;
    }

    function openEdit(sessionData) {
        if (!sessionData || (!sessionData.sessionId && !sessionData.paneId))
            return;
        editingSessionId = sessionData.sessionId || "";
        editingPaneId = sessionData.paneId || "";
        reconnecting = false;
        protocolIndex = sessionData.transportKind;
        validationError = "";
        const forms = [localForm, sshForm, serialForm, telnetForm];
        if (!forms[protocolIndex])
            return;
        forms[protocolIndex].initialize(sessionData);
        open = true;
    }

    function submitForm() {
        if (!workspaceController)
            return;
        switch (protocolIndex) {
        case 0: validationError = localForm.submit(workspaceController, editingSessionId, editingPaneId); break;
        case 1: validationError = sshForm.submit(workspaceController, editingSessionId, reconnecting, editingPaneId); break;
        case 2: validationError = serialForm.submit(workspaceController, editingSessionId, editingPaneId); break;
        case 3: validationError = telnetForm.submit(workspaceController, editingSessionId, editingPaneId); break;
        default: return;
        }
        if (!validationError)
            open = false;
    }

    ModalFrame {
        id: dialogCard
        cardWidth: Math.min(860, parent.width - 48)
        cardHeight: Math.min(660, parent.height - 32)
        onDismissRequested: dialogOverlay.open = false

        ColumnLayout {
            anchors.fill: parent
            spacing: 0

            // 弹窗标题栏
            RowLayout {
                Layout.fillWidth: true
                Layout.preferredHeight: 44
                Layout.leftMargin: 20
                Layout.rightMargin: 10

                HusText {
                    Layout.fillWidth: true
                    text: dialogOverlay.reconnecting ? qsTr("Reconnect") : dialogOverlay.editing ? qsTr("Edit Session") : qsTr("Session")
                    font.pixelSize: Tokens.fontTitle
                    font.weight: Font.DemiBold
                }

                HusIconButton {
                    id: connCloseBtn
                    iconSource: HusIcon.CloseOutlined
                    iconSize: 13
                    type: HusButton.Type_Text
                    Accessible.name: qsTr("Close")
                    onClicked: dialogOverlay.open = false
                    HusToolTip {
                        visible: connCloseBtn.hovered
                        text: qsTr("Close")
                        position: HusToolTip.Position_Bottom
                    }
                }
            }

            Rectangle { Layout.fillWidth: true; Layout.preferredHeight: 1; color: HusTheme.Primary.colorBorderSecondary }

            // 主体：左侧竖向 4 协议选项卡 + 右侧卡片表单
            RowLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                spacing: 0

                Rectangle {
                    Layout.preferredWidth: 156
                    Layout.fillHeight: true
                    color: HusTheme.Primary.colorFillQuaternary

                    ColumnLayout {
                        anchors.fill: parent
                        anchors.margins: 10
                        spacing: 4

                        Repeater {
                            model: [
                                { title: qsTr("Local Shell"), icon: HusIcon.CodeOutlined },
                                { title: qsTr("SSH"), icon: HusIcon.CloudServerOutlined },
                                { title: qsTr("Serial Port"), icon: HusIcon.UsbOutlined },
                                { title: qsTr("Telnet"), icon: HusIcon.GlobalOutlined }
                            ]

                            delegate: Rectangle {
                                id: protoTab
                                required property int index
                                required property var modelData
                                Layout.fillWidth: true
                                Layout.preferredHeight: 38
                                radius: Tokens.radiusControl
                                opacity: (dialogOverlay.editing && dialogOverlay.protocolIndex !== protoTab.index) ? 0.45 : 1.0
                                color: dialogOverlay.protocolIndex === protoTab.index
                                    ? HusTheme.Primary.colorPrimaryBg
                                    : (tabHover.containsMouse ? HusTheme.Primary.colorFillTertiary : "transparent")
                                Behavior on color { ColorAnimation { duration: Tokens.durationFast } }
                                border.width: dialogOverlay.protocolIndex === protoTab.index ? 1 : 0
                                border.color: HusTheme.Primary.colorPrimary
                                activeFocusOnTab: tabHover.enabled
                                Accessible.role: Accessible.PageTab
                                Accessible.name: protoTab.modelData.title
                                Keys.onPressed: function(event) {
                                    if (event.key === Qt.Key_Space || event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
                                        tabHover.clicked(null);
                                        event.accepted = true;
                                    }
                                }

                                FocusRing { baseRadius: protoTab.radius }

                                RowLayout {
                                    anchors.fill: parent
                                    anchors.leftMargin: 10
                                    anchors.rightMargin: 10
                                    spacing: 8

                                    HusIconText {
                                        iconSource: protoTab.modelData.icon
                                        iconSize: 14
                                        colorIcon: dialogOverlay.protocolIndex === protoTab.index
                                            ? HusTheme.Primary.colorPrimary
                                            : HusTheme.Primary.colorTextSecondary
                                    }

                                    HusText {
                                        Layout.fillWidth: true
                                        text: protoTab.modelData.title
                                        font.pixelSize: Tokens.fontEmphasis
                                        font.weight: dialogOverlay.protocolIndex === protoTab.index ? Font.DemiBold : Font.Normal
                                    }
                                }

                                MouseArea {
                                    id: tabHover
                                    enabled: !dialogOverlay.editing
                                    anchors.fill: parent
                                    hoverEnabled: true
                                    onClicked: {
                                        dialogOverlay.protocolIndex = protoTab.index;
                                        dialogOverlay.validationError = "";
                                    }
                                }
                            }
                        }

                        Item { Layout.fillHeight: true }
                    }
                }

                Rectangle { Layout.preferredWidth: 1; Layout.fillHeight: true; color: HusTheme.Primary.colorBorderSecondary }

                // 右侧滚动表单区
                Flickable {
                    id: formFlick
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    contentWidth: width
                    contentHeight: formContainer.implicitHeight + 28
                    boundsBehavior: Flickable.StopAtBounds
                    clip: true
                    ScrollBar.vertical: HusScrollBar { policy: ScrollBar.AsNeeded }

                    ColumnLayout {
                        id: formContainer
                        width: formFlick.width - 32
                        x: 16
                        y: 16
                        spacing: 12

                        LocalShellForm {
                            id: localForm
                            visible: dialogOverlay.protocolIndex === 0
                            appController: dialogOverlay.appController
                            onSubmitRequested: dialogOverlay.submitForm()
                        }

                        SshForm {
                            id: sshForm
                            credentialsOnly: dialogOverlay.reconnecting
                            visible: dialogOverlay.protocolIndex === 1
                            appController: dialogOverlay.appController
                            onSubmitRequested: dialogOverlay.submitForm()
                        }

                        SerialForm {
                            id: serialForm
                            editing: dialogOverlay.editing
                            visible: dialogOverlay.protocolIndex === 2
                            appController: dialogOverlay.appController
                            onSubmitRequested: dialogOverlay.submitForm()
                        }

                        TelnetForm {
                            id: telnetForm
                            visible: dialogOverlay.protocolIndex === 3
                            onSubmitRequested: dialogOverlay.submitForm()
                        }
                    }
                }
            }

            Rectangle { Layout.fillWidth: true; Layout.preferredHeight: 1; color: HusTheme.Primary.colorBorderSecondary }

            // 固定底部操作栏：Cancel + Confirm
            RowLayout {
                Layout.fillWidth: true
                Layout.preferredHeight: 54
                Layout.leftMargin: 20
                Layout.rightMargin: 20
                spacing: 10

                HusText {
                    objectName: "connectionValidationError"
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    text: dialogOverlay.validationError
                    wrapMode: Text.Wrap
                    color: HusTheme.Primary.colorError
                    font.pixelSize: Tokens.fontBody
                }

                HusButton {
                    id: cancelBtn
                    objectName: "connectionCancelButton"
                    text: qsTr("Cancel")
                    onClicked: dialogOverlay.open = false
                    HusToolTip { visible: cancelBtn.hovered; text: qsTr("Cancel (Esc)"); position: HusToolTip.Position_Top }
                }

                HusButton {
                    id: confirmBtn
                    objectName: "connectionSubmitButton"
                    type: HusButton.Type_Primary
                    text: dialogOverlay.editingPaneId.length ? qsTr("Reconnect") : qsTr("Confirm")
                    onClicked: dialogOverlay.submitForm()
                    HusToolTip { visible: confirmBtn.hovered; text: qsTr("Confirm (Enter)"); position: HusToolTip.Position_Top }
                }
            }
        }
    }
}
