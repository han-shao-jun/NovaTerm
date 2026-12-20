pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import HuskarUI.Basic
import NovaTerm.App

// 1:1 复刻原 MainWindow 关闭确认框（Cancel / Minimize / Exit + Do not ask again）。
Item {
    id: exitOverlay
    objectName: "exitConfirmDialog"

    property bool open: false
    property bool escapeShortcutEnabled: true
    signal minimizeRequested()
    signal exitConfirmed(bool dontAskAgain)
    signal closed()

    anchors.fill: parent
    visible: open
    focus: open
    z: 1050

    onOpenChanged: {
        if (open) {
            dontAskCheck.checked = false;
            forceActiveFocus();
        } else {
            closed();
        }
    }

    function closeWithCancel() {
        exitOverlay.open = false;
    }

    function confirmExit() {
        const skipNext = dontAskCheck.checked;
        exitOverlay.open = false;
        exitOverlay.exitConfirmed(skipNext);
    }

    Shortcut {
        sequences: [StandardKey.Cancel]
        enabled: exitOverlay.escapeShortcutEnabled && exitOverlay.open
        onActivated: exitOverlay.closeWithCancel()
    }

    Keys.priority: Keys.AfterItem
    Keys.onPressed: function(event) {
        if (!exitOverlay.open || event.isAutoRepeat)
            return;
        const mods = event.modifiers & ~Qt.KeypadModifier;
        if (mods !== Qt.NoModifier)
            return;
        if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
            if (cancelBtn.activeFocus)
                exitOverlay.closeWithCancel();
            else if (minimizeBtn.activeFocus) {
                exitOverlay.open = false;
                exitOverlay.minimizeRequested();
            } else {
                exitOverlay.confirmExit();
            }
            event.accepted = true;
        } else if (event.key === Qt.Key_Escape) {
            exitOverlay.closeWithCancel();
            event.accepted = true;
        }
    }

    ModalFrame {
        cardWidth: Math.min(420, parent.width - 48)
        cardHeight: exitCol.implicitHeight + 48
        onDismissRequested: exitOverlay.open = false

        ColumnLayout {
            id: exitCol
            anchors.fill: parent
            anchors.margins: 24
            spacing: 12

            HusText {
                text: qsTr("Exit")
                font.pixelSize: Tokens.fontTitle
                font.weight: Font.DemiBold
            }

            HusText {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                text: qsTr("Are you sure you want to exit NovaTerm?")
                font.pixelSize: Tokens.fontEmphasis
            }

            HusCheckBox {
                id: dontAskCheck
                text: qsTr("Do not ask again")
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                Item { Layout.fillWidth: true }

                HusButton {
                    id: cancelBtn
                    objectName: "exitCancelButton"
                    text: qsTr("Cancel")
                    onClicked: exitOverlay.closeWithCancel()
                }
                HusButton {
                    id: minimizeBtn
                    objectName: "exitMinimizeButton"
                    text: qsTr("Minimize")
                    onClicked: {
                        exitOverlay.open = false;
                        exitOverlay.minimizeRequested();
                    }
                }
                DangerButton {
                    id: exitBtn
                    objectName: "exitConfirmButton"
                    filled: true
                    text: qsTr("Exit")
                    onClicked: exitOverlay.confirmExit()
                }
            }
        }
    }
}
