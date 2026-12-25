pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Dialogs
import QtQuick.Layouts
import HuskarUI.Basic
import NovaTerm.App

ColumnLayout {
    id: form
    property AppController appController: null
    property bool credentialsOnly: false
    property bool showSshPassword: false
    property bool showKeyPassphrase: false
    property int authMethodIndex: 0
    property bool hasSecret: false
    property string originalTarget: ""
    // 与控制器沿用凭据的条件一致：主机、端口、用户、认证方式和私钥路径均未改变。
    readonly property string target: JSON.stringify([sshHostInput.text.trim(), sshPortSpin.value,
        sshUserInput.text.trim(), sshAuthCombo.currentIndex, sshKeyInput.text.trim()])
    readonly property bool keepsSecret: hasSecret && !credentialsOnly && target === originalTarget
    signal submitRequested()

    function clearSecrets() {
        sshPassInput.text = "";
        sshPassphraseInput.text = "";
        showSshPassword = false;
        showKeyPassphrase = false;
        clearPassphraseCheck.checked = false;
    }

    function dismissActivePopup(): bool {
        if (sshAuthCombo.popup.opened) { sshAuthCombo.popup.close(); return true; }
        if (sshTermTypeCombo.popup.opened) { sshTermTypeCombo.popup.close(); return true; }
        return false;
    }

    function initialize(data) {
        clearSecrets();
        sshTermTypeCombo.restore(data.terminalType || "xterm-256color");
        sshHostInput.text = data.host || "";
        sshPortSpin.value = data.port || 22;
        sshUserInput.text = data.username || "";
        authMethodIndex = (data.authMethod === "publickey") ? 1 : 0;
        sshAuthCombo.currentIndex = authMethodIndex;
        sshKeyInput.text = data.privateKeyPath || "";
        sshKeepAliveSpin.value = (data.keepAliveSeconds !== undefined) ? data.keepAliveSeconds : 30;
        sshLabelInput.text = data.label || "";
        hasSecret = data.hasSecret ?? false;
        originalTarget = target;
    }

    function submit(workspaceController, editingSessionId, reconnecting, editingPaneId) {
        const host = sshHostInput.text.trim();
        const user = sshUserInput.text.trim();
        if (host.length === 0) {
            return qsTr("Please enter the SSH host.");
        }
        if (user.length === 0) {
            return qsTr("Please enter the SSH user name.");
        }
        const authMethod = sshAuthCombo.currentIndex === 1 ? "publickey" : "password";
        const termType = sshTermTypeCombo.currentText;
        const clearSecret = clearPassphraseCheck.visible && clearPassphraseCheck.checked;
        const secret = clearSecret ? "" : (authMethod === "password" ? sshPassInput.text : sshPassphraseInput.text);
        if ((reconnecting || !editingSessionId) && authMethod === "password" && !secret && !keepsSecret) {
            return qsTr("Please enter the SSH password.");
        }
        if (reconnecting) {
            if (!workspaceController.reconnectSavedSsh(editingSessionId, secret))
                return workspaceController.lastCreateError() || qsTr("Could not open the SSH session.");
        } else if (editingSessionId.length > 0) {
            if (!workspaceController.updateSavedSsh(
                editingSessionId, host, sshPortSpin.value, user,
                sshKeyInput.text, sshKeepAliveSpin.value, sshLabelInput.text,
                authMethod, termType, secret, clearSecret)) {
                return workspaceController.lastCreateError()
                    || qsTr("Could not save the SSH session or credential.");
            }
        } else {
            const paneId = workspaceController.createSshTab(
                host, sshPortSpin.value, user, clearSecret ? "" : sshPassInput.text,
                sshKeyInput.text, sshKeepAliveSpin.value, sshLabelInput.text,
                !editingPaneId, authMethod, clearSecret ? "" : sshPassphraseInput.text, termType, editingPaneId, clearSecret);
            // 控制器在输入边界校验失败时不启动会话、不写历史，并给出原因。
            if (!paneId)
                return workspaceController.lastCreateError() || qsTr("Could not open the SSH session.");
        }
        return "";
    }

    Layout.fillWidth: true
    spacing: 10

    // 卡片 1：Connection
    Rectangle {
        Layout.fillWidth: true
        implicitHeight: sshConnCol.implicitHeight + 24
        radius: Tokens.radiusCard
        color: HusTheme.Primary.colorBgElevated
        border.width: 1
        border.color: HusTheme.Primary.colorBorderSecondary

        ColumnLayout {
            id: sshConnCol
            enabled: !form.credentialsOnly
            anchors.fill: parent
            anchors.margins: 12
            spacing: 8

            RowLayout {
                spacing: 8
                HusIconText { iconSource: HusIcon.CloudServerOutlined; iconSize: 14; colorIcon: HusTheme.Primary.colorPrimary }
                HusText { text: qsTr("Connection"); font.pixelSize: Tokens.fontEmphasis; font.weight: Font.DemiBold }
            }

            GridLayout {
                Layout.fillWidth: true
                columns: 2
                columnSpacing: 12
                rowSpacing: 8

                HusText { text: qsTr("Host"); Layout.preferredWidth: 140 }
                HusInput {
                    id: sshHostInput
                    objectName: "sshHostInput"
                    Layout.fillWidth: true
                    clearEnabled: true
                    placeholderText: qsTr("Hostname or IP address, e.g. 192.168.0.1")
                    onAccepted: form.submitRequested()
                }

                HusText { text: qsTr("Port"); Layout.preferredWidth: 140 }
                HusInputInteger {
                    id: sshPortSpin
                    Layout.preferredWidth: 140
                    min: 1
                    max: 65535
                    value: 22
                }
            }
        }
    }

    // 卡片 2：Authentication
    Rectangle {
        Layout.fillWidth: true
        implicitHeight: sshAuthCol.implicitHeight + 24
        radius: Tokens.radiusCard
        color: HusTheme.Primary.colorBgElevated
        border.width: 1
        border.color: HusTheme.Primary.colorBorderSecondary

        ColumnLayout {
            id: sshAuthCol
            anchors.fill: parent
            anchors.margins: 12
            spacing: 8

            RowLayout {
                spacing: 8
                HusIconText { iconSource: HusIcon.KeyOutlined; iconSize: 14; colorIcon: HusTheme.Primary.colorPrimary }
                HusText { text: qsTr("Authentication"); font.pixelSize: Tokens.fontEmphasis; font.weight: Font.DemiBold }
            }

            GridLayout {
                Layout.fillWidth: true
                columns: 2
                columnSpacing: 12
                rowSpacing: 8

                HusText { text: qsTr("Authentication"); Layout.preferredWidth: 140 }
                HusSelect {
                    id: sshAuthCombo
                    enabled: !form.credentialsOnly
                    Layout.fillWidth: true
                    clearEnabled: false
                    model: [
                        { label: qsTr("Password"), value: "password" },
                        { label: qsTr("Private Key"), value: "publickey" }
                    ]
                    onModelChanged: currentIndex = form.authMethodIndex
                    onActivated: function(idx) { form.authMethodIndex = idx; }
                }

                HusText { text: qsTr("User Name"); Layout.preferredWidth: 140 }
                HusInput {
                    id: sshUserInput
                    enabled: !form.credentialsOnly
                    Layout.fillWidth: true
                    clearEnabled: true
                    placeholderText: qsTr("User name")
                    onAccepted: form.submitRequested()
                }

                HusText { visible: sshAuthCombo.currentIndex === 0; text: qsTr("Password"); Layout.preferredWidth: 140 }
                RowLayout {
                    visible: sshAuthCombo.currentIndex === 0
                    Layout.fillWidth: true
                    spacing: 6
                    HusInput {
                        id: sshPassInput
                        Layout.fillWidth: true
                        echoMode: form.showSshPassword ? TextInput.Normal : TextInput.Password
                        placeholderText: form.keepsSecret
                            ? qsTr("Leave blank to keep the current password") : qsTr("Password")
                        onAccepted: form.submitRequested()
                    }
                    HusIconButton {
                        id: sshPassEyeBtn
                        Layout.preferredWidth: 32
                        Layout.preferredHeight: 32
                        iconSource: form.showSshPassword ? HusIcon.EyeInvisibleOutlined : HusIcon.EyeOutlined
                        type: form.showSshPassword ? HusButton.Type_Primary : HusButton.Type_Default
                        Accessible.name: form.showSshPassword ? qsTr("Hide password") : qsTr("Show password")
                        onClicked: form.showSshPassword = !form.showSshPassword
                        HusToolTip {
                            visible: sshPassEyeBtn.hovered
                            text: form.showSshPassword ? qsTr("Hide password") : qsTr("Show password")
                            position: HusToolTip.Position_Top
                        }
                    }
                }

                HusText { visible: sshAuthCombo.currentIndex === 1; text: qsTr("Private Key"); Layout.preferredWidth: 140 }
                RowLayout {
                    visible: sshAuthCombo.currentIndex === 1
                    enabled: !form.credentialsOnly
                    Layout.fillWidth: true
                    spacing: 8
                    HusInput {
                        id: sshKeyInput
                        Layout.fillWidth: true
                        clearEnabled: true
                        placeholderText: qsTr("Private key file")
                        onAccepted: form.submitRequested()
                    }
                    HusButton {
                        text: qsTr("Browse...")
                        onClicked: sshKeyDialog.open()
                    }
                }

                HusText { visible: sshAuthCombo.currentIndex === 1; text: qsTr("Key Passphrase"); Layout.preferredWidth: 140 }
                RowLayout {
                    visible: sshAuthCombo.currentIndex === 1
                    Layout.fillWidth: true
                    spacing: 6
                    HusInput {
                        id: sshPassphraseInput
                        objectName: "sshPassphraseInput"
                        enabled: !clearPassphraseCheck.visible || !clearPassphraseCheck.checked
                        Layout.fillWidth: true
                        echoMode: form.showKeyPassphrase ? TextInput.Normal : TextInput.Password
                        placeholderText: form.keepsSecret
                            ? qsTr("Leave blank to keep the current passphrase") : qsTr("Optional passphrase")
                        onAccepted: form.submitRequested()
                    }
                    HusIconButton {
                        id: sshPassphraseEyeBtn
                        Layout.preferredWidth: 32
                        Layout.preferredHeight: 32
                        iconSource: form.showKeyPassphrase ? HusIcon.EyeInvisibleOutlined : HusIcon.EyeOutlined
                        type: form.showKeyPassphrase ? HusButton.Type_Primary : HusButton.Type_Default
                        Accessible.name: form.showKeyPassphrase ? qsTr("Hide passphrase") : qsTr("Show passphrase")
                        onClicked: form.showKeyPassphrase = !form.showKeyPassphrase
                        HusToolTip {
                            visible: sshPassphraseEyeBtn.hovered
                            text: form.showKeyPassphrase ? qsTr("Hide passphrase") : qsTr("Show passphrase")
                            position: HusToolTip.Position_Top
                        }
                    }
                }

                Item { visible: clearPassphraseCheck.visible; Layout.preferredWidth: 140 }
                HusCheckBox {
                    id: clearPassphraseCheck
                    objectName: "sshClearPassphraseCheck"
                    visible: form.keepsSecret && sshAuthCombo.currentIndex === 1
                    text: qsTr("Clear the saved passphrase")
                    onVisibleChanged: if (!visible) checked = false
                    onCheckedChanged: if (checked) sshPassphraseInput.text = ""
                }
            }
        }
    }

    // 卡片 3：Terminal & Session
    Rectangle {
        Layout.fillWidth: true
        implicitHeight: sshTermCol.implicitHeight + 24
        radius: Tokens.radiusCard
        color: HusTheme.Primary.colorBgElevated
        border.width: 1
        border.color: HusTheme.Primary.colorBorderSecondary

        ColumnLayout {
            id: sshTermCol
            enabled: !form.credentialsOnly
            anchors.fill: parent
            anchors.margins: 12
            spacing: 8

            RowLayout {
                spacing: 8
                HusIconText { iconSource: HusIcon.SettingOutlined; iconSize: 14; colorIcon: HusTheme.Primary.colorPrimary }
                HusText { text: qsTr("Terminal & Session"); font.pixelSize: Tokens.fontEmphasis; font.weight: Font.DemiBold }
            }

            GridLayout {
                Layout.fillWidth: true
                columns: 2
                columnSpacing: 12
                rowSpacing: 8

                HusText { text: qsTr("Terminal Type"); Layout.preferredWidth: 140 }
                SessionChoice {
                    id: sshTermTypeCombo
                    Layout.fillWidth: true
                    clearEnabled: false
                    presetModel: [
                        { label: "xterm-256color", value: "xterm-256color" },
                        { label: "xterm", value: "xterm" },
                        { label: "vt100", value: "vt100" }
                    ]
                }

                HusText { text: qsTr("Keep Alive (s, 0=Off)"); Layout.preferredWidth: 140 }
                HusInputInteger {
                    id: sshKeepAliveSpin
                    Layout.preferredWidth: 140
                    min: 0
                    max: 3600
                    value: 30
                }

                HusText { text: qsTr("Label"); Layout.preferredWidth: 140 }
                HusInput {
                    id: sshLabelInput
                    Layout.fillWidth: true
                    placeholderText: qsTr("Optional session name")
                    onAccepted: form.submitRequested()
                }
            }
        }
    }

    FileDialog {
        id: sshKeyDialog
        title: qsTr("Select SSH Private Key")
        onAccepted: {
            sshKeyInput.text = form.appController
                ? form.appController.urlToLocalPath(selectedFile)
                : selectedFile.toString().replace(/^file:\/\//, "");
        }
    }
}
