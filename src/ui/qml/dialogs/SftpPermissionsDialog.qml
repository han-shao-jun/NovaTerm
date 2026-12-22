pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import HuskarUI.Basic
import NovaTerm.App

// 目标路径在打开时固定，不跟随列表刷新或选择变化。
Loader {
    id: dialog
    objectName: "sftpPermissionsDialog"
    property SftpPanelController controller
    property bool open: false
    property string remotePath
    property int mode

    anchors.fill: parent
    z: 960
    active: open
    visible: open
    focus: open
    onControllerChanged: open = false

    sourceComponent: ModalFrame {
        cardWidth: Math.min(520, width - 48)
        cardHeight: form.implicitHeight + 48
        onDismissRequested: dialog.open = false

        Connections {
            target: dialog.controller
            function onActionTargetChanged() { dialog.open = false; }
        }

        ColumnLayout {
            id: form
            anchors.fill: parent
            anchors.margins: 24
            spacing: 16

            HusText {
                text: qsTranslate("SftpPanel", "Modify file permissions")
                font.pixelSize: Tokens.fontTitle
                font.weight: Font.DemiBold
            }
            HusText {
                Layout.fillWidth: true
                textFormat: Text.PlainText
                text: dialog.remotePath
                elide: Text.ElideMiddle
                color: HusTheme.Primary.colorTextSecondary
            }

            Repeater {
                model: [qsTranslate("SftpPanel", "Owner"), qsTranslate("SftpPanel", "Group"),
                        qsTranslate("SftpPanel", "Others")]
                delegate: RowLayout {
                    id: groupRow
                    required property int index
                    required property string modelData
                    Layout.fillWidth: true
                    HusText {
                        Layout.preferredWidth: 96
                        text: groupRow.modelData
                        font.weight: Font.DemiBold
                    }
                    Repeater {
                        model: [qsTranslate("SftpPanel", "Read"), qsTranslate("SftpPanel", "Write"),
                                qsTranslate("SftpPanel", "Execute")]
                        delegate: HusCheckBox {
                            required property int index
                            required property string modelData
                            readonly property int bit: 1 << (8 - groupRow.index * 3 - index)
                            objectName: "sftpPermissionBit" + bit
                            Layout.fillWidth: true
                            text: modelData
                            Accessible.name: groupRow.modelData + " " + modelData
                            checked: (dialog.mode & bit) !== 0
                            // 只切换对应 rwx 位，保留特殊权限位。
                            onClicked: octal.text = (dialog.mode ^ bit).toString(8).padStart(4, "0")
                        }
                    }
                }
            }

            RowLayout {
                Layout.fillWidth: true
                HusText {
                    Layout.preferredWidth: 96
                    text: qsTranslate("SftpPanel", "Octal (&O)").replace("&", "")
                }
                HusInput {
                    id: octal
                    objectName: "sftpPermissionsOctal"
                    Layout.fillWidth: true
                    maximumLength: 4
                    validator: RegularExpressionValidator { regularExpression: /[0-7]{3,4}/ }
                    onTextChanged: {
                        if (acceptableInput)
                            dialog.mode = parseInt(text, 8);
                    }
                    onAccepted: confirm.click()
                    Component.onCompleted: {
                        text = dialog.mode.toString(8).padStart(4, "0");
                        forceActiveFocus();
                        selectAll();
                    }
                }
                Shortcut {
                    sequence: "Alt+O"
                    enabled: dialog.enabled
                    onActivated: { octal.forceActiveFocus(); octal.selectAll(); }
                }
            }
            HusText {
                visible: !octal.acceptableInput
                color: HusTheme.Primary.colorError
                text: qsTranslate("SftpPane", "Enter a 3 or 4 digit octal mode (e.g. 0644).")
            }
            RowLayout {
                Layout.fillWidth: true
                Item { Layout.fillWidth: true }
                HusButton {
                    text: qsTranslate("SftpPanel", "Cancel")
                    onClicked: dialog.open = false
                }
                HusButton {
                    id: confirm
                    objectName: "sftpPermissionsConfirm"
                    type: HusButton.Type_Primary
                    text: qsTranslate("SftpPanel", "Confirm")
                    enabled: octal.acceptableInput && dialog.controller && dialog.controller.connected
                             && !dialog.controller.busy && !dialog.controller.transferActive
                    onClicked: {
                        dialog.controller.changePermissions(dialog.remotePath, dialog.mode);
                        dialog.open = false;
                    }
                }
            }
        }
    }
}
