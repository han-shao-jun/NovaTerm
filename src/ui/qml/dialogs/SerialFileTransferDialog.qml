pragma ComponentBehavior: Bound

import QtQuick
import HuskarUI.Basic
import "../panels"

// 1:1 复刻原 SerialFileTransferDialog：从串口文件传输停靠面板展开的独立模态窗口，共享同一 SerialTransferBridge。
Item {
    id: serialDlgOverlay
    objectName: "serialFileTransferDialog"

    property bool open: false
    property bool escapeShortcutEnabled: true
    property var bridge: null
    signal closed()

    anchors.fill: parent
    visible: open
    focus: open
    z: 960

    onOpenChanged: {
        if (open)
            forceActiveFocus();
        else
            closed();
    }

    Shortcut {
        sequences: [StandardKey.Cancel]
        enabled: serialDlgOverlay.escapeShortcutEnabled && serialDlgOverlay.open
        onActivated: serialDlgOverlay.open = false
    }

    ModalFrame {
        cardWidth: Math.min(540, parent.width - 48)
        cardHeight: Math.min(440, parent.height - 48)
        onDismissRequested: serialDlgOverlay.open = false

        SerialTransferPane {
            anchors.fill: parent
            anchors.margins: 1
            bridge: serialDlgOverlay.bridge
            dockable: false
            onCloseRequested: serialDlgOverlay.open = false
        }
    }
}
