pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import HuskarUI.Basic
import NovaTerm.App

// 通用异步确认弹窗（覆盖 SSH 主机密钥信任/变更、SFTP 覆盖/删除确认及错误通知），关闭/拒绝均 fail-closed。
Item {
    id: overlayRoot
    objectName: "hostKeyConfirmationOverlay"

    property var promptService: null
    /** @brief 指纹等等宽内容使用的字体，由宿主传入用户的终端字体。 */
    property string monoFontFamily: "monospace"
    property bool escapeShortcutEnabled: true
    signal closed()

    anchors.fill: parent
    visible: promptService !== null && promptService.hasActivePrompt
    focus: visible
    z: 1000

    // 对齐原 SshHostKeyDialog：主机密钥变更或危险确认时默认落在“拒绝”，Enter 必须 fail-closed。
    readonly property bool defaultToReject: promptService !== null
        && (promptService.activeKeyChanged || promptService.activeDanger)
        && !promptService.activeIsNotice

    function syncDefaultFocus() {
        if (!visible)
            return;
        if (defaultToReject && rejectBtn.visible)
            rejectBtn.forceActiveFocus();
        else
            acceptBtn.forceActiveFocus();
    }

    onVisibleChanged: {
        if (visible)
            syncDefaultFocus();
        else
            closed();
    }

    Connections {
        target: overlayRoot.promptService
        function onActivePromptChanged() {
            overlayRoot.syncDefaultFocus();
        }
    }

    function respondDecision(accepted) {
        if (overlayRoot.promptService && overlayRoot.promptService.hasActivePrompt)
            overlayRoot.promptService.respond(overlayRoot.promptService.activeRequestId, accepted);
    }

    Shortcut {
        sequences: [StandardKey.Cancel]
        enabled: overlayRoot.escapeShortcutEnabled && overlayRoot.visible
        onActivated: overlayRoot.respondDecision(false)
    }

    Keys.priority: Keys.AfterItem
    Keys.onPressed: function(event) {
        if (!overlayRoot.visible || event.isAutoRepeat)
            return;
        const mods = event.modifiers & ~Qt.KeypadModifier;
        if (mods !== Qt.NoModifier)
            return;
        if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
            if (overlayRoot.defaultToReject)
                overlayRoot.respondDecision(acceptBtn.activeFocus);
            else
                overlayRoot.respondDecision(!rejectBtn.activeFocus);
            event.accepted = true;
        } else if (event.key === Qt.Key_Escape) {
            overlayRoot.respondDecision(false);
            event.accepted = true;
        }
    }

    ModalFrame {
        cardWidth: Math.min(500, parent.width - 48)
        cardHeight: Math.min(promptTitle.implicitHeight + promptScrollCol.implicitHeight + promptButtonRow.implicitHeight + 72, parent.height - 32)
        borderColor: overlayRoot.promptService && (overlayRoot.promptService.activeKeyChanged || overlayRoot.promptService.activeDanger)
            ? HusTheme.Primary.colorError
            : HusTheme.Primary.colorBorder
        onDismissRequested: {
            if (overlayRoot.promptService && overlayRoot.promptService.hasActivePrompt)
                overlayRoot.promptService.respond(overlayRoot.promptService.activeRequestId, false);
        }

        ColumnLayout {
            id: dialogContent
            anchors.fill: parent
            anchors.margins: 24
            spacing: 12

            HusText {
                id: promptTitle
                objectName: "promptTitleText"
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                text: overlayRoot.promptService ? overlayRoot.promptService.activeTitle : ""
                font.pixelSize: Tokens.fontTitle
                font.weight: Font.DemiBold
                color: overlayRoot.promptService && (overlayRoot.promptService.activeKeyChanged || overlayRoot.promptService.activeDanger)
                    ? HusTheme.Primary.colorError
                    : HusTheme.Primary.colorTextBase
            }

            Flickable {
                id: promptBodyFlick
                Layout.fillWidth: true
                Layout.fillHeight: true
                contentWidth: width
                contentHeight: promptScrollCol.implicitHeight
                boundsBehavior: Flickable.StopAtBounds
                clip: true
                ScrollBar.vertical: HusScrollBar { policy: ScrollBar.AsNeeded }

                ColumnLayout {
                    id: promptScrollCol
                    width: promptBodyFlick.width
                    spacing: 12

                    HusText {
                        objectName: "promptMessageText"
                        Layout.fillWidth: true
                        wrapMode: Text.WordWrap
                        text: overlayRoot.promptService ? overlayRoot.promptService.activeMessage : ""
                    }

                    HusText {
                        objectName: "promptFingerprintText"
                        visible: overlayRoot.promptService !== null && overlayRoot.promptService.activeIsHostKey
                        Layout.fillWidth: true
                        wrapMode: Text.WrapAnywhere
                        text: overlayRoot.promptService
                            ? (qsTr("Host: %1:%2\nKey Type: %3\nFingerprint: %4")
                                .arg(overlayRoot.promptService.activeHost)
                                .arg(overlayRoot.promptService.activePort)
                                .arg(overlayRoot.promptService.activeKeyType)
                                .arg(overlayRoot.promptService.activeFingerprint))
                            : ""
                        font.family: overlayRoot.monoFontFamily
                        font.pixelSize: Tokens.fontBody
                        color: HusTheme.Primary.colorTextSecondary
                    }
                }
            }

            RowLayout {
                id: promptButtonRow
                Layout.fillWidth: true
                spacing: 10
                Item { Layout.fillWidth: true }

                HusButton {
                    id: rejectBtn
                    objectName: "promptRejectButton"
                    type: overlayRoot.defaultToReject ? HusButton.Type_Primary : HusButton.Type_Default
                    // 错误通知只保留“确定”按钮。
                    visible: !(overlayRoot.promptService && overlayRoot.promptService.activeIsNotice)
                    text: overlayRoot.promptService ? overlayRoot.promptService.activeRejectLabel : qsTr("Cancel")
                    onClicked: overlayRoot.respondDecision(false)
                }

                HusButton {
                    id: acceptBtn
                    objectName: "promptAcceptButton"
                    type: overlayRoot.defaultToReject ? HusButton.Type_Default : HusButton.Type_Primary
                    text: overlayRoot.promptService ? overlayRoot.promptService.activeAcceptLabel : qsTr("Confirm")
                    onClicked: overlayRoot.respondDecision(true)
                }
            }
        }
    }
}
