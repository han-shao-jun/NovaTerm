pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import HuskarUI.Basic
import NovaTerm.App
import ".."

// 1:1 复刻原 McpSettingsDialog：顶部服务配置与接入操作卡片 + “会话授权”标题行/接管按钮 + 10 列会话授权表 + 提权凭据内联设置。
Item {
    id: mcpOverlay
    objectName: "mcpSettingsDialog"

    property bool open: false
    property bool escapeShortcutEnabled: true
    property var controller: null
    // 按会话 ID 记住选中项；列表刷新会重置模型并可能重排，行号不可靠。
    property string selectedSessionId: ""
    property bool selectedCanTakeOver: false
    property string credentialSessionId: ""
    property string credentialSessionTitle: ""

    signal closed()

    function clearCredentialInputs() {
        sudoPassInput.text = "";
        suPassInput.text = "";
    }

    function dismissActivePopup(): bool {
        if (listenAddrSelect.popup.opened) {
            listenAddrSelect.popup.close();
            return true;
        }
        return false;
    }

    function dismissInlineCard(): bool {
        if (credentialSessionId.length > 0) {
            credentialSessionId = "";
            clearCredentialInputs();
            return true;
        }
        return false;
    }

    anchors.fill: parent
    visible: open
    focus: open
    z: 960

    onOpenChanged: {
        if (open) {
            forceActiveFocus();
            if (controller) {
                selectedSessionId = "";
                selectedCanTakeOver = false;
                credentialSessionId = "";
                clearCredentialInputs();
                controller.refresh();
            }
        } else {
            credentialSessionId = "";
            clearCredentialInputs();
            closed();
        }
    }

    Shortcut {
        sequences: [StandardKey.Cancel]
        enabled: mcpOverlay.escapeShortcutEnabled && mcpOverlay.open
        onActivated: {
            if (!mcpOverlay.dismissActivePopup() && !mcpOverlay.dismissInlineCard())
                mcpOverlay.open = false;
        }
    }

    // Qt 6 会在 HusSelect 下拉框（CloseOnEscape）展开时拦截窗口级 Shortcut；
    // 这里在 AfterItem 兜底处理 Esc，按“下拉框 → 内联卡片 → 弹窗”分层关闭。
    Keys.priority: Keys.AfterItem
    Keys.onPressed: function(event) {
        if (!mcpOverlay.open || event.isAutoRepeat)
            return;
        const mods = event.modifiers & ~Qt.KeypadModifier;
        if (mods === Qt.NoModifier && event.key === Qt.Key_Escape) {
            if (!mcpOverlay.dismissActivePopup() && !mcpOverlay.dismissInlineCard())
                mcpOverlay.open = false;
            event.accepted = true;
        }
    }

    ModalFrame {
        cardWidth: Math.min(1040, parent.width - 40)
        cardHeight: Math.min(660, parent.height - 40)
        onDismissRequested: mcpOverlay.open = false

        ColumnLayout {
            anchors.fill: parent
            spacing: 0

            // 标题栏
            RowLayout {
                Layout.fillWidth: true
                Layout.preferredHeight: 44
                Layout.leftMargin: 20
                Layout.rightMargin: 10

                HusText {
                    Layout.fillWidth: true
                    text: qsTr("AI MCP access")
                    font.pixelSize: Tokens.fontTitle
                    font.weight: Font.DemiBold
                }

                HusIconButton {
                    id: mcpCloseBtn
                    objectName: "mcpCloseButton"
                    iconSource: HusIcon.CloseOutlined
                    iconSize: 13
                    type: HusButton.Type_Text
                    Accessible.name: qsTr("Close")
                    onClicked: mcpOverlay.open = false
                    HusToolTip {
                        visible: mcpCloseBtn.hovered
                        text: qsTr("Close")
                        position: HusToolTip.Position_Bottom
                    }
                }
            }

            Rectangle { Layout.fillWidth: true; Layout.preferredHeight: 1; color: HusTheme.Primary.colorBorderSecondary }

            Flickable {
                id: mcpFlick
                Layout.fillWidth: true
                Layout.fillHeight: true
                contentWidth: width
                contentHeight: Math.max(height, mcpBodyCol.implicitHeight + 32)
                boundsBehavior: Flickable.StopAtBounds
                clip: true
                ScrollBar.vertical: HusScrollBar { policy: ScrollBar.AsNeeded }

                ColumnLayout {
                    id: mcpBodyCol
                    width: mcpFlick.width - 32
                    height: Math.max(mcpFlick.height - 32, implicitHeight)
                    x: 16
                    y: 16
                    spacing: 12

                // ── 顶部 MCP 服务配置与接入操作卡片 ────────────
                Rectangle {
                    Layout.fillWidth: true
                    implicitHeight: serviceCardCol.implicitHeight + 24
                    radius: Tokens.radiusCard
                    color: HusTheme.Primary.colorBgElevated
                    border.width: 1
                    border.color: HusTheme.Primary.colorBorderSecondary

                    ColumnLayout {
                        id: serviceCardCol
                        anchors.fill: parent
                        anchors.margins: 12
                        spacing: 10

                        // 顶部控制栏：总开关、局域网开关、监听地址选择（窄窗自动折行）
                        Flow {
                            enabled: mcpOverlay.controller !== null && mcpOverlay.controller.serviceAvailable
                            Layout.fillWidth: true
                            spacing: 12

                            HusCheckBox {
                                objectName: "mcpEnabledCheck"
                                height: 32
                                text: qsTr("Enable local MCP access")
                                Binding on checked {
                                    value: mcpOverlay.controller ? mcpOverlay.controller.enabled : false
                                }
                                onToggled: if (mcpOverlay.controller) mcpOverlay.controller.setEnabled(checked)
                            }

                            HusCheckBox {
                                objectName: "mcpLanAccessCheck"
                                height: 32
                                text: qsTr("Allow LAN access")
                                Binding on checked {
                                    value: mcpOverlay.controller ? mcpOverlay.controller.lanAccess : false
                                }
                                onToggled: if (mcpOverlay.controller) mcpOverlay.controller.setLanAccess(checked)
                            }

                            HusSelect {
                                id: listenAddrSelect
                                objectName: "mcpListenAddressSelect"
                                width: 210
                                clearEnabled: false
                                enabled: mcpOverlay.controller !== null && mcpOverlay.controller.lanAccess
                                model: {
                                    const opts = mcpOverlay.controller ? mcpOverlay.controller.listenAddressOptions : ["127.0.0.1"];
                                    const out = [];
                                    for (let i = 0; i < opts.length; ++i)
                                        out.push({ label: opts[i], value: opts[i] });
                                    return out;
                                }
                                function syncCurrentIndex() {
                                    if (!mcpOverlay.controller) {
                                        currentIndex = 0;
                                        return;
                                    }
                                    const idx = mcpOverlay.controller.listenAddressOptions.indexOf(mcpOverlay.controller.listenAddress);
                                    currentIndex = idx >= 0 ? idx : 0;
                                }
                                onModelChanged: syncCurrentIndex()
                                Binding on currentIndex {
                                    value: {
                                        if (!mcpOverlay.controller) return 0;
                                        const idx = mcpOverlay.controller.listenAddressOptions.indexOf(mcpOverlay.controller.listenAddress);
                                        return idx >= 0 ? idx : 0;
                                    }
                                }
                                onActivated: function(idx) {
                                    if (mcpOverlay.controller && idx >= 0)
                                        mcpOverlay.controller.setListenAddress(mcpOverlay.controller.listenAddressOptions[idx]);
                                }
                            }
                        }

                        // 状态行
                        HusText {
                            objectName: "mcpStatusText"
                            Layout.fillWidth: true
                            text: mcpOverlay.controller ? mcpOverlay.controller.statusText : ""
                            wrapMode: Text.WordWrap
                            font.pixelSize: Tokens.fontBody
                            color: HusTheme.Primary.colorTextSecondary
                        }

                        // 4 个操作按钮（窄窗时自动折行，杜绝超出卡片边界）
                        Flow {
                            Layout.fillWidth: true
                            spacing: 8

                            HusButton {
                                type: HusButton.Type_Primary
                                text: qsTr("Copy MCP configuration")
                                onClicked: if (mcpOverlay.controller) mcpOverlay.controller.copyMcpConfiguration()
                            }
                            HusButton {
                                text: qsTr("Copy for CC Switch")
                                onClicked: if (mcpOverlay.controller) mcpOverlay.controller.copyForCcSwitch()
                            }
                            HusButton {
                                text: qsTr("Clear upload confirmation memory")
                                onClicked: if (mcpOverlay.controller) mcpOverlay.controller.clearUploadMemory()
                            }
                            HusButton {
                                text: qsTr("Reset access token")
                                onClicked: if (mcpOverlay.controller) mcpOverlay.controller.resetAccessToken()
                            }
                        }
                    }
                }

                // ── 会话授权标题行 + 接管选中会话按钮 ───────────
                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8

                    HusIconText { iconSource: HusIcon.SafetyOutlined; iconSize: 15; colorIcon: HusTheme.Primary.colorPrimary }
                    HusText { Layout.fillWidth: true; text: qsTr("Session authorization"); font.pixelSize: Tokens.fontEmphasis; font.weight: Font.DemiBold }
                    HusButton {
                        text: qsTr("Take over selected session")
                        enabled: mcpOverlay.selectedSessionId.length > 0 && mcpOverlay.selectedCanTakeOver
                        onClicked: {
                            if (mcpOverlay.controller && mcpOverlay.selectedSessionId.length > 0)
                                mcpOverlay.controller.takeOverSession(mcpOverlay.selectedSessionId);
                        }
                    }
                }

                // ── 10 列会话授权表（窄窗支持水平滚动，确保 Session 列不被压扁）──
                Flickable {
                    id: permTableFlick
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    Layout.minimumHeight: 120
                    contentWidth: Math.max(width, 820)
                    contentHeight: height
                    flickableDirection: Flickable.HorizontalFlick
                    boundsBehavior: Flickable.StopAtBounds
                    clip: true
                    ScrollBar.horizontal: HusScrollBar { policy: ScrollBar.AsNeeded }

                    ColumnLayout {
                        width: permTableFlick.contentWidth
                        height: permTableFlick.height
                        spacing: 6

                        // ── 10 列会话授权表头 ──────────────────────────
                        Rectangle {
                            Layout.fillWidth: true
                            Layout.preferredHeight: 30
                            radius: Tokens.radiusSmall
                            color: HusTheme.Primary.colorFillQuaternary

                            RowLayout {
                                anchors.fill: parent
                                anchors.leftMargin: 8
                                anchors.rightMargin: 8
                                spacing: 6

                                HusText { Layout.fillWidth: true; Layout.minimumWidth: 120; text: qsTr("Session"); font.pixelSize: Tokens.fontCaption; font.weight: Font.DemiBold }
                                HusText { Layout.preferredWidth: 70; text: qsTr("State"); font.pixelSize: Tokens.fontCaption; font.weight: Font.DemiBold }
                                HusText { Layout.preferredWidth: 56; horizontalAlignment: Text.AlignHCenter; text: qsTr("Read"); font.pixelSize: Tokens.fontCaption; font.weight: Font.DemiBold }
                                HusText { Layout.preferredWidth: 64; horizontalAlignment: Text.AlignHCenter; text: qsTr("Transfer"); font.pixelSize: Tokens.fontCaption; font.weight: Font.DemiBold }
                                HusText { Layout.preferredWidth: 64; horizontalAlignment: Text.AlignHCenter; text: qsTr("Command"); font.pixelSize: Tokens.fontCaption; font.weight: Font.DemiBold }
                                HusText { Layout.preferredWidth: 64; horizontalAlignment: Text.AlignHCenter; text: qsTr("Elevation"); font.pixelSize: Tokens.fontCaption; font.weight: Font.DemiBold }
                                HusText { Layout.preferredWidth: 56; horizontalAlignment: Text.AlignHCenter; text: qsTr("Clear"); font.pixelSize: Tokens.fontCaption; font.weight: Font.DemiBold }
                                HusText { Layout.preferredWidth: 60; horizontalAlignment: Text.AlignHCenter; text: qsTr("Relaxed"); font.pixelSize: Tokens.fontCaption; font.weight: Font.DemiBold }
                                HusText { Layout.preferredWidth: 88; horizontalAlignment: Text.AlignHCenter; text: qsTr("Creds"); font.pixelSize: Tokens.fontCaption; font.weight: Font.DemiBold }
                                HusText { Layout.preferredWidth: 86; text: qsTr("Operation"); font.pixelSize: Tokens.fontCaption; font.weight: Font.DemiBold }
                            }
                        }

                        // ── 会话行列表 + 空状态 ────────────────────────
                        Item {
                            Layout.fillWidth: true
                            Layout.fillHeight: true

                            ListView {
                                id: permList
                                anchors.fill: parent
                                clip: true
                                spacing: 2
                                boundsBehavior: Flickable.StopAtBounds
                                ScrollBar.vertical: HusScrollBar { policy: ScrollBar.AsNeeded }
                                model: mcpOverlay.controller ? mcpOverlay.controller.sessionsModel : null

                                Connections {
                                    target: mcpOverlay.controller ? mcpOverlay.controller.sessionsModel : null
                                    function onModelReset() {
                                        if (!mcpOverlay.controller || mcpOverlay.selectedSessionId.length === 0)
                                            return;
                                        if (!mcpOverlay.controller.hasSession(mcpOverlay.selectedSessionId)) {
                                            mcpOverlay.selectedSessionId = "";
                                            mcpOverlay.selectedCanTakeOver = false;
                                        }
                                    }
                                }

                                delegate: Rectangle {
                                    id: permRow
                                    required property int index
                                    required property string sessionId
                                    required property string title
                                    required property string stateText
                                    required property bool readOutput
                                    required property bool fileTransfer
                                    required property bool fileTransferEnabled
                                    required property bool terminalInput
                                    required property bool elevation
                                    required property bool elevationEnabled
                                    required property bool clearTerminal
                                    required property bool clearTerminalEnabled
                                    required property bool relaxedPermissions
                                    required property bool relaxedPermissionsEnabled
                                    required property string credentialsText
                                    required property string operationText
                                    required property bool canTakeOver

                                    // 模型重置会重建委托，创建时同步选中行的可接管状态。
                                    Component.onCompleted: {
                                        if (mcpOverlay.selectedSessionId === permRow.sessionId)
                                            mcpOverlay.selectedCanTakeOver = permRow.canTakeOver;
                                    }
                                    onCanTakeOverChanged: {
                                        if (mcpOverlay.selectedSessionId === permRow.sessionId)
                                            mcpOverlay.selectedCanTakeOver = permRow.canTakeOver;
                                    }

                                    width: permList.width
                                    height: 36
                                    radius: Tokens.radiusSmall
                                    color: mcpOverlay.selectedSessionId === permRow.sessionId
                                        ? HusTheme.Primary.colorPrimaryBg
                                        : (permRow.index % 2 === 1 ? HusTheme.Primary.colorFillQuaternary : "transparent")
                                    Behavior on color { ColorAnimation { duration: Tokens.durationFast } }

                                    MouseArea {
                                        anchors.fill: parent
                                        onClicked: {
                                            mcpOverlay.selectedSessionId = permRow.sessionId;
                                            mcpOverlay.selectedCanTakeOver = permRow.canTakeOver;
                                        }
                                    }

                                    RowLayout {
                                        anchors.fill: parent
                                        anchors.leftMargin: 8
                                        anchors.rightMargin: 8
                                        spacing: 6

                                        HusText { Layout.fillWidth: true; Layout.minimumWidth: 120; text: permRow.title; elide: Text.ElideRight; font.pixelSize: Tokens.fontBody }
                                        HusText { Layout.preferredWidth: 70; text: permRow.stateText; elide: Text.ElideRight; font.pixelSize: Tokens.fontCaption; color: HusTheme.Primary.colorTextSecondary }

                                        // Col 2: ReadOutput
                                        Item {
                                            Layout.preferredWidth: 56; Layout.fillHeight: true
                                            HusCheckBox {
                                                anchors.centerIn: parent
                                                Binding on checked { value: permRow.readOutput }
                                                onToggled: if (mcpOverlay.controller) mcpOverlay.controller.togglePermission(permRow.sessionId, 2)
                                            }
                                        }
                                        // Col 3: FileTransfer
                                        Item {
                                            Layout.preferredWidth: 64; Layout.fillHeight: true
                                            HusCheckBox {
                                                anchors.centerIn: parent
                                                Binding on checked { value: permRow.fileTransfer }
                                                enabled: permRow.fileTransferEnabled
                                                onToggled: if (mcpOverlay.controller) mcpOverlay.controller.togglePermission(permRow.sessionId, 3)
                                            }
                                        }
                                        // Col 4: TerminalInput
                                        Item {
                                            Layout.preferredWidth: 64; Layout.fillHeight: true
                                            HusCheckBox {
                                                anchors.centerIn: parent
                                                Binding on checked { value: permRow.terminalInput }
                                                onToggled: if (mcpOverlay.controller) mcpOverlay.controller.togglePermission(permRow.sessionId, 4)
                                            }
                                        }
                                        // Col 5: Elevation
                                        Item {
                                            Layout.preferredWidth: 64; Layout.fillHeight: true
                                            HusCheckBox {
                                                anchors.centerIn: parent
                                                Binding on checked { value: permRow.elevation }
                                                enabled: permRow.elevationEnabled
                                                onToggled: if (mcpOverlay.controller) mcpOverlay.controller.togglePermission(permRow.sessionId, 5)
                                            }
                                        }
                                        // Col 6: ClearTerminal
                                        Item {
                                            Layout.preferredWidth: 56; Layout.fillHeight: true
                                            HusCheckBox {
                                                anchors.centerIn: parent
                                                Binding on checked { value: permRow.clearTerminal }
                                                enabled: permRow.clearTerminalEnabled
                                                onToggled: if (mcpOverlay.controller) mcpOverlay.controller.togglePermission(permRow.sessionId, 6)
                                            }
                                        }
                                        // Col 7: RelaxedPermissions
                                        Item {
                                            Layout.preferredWidth: 60; Layout.fillHeight: true
                                            HusCheckBox {
                                                anchors.centerIn: parent
                                                Binding on checked { value: permRow.relaxedPermissions }
                                                enabled: permRow.relaxedPermissionsEnabled
                                                onToggled: if (mcpOverlay.controller) mcpOverlay.controller.togglePermission(permRow.sessionId, 7)
                                            }
                                        }
                                        // Col 8: Credentials button
                                        HusButton {
                                            Layout.preferredWidth: 88
                                            Layout.preferredHeight: 26
                                            text: permRow.credentialsText
                                            type: HusButton.Type_Text
                                            onClicked: {
                                                mcpOverlay.credentialSessionId = permRow.sessionId;
                                                mcpOverlay.credentialSessionTitle = permRow.title;
                                                mcpOverlay.clearCredentialInputs();
                                            }
                                        }
                                        // Col 9: Operation
                                        HusText {
                                            Layout.preferredWidth: 86
                                            text: permRow.operationText
                                            elide: Text.ElideRight
                                            font.pixelSize: Tokens.fontCaption
                                            color: HusTheme.Primary.colorTextSecondary
                                        }
                                    }
                                }
                            }

                            EmptyState {
                                anchors.centerIn: parent
                                visible: permList.count === 0
                                iconSource: HusIcon.ApiOutlined
                                title: (mcpOverlay.controller && !mcpOverlay.controller.serviceAvailable)
                                    ? qsTr("MCP service unavailable")
                                    : qsTr("No active terminal sessions")
                                description: (mcpOverlay.controller && !mcpOverlay.controller.serviceAvailable)
                                    ? qsTr("MCP access is disabled for this session.")
                                    : qsTr("Open a terminal session to grant AI MCP access to it.")
                            }
                        }
                    }
                }

                // 提权凭据内联卡片（点击某行凭据列展开，不回填已存密码）
                Rectangle {
                    visible: mcpOverlay.credentialSessionId.length > 0
                    Layout.fillWidth: true
                    implicitHeight: credCol.implicitHeight + 20
                    radius: Tokens.radiusCard
                    color: HusTheme.Primary.colorBgElevated
                    border.width: 1
                    border.color: HusTheme.Primary.colorPrimary

                    ColumnLayout {
                        id: credCol
                        anchors.fill: parent
                        anchors.margins: 10
                        spacing: 8

                        RowLayout {
                            Layout.fillWidth: true
                            HusText {
                                Layout.fillWidth: true
                                text: qsTr("Elevation credentials — %1").arg(mcpOverlay.credentialSessionTitle)
                                font.pixelSize: Tokens.fontEmphasis
                                font.weight: Font.DemiBold
                            }
                            HusIconButton {
                                id: credCloseBtn
                                iconSource: HusIcon.CloseOutlined
                                iconSize: 11
                                type: HusButton.Type_Text
                                Accessible.name: qsTr("Close")
                                onClicked: mcpOverlay.dismissInlineCard()
                                HusToolTip {
                                    visible: credCloseBtn.hovered
                                    text: qsTr("Close")
                                    position: HusToolTip.Position_Top
                                }
                            }
                        }

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 8
                            HusText { text: qsTr("sudo password"); Layout.preferredWidth: 110 }
                            HusInput {
                                id: sudoPassInput
                                Layout.fillWidth: true
                                echoMode: TextInput.Password
                                placeholderText: qsTr("New password")
                                onAccepted: {
                                    if (mcpOverlay.controller && text.length > 0) {
                                        mcpOverlay.controller.setElevationCredential(mcpOverlay.credentialSessionId, "sudo", text, false);
                                        text = "";
                                    }
                                }
                            }
                            HusButton {
                                type: HusButton.Type_Primary
                                text: qsTr("Save")
                                enabled: sudoPassInput.text.length > 0
                                onClicked: {
                                    if (mcpOverlay.controller && sudoPassInput.text.length > 0) {
                                        mcpOverlay.controller.setElevationCredential(mcpOverlay.credentialSessionId, "sudo", sudoPassInput.text, false);
                                        sudoPassInput.text = "";
                                    }
                                }
                            }
                            DangerButton {
                                text: qsTr("Delete")
                                onClicked: if (mcpOverlay.controller) mcpOverlay.controller.setElevationCredential(mcpOverlay.credentialSessionId, "sudo", "", true)
                            }
                        }

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 8
                            HusText { text: qsTr("su root password"); Layout.preferredWidth: 110 }
                            HusInput {
                                id: suPassInput
                                Layout.fillWidth: true
                                echoMode: TextInput.Password
                                placeholderText: qsTr("New password")
                                onAccepted: {
                                    if (mcpOverlay.controller && text.length > 0) {
                                        mcpOverlay.controller.setElevationCredential(mcpOverlay.credentialSessionId, "su", text, false);
                                        text = "";
                                    }
                                }
                            }
                            HusButton {
                                type: HusButton.Type_Primary
                                text: qsTr("Save")
                                enabled: suPassInput.text.length > 0
                                onClicked: {
                                    if (mcpOverlay.controller && suPassInput.text.length > 0) {
                                        mcpOverlay.controller.setElevationCredential(mcpOverlay.credentialSessionId, "su", suPassInput.text, false);
                                        suPassInput.text = "";
                                    }
                                }
                            }
                            DangerButton {
                                text: qsTr("Delete")
                                onClicked: if (mcpOverlay.controller) mcpOverlay.controller.setElevationCredential(mcpOverlay.credentialSessionId, "su", "", true)
                            }
                        }
                    }
                }
            }
            }
        }
    }
}
