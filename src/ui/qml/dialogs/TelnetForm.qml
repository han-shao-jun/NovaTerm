pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import HuskarUI.Basic
import NovaTerm.App

ColumnLayout {
    id: form
    signal submitRequested()

    function dismissActivePopup(): bool {
        if (telnetTermTypeCombo.popup.opened) {
            telnetTermTypeCombo.popup.close();
            return true;
        }
        return false;
    }

    function initialize(data) {
        telnetTermTypeCombo.restore(data.terminalType || "xterm-256color");
        telnetHostInput.text = data.host || "";
        telnetPortSpin.value = data.port || 23;
        telnetNawsCheck.checked = data.naws !== false;
        telnetBinaryCheck.checked = data.binaryMode === true;
        telnetKeepAliveSpin.value = data.keepAliveSeconds || 0;
        telnetLabelInput.text = data.label || "";
    }

    function submit(workspaceController, editingSessionId, editingPaneId) {
        const host = telnetHostInput.text.trim();
        if (host.length === 0) {
            return qsTr("Please enter the Telnet host.");
        }
        const termType = telnetTermTypeCombo.currentText;
        if (editingSessionId.length > 0) {
            if (!workspaceController.updateSavedTelnet(
                editingSessionId, host, telnetPortSpin.value,
                telnetKeepAliveSpin.value, telnetLabelInput.text,
                termType, telnetNawsCheck.checked, telnetBinaryCheck.checked))
                return workspaceController.lastCreateError() || qsTr("Could not save the session.");
        } else {
            const paneId = workspaceController.createTelnetTab(
                host, telnetPortSpin.value, telnetKeepAliveSpin.value,
                telnetLabelInput.text, !editingPaneId, termType,
                telnetNawsCheck.checked, telnetBinaryCheck.checked, editingPaneId);
            if (!paneId)
                return workspaceController.lastCreateError() || qsTr("Could not open the Telnet session.");
        }
        return "";
    }

    Layout.fillWidth: true
    spacing: 10

    Rectangle {
        Layout.fillWidth: true
        implicitHeight: warnRow.implicitHeight + 16
        radius: Tokens.radiusCard
        color: HusTheme.Primary.colorWarningBg
        border.width: 1
        border.color: HusTheme.Primary.colorWarningBorder

        RowLayout {
            id: warnRow
            anchors.fill: parent
            anchors.margins: 8
            spacing: 8
            HusIconText { iconSource: HusIcon.InfoCircleOutlined; iconSize: 14; colorIcon: HusTheme.Primary.colorWarning }
            HusText {
                Layout.fillWidth: true
                text: qsTr("Warning: Telnet sends all data without encryption.")
                font.pixelSize: Tokens.fontBody
                wrapMode: Text.WordWrap
            }
        }
    }

    Rectangle {
        Layout.fillWidth: true
        implicitHeight: telnetConnCol.implicitHeight + 24
        radius: Tokens.radiusCard
        color: HusTheme.Primary.colorBgElevated
        border.width: 1
        border.color: HusTheme.Primary.colorBorderSecondary

        ColumnLayout {
            id: telnetConnCol
            anchors.fill: parent
            anchors.margins: 12
            spacing: 8

            RowLayout {
                spacing: 8
                HusIconText { iconSource: HusIcon.GlobalOutlined; iconSize: 14; colorIcon: HusTheme.Primary.colorPrimary }
                HusText { text: qsTr("Connection"); font.pixelSize: Tokens.fontEmphasis; font.weight: Font.DemiBold }
            }

            GridLayout {
                Layout.fillWidth: true
                columns: 2
                columnSpacing: 12
                rowSpacing: 8

                HusText { text: qsTr("Host"); Layout.preferredWidth: 140 }
                HusInput {
                    id: telnetHostInput
                    Layout.fillWidth: true
                    clearEnabled: true
                    placeholderText: qsTr("Hostname or IP address, e.g. 192.168.0.1")
                    onAccepted: form.submitRequested()
                }

                HusText { text: qsTr("Port"); Layout.preferredWidth: 140 }
                HusInputInteger {
                    id: telnetPortSpin
                    Layout.preferredWidth: 140
                    min: 1
                    max: 65535
                    value: 23
                }
            }
        }
    }

    Rectangle {
        Layout.fillWidth: true
        implicitHeight: telnetProtoCol.implicitHeight + 24
        radius: Tokens.radiusCard
        color: HusTheme.Primary.colorBgElevated
        border.width: 1
        border.color: HusTheme.Primary.colorBorderSecondary

        ColumnLayout {
            id: telnetProtoCol
            anchors.fill: parent
            anchors.margins: 12
            spacing: 8

            RowLayout {
                spacing: 8
                HusIconText { iconSource: HusIcon.SettingOutlined; iconSize: 14; colorIcon: HusTheme.Primary.colorPrimary }
                HusText { text: qsTr("Protocol & Session"); font.pixelSize: Tokens.fontEmphasis; font.weight: Font.DemiBold }
            }

            GridLayout {
                Layout.fillWidth: true
                columns: 2
                columnSpacing: 12
                rowSpacing: 8

                HusText { text: qsTr("Terminal Type"); Layout.preferredWidth: 140 }
                SessionChoice {
                    id: telnetTermTypeCombo
                    Layout.fillWidth: true
                    clearEnabled: false
                    presetModel: [
                        { label: "xterm-256color", value: "xterm-256color" },
                        { label: "xterm", value: "xterm" },
                        { label: "vt100", value: "vt100" }
                    ]
                }

                HusText { text: qsTr("Negotiation"); Layout.preferredWidth: 140 }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 12
                    HusCheckBox { id: telnetNawsCheck; text: qsTr("Window size (NAWS)"); checked: true }
                    HusCheckBox { id: telnetBinaryCheck; text: qsTr("Binary mode") }
                }

                HusText { text: qsTr("Keep Alive (s, 0=Off)"); Layout.preferredWidth: 140 }
                HusInputInteger {
                    id: telnetKeepAliveSpin
                    Layout.preferredWidth: 140
                    min: 0
                    max: 3600
                    value: 0
                }

                HusText { text: qsTr("Label"); Layout.preferredWidth: 140 }
                HusInput {
                    id: telnetLabelInput
                    Layout.fillWidth: true
                    placeholderText: qsTr("Optional session name")
                    onAccepted: form.submitRequested()
                }
            }
        }
    }
}
