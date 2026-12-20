pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts
import HuskarUI.Basic
import NovaTerm.App
import ".."

// 1:1 复刻原 SftpPanel：停靠标题栏 + 状态与延迟进度条 + 7 图标紧凑工具栏 + 路径输入框 + 双列可排序文件列表 + 右键菜单 + 权限编辑框。
Rectangle {
    id: sftpRoot
    objectName: "sftpPane"

    property SftpPanelController controller: null
    property string dockArea: "left"
    property bool collapsed: false
    signal dragStarted(real sceneX, real sceneY)
    signal dragMoved(real sceneX, real sceneY)
    signal dragFinished(real sceneX, real sceneY)
    signal toggleCollapseRequested()
    signal closeRequested()

    color: HusTheme.Primary.colorBgContainer
    border.width: 1
    border.color: HusTheme.Primary.colorBorderSecondary

    property string selectedPath: ""
    property string selectedName: ""
    property bool selectedIsDir: false
    property int selectedPerms: 420 // 0644
    property int currentRow: -1
    readonly property bool contextMenuOpen: sftpContextMenu.opened

    // 轻量内联弹层状态（新建目录 / 重命名 / 修改权限）
    property string inlinePromptMode: "" // "" | "mkdir" | "rename" | "chmod"
    property string inlinePromptError: ""
    property string editPath: ""

    function dismissContextMenu(): bool {
        if (sftpContextMenu.opened) {
            sftpContextMenu.close();
            return true;
        }
        return false;
    }

    function selectEntryAt(row: int) {
        if (!sftpRoot.controller || fileListView.count === 0)
            return;
        const clamped = Math.max(0, Math.min(fileListView.count - 1, row));
        const entry = sftpRoot.controller.fileModel.entryAt(clamped);
        if (!entry || !entry.remotePath)
            return;
        sftpRoot.currentRow = clamped;
        sftpRoot.selectedPath = entry.remotePath;
        sftpRoot.selectedName = entry.name;
        sftpRoot.selectedIsDir = entry.isDirectory;
        sftpRoot.selectedPerms = entry.permissions;
        fileListView.positionViewAtIndex(clamped, ListView.Contain);
    }

    function activateSelectedEntry() {
        if (!sftpRoot.controller || sftpRoot.selectedPath.length === 0)
            return;
        if (sftpRoot.controller.fileModel.entryAt(sftpRoot.currentRow).canEnter)
            sftpRoot.controller.navigateTo(sftpRoot.selectedPath);
        else
            downloadFolderDialog.open();
    }

    // 面板级快捷键（Alt+Up / F5 / Ctrl+R / Ctrl+Shift+N）：目录为空时仍可用，不干扰输入框编辑。
    Keys.priority: Keys.AfterItem
    Keys.onPressed: function(event) {
        if (!sftpRoot.controller || sftpRoot.collapsed || sftpRoot.inlinePromptMode.length > 0)
            return;
        const mods = event.modifiers & ~Qt.KeypadModifier;
        if (event.isAutoRepeat)
            return;
        if ((event.key === Qt.Key_F5 && mods === Qt.NoModifier)
            || (event.key === Qt.Key_R && mods === Qt.ControlModifier)) {
            if (sftpRoot.controller.available) {
                sftpRoot.controller.refresh();
                event.accepted = true;
            }
            return;
        }
        if (!sftpRoot.controller.connected || pathInput.activeFocus)
            return;
        if (event.key === Qt.Key_Up && mods === Qt.AltModifier) {
            sftpRoot.controller.navigateUp();
            event.accepted = true;
        } else if (event.key === Qt.Key_N && mods === (Qt.ControlModifier | Qt.ShiftModifier)) {
            sftpRoot.openInlinePrompt("mkdir", "");
            event.accepted = true;
        }
    }

    function openInlinePrompt(mode: string, initialText: string) {
        inlinePromptMode = mode;
        inlinePromptError = "";
        inlineInput.text = initialText;
        inlineInput.forceActiveFocus();
        inlineInput.selectAll();
    }

    function commitInlinePrompt() {
        if (!sftpRoot.controller)
            return;
        const val = inlineInput.text.trim();
        if (sftpRoot.inlinePromptMode === "mkdir") {
            if (val.length === 0) {
                inlinePromptError = qsTr("Please enter a folder name.");
                return;
            }
            sftpRoot.controller.createDirectory(val);
        } else if (sftpRoot.inlinePromptMode === "rename") {
            if (val.length === 0) {
                inlinePromptError = qsTr("Please enter a new name.");
                return;
            }
            sftpRoot.controller.renameEntry(sftpRoot.editPath, val);
        } else if (sftpRoot.inlinePromptMode === "chmod") {
            if (!/^[0-7]{3,4}$/.test(val)) {
                inlinePromptError = qsTr("Enter a 3 or 4 digit octal mode (e.g. 0644).");
                return;
            }
            const parsed = parseInt(val, 8);
            if (isNaN(parsed) || parsed < 0 || parsed > 4095) {
                inlinePromptError = qsTr("Enter a 3 or 4 digit octal mode (e.g. 0644).");
                return;
            }
            sftpRoot.controller.changePermissions(sftpRoot.editPath, parsed);
        }
        sftpRoot.inlinePromptError = "";
        sftpRoot.inlinePromptMode = "";
    }

    Connections {
        target: sftpRoot.controller
        function onActionTargetChanged() {
            sftpRoot.inlinePromptMode = "";
            sftpRoot.inlinePromptError = "";
            sftpRoot.editPath = "";
            sftpRoot.selectedPath = "";
            sftpRoot.currentRow = -1;
            downloadFolderDialog.path = "";
            downloadFolderDialog.close();
            uploadDialog.close();
        }
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        // 停靠面板标题栏（抓手 + 标题拖动停靠 + 折叠 + 关闭）
        DockPanelHeader {
            Layout.fillWidth: true
            Layout.preferredHeight: 32
            title: sftpRoot.controller && sftpRoot.controller.sessionLabel.length > 0
                ? (qsTr("SFTP transfer") + " — " + sftpRoot.controller.sessionLabel)
                : qsTr("SFTP transfer")
            dockArea: sftpRoot.dockArea
            collapsed: sftpRoot.collapsed
            dragHandleObjectName: "sftpDragHandle"
            collapseButtonObjectName: "sftpCollapseButton"
            closeButtonObjectName: "sftpCloseButton"
            onDragStarted: function(sx, sy) { sftpRoot.dragStarted(sx, sy); }
            onDragMoved: function(sx, sy) { sftpRoot.dragMoved(sx, sy); }
            onDragFinished: function(sx, sy) { sftpRoot.dragFinished(sx, sy); }
            onToggleCollapseRequested: sftpRoot.toggleCollapseRequested()
            onCloseRequested: sftpRoot.closeRequested()
        }

        Rectangle {
            visible: !sftpRoot.collapsed
            Layout.fillWidth: true
            Layout.preferredHeight: 1
            color: HusTheme.Primary.colorBorderSecondary
        }

        ColumnLayout {
            visible: !sftpRoot.collapsed
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.margins: 8
            spacing: 6

            // 状态文本
            HusText {
                Layout.fillWidth: true
                text: sftpRoot.controller ? sftpRoot.controller.statusMessage : qsTr("Select an SSH session to browse files.")
                wrapMode: Text.WordWrap
                font.pixelSize: Tokens.fontBody
                color: HusTheme.Primary.colorTextSecondary
            }

            // 延迟显示的传输进度条（400ms 后显示）
            ColumnLayout {
                visible: sftpRoot.controller !== null && sftpRoot.controller.showTransferBar
                Layout.fillWidth: true
                spacing: 2

                HusText {
                    Layout.fillWidth: true
                    text: sftpRoot.controller ? sftpRoot.controller.transferText : ""
                    elide: Text.ElideMiddle
                    font.pixelSize: Tokens.fontCaption
                    color: HusTheme.Primary.colorTextSecondary
                }

                Rectangle {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 6
                    radius: Tokens.radiusSmall
                    color: HusTheme.Primary.colorFillSecondary
                    clip: true

                    Rectangle {
                        height: parent.height
                        width: parent.width * (sftpRoot.controller ? sftpRoot.controller.transferProgress : 0)
                        radius: Tokens.radiusSmall
                        color: HusTheme.Primary.colorPrimary
                    }
                }
            }

            // 7 按钮紧凑工具栏（与原 SftpPanel::buildUi 顺序完全一致）
            RowLayout {
                Layout.fillWidth: true
                spacing: 2
                readonly property bool ready: sftpRoot.controller !== null && sftpRoot.controller.connected && !sftpRoot.controller.busy

                HusIconButton {
                    id: sftpUpBtn
                    objectName: "sftpUpButton"
                    Layout.preferredWidth: 24
                    Layout.preferredHeight: 28
                    iconSource: HusIcon.ArrowUpOutlined
                    iconSize: 13
                    type: HusButton.Type_Text
                    enabled: parent.ready
                    Accessible.name: qsTr("Parent directory")
                    onClicked: if (sftpRoot.controller) sftpRoot.controller.navigateUp()
                    HusToolTip { visible: sftpUpBtn.hovered; text: qsTr("Parent directory (Alt+Up)"); position: HusToolTip.Position_Bottom }
                }
                HusIconButton {
                    id: sftpRefreshBtn
                    objectName: "sftpRefreshButton"
                    Layout.preferredWidth: 24
                    Layout.preferredHeight: 28
                    iconSource: HusIcon.ReloadOutlined
                    iconSize: 13
                    type: HusButton.Type_Text
                    enabled: sftpRoot.controller !== null && sftpRoot.controller.available
                    Accessible.name: qsTr("Refresh")
                    onClicked: if (sftpRoot.controller) sftpRoot.controller.refresh()
                    HusToolTip { visible: sftpRefreshBtn.hovered; text: qsTr("Refresh (F5)"); position: HusToolTip.Position_Bottom }
                }
                HusIconButton {
                    id: sftpPasteBtn
                    objectName: "sftpPastePathButton"
                    Layout.preferredWidth: 24
                    Layout.preferredHeight: 28
                    iconSource: HusIcon.ArrowRightOutlined
                    iconSize: 13
                    type: HusButton.Type_Text
                    enabled: parent.ready
                    Accessible.name: qsTr("Paste path to terminal")
                    onClicked: if (sftpRoot.controller) sftpRoot.controller.requestPastePathToTerminal()
                    HusToolTip { visible: sftpPasteBtn.hovered; text: qsTr("Paste path to terminal"); position: HusToolTip.Position_Bottom }
                }
                HusIconButton {
                    id: sftpSyncTermBtn
                    objectName: "sftpSyncTerminalButton"
                    Layout.preferredWidth: 24
                    Layout.preferredHeight: 28
                    iconSource: HusIcon.EnvironmentOutlined
                    iconSize: 13
                    type: HusButton.Type_Text
                    enabled: parent.ready
                    Accessible.name: qsTr("Sync terminal to SFTP directory")
                    onClicked: if (sftpRoot.controller) sftpRoot.controller.requestSyncTerminalToSftpPath()
                    HusToolTip { visible: sftpSyncTermBtn.hovered; text: qsTr("Sync terminal to SFTP directory"); position: HusToolTip.Position_Bottom }
                }
                HusIconButton {
                    id: sftpSyncFromTermBtn
                    objectName: "sftpSyncFromTerminalButton"
                    Layout.preferredWidth: 24
                    Layout.preferredHeight: 28
                    iconSource: HusIcon.AimOutlined
                    iconSize: 13
                    type: HusButton.Type_Text
                    enabled: parent.ready
                    Accessible.name: qsTr("Sync SFTP to terminal directory")
                    onClicked: if (sftpRoot.controller) sftpRoot.controller.requestSyncSftpFromTerminalPath()
                    HusToolTip { visible: sftpSyncFromTermBtn.hovered; text: qsTr("Sync SFTP to terminal directory"); position: HusToolTip.Position_Bottom }
                }

                Item { Layout.fillWidth: true }

                HusIconButton {
                    id: sftpUploadBtn
                    objectName: "sftpUploadButton"
                    Layout.preferredWidth: 24
                    Layout.preferredHeight: 28
                    iconSource: HusIcon.UploadOutlined
                    iconSize: 13
                    type: HusButton.Type_Text
                    enabled: parent.ready
                    Accessible.name: qsTr("Upload")
                    onClicked: uploadDialog.open()
                    HusToolTip { visible: sftpUploadBtn.hovered; text: qsTr("Upload"); position: HusToolTip.Position_Bottom }
                }
                HusIconButton {
                    id: sftpDownloadBtn
                    objectName: "sftpDownloadButton"
                    Layout.preferredWidth: 24
                    Layout.preferredHeight: 28
                    iconSource: HusIcon.DownloadOutlined
                    iconSize: 13
                    type: HusButton.Type_Text
                    enabled: parent.ready && sftpRoot.selectedPath.length > 0
                    Accessible.name: qsTr("Download")
                    onClicked: downloadFolderDialog.open()
                    HusToolTip { visible: sftpDownloadBtn.hovered; text: qsTr("Download"); position: HusToolTip.Position_Bottom }
                }
            }

            // 远端路径输入框
            HusInput {
                id: pathInput
                objectName: "sftpPathInput"
                Layout.fillWidth: true
                Layout.preferredHeight: 30
                enabled: sftpRoot.controller !== null && sftpRoot.controller.connected
                Binding on text {
                    value: sftpRoot.controller ? sftpRoot.controller.currentPath : "/"
                }
                onAccepted: {
                    if (sftpRoot.controller)
                        sftpRoot.controller.navigateTo(text);
                }
                Keys.onEscapePressed: {
                    text = sftpRoot.controller ? sftpRoot.controller.currentPath : "/";
                    focus = false;
                }
            }

            // 双列表头：Name | Size（支持点击排序与排序方向指示）
            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 24
                color: HusTheme.Primary.colorFillQuaternary
                radius: Tokens.radiusSmall

                readonly property int sortCol: sftpRoot.controller ? sftpRoot.controller.fileModel.sortColumn : 0
                readonly property bool sortAsc: sftpRoot.controller ? sftpRoot.controller.fileModel.sortAscending : true

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 6
                    anchors.rightMargin: 6
                    spacing: 4

                    Item {
                        Layout.fillWidth: true
                        Layout.fillHeight: true

                        RowLayout {
                            anchors.fill: parent
                            spacing: 4
                            HusText {
                                text: qsTr("Name")
                                font.pixelSize: Tokens.fontCaption
                                font.weight: Font.DemiBold
                                color: HusTheme.Primary.colorTextSecondary
                            }
                            HusIconText {
                                visible: sftpRoot.controller !== null && sftpRoot.controller.fileModel.sortColumn === 0
                                iconSource: (sftpRoot.controller && sftpRoot.controller.fileModel.sortAscending)
                                    ? HusIcon.CaretUpOutlined : HusIcon.CaretDownOutlined
                                iconSize: 10
                                colorIcon: HusTheme.Primary.colorPrimary
                            }
                            Item { Layout.fillWidth: true }
                        }

                        MouseArea {
                            anchors.fill: parent
                            cursorShape: Qt.PointingHandCursor
                            onClicked: if (sftpRoot.controller) sftpRoot.controller.fileModel.toggleSort(0)
                        }
                    }

                    Item {
                        Layout.preferredWidth: 74
                        Layout.fillHeight: true

                        RowLayout {
                            anchors.fill: parent
                            spacing: 4
                            Item { Layout.fillWidth: true }
                            HusIconText {
                                visible: sftpRoot.controller !== null && sftpRoot.controller.fileModel.sortColumn === 1
                                iconSource: (sftpRoot.controller && sftpRoot.controller.fileModel.sortAscending)
                                    ? HusIcon.CaretUpOutlined : HusIcon.CaretDownOutlined
                                iconSize: 10
                                colorIcon: HusTheme.Primary.colorPrimary
                            }
                            HusText {
                                text: qsTr("Size")
                                font.pixelSize: Tokens.fontCaption
                                font.weight: Font.DemiBold
                                color: HusTheme.Primary.colorTextSecondary
                            }
                        }

                        MouseArea {
                            anchors.fill: parent
                            cursorShape: Qt.PointingHandCursor
                            onClicked: if (sftpRoot.controller) sftpRoot.controller.fileModel.toggleSort(1)
                        }
                    }
                }
            }

            // 文件树列表 + 居中空状态提示
            Item {
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true

                // 空白区域右键支持在空目录中新建文件夹
                MouseArea {
                    anchors.fill: parent
                    acceptedButtons: Qt.RightButton
                    enabled: sftpRoot.controller !== null && sftpRoot.controller.connected
                    onClicked: function(mouse) {
                        sftpRoot.selectedPath = "";
            sftpRoot.currentRow = -1;
                        sftpRoot.selectedName = "";
                        sftpRoot.selectedIsDir = false;
                        const pt = mapToItem(sftpRoot, mouse.x, mouse.y);
                        sftpContextMenu.x = Math.max(0, Math.min(pt.x, Math.max(0, sftpRoot.width - sftpContextMenu.defaultMenuWidth - 6)));
                        sftpContextMenu.y = Math.max(0, Math.min(pt.y, Math.max(0, sftpRoot.height - 240)));
                        sftpContextMenu.open();
                    }
                }

                ListView {
                    id: fileListView
                    objectName: "sftpFileList"
                    anchors.fill: parent
                    clip: true
                    spacing: 1
                    boundsBehavior: Flickable.StopAtBounds
                    activeFocusOnTab: sftpRoot.controller !== null && sftpRoot.controller.connected && !sftpRoot.collapsed
                    ScrollBar.vertical: HusScrollBar { policy: ScrollBar.AsNeeded }
                    model: sftpRoot.controller ? sftpRoot.controller.fileModel : null

                    // 键盘导航、操作与原有 Delete 删除（非行内编辑时）。
                    Keys.onPressed: function(event) {
                        if (sftpRoot.inlinePromptMode.length > 0)
                            return;
                        const mods = event.modifiers & ~Qt.KeypadModifier;
                        if (event.key === Qt.Key_Delete && mods === Qt.NoModifier) {
                            if (sftpRoot.controller && sftpRoot.selectedPath.length > 0 && !event.isAutoRepeat)
                                sftpRoot.controller.removeEntry(sftpRoot.selectedPath, sftpRoot.selectedIsDir);
                            event.accepted = true;
                            return;
                        }
                        if (!sftpRoot.controller || !sftpRoot.controller.connected)
                            return;
                        if (event.key === Qt.Key_Up && mods === Qt.NoModifier) {
                            sftpRoot.selectEntryAt(sftpRoot.currentRow >= 0 ? sftpRoot.currentRow - 1 : fileListView.count - 1);
                            event.accepted = true;
                        } else if (event.key === Qt.Key_Down && mods === Qt.NoModifier) {
                            sftpRoot.selectEntryAt(sftpRoot.currentRow >= 0 ? sftpRoot.currentRow + 1 : 0);
                            event.accepted = true;
                        } else if (event.key === Qt.Key_Home && mods === Qt.NoModifier) {
                            sftpRoot.selectEntryAt(0);
                            event.accepted = true;
                        } else if (event.key === Qt.Key_End && mods === Qt.NoModifier) {
                            sftpRoot.selectEntryAt(fileListView.count - 1);
                            event.accepted = true;
                        } else if (event.isAutoRepeat) {
                            if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter
                                || event.key === Qt.Key_Backspace || event.key === Qt.Key_F2) {
                                event.accepted = true;
                            }
                        } else if ((event.key === Qt.Key_Return || event.key === Qt.Key_Enter)
                                   && mods === Qt.NoModifier) {
                            if (sftpRoot.selectedPath.length > 0) {
                                sftpRoot.activateSelectedEntry();
                                event.accepted = true;
                            }
                        } else if (event.key === Qt.Key_Backspace && mods === Qt.NoModifier) {
                            sftpRoot.controller.navigateUp();
                            event.accepted = true;
                        } else if (event.key === Qt.Key_F2 && mods === Qt.NoModifier
                                   && sftpRoot.selectedPath.length > 0) {
                            sftpRoot.editPath = sftpRoot.selectedPath;
                            sftpRoot.openInlinePrompt("rename", sftpRoot.selectedName);
                            event.accepted = true;
                        }
                    }

                    Connections {
                        target: sftpRoot.controller ? sftpRoot.controller.fileModel : null
                        function onModelReset() {
                            if (!sftpRoot.controller || sftpRoot.selectedPath.length === 0) {
                                sftpRoot.currentRow = -1;
                                return;
                            }
                            const nextRow = sftpRoot.controller.fileModel.rowForPath(sftpRoot.selectedPath);
                            sftpRoot.currentRow = nextRow;
                            if (nextRow < 0)
                                sftpRoot.selectedPath = "";
                            else
                                sftpRoot.selectEntryAt(nextRow);
                        }
                    }

                    delegate: Rectangle {
                        id: fileRow
                        required property int index
                        required property string name
                        required property string remotePath
                        required property string sizeText
                        required property bool isDirectory
                        required property bool canEnter
                        required property int permissions
                        width: fileListView.width
                        height: 26
                        radius: Tokens.radiusSmall
                        readonly property bool selected: sftpRoot.selectedPath === remotePath
                        color: selected
                            ? HusTheme.Primary.colorPrimaryBg
                            : (rowHover.containsMouse ? HusTheme.Primary.colorFillTertiary : "transparent")
                        border.width: (fileListView.activeFocus && selected) ? 1 : 0
                        border.color: (fileListView.activeFocus && selected) ? HusTheme.Primary.colorPrimary : "transparent"
                        Behavior on color { ColorAnimation { duration: Tokens.durationFast } }

                        RowLayout {
                            anchors.fill: parent
                            anchors.leftMargin: 6
                            anchors.rightMargin: 6
                            spacing: 6

                            HusIconText {
                                iconSource: fileRow.canEnter ? HusIcon.FolderOutlined : HusIcon.FileOutlined
                                iconSize: 13
                                colorIcon: fileRow.canEnter
                                    ? HusTheme.Primary.colorPrimary
                                    : HusTheme.Primary.colorTextSecondary
                            }

                            HusText {
                                Layout.fillWidth: true
                                text: fileRow.name
                                elide: Text.ElideRight
                                font.pixelSize: Tokens.fontBody
                            }

                            HusText {
                                Layout.preferredWidth: 64
                                horizontalAlignment: Text.AlignRight
                                text: fileRow.sizeText
                                font.pixelSize: Tokens.fontCaption
                                color: HusTheme.Primary.colorTextSecondary
                            }
                        }

                        MouseArea {
                            id: rowHover
                            anchors.fill: parent
                            hoverEnabled: true
                            acceptedButtons: Qt.LeftButton | Qt.RightButton
                            onClicked: function(mouse) {
                                sftpRoot.currentRow = fileRow.index;
                                sftpRoot.selectedPath = fileRow.remotePath;
                                sftpRoot.selectedName = fileRow.name;
                                sftpRoot.selectedIsDir = fileRow.isDirectory;
                                sftpRoot.selectedPerms = fileRow.permissions;
                                fileListView.forceActiveFocus();
                                if (mouse.button === Qt.RightButton) {
                                    const pt = fileRow.mapToItem(sftpRoot, mouse.x, mouse.y);
                                    sftpContextMenu.x = Math.max(0, Math.min(pt.x, Math.max(0, sftpRoot.width - sftpContextMenu.defaultMenuWidth - 6)));
                                    sftpContextMenu.y = Math.max(0, Math.min(pt.y, Math.max(0, sftpRoot.height - 240)));
                                    sftpContextMenu.open();
                                }
                            }
                            onDoubleClicked: {
                                if (!sftpRoot.controller)
                                    return;
                                if (fileRow.canEnter)
                                    sftpRoot.controller.navigateTo(fileRow.remotePath);
                                else {
                                    sftpRoot.selectedPath = fileRow.remotePath;
                                    sftpRoot.selectedName = fileRow.name;
                                    sftpRoot.selectedIsDir = false;
                                    downloadFolderDialog.open();
                                }
                            }
                        }
                    }
                }

                // 目录尚未取回时显示骨架行，避免空白闪烁；动画仅在可见时运行。
                Column {
                    id: sftpSkeleton
                    readonly property bool loading: sftpRoot.controller !== null && sftpRoot.controller.busy
                    anchors.fill: parent
                    anchors.margins: 8
                    spacing: 10
                    visible: loading && fileListView.count === 0

                    SequentialAnimation on opacity {
                        running: sftpSkeleton.visible
                        loops: Animation.Infinite
                        NumberAnimation { from: 1.0; to: 0.45; duration: 700; easing.type: Easing.InOutSine }
                        NumberAnimation { from: 0.45; to: 1.0; duration: 700; easing.type: Easing.InOutSine }
                    }

                    Repeater {
                        model: 6
                        delegate: Row {
                            id: skeletonRow
                            required property int index
                            spacing: 8
                            Rectangle { width: 16; height: 16; radius: Tokens.radiusSmall; color: HusTheme.Primary.colorFillSecondary }
                            Rectangle {
                                anchors.verticalCenter: parent.verticalCenter
                                width: (sftpSkeleton.width - 24) * (0.45 + ((skeletonRow.index * 37) % 40) / 100)
                                height: 10
                                radius: Tokens.radiusSmall
                                color: HusTheme.Primary.colorFillSecondary
                            }
                        }
                    }
                }

                EmptyState {
                    readonly property string hint: sftpRoot.controller ? sftpRoot.controller.hintText : qsTr("SFTP is available for connected SSH sessions.")
                    // 底部停靠时高度很小：放不下就贴顶显示，避免居中后上下都被裁掉。
                    anchors.horizontalCenter: parent.horizontalCenter
                    y: Math.max(8, (parent.height - height) / 2)
                    visible: fileListView.count === 0 && !sftpSkeleton.visible && hint.length > 0
                    maximumTextWidth: Math.max(120, parent.width - 32)
                    availableHeight: parent.height - 16
                    iconSource: sftpRoot.controller && sftpRoot.controller.connected ? HusIcon.FolderOpenOutlined : HusIcon.CloudServerOutlined
                    description: hint
                }
            }

            // 内联快速操作卡片（新建文件夹 / 重命名 / 权限修改）
            Rectangle {
                visible: sftpRoot.inlinePromptMode.length > 0
                Layout.fillWidth: true
                implicitHeight: inlineCol.implicitHeight + 16
                radius: Tokens.radiusControl
                color: HusTheme.Primary.colorBgElevated
                border.width: 1
                border.color: HusTheme.Primary.colorPrimary

                ColumnLayout {
                    id: inlineCol
                    anchors.fill: parent
                    anchors.margins: 8
                    spacing: 6

                    HusText {
                        text: sftpRoot.inlinePromptMode === "mkdir"
                            ? qsTr("New folder")
                            : (sftpRoot.inlinePromptMode === "rename"
                                ? qsTr("Rename")
                                : qsTr("Modify permissions (octal)"))
                        font.pixelSize: Tokens.fontBody
                        font.weight: Font.DemiBold
                    }

                    HusInput {
                        id: inlineInput
                        Layout.fillWidth: true
                        Layout.preferredHeight: 30
                        onTextChanged: sftpRoot.inlinePromptError = ""
                        Keys.onReturnPressed: sftpRoot.commitInlinePrompt()
                        Keys.onEnterPressed: sftpRoot.commitInlinePrompt()
                        Keys.onEscapePressed: {
                            sftpRoot.inlinePromptError = "";
                            sftpRoot.inlinePromptMode = "";
                        }
                    }

                    HusText {
                        visible: sftpRoot.inlinePromptError.length > 0
                        Layout.fillWidth: true
                        wrapMode: Text.WordWrap
                        text: sftpRoot.inlinePromptError
                        font.pixelSize: Tokens.fontCaption
                        color: HusTheme.Primary.colorError
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        Item { Layout.fillWidth: true }
                        HusButton {
                            text: qsTr("Cancel")
                            onClicked: {
                                sftpRoot.inlinePromptError = "";
                                sftpRoot.inlinePromptMode = "";
                            }
                        }
                        HusButton {
                            type: HusButton.Type_Primary
                            text: qsTr("Confirm")
                            onClicked: sftpRoot.commitInlinePrompt()
                        }
                    }
                }
            }
        }

        // 折叠态底部占位，使顶部展开按钮固定在标题栏位置
        Item {
            visible: sftpRoot.collapsed
            Layout.fillWidth: true
            Layout.fillHeight: true
        }
    }

    HusContextMenu {
        id: sftpContextMenu
        focus: true
        defaultMenuWidth: 212
        initModel: {
            const hasSelection = sftpRoot.selectedPath.length > 0;
            return [
                { label: qsTr("Download (Enter)"), key: "download", enabled: hasSelection },
                { label: qsTr("Copy path"), key: "copyPath", enabled: hasSelection },
                { type: "divider" },
                { label: qsTr("New folder (Ctrl+Shift+N)"), key: "mkdir", enabled: true },
                { label: qsTr("Rename (F2)"), key: "rename", enabled: hasSelection },
                { label: qsTr("Modify permissions"), key: "chmod", enabled: hasSelection },
                { type: "divider" },
                { label: qsTr("Delete (Del)"), key: "delete", enabled: hasSelection }
            ];
        }
        onClickMenu: function(deep, menuKey, keyPath, menuData) {
            if (!sftpRoot.controller)
                return;
            if (menuKey === "download" && sftpRoot.selectedPath.length > 0)
                downloadFolderDialog.open();
            else if (menuKey === "copyPath" && sftpRoot.selectedPath.length > 0)
                sftpRoot.controller.copyPathToClipboard(sftpRoot.selectedPath);
            else if (menuKey === "mkdir") {
                sftpRoot.openInlinePrompt("mkdir", "");
            } else if (menuKey === "rename" && sftpRoot.selectedPath.length > 0) {
                sftpRoot.editPath = sftpRoot.selectedPath;
                sftpRoot.openInlinePrompt("rename", sftpRoot.selectedName);
            } else if (menuKey === "chmod" && sftpRoot.selectedPath.length > 0) {
                sftpRoot.editPath = sftpRoot.selectedPath;
                sftpRoot.openInlinePrompt("chmod", sftpRoot.selectedPerms.toString(8).padStart(4, "0"));
            } else if (menuKey === "delete" && sftpRoot.selectedPath.length > 0) {
                sftpRoot.controller.removeEntry(sftpRoot.selectedPath, sftpRoot.selectedIsDir);
            }
        }
    }

    FileDialog {
        id: uploadDialog
        title: qsTr("Select files to upload")
        fileMode: FileDialog.OpenFiles
        onAccepted: {
            if (sftpRoot.controller)
                sftpRoot.controller.uploadLocalUrls(selectedFiles);
        }
    }

    FolderDialog {
        id: downloadFolderDialog
        property string path: ""
        property bool directory: false
        onVisibleChanged: {
            if (visible) {
                path = sftpRoot.selectedPath;
                directory = sftpRoot.selectedIsDir;
            }
        }
        title: qsTr("Select local download directory")
        onAccepted: {
            if (sftpRoot.controller && path.length > 0) {
                sftpRoot.controller.downloadRemoteEntryToUrl(
                    path, directory, selectedFolder);
            }
        }
    }
}
