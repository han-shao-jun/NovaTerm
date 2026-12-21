pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import HuskarUI.Basic
import NovaTerm.App

ColumnLayout {
    id: form
    objectName: "serialConnectionForm"
    required property AppController appController
    property bool editing: false
    readonly property bool batchMode: !editing && multiplePorts.checked
    readonly property var requestedPorts: batchMode ? serialMultiPicker.selectedKeys
        : (serialPortInput.text.trim() ? [serialPortInput.text.trim()] : [])
    property bool serialMcpExpanded: false
    property list<string> serialPorts
    signal submitRequested()

    function dismissActivePopup(): bool {
        const combos = [
            serialPortPicker, serialMultiPicker, serialBaudCombo, serialParityCombo,
            serialDataBitsCombo, serialStopBitsCombo, serialFlowCombo,
            serialLineEndingCombo
        ];
        for (let i = 0; i < combos.length; ++i) {
            if (combos[i].popup.opened) {
                combos[i].popup.close();
                return true;
            }
        }
        return false;
    }

    function initialize(data) {
        serialMcpExpanded = false;
        multiplePorts.checked = false;
        serialMultiPicker.clearTag();
        serialPorts = appController ? appController.availableSerialPorts() : [];
        serialPortInput.text = data.portName ?? (serialPorts.length > 0 ? serialPorts[0] : "");
        serialPortPicker.currentIndex = serialPorts.indexOf(serialPortInput.text);
        serialBaudCombo.restore(data.baudRate ?? 115200);
        serialDataBitsCombo.restore(data.dataBits ?? 8);
        serialParityCombo.restore(data.parity ?? 0);
        serialStopBitsCombo.restore(data.stopBits ?? 1);
        serialFlowCombo.restore(data.flowControl ?? 0);
        serialLineEndingCombo.restore(data.interactiveLineEnding || "cr");
        serialReconnectSpin.value = data.reconnectSeconds || 0;
        serialLabelInput.text = data.label || "";
        serialLfCheck.checked = data.lfImpliesCr === true;
        serialPromptInput.text = data.interactivePromptPattern || "";
        serialRemoteEchoCheck.checked = data.interactiveRemoteEcho !== false;
    }

    function submit(workspaceController, editingSessionId, editingPaneId) {
        const ports = requestedPorts.slice();
        if (ports.length === 0) {
            return qsTr("Please enter or select a serial port.");
        }
        const baud = serialBaudCombo.currentValue;
        if (editingSessionId.length > 0) {
            if (!workspaceController.updateSavedSerial(
                editingSessionId, ports[0], baud,
                serialDataBitsCombo.currentValue,
                serialParityCombo.currentValue,
                serialStopBitsCombo.currentValue,
                serialFlowCombo.currentValue,
                serialLfCheck.checked, serialReconnectSpin.value, serialLabelInput.text,
                serialPromptInput.text, serialLineEndingCombo.currentValue,
                serialRemoteEchoCheck.checked))
                return workspaceController.lastCreateError() || qsTr("Could not save the session.");
        } else {
            for (const portName of ports) {
                const paneId = workspaceController.createSerialTab(
                    portName, baud,
                    serialDataBitsCombo.currentValue,
                    serialParityCombo.currentValue,
                    serialStopBitsCombo.currentValue,
                    serialFlowCombo.currentValue,
                    serialLfCheck.checked, serialReconnectSpin.value, serialLabelInput.text,
                    !editingPaneId, serialPromptInput.text, serialLineEndingCombo.currentValue,
                    serialRemoteEchoCheck.checked, editingPaneId);
                if (!paneId)
                    return workspaceController.lastCreateError() || qsTr("Could not open the serial session.");
                // 已打开的端口移出多选，失败后再次提交不会重复建标签。
                if (batchMode)
                    serialMultiPicker.removeTagAtKey(portName);
            }
        }
        return "";
    }

    Layout.fillWidth: true
    spacing: 10

    Rectangle {
        Layout.fillWidth: true
        implicitHeight: serialPortCol.implicitHeight + 24
        radius: Tokens.radiusCard
        color: HusTheme.Primary.colorBgElevated
        border.width: 1
        border.color: HusTheme.Primary.colorBorderSecondary

        ColumnLayout {
            id: serialPortCol
            anchors.fill: parent
            anchors.margins: 12
            spacing: 8

            RowLayout {
                spacing: 8
                HusIconText { iconSource: HusIcon.UsbOutlined; iconSize: 14; colorIcon: HusTheme.Primary.colorPrimary }
                HusText { text: qsTr("Serial port & framing"); font.pixelSize: Tokens.fontEmphasis; font.weight: Font.DemiBold }
            }

            GridLayout {
                Layout.fillWidth: true
                columns: 2
                columnSpacing: 12
                rowSpacing: 8

                HusText { text: qsTr("Port"); Layout.preferredWidth: 140 }
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 6
                    HusInput {
                        id: serialPortInput
                        visible: !form.batchMode
                        Layout.fillWidth: true
                        placeholderText: qsTr("/dev/ttyUSB0 or COM3")
                        onAccepted: form.submitRequested()
                    }
                    HusSelect {
                        id: serialPortPicker
                        visible: !form.batchMode && form.serialPorts.length > 0
                        Layout.preferredWidth: 150
                        clearEnabled: false
                        placeholderText: qsTr("Detected")
                        model: {
                            const out = [];
                            for (let i = 0; i < form.serialPorts.length; ++i)
                                out.push({ label: form.serialPorts[i], value: form.serialPorts[i] });
                            return out;
                        }
                        onModelChanged: currentIndex = form.serialPorts.indexOf(serialPortInput.text)
                        onActivated: function(idx) {
                            if (idx >= 0 && idx < form.serialPorts.length)
                                serialPortInput.text = form.serialPorts[idx];
                        }
                    }
                    HusMultiSelect {
                        id: serialMultiPicker
                        objectName: "serialMultiPicker"
                        visible: form.batchMode
                        Layout.fillWidth: true
                        searchEnabled: false
                        placeholderText: qsTranslate("SessionPage", "Select one or more serial ports")
                        options: form.serialPorts.map(port => ({ key: port, label: port }))
                    }
                    HusCheckBox {
                        id: multiplePorts
                        objectName: "serialBatchMode"
                        visible: !form.editing && (checked || form.serialPorts.length > 1)
                        text: qsTr("Multi-select")
                    }
                    HusButton {
                        text: qsTr("Refresh")
                        onClicked: {
                            if (form.appController) {
                                const selected = serialMultiPicker.selectedKeys;
                                serialMultiPicker.clearTag();
                                form.serialPorts = form.appController.availableSerialPorts();
                                for (const port of selected)
                                    serialMultiPicker.appendTag(port);
                                if (form.serialPorts.length > 0 && serialPortInput.text.length === 0)
                                    serialPortInput.text = form.serialPorts[0];
                                serialPortPicker.currentIndex = form.serialPorts.indexOf(serialPortInput.text);
                            }
                        }
                    }
                }

                HusText { text: qsTr("Baud Rate"); Layout.preferredWidth: 140 }
                SessionChoice {
                    id: serialBaudCombo
                    objectName: "serialBaudChoice"
                    Layout.fillWidth: true
                    clearEnabled: false
                    presetModel: [
                        { label: "110", value: 110 }, { label: "300", value: 300 },
                        { label: "600", value: 600 }, { label: "1200", value: 1200 },
                        { label: "2400", value: 2400 }, { label: "4800", value: 4800 },
                        { label: "9600", value: 9600 }, { label: "19200", value: 19200 },
                        { label: "38400", value: 38400 }, { label: "57600", value: 57600 },
                        { label: "115200", value: 115200 }, { label: "230400", value: 230400 },
                        { label: "460800", value: 460800 }, { label: "921600", value: 921600 }
                    ]
                }

                HusText { text: qsTr("Parity"); Layout.preferredWidth: 140 }
                SessionChoice {
                    id: serialParityCombo
                    Layout.fillWidth: true
                    clearEnabled: false
                    presetModel: [
                        { label: qsTr("None"), value: 0 },
                        { label: qsTr("Even"), value: 2 },
                        { label: qsTr("Odd"), value: 3 },
                        { label: qsTr("Mark"), value: 5 },
                        { label: qsTr("Space"), value: 4 }
                    ]
                }

                HusText { text: qsTr("Data Bits"); Layout.preferredWidth: 140 }
                SessionChoice {
                    id: serialDataBitsCombo
                    Layout.fillWidth: true
                    clearEnabled: false
                    presetModel: [
                        { label: "5", value: 5 }, { label: "6", value: 6 },
                        { label: "7", value: 7 }, { label: "8", value: 8 }
                    ]
                    currentIndex: 3
                }

                HusText { text: qsTr("Stop Bits"); Layout.preferredWidth: 140 }
                SessionChoice {
                    id: serialStopBitsCombo
                    Layout.fillWidth: true
                    clearEnabled: false
                    presetModel: [
                        { label: "1", value: 1 },
                        { label: "1.5", value: 3 },
                        { label: "2", value: 2 }
                    ]
                }

                HusText { text: qsTr("Flow Control"); Layout.preferredWidth: 140 }
                SessionChoice {
                    id: serialFlowCombo
                    Layout.fillWidth: true
                    clearEnabled: false
                    presetModel: [
                        { label: qsTr("None"), value: 0 },
                        { label: qsTr("Hardware (RTS/CTS)"), value: 1 },
                        { label: qsTr("Software (XON/XOFF)"), value: 2 }
                    ]
                }
            }
        }
    }

    Rectangle {
        Layout.fillWidth: true
        implicitHeight: serialSessCol.implicitHeight + 24
        radius: Tokens.radiusCard
        color: HusTheme.Primary.colorBgElevated
        border.width: 1
        border.color: HusTheme.Primary.colorBorderSecondary

        ColumnLayout {
            id: serialSessCol
            anchors.fill: parent
            anchors.margins: 12
            spacing: 8

            RowLayout {
                spacing: 8
                HusIconText { iconSource: HusIcon.SettingOutlined; iconSize: 14; colorIcon: HusTheme.Primary.colorPrimary }
                HusText { text: qsTr("Session & Reconnect"); font.pixelSize: Tokens.fontEmphasis; font.weight: Font.DemiBold }
            }

            GridLayout {
                Layout.fillWidth: true
                columns: 2
                columnSpacing: 12
                rowSpacing: 8

                HusText { text: qsTr("Reconnect Time (s)"); Layout.preferredWidth: 140 }
                HusInputInteger {
                    id: serialReconnectSpin
                    Layout.preferredWidth: 140
                    min: 0
                    max: 86400
                    value: 0
                }

                HusText { text: qsTr("Label"); Layout.preferredWidth: 140 }
                HusInput {
                    id: serialLabelInput
                    Layout.fillWidth: true
                    placeholderText: qsTr("Optional session name")
                    onAccepted: form.submitRequested()
                }

                Item { Layout.preferredWidth: 140 }
                HusCheckBox {
                    id: serialLfCheck
                    text: qsTr("LF automatic carriage return (LF → CRLF)")
                }
            }
        }
    }

    // 可折叠 MCP 交互命令抽屉
    Rectangle {
        Layout.fillWidth: true
        implicitHeight: mcpDrawerCol.implicitHeight + 20
        radius: Tokens.radiusCard
        color: HusTheme.Primary.colorBgElevated
        border.width: 1
        border.color: HusTheme.Primary.colorBorderSecondary

        ColumnLayout {
            id: mcpDrawerCol
            anchors.fill: parent
            anchors.margins: 10
            spacing: 8

            Item {
                Layout.fillWidth: true
                implicitHeight: mcpHeaderRow.implicitHeight

                MouseArea {
                    anchors.fill: parent
                    cursorShape: Qt.PointingHandCursor
                    onClicked: form.serialMcpExpanded = !form.serialMcpExpanded
                }

                RowLayout {
                    id: mcpHeaderRow
                    anchors.fill: parent
                    spacing: 8
                    HusIconText { iconSource: HusIcon.RobotOutlined; iconSize: 14; colorIcon: HusTheme.Primary.colorPrimary }
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 1
                        HusText { text: qsTr("MCP interactive commands"); font.pixelSize: Tokens.fontEmphasis; font.weight: Font.DemiBold }
                        HusText {
                            Layout.fillWidth: true
                            wrapMode: Text.WordWrap
                            text: qsTr("Optional prompt regex, line ending and echo settings for AI tools")
                            font.pixelSize: Tokens.fontCaption
                            color: HusTheme.Primary.colorTextSecondary
                        }
                    }
                    HusIconButton {
                        iconSource: form.serialMcpExpanded ? HusIcon.UpOutlined : HusIcon.DownOutlined
                        iconSize: 12
                        type: HusButton.Type_Text
                        Accessible.name: form.serialMcpExpanded ? qsTr("Collapse") : qsTr("Expand")
                        onClicked: form.serialMcpExpanded = !form.serialMcpExpanded
                    }
                }
            }

            GridLayout {
                visible: form.serialMcpExpanded
                Layout.fillWidth: true
                columns: 2
                columnSpacing: 12
                rowSpacing: 8

                HusText { text: qsTr("MCP command prompt (regex)"); Layout.preferredWidth: 165 }
                HusInput {
                    id: serialPromptInput
                    Layout.fillWidth: true
                    placeholderText: qsTr("Leave empty to finish by idle detection")
                    onAccepted: form.submitRequested()
                }

                HusText { text: qsTr("MCP command line ending"); Layout.preferredWidth: 165 }
                SessionChoice {
                    id: serialLineEndingCombo
                    Layout.fillWidth: true
                    clearEnabled: false
                    presetModel: [
                        { label: "CR", value: "cr" },
                        { label: "LF", value: "lf" },
                        { label: "CRLF", value: "crlf" }
                    ]
                }

                Item { Layout.preferredWidth: 165 }
                HusCheckBox {
                    id: serialRemoteEchoCheck
                    text: qsTr("Device echoes command input")
                    checked: true
                }
            }
        }
    }
}
