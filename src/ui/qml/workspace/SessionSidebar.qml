pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import HuskarUI.Basic
import NovaTerm.App
import ".."

// 历史会话浮层面板：标题栏 + 新建会话主按钮 + 搜索框 + 按协议分组的可折叠两行会话树与右键菜单。
Rectangle {
    id: sidebarRoot
    objectName: "sessionSidebar"

    property var historyModel: null
    property color primaryTextColor: Tokens.colorOnPrimary

    signal newSessionRequested()
    signal openSessionRequested(string sessionId)
    signal openSessionsRequested(var sessionIds)
    signal editSessionRequested(string sessionId)
    signal deleteSessionRequested(string sessionId)
    signal deleteSessionsRequested(var sessionIds)
    signal closeRequested()

    function focusSearch() {
        searchInput.forceActiveFocus();
        searchInput.selectAll();
    }

    function closeContextMenu() {
        sessionContextMenu.close();
    }

    function dismissContextMenu(): bool {
        if (sessionContextMenu.opened) {
            sessionContextMenu.close();
            return true;
        }
        return false;
    }

    radius: Tokens.radiusCard
    color: HusTheme.Primary.colorBgElevated
    border.width: 1
    border.color: HusTheme.Primary.colorBorder

    property string contextSessionId: ""
    property string selectedSessionId: ""
    property var selectedSessionIds: []
    property string anchorSessionId: ""
    property int currentRow: -1
    property bool _syncingSelection: false

    onSelectedSessionIdChanged: {
        if (_syncingSelection)
            return;
        _syncingSelection = true;
        if (selectedSessionId.length === 0) {
            selectedSessionIds = [];
            anchorSessionId = "";
            currentRow = -1;
        } else if (!isSessionSelected(selectedSessionId)) {
            selectedSessionIds = [selectedSessionId];
            anchorSessionId = selectedSessionId;
            if (historyModel)
                currentRow = historyModel.rowForSessionId(selectedSessionId);
        }
        _syncingSelection = false;
    }

    function isSessionSelected(sessionId) {
        return sessionId.length > 0 && selectedSessionIds.indexOf(sessionId) >= 0;
    }

    function orderedSelectedIds() {
        if (!historyModel || selectedSessionIds.length === 0)
            return [];
        const visible = historyModel.visibleSessionIds();
        const result = [];
        for (let i = 0; i < visible.length; ++i) {
            if (selectedSessionIds.indexOf(visible[i]) >= 0)
                result.push(visible[i]);
        }
        return result;
    }

    function applySelectionState(nextIds, focusId, anchorId, row) {
        _syncingSelection = true;
        selectedSessionIds = nextIds;
        selectedSessionId = focusId;
        anchorSessionId = anchorId;
        currentRow = row;
        _syncingSelection = false;
        if (row >= 0 && row < groupedList.count)
            groupedList.positionViewAtIndex(row, ListView.Contain);
    }

    function setSingleSelection(sessionId, row) {
        if (sessionId.length === 0) {
            applySelectionState([], "", "", row);
            return;
        }
        applySelectionState([sessionId], sessionId, sessionId, row);
    }

    function toggleSelection(sessionId, row) {
        if (sessionId.length === 0 || !historyModel)
            return;
        const next = orderedSelectedIds();
        const pos = next.indexOf(sessionId);
        if (pos >= 0)
            next.splice(pos, 1);
        else
            next.push(sessionId);
        const ordered = [];
        const visible = historyModel.visibleSessionIds();
        for (let i = 0; i < visible.length; ++i) {
            if (next.indexOf(visible[i]) >= 0)
                ordered.push(visible[i]);
        }
        applySelectionState(ordered, sessionId, sessionId, row);
    }

    function selectRange(toSessionId, row) {
        if (toSessionId.length === 0 || !historyModel)
            return;
        const visible = historyModel.visibleSessionIds();
        const toIndex = visible.indexOf(toSessionId);
        if (toIndex < 0)
            return;
        const effectiveAnchor = anchorSessionId.length > 0 && visible.indexOf(anchorSessionId) >= 0
            ? anchorSessionId
            : (selectedSessionId.length > 0 && visible.indexOf(selectedSessionId) >= 0
                ? selectedSessionId
                : toSessionId);
        const fromIndex = visible.indexOf(effectiveAnchor);
        const start = Math.min(fromIndex, toIndex);
        const end = Math.max(fromIndex, toIndex);
        applySelectionState(visible.slice(start, end + 1), toSessionId, effectiveAnchor, row);
    }

    function selectAllVisible() {
        if (!historyModel)
            return;
        const visible = historyModel.visibleSessionIds();
        if (visible.length === 0)
            return;
        const focusId = selectedSessionId.length > 0 && visible.indexOf(selectedSessionId) >= 0
            ? selectedSessionId
            : visible[0];
        const anchorId = anchorSessionId.length > 0 && visible.indexOf(anchorSessionId) >= 0
            ? anchorSessionId
            : visible[0];
        const row = historyModel.rowForSessionId(focusId);
        applySelectionState(visible, focusId, anchorId, row);
    }

    function moveToSessionOffset(delta, extendSelection) {
        if (!historyModel)
            return;
        const visible = historyModel.visibleSessionIds();
        if (visible.length === 0)
            return;
        let idx = visible.indexOf(selectedSessionId);
        if (idx < 0) {
            // 当前停在组头或未选中：按当前行位置找相邻可见会话。
            let fallback = delta >= 0 ? 0 : visible.length - 1;
            if (currentRow >= 0) {
                for (let i = 0; i < visible.length; ++i) {
                    const row = historyModel.rowForSessionId(visible[i]);
                    if (delta >= 0 && row > currentRow) {
                        fallback = i;
                        break;
                    }
                    if (delta < 0 && row < currentRow)
                        fallback = i;
                }
            }
            idx = fallback;
        } else {
            idx = Math.max(0, Math.min(visible.length - 1, idx + delta));
        }
        const targetId = visible[idx];
        const targetRow = historyModel.rowForSessionId(targetId);
        if (extendSelection)
            selectRange(targetId, targetRow);
        else
            setSingleSelection(targetId, targetRow);
    }

    function moveToRow(row) {
        if (!historyModel || groupedList.count === 0)
            return;
        const clamped = Math.max(0, Math.min(groupedList.count - 1, row));
        const info = historyModel.rowAt(clamped);
        if (info.isGroup)
            applySelectionState([], "", "", clamped);
        else
            setSingleSelection(info.sessionId, clamped);
    }

    function findParentGroupRow(row) {
        if (!historyModel)
            return -1;
        for (let r = Math.min(row, groupedList.count - 1); r >= 0; --r) {
            if (historyModel.rowAt(r).isGroup)
                return r;
        }
        return -1;
    }

    function syncSelectionAfterReset() {
        if (!historyModel) {
            applySelectionState([], "", "", -1);
            return;
        }
        const ordered = orderedSelectedIds();
        const visible = historyModel.visibleSessionIds();
        let nextFocus = selectedSessionId;
        if (nextFocus.length > 0 && visible.indexOf(nextFocus) < 0)
            nextFocus = ordered.length > 0 ? ordered[0] : "";
        let nextAnchor = anchorSessionId;
        if (nextAnchor.length > 0 && visible.indexOf(nextAnchor) < 0)
            nextAnchor = nextFocus;
        let nextRow = nextFocus.length > 0
            ? historyModel.rowForSessionId(nextFocus)
            : (currentRow >= 0 && currentRow < groupedList.count ? currentRow : -1);
        _syncingSelection = true;
        selectedSessionIds = ordered;
        selectedSessionId = nextFocus;
        anchorSessionId = nextAnchor;
        currentRow = nextRow;
        _syncingSelection = false;
    }

    // 拦截面板空白处点击，避免穿透至外部遮罩误关浮层。
    MouseArea {
        anchors.fill: parent
        acceptedButtons: Qt.AllButtons
        onWheel: function(wheel) { wheel.accepted = true; }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.leftMargin: 10
        anchors.rightMargin: 10
        anchors.topMargin: 10
        anchors.bottomMargin: 10
        spacing: 8

        // 顶部标题与关闭按钮
        RowLayout {
            Layout.fillWidth: true
            Layout.preferredHeight: 24
            spacing: 6

            HusText {
                Layout.fillWidth: true
                text: qsTr("Session history")
                font.pixelSize: Tokens.fontEmphasis
                font.weight: Font.DemiBold
                elide: Text.ElideRight
            }

            HusIconButton {
                id: panelCloseBtn
                objectName: "sessionsPanelCloseButton"
                Layout.preferredWidth: 24
                Layout.preferredHeight: 24
                leftPadding: 0
                rightPadding: 0
                topPadding: 0
                bottomPadding: 0
                iconSource: HusIcon.CloseOutlined
                iconSize: 11
                radiusBg.all: Tokens.radiusSmall
                type: HusButton.Type_Text
                Accessible.name: qsTr("Close")
                onClicked: sidebarRoot.closeRequested()
            }
        }

        // 新建会话主按钮
        HusButton {
            objectName: "sidebarNewSessionButton"
            Layout.fillWidth: true
            Layout.preferredHeight: 32
            type: HusButton.Type_Primary
            colorText: sidebarRoot.primaryTextColor
            text: qsTr("New Session")
            font.weight: Font.DemiBold
            onClicked: sidebarRoot.newSessionRequested()
        }

        // 搜索输入框（32px 高，带清除按钮）
        HusInput {
            id: searchInput
            objectName: "sidebarSearchInput"
            Layout.fillWidth: true
            Layout.preferredHeight: 32
            placeholderText: qsTr("Search sessions…")
            clearEnabled: true
            iconSource: HusIcon.SearchOutlined
            onTextChanged: {
                if (sidebarRoot.historyModel)
                    sidebarRoot.historyModel.filterText = text;
            }
            Keys.onPressed: function(event) {
                const mods = event.modifiers & ~Qt.KeypadModifier;
                if (event.key === Qt.Key_Down && mods === Qt.NoModifier && groupedList.count > 0) {
                    groupedList.forceActiveFocus();
                    if (sidebarRoot.selectedSessionId.length === 0 && sidebarRoot.currentRow < 0) {
                        const visible = sidebarRoot.historyModel ? sidebarRoot.historyModel.visibleSessionIds() : [];
                        if (visible.length > 0)
                            sidebarRoot.setSingleSelection(visible[0], sidebarRoot.historyModel.rowForSessionId(visible[0]));
                        else
                            sidebarRoot.moveToRow(0);
                    }
                    event.accepted = true;
                }
            }
        }

        // 按连接类型分组的会话树（Local terminals / SSH hosts / Serial ports / Telnet hosts）
        ListView {
            id: groupedList
            objectName: "sidebarSessionList"
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            spacing: 2
            boundsBehavior: Flickable.StopAtBounds
            activeFocusOnTab: sidebarRoot.visible
            ScrollBar.vertical: HusScrollBar { policy: ScrollBar.AsNeeded }
            // 模型本身即分组扁平行；过滤/折叠会重置模型，重置前后保留滚动位置。
            model: sidebarRoot.historyModel
            property real savedContentY: 0

            // 对齐原 SessionPanel（QTreeWidget + ExtendedSelection）：方向键导航、Shift 连选、Ctrl+A 全选、
            // 左右键折叠/展开分组、Return/Enter 批量重连、Delete 批量删除（忽略长按重复）。
            Keys.onPressed: function(event) {
                if (!sidebarRoot.historyModel)
                    return;
                const mods = event.modifiers & ~Qt.KeypadModifier;
                const extend = mods === Qt.ShiftModifier;
                const pageStep = Math.max(1, Math.floor(groupedList.height / 42));

                if (event.key === Qt.Key_A && mods === Qt.ControlModifier) {
                    sidebarRoot.selectAllVisible();
                    event.accepted = true;
                    return;
                }
                if (event.key === Qt.Key_Up && (mods === Qt.NoModifier || extend)) {
                    if (extend)
                        sidebarRoot.moveToSessionOffset(-1, true);
                    else
                        sidebarRoot.moveToRow(sidebarRoot.currentRow >= 0 ? sidebarRoot.currentRow - 1 : groupedList.count - 1);
                    event.accepted = true;
                    return;
                }
                if (event.key === Qt.Key_Down && (mods === Qt.NoModifier || extend)) {
                    if (extend)
                        sidebarRoot.moveToSessionOffset(1, true);
                    else
                        sidebarRoot.moveToRow(sidebarRoot.currentRow >= 0 ? sidebarRoot.currentRow + 1 : 0);
                    event.accepted = true;
                    return;
                }
                if (event.key === Qt.Key_Home && (mods === Qt.NoModifier || extend)) {
                    if (extend) {
                        const visible = sidebarRoot.historyModel.visibleSessionIds();
                        if (visible.length > 0)
                            sidebarRoot.selectRange(visible[0], sidebarRoot.historyModel.rowForSessionId(visible[0]));
                    } else {
                        sidebarRoot.moveToRow(0);
                    }
                    event.accepted = true;
                    return;
                }
                if (event.key === Qt.Key_End && (mods === Qt.NoModifier || extend)) {
                    if (extend) {
                        const visible = sidebarRoot.historyModel.visibleSessionIds();
                        if (visible.length > 0) {
                            const lastId = visible[visible.length - 1];
                            sidebarRoot.selectRange(lastId, sidebarRoot.historyModel.rowForSessionId(lastId));
                        }
                    } else {
                        sidebarRoot.moveToRow(groupedList.count - 1);
                    }
                    event.accepted = true;
                    return;
                }
                if (event.key === Qt.Key_PageUp && (mods === Qt.NoModifier || extend)) {
                    if (extend)
                        sidebarRoot.moveToSessionOffset(-pageStep, true);
                    else
                        sidebarRoot.moveToRow((sidebarRoot.currentRow >= 0 ? sidebarRoot.currentRow : 0) - pageStep);
                    event.accepted = true;
                    return;
                }
                if (event.key === Qt.Key_PageDown && (mods === Qt.NoModifier || extend)) {
                    if (extend)
                        sidebarRoot.moveToSessionOffset(pageStep, true);
                    else
                        sidebarRoot.moveToRow((sidebarRoot.currentRow >= 0 ? sidebarRoot.currentRow : 0) + pageStep);
                    event.accepted = true;
                    return;
                }
                if (event.key === Qt.Key_Left && mods === Qt.NoModifier && sidebarRoot.currentRow >= 0) {
                    const info = sidebarRoot.historyModel.rowAt(sidebarRoot.currentRow);
                    if (info.isGroup) {
                        if (info.expanded)
                            sidebarRoot.historyModel.toggleGroup(info.transportKind);
                    } else {
                        const parentRow = sidebarRoot.findParentGroupRow(sidebarRoot.currentRow);
                        if (parentRow >= 0)
                            sidebarRoot.moveToRow(parentRow);
                    }
                    event.accepted = true;
                    return;
                }
                if (event.key === Qt.Key_Right && mods === Qt.NoModifier && sidebarRoot.currentRow >= 0) {
                    const info = sidebarRoot.historyModel.rowAt(sidebarRoot.currentRow);
                    if (info.isGroup) {
                        if (!info.expanded)
                            sidebarRoot.historyModel.toggleGroup(info.transportKind);
                        else if (sidebarRoot.currentRow + 1 < groupedList.count)
                            sidebarRoot.moveToRow(sidebarRoot.currentRow + 1);
                    }
                    event.accepted = true;
                    return;
                }
                if (event.key !== Qt.Key_Return && event.key !== Qt.Key_Enter
                    && event.key !== Qt.Key_Delete) {
                    return;
                }
                if (event.isAutoRepeat) {
                    event.accepted = true;
                    return;
                }
                const ids = sidebarRoot.orderedSelectedIds();
                if (event.key === Qt.Key_Delete) {
                    if (ids.length === 0)
                        return;
                    sidebarRoot.deleteSessionsRequested(ids);
                    event.accepted = true;
                    return;
                }
                if (ids.length > 0) {
                    sidebarRoot.openSessionsRequested(ids);
                    event.accepted = true;
                    return;
                }
                if (sidebarRoot.currentRow >= 0) {
                    const info = sidebarRoot.historyModel.rowAt(sidebarRoot.currentRow);
                    if (info.isGroup) {
                        sidebarRoot.historyModel.toggleGroup(info.transportKind);
                        event.accepted = true;
                    }
                }
            }

            Connections {
                target: sidebarRoot.historyModel
                function onModelAboutToBeReset() { groupedList.savedContentY = groupedList.contentY; }
                function onModelReset() {
                    groupedList.forceLayout();
                    groupedList.contentY = Math.max(groupedList.originY,
                        Math.min(groupedList.savedContentY,
                                 groupedList.originY + groupedList.contentHeight - groupedList.height));
                    sidebarRoot.syncSelectionAfterReset();
                }
            }

            delegate: Rectangle {
                id: entryRow
                required property int index
                required property bool isGroup
                required property bool expanded
                required property int transportKind
                required property string sessionId
                required property string title
                required property string subtitle
                required property int groupCount
                readonly property bool selected: !isGroup && sidebarRoot.isSessionSelected(sessionId)
                readonly property bool focusedRow: groupedList.activeFocus && sidebarRoot.currentRow === index
                width: groupedList.width
                height: isGroup ? 28 : 42
                radius: Tokens.radiusControl
                color: selected
                    ? HusTheme.Primary.colorPrimaryBg
                    : (rowMouse.containsMouse
                        ? HusTheme.Primary.colorFillTertiary
                        : "transparent")
                Behavior on color { ColorAnimation { duration: Tokens.durationFast } }
                border.width: focusedRow ? 1 : 0
                border.color: focusedRow ? HusTheme.Primary.colorPrimary : "transparent"

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: entryRow.isGroup ? 6 : 12
                    anchors.rightMargin: 6
                    spacing: 8

                    // 分组折叠箭头
                    HusIconText {
                        visible: entryRow.isGroup
                        iconSource: entryRow.expanded ? HusIcon.DownOutlined : HusIcon.RightOutlined
                        iconSize: 10
                        colorIcon: HusTheme.Primary.colorTextSecondary
                    }

                    // 图标（分组为文件夹，会话为 24x24 徽标）
                    Rectangle {
                        Layout.preferredWidth: entryRow.isGroup ? 16 : 24
                        Layout.preferredHeight: entryRow.isGroup ? 16 : 24
                        radius: Tokens.radiusSmall
                        color: entryRow.isGroup ? "transparent" : Tokens.alpha(Tokens.protocolColor(entryRow.transportKind), 0.14)

                        HusIconText {
                            anchors.centerIn: parent
                            iconSource: entryRow.isGroup
                                ? HusIcon.FolderOutlined
                                : (entryRow.transportKind === 0
                                    ? HusIcon.LaptopOutlined
                                    : (entryRow.transportKind === 2
                                        ? HusIcon.UsbOutlined
                                        : (entryRow.transportKind === 3
                                            ? HusIcon.GlobalOutlined
                                            : HusIcon.CloudServerOutlined)))
                            iconSize: 13
                            colorIcon: entryRow.isGroup ? HusTheme.Primary.colorTextSecondary : Tokens.protocolColor(entryRow.transportKind)
                        }
                    }

                    // 分组单行标题 / 会话两行展示（名称 + 连接详情）
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 1

                        HusText {
                            Layout.fillWidth: true
                            text: entryRow.isGroup
                                ? (entryRow.title + " (" + entryRow.groupCount + ")")
                                : entryRow.title
                            elide: Text.ElideRight
                            font.pixelSize: Tokens.fontBody
                            font.weight: entryRow.isGroup ? Font.DemiBold : Font.Normal
                            color: entryRow.isGroup
                                ? HusTheme.Primary.colorTextSecondary
                                : HusTheme.Primary.colorTextBase
                        }

                        HusText {
                            visible: !entryRow.isGroup && entryRow.subtitle.length > 0
                            Layout.fillWidth: true
                            text: entryRow.subtitle
                            elide: Text.ElideRight
                            font.pixelSize: Tokens.fontCaption
                            color: HusTheme.Primary.colorTextSecondary
                        }
                    }
                }

                MouseArea {
                    id: rowMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: entryRow.isGroup ? Qt.PointingHandCursor : Qt.ArrowCursor
                    acceptedButtons: Qt.LeftButton | Qt.RightButton
                    onClicked: function(mouse) {
                        groupedList.forceActiveFocus();
                        if (entryRow.isGroup && mouse.button === Qt.LeftButton) {
                            sidebarRoot.applySelectionState([], "", "", entryRow.index);
                            if (sidebarRoot.historyModel)
                                sidebarRoot.historyModel.toggleGroup(entryRow.transportKind);
                            return;
                        }
                        if (!entryRow.isGroup && mouse.button === Qt.LeftButton) {
                            if (mouse.modifiers & Qt.ShiftModifier)
                                sidebarRoot.selectRange(entryRow.sessionId, entryRow.index);
                            else if (mouse.modifiers & Qt.ControlModifier)
                                sidebarRoot.toggleSelection(entryRow.sessionId, entryRow.index);
                            else
                                sidebarRoot.setSingleSelection(entryRow.sessionId, entryRow.index);
                            return;
                        }
                        if (!entryRow.isGroup && mouse.button === Qt.RightButton) {
                            // 对齐原 SessionPanel::showItemContextMenu：右键点中已选条目时保留原多选选区。
                            if (!sidebarRoot.isSessionSelected(entryRow.sessionId))
                                sidebarRoot.setSingleSelection(entryRow.sessionId, entryRow.index);
                            sidebarRoot.contextSessionId = entryRow.sessionId;
                            const pt = entryRow.mapToItem(sidebarRoot, mouse.x, mouse.y);
                            sessionContextMenu.x = Math.max(0, Math.min(pt.x, Math.max(0, sidebarRoot.width - 156)));
                            sessionContextMenu.y = Math.max(0, Math.min(pt.y, Math.max(0, sidebarRoot.height - 130)));
                            sessionContextMenu.open();
                        }
                    }
                    onDoubleClicked: {
                        if (!entryRow.isGroup)
                            sidebarRoot.openSessionRequested(entryRow.sessionId);
                    }
                }
            }
        }

        // 空状态（区分加载失败、无历史记录与搜索无结果），居中覆盖在列表区域上
        EmptyState {
            id: sidebarEmptyState
            objectName: "sidebarEmptyState"
            readonly property bool loadFailed: sidebarRoot.historyModel !== null && sidebarRoot.historyModel.loadFailed
            readonly property bool searching: !loadFailed && searchInput.text.trim().length > 0
            parent: groupedList
            anchors.centerIn: parent
            visible: groupedList.count === 0
            maximumTextWidth: Math.max(120, groupedList.width - 32)
            iconSource: loadFailed
                ? HusIcon.ExclamationCircleOutlined
                : (searching ? HusIcon.FileSearchOutlined : HusIcon.HistoryOutlined)
            title: loadFailed
                ? qsTr("Could not load saved sessions")
                : (searching ? qsTr("No matching sessions") : qsTr("No saved sessions yet"))
            description: loadFailed
                ? qsTr("Check the session history file and reload.")
                : (searching ? "" : qsTr("Connected sessions are saved here for quick reconnect."))
            actionText: loadFailed
                ? qsTr("Reload")
                : (searching ? qsTr("Clear search") : "")
            onActionTriggered: {
                if (loadFailed) {
                    if (sidebarRoot.historyModel)
                        sidebarRoot.historyModel.reload();
                    return;
                }
                searchInput.text = "";
                searchInput.forceActiveFocus();
            }
        }
    }

    HusContextMenu {
        id: sessionContextMenu
        focus: true
        defaultMenuWidth: 168
        initModel: [
            { label: qsTr("Reconnect (Enter)"), key: "reconnect" },
            { label: qsTr("Edit"), key: "edit" },
            { type: "divider" },
            { label: qsTr("Delete (Del)"), key: "delete" }
        ]
        onClickMenu: function(deep, menuKey, keyPath, menuData) {
            if (sidebarRoot.contextSessionId.length === 0)
                return;
            if (menuKey === "reconnect")
                sidebarRoot.openSessionRequested(sidebarRoot.contextSessionId);
            else if (menuKey === "edit")
                sidebarRoot.editSessionRequested(sidebarRoot.contextSessionId);
            else if (menuKey === "delete")
                sidebarRoot.deleteSessionRequested(sidebarRoot.contextSessionId);
        }
    }
}
