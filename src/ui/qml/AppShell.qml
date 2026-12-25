pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import HuskarUI.Impl
import HuskarUI.Basic
import NovaTerm.App
import "workspace"
import "panels"
import "dialogs"

// 1:1 复刻原 NovaTerm 工作区布局，并采用 Netcatty 风格一体化 36px 顶部标题栏：
// - 左侧 Logo + 底部对齐顶部圆角终端标签条（含协议图标、标题、状态圆点、关闭按钮）+ 紧随末尾的“+”新建下拉菜单；
// - 右侧辅助工具开关（历史会话 / SFTP / 资源监视 / AI MCP / 历史录制 / 设置 / 关于）+ 满高最小化/最大化/关闭按钮。
// - 主工作区 3 栏可拖拽分隔布局：1.左停靠槽（默认 SFTP/串口传输面板，260px，可关闭） | 2.中央终端视口 | 3.右停靠槽（默认系统资源监视面板，290px，可关闭）。
HusWindow {
    id: root
    objectName: "mainWindow"

    property bool initialDark: true
    property bool autoOpenPopup: false
    property string initialDialog: ""
    property AppController appController: null
    property SessionHistoryModel historyModel: null
    property WorkspaceController workspaceController: null
    property var promptService: null
    property SftpPanelController sftpController: null
    property var monitorController: null
    property var serialTransferBridge: null
    property var historyRecordingController: null
    property var mcpController: null

    // 标题栏右侧历史会话浮层与停靠面板状态
    property bool sessionsPanelOpen: false
    property var pendingSessionIds: []

    function openNextSessions() {
        while (pendingSessionIds.length && workspaceController && !connectionDialog.open) {
            const id = pendingSessionIds.shift();
            workspaceController.openSavedSession(id);
        }
        if (!connectionDialog.open)
            restoreTerminalFocus();
    }
    property bool sftpDockVisible: true
    property bool monitorDockVisible: true
    property string sftpDockArea: "left"     // "left" | "right" | "top" | "bottom"
    property string monitorDockArea: "right" // "left" | "right" | "top" | "bottom"
    property bool sftpDockCollapsed: false
    property bool monitorDockCollapsed: false
    property bool dockStateRestoring: false
    property string draggingDockId: ""       // "" | "sftp" | "monitor"
    property real leftDockExpandedWidth: 260
    property real rightDockExpandedWidth: 290
    property real topDockExpandedHeight: 220
    property real bottomDockExpandedHeight: 220
    property bool forceCloseApproved: false
    property string contextMenuLinkUrl: ""
    property bool contextMenuCanPaste: true
    property string contextMenuTabPaneId: ""
    property bool contextMenuTabConnected: false
    property bool contextMenuTabCanReconnect: false
    property real titleBarLeftWidth: Qt.platform.os === "osx" ? 104 : 38
    property real titleBarExtraWidth: 0
    property real titleBarWinButtonsWidth: Qt.platform.os === "osx" ? 0 : 120

    // 程序 UI 配色统一取自 HusTheme（由 UiThemeStore 按所选 UI 主题生成）；
    // QML 版同时由 UiThemeStore::applyToTerminalScheme() 将 UI 主题叠加至终端有效配色（不改写已保存终端方案名）。
    readonly property color titleBarBg: HusTheme.Primary.colorFillQuaternary
    readonly property color titleBarActiveTabBg: HusTheme.Primary.colorBgContainer
    readonly property color titleBarInactiveTabHoverBg: Tokens.alpha(titleBarActiveTabBg, HusTheme.isDark ? 0.45 : 0.55)
    // 窗口失焦时标题栏文字、图标与状态点降低对比，提示当前非活动窗口。
    readonly property color titleBarFg: root.active ? HusTheme.Primary.colorTextPrimary : HusTheme.Primary.colorTextSecondary
    readonly property color titleBarMuted: root.active ? HusTheme.Primary.colorTextSecondary : Tokens.alpha(HusTheme.Primary.colorTextSecondary, 0.6)
    readonly property color titleBarDestructive: Tokens.colorDanger
    readonly property color titleBarToolHoverBg: Tokens.alpha(titleBarFg, HusTheme.isDark ? 0.10 : 0.08)
    readonly property color titleBarToolActiveBg: Tokens.alpha(HusTheme.Primary.colorPrimary, HusTheme.isDark ? 0.18 : 0.14)
    readonly property color tabConnectedActiveColor: root.active ? Tokens.colorSuccess : Tokens.alpha(Tokens.colorSuccess, 0.55)
    readonly property color tabConnectedInactiveColor: Tokens.alpha(tabConnectedActiveColor, HusTheme.isDark ? 0.65 : 0.72)

    // 仅作初始尺寸：windowStateChanged 也随面板状态发出，Component.onCompleted 中解除绑定，
    // 否则停靠或折叠面板会把窗口弹回启动尺寸。
    width: appController ? appController.windowWidth : 1280
    height: appController ? appController.windowHeight : 800
    // 最近一次的普通窗口尺寸；最大化时 width/height 为屏幕尺寸，不能保存为还原尺寸。
    property int normalWidth: width
    property int normalHeight: height
    onWidthChanged: if (visibility === Window.Windowed) normalWidth = width
    onHeightChanged: if (visibility === Window.Windowed) normalHeight = height
    minimumWidth: 800
    minimumHeight: 520
    visible: true
    color: root.titleBarActiveTabBg
    title: qsTr("NovaTerm")
    captionBar.height: 36
    captionBar.color: root.titleBarBg
    captionBar.showWinIcon: false
    captionBar.showWinTitle: false
    captionBar.showThemeButton: false
    captionBar.showTopButton: false
    captionBar.closeCallback: function() {
        root.requestWindowClose();
    }

    // 应用 Netcatty UI 主题预设与自定义强调色（不改写已保存的终端配色方案名与字体配置）
    function applyNovaTermTheme(dark) {
        HusTheme.darkMode = dark ? HusTheme.Dark : HusTheme.Light;
        if (appController) {
            const indexPath = appController.writeHusThemeFile();
            if (indexPath.length > 0)
                HusTheme.installIndexTheme(indexPath);
        }
    }

    function configureSlotPanels(slotItem: Item, splitView: SplitView, wrapperA: Item, wrapperB: Item, horizontalSlot: bool, panels: var, collapsedFlags: var, expandedExtent: real) {
        const count = panels.length;
        if (count === 0) {
            wrapperA.visible = false;
            wrapperB.visible = false;
            slotItem.visible = false;
            return;
        }

        let allCollapsed = true;
        for (let i = 0; i < count; ++i) {
            if (!collapsedFlags[i])
                allCollapsed = false;
        }

        if (horizontalSlot) {
            // 左右停靠槽（位于水平 mainSplit 内，内部通过静态 wrapperA/B 垂直堆叠）
            if (allCollapsed) {
                slotItem.SplitView.minimumWidth = 40;
                slotItem.SplitView.maximumWidth = 40;
                slotItem.SplitView.preferredWidth = 40;
            } else {
                slotItem.SplitView.minimumWidth = 200;
                slotItem.SplitView.maximumWidth = 560;
                slotItem.SplitView.preferredWidth = Math.max(200, Math.min(560, expandedExtent));
            }
        } else {
            // 上下停靠槽（位于垂直 centerSplit 内，内部通过静态 wrapperA/B 水平并排）
            if (allCollapsed) {
                slotItem.SplitView.minimumHeight = 34;
                slotItem.SplitView.maximumHeight = 34;
                slotItem.SplitView.preferredHeight = 34;
            } else {
                slotItem.SplitView.minimumHeight = 140;
                slotItem.SplitView.maximumHeight = 420;
                slotItem.SplitView.preferredHeight = Math.max(140, Math.min(420, expandedExtent));
            }
        }

        const wrappers = [wrapperA, wrapperB];
        for (let wIdx = 0; wIdx < 2; ++wIdx) {
            const w = wrappers[wIdx];
            if (wIdx >= count) {
                w.visible = false;
                continue;
            }

            const p = panels[wIdx];
            const isCollapsed = collapsedFlags[wIdx];
            if (p.parent !== w) {
                p.anchors.fill = undefined;
                p.parent = w;
            }
            p.anchors.fill = w;
            p.visible = true;

            if (horizontalSlot) {
                // 内部垂直 SplitView 的静态包装槽
                w.SplitView.fillWidth = true;
                if (count === 1) {
                    w.SplitView.minimumHeight = 0;
                    w.SplitView.maximumHeight = Infinity;
                    w.SplitView.preferredHeight = -1;
                    w.SplitView.fillHeight = true;
                } else if (isCollapsed) {
                    w.SplitView.fillHeight = false;
                    w.SplitView.minimumHeight = 34;
                    w.SplitView.maximumHeight = 34;
                    w.SplitView.preferredHeight = 34;
                } else {
                    const otherCollapsed = collapsedFlags[1 - wIdx];
                    w.SplitView.minimumHeight = 140;
                    w.SplitView.maximumHeight = Infinity;
                    if (otherCollapsed || wIdx === count - 1) {
                        w.SplitView.preferredHeight = -1;
                        w.SplitView.fillHeight = true;
                    } else {
                        w.SplitView.fillHeight = false;
                        w.SplitView.preferredHeight = Math.max(160, Math.round((splitView.height > 200 ? splitView.height : 500) / 2));
                    }
                }
            } else {
                // 内部水平 SplitView 的静态包装槽
                w.SplitView.fillHeight = true;
                if (count === 1) {
                    w.SplitView.minimumWidth = 0;
                    w.SplitView.maximumWidth = Infinity;
                    w.SplitView.preferredWidth = -1;
                    w.SplitView.fillWidth = true;
                } else if (isCollapsed) {
                    w.SplitView.fillWidth = false;
                    w.SplitView.minimumWidth = 180;
                    w.SplitView.maximumWidth = 220;
                    w.SplitView.preferredWidth = 180;
                } else {
                    const otherCollapsed = collapsedFlags[1 - wIdx];
                    w.SplitView.minimumWidth = 220;
                    w.SplitView.maximumWidth = Infinity;
                    if (otherCollapsed || wIdx === count - 1) {
                        w.SplitView.preferredWidth = -1;
                        w.SplitView.fillWidth = true;
                    } else {
                        w.SplitView.fillWidth = false;
                        w.SplitView.preferredWidth = Math.max(240, Math.round((splitView.width > 300 ? splitView.width : 700) / 2));
                    }
                }
            }
            w.visible = true;
        }

        slotItem.visible = true;
    }

    function syncDockLayout() {
        const buckets = {
            left: { panels: [], collapsed: [] },
            right: { panels: [], collapsed: [] },
            top: { panels: [], collapsed: [] },
            bottom: { panels: [], collapsed: [] }
        };

        if (sftpDockVisible) {
            const area = buckets[sftpDockArea] ? sftpDockArea : "left";
            buckets[area].panels.push(fileTransferDock);
            buckets[area].collapsed.push(sftpDockCollapsed);
        } else {
            fileTransferDock.visible = false;
            fileTransferDock.anchors.fill = undefined;
            fileTransferDock.parent = dockParking;
        }

        if (monitorDockVisible) {
            const area = buckets[monitorDockArea] ? monitorDockArea : "right";
            buckets[area].panels.push(monitorDock);
            buckets[area].collapsed.push(monitorDockCollapsed);
        } else {
            monitorDock.visible = false;
            monitorDock.anchors.fill = undefined;
            monitorDock.parent = dockParking;
        }

        configureSlotPanels(leftDockSlot, leftDockSplit, leftSlotA, leftSlotB, true, buckets.left.panels, buckets.left.collapsed, leftDockExpandedWidth);
        configureSlotPanels(rightDockSlot, rightDockSplit, rightSlotA, rightSlotB, true, buckets.right.panels, buckets.right.collapsed, rightDockExpandedWidth);
        configureSlotPanels(topDockSlot, topDockSplit, topSlotA, topSlotB, false, buckets.top.panels, buckets.top.collapsed, topDockExpandedHeight);
        configureSlotPanels(bottomDockSlot, bottomDockSplit, bottomSlotA, bottomSlotB, false, buckets.bottom.panels, buckets.bottom.collapsed, bottomDockExpandedHeight);
    }

    function beginDockDrag(dockId: string, title: string, sceneX: real, sceneY: real) {
        draggingDockId = dockId;
        dockDropOverlay.begin(title, sceneX, sceneY);
    }

    function updateDockDrag(sceneX: real, sceneY: real) {
        if (draggingDockId.length === 0)
            return;
        dockDropOverlay.updatePointer(sceneX, sceneY);
    }

    function finishDockDrag(sceneX: real, sceneY: real) {
        if (draggingDockId.length === 0)
            return;
        if (sceneX >= 0 && sceneY >= 0)
            dockDropOverlay.updatePointer(sceneX, sceneY);
        const targetArea = dockDropOverlay.finish();
        const movedId = draggingDockId;
        draggingDockId = "";
        if (targetArea.length === 0)
            return;
        if (movedId === "sftp")
            sftpDockArea = targetArea;
        else if (movedId === "monitor")
            monitorDockArea = targetArea;
    }

    onSftpDockVisibleChanged: syncDockLayout()
    onMonitorDockVisibleChanged: syncDockLayout()
    onSftpDockAreaChanged: {
        syncDockLayout();
        if (appController && !dockStateRestoring)
            appController.sftpDockArea = sftpDockArea;
    }
    onMonitorDockAreaChanged: {
        syncDockLayout();
        if (appController && !dockStateRestoring)
            appController.systemMonitorDockArea = monitorDockArea;
    }
    onSftpDockCollapsedChanged: {
        syncDockLayout();
        if (appController && !dockStateRestoring)
            appController.sftpPanelCollapsed = sftpDockCollapsed;
    }
    onMonitorDockCollapsedChanged: {
        syncDockLayout();
        if (appController && !dockStateRestoring)
            appController.systemMonitorPanelCollapsed = monitorDockCollapsed;
    }
    onLeftDockExpandedWidthChanged: {
        if (appController && !dockStateRestoring)
            appController.leftDockExpandedWidth = Math.round(leftDockExpandedWidth);
    }
    onRightDockExpandedWidthChanged: {
        if (appController && !dockStateRestoring)
            appController.rightDockExpandedWidth = Math.round(rightDockExpandedWidth);
    }
    onTopDockExpandedHeightChanged: {
        if (appController && !dockStateRestoring)
            appController.topDockExpandedHeight = Math.round(topDockExpandedHeight);
    }
    onBottomDockExpandedHeightChanged: {
        if (appController && !dockStateRestoring)
            appController.bottomDockExpandedHeight = Math.round(bottomDockExpandedHeight);
    }

    // 阻塞级提示弹窗（关闭确认 / SSH 主机密钥确认等）打开时，禁止通过标题栏叠加其它业务弹窗
    readonly property bool blockingPromptOpen: exitConfirmDialog.open || hostKeyOverlay.visible

    function closeRegularDialogs() {
        root.sessionsPanelOpen = false;
        sessionSidebar.closeContextMenu();
        connectionDialog.open = false;
        settingsDialog.open = false;
        aboutDialog.open = false;
        mcpSettingsDialog.open = false;
        historyRecordingDialog.open = false;
        sftpPermissions.open = false;
        systemInfoDialog.open = false;
        serialFileTransferDialog.open = false;
        newSessionMenu.close();
        tabContextMenu.close();
        terminalContextMenu.close();
    }

    function toggleSessionsPanel() {
        if (blockingPromptOpen)
            return;
        if (root.sessionsPanelOpen) {
            root.sessionsPanelOpen = false;
            sessionSidebar.closeContextMenu();
            root.restoreTerminalFocus();
            return;
        }
        closeRegularDialogs();
        if (root.historyModel)
            root.historyModel.reload();
        root.sessionsPanelOpen = true;
        sessionSidebar.focusSearch();
    }

    function openConnectionNew(initialProtocolIndex) {
        if (blockingPromptOpen)
            return;
        closeRegularDialogs();
        connectionDialog.openNew(initialProtocolIndex);
    }

    function openConnectionEdit(sessionData) {
        if (blockingPromptOpen)
            return;
        closeRegularDialogs();
        connectionDialog.openEdit(sessionData);
    }

    function openSettingsModal() {
        if (blockingPromptOpen)
            return;
        closeRegularDialogs();
        settingsDialog.openSettings();
    }

    function openRegularModal(dialogItem) {
        if (blockingPromptOpen || !dialogItem)
            return;
        closeRegularDialogs();
        dialogItem.open = true;
    }

    function requestWindowClose() {
        if (forceCloseApproved || !appController || !appController.confirmExit) {
            forceCloseApproved = true;
            close();
            return;
        }
        exitConfirmDialog.open = true;
    }

    onVisibilityChanged: function(vis) {
        if (monitorController)
            monitorController.setWindowMinimized(vis === Window.Minimized);
    }

    onClosing: function(closeEvent) {
        if (!forceCloseApproved && appController && appController.confirmExit) {
            closeEvent.accepted = false;
            exitConfirmDialog.open = true;
            return;
        }
        if (appController) {
            appController.saveWindowState(
                normalWidth, normalHeight, appController.sidebarCollapsed,
                visibility === Window.Maximized, appController.sidebarExpandedWidth);
        }
    }

    Component.onCompleted: {
        // HuskarUI 浮层阴影默认取文字色，深色主题下会变成白色光晕；令牌覆盖在切换主题后仍保留。
        HusTheme.installComponentToken("HusPopup", "colorShadow", "#000000");
        HusTheme.installComponentToken("HusToolTip", "colorShadow", "#000000");
        // Linux QWindowKit (QtWindowContext) 双击标题栏最大化会检查 WindowMaximizeButtonHint；
        // QML Window 默认标志不含该位，此处补齐并保留无边框标志。
        if (Qt.platform.os === "linux")
            flags |= Qt.WindowMinMaxButtonsHint;
        const isDark = appController ? appController.uiDark : initialDark;
        applyNovaTermTheme(isDark);
        if (appController) {
            width = appController.windowWidth;
            height = appController.windowHeight;
            normalWidth = width;
            normalHeight = height;
            dockStateRestoring = true;
            sftpDockVisible = appController.sftpPanelVisible;
            monitorDockVisible = appController.systemMonitorPanelVisible;
            sftpDockCollapsed = appController.sftpPanelCollapsed;
            monitorDockCollapsed = appController.systemMonitorPanelCollapsed;
            sftpDockArea = appController.sftpDockArea;
            monitorDockArea = appController.systemMonitorDockArea;
            leftDockExpandedWidth = appController.leftDockExpandedWidth;
            rightDockExpandedWidth = appController.rightDockExpandedWidth;
            topDockExpandedHeight = appController.topDockExpandedHeight;
            bottomDockExpandedHeight = appController.bottomDockExpandedHeight;
            dockStateRestoring = false;
            if (appController.windowMaximized)
                visibility = Window.Maximized;
        }
        if (monitorController)
            monitorController.setPanelVisible(monitorDockVisible);
        syncDockLayout();
        if (initialDialog === "connection")
            connectionDialog.openNew(0);
        else if (initialDialog === "settings")
            settingsDialog.openSettings();
        else if (initialDialog === "about")
            aboutDialog.open = true;
        else if (initialDialog === "mcp")
            mcpSettingsDialog.open = true;
        else if (initialDialog === "history")
            historyRecordingDialog.open = true;
        else if (autoOpenPopup)
            terminalContextMenu.open();
    }

    Connections {
        target: root.appController
        function onUiThemeChanged() {
            if (root.appController)
                root.applyNovaTermTheme(root.appController.uiDark);
        }
    }

    // ── 顶部 36px Netcatty 风格一体化标题栏 ──
    captionBar.winNavButtonsDelegate: Item {
        id: titleBarLogoArea
        implicitWidth: (Qt.platform.os === "osx" ? 76 : 10) + 22 + 6
        Component.onCompleted: root.titleBarLeftWidth = width
        onWidthChanged: root.titleBarLeftWidth = width

        Image {
            anchors.left: parent.left
            anchors.leftMargin: Qt.platform.os === "osx" ? 76 : 10
            anchors.bottom: parent.bottom
            anchors.bottomMargin: 3
            width: 22
            height: 22
            source: "qrc:/icons/app_logo.svg"
            sourceSize.width: 44
            sourceSize.height: 44
            fillMode: Image.PreserveAspectFit
        }
    }

    captionBar.winExtraButtonsDelegate: Item {
        id: titleBarToolsHost
        implicitWidth: titleBarTools.implicitWidth
        Component.onCompleted: {
            root.titleBarExtraWidth = width;
            titleBarTools.registerItems();
        }
        onWidthChanged: root.titleBarExtraWidth = width

        Connections {
            target: root.captionBar
            function onWindowAgentChanged() {
                titleBarTools.registerItems();
            }
        }

        Row {
            id: titleBarTools
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            height: 28
            spacing: 2
            rightPadding: 6

            function registerItems() {
                if (!root.captionBar)
                    return;
                root.captionBar.addInteractionItem(sessionsBtn);
                root.captionBar.addInteractionItem(sftpToggleBtn);
                root.captionBar.addInteractionItem(monitorToggleBtn);
                root.captionBar.addInteractionItem(mcpBtn);
                root.captionBar.addInteractionItem(historyBtn);
                root.captionBar.addInteractionItem(settingsBtn);
                root.captionBar.addInteractionItem(aboutBtn);
            }

            // 历史会话面板开关按钮
            HusIconButton {
                id: sessionsBtn
                objectName: "titleBarSessionsButton"
                width: 28
                height: 28
                leftPadding: 0
                rightPadding: 0
                topPadding: 0
                bottomPadding: 0
                iconSource: HusIcon.UnorderedListOutlined
                iconSize: 15
                radiusBg.all: Tokens.radiusSmall
                type: HusButton.Type_Text
                colorIcon: root.sessionsPanelOpen
                    ? HusTheme.Primary.colorPrimary
                    : (hovered ? root.titleBarFg : root.titleBarMuted)
                colorBg: hovered
                    ? root.titleBarToolHoverBg
                    : (root.sessionsPanelOpen ? root.titleBarToolActiveBg : "transparent")
                enabled: !root.blockingPromptOpen
                Accessible.name: qsTr("Session history")
                onClicked: root.toggleSessionsPanel()
                HusToolTip { visible: sessionsBtn.hovered; text: qsTr("Session history"); position: HusToolTip.Position_Bottom }
            }

            // SFTP 面板开关按钮
            HusIconButton {
                id: sftpToggleBtn
                objectName: "titleBarSftpToggle"
                width: 28
                height: 28
                leftPadding: 0
                rightPadding: 0
                topPadding: 0
                bottomPadding: 0
                iconSource: HusIcon.FolderOpenOutlined
                iconSize: 15
                radiusBg.all: Tokens.radiusSmall
                type: HusButton.Type_Text
                colorIcon: root.sftpDockVisible
                    ? HusTheme.Primary.colorPrimary
                    : (hovered ? root.titleBarFg : root.titleBarMuted)
                colorBg: hovered
                    ? root.titleBarToolHoverBg
                    : (root.sftpDockVisible ? root.titleBarToolActiveBg : "transparent")
                enabled: !root.blockingPromptOpen
                Accessible.name: qsTr("SFTP transfer")
                onClicked: {
                    root.sftpDockVisible = !root.sftpDockVisible;
                    if (root.sftpDockVisible && root.sftpDockCollapsed)
                        root.sftpDockCollapsed = false;
                    if (root.appController)
                        root.appController.sftpPanelVisible = root.sftpDockVisible;
                }
                HusToolTip { visible: sftpToggleBtn.hovered; text: qsTr("SFTP transfer"); position: HusToolTip.Position_Bottom }
            }

            // 系统资源监视面板开关按钮
            HusIconButton {
                id: monitorToggleBtn
                objectName: "titleBarMonitorToggle"
                width: 28
                height: 28
                leftPadding: 0
                rightPadding: 0
                topPadding: 0
                bottomPadding: 0
                iconSource: HusIcon.DashboardOutlined
                iconSize: 15
                radiusBg.all: Tokens.radiusSmall
                type: HusButton.Type_Text
                colorIcon: root.monitorDockVisible
                    ? HusTheme.Primary.colorPrimary
                    : (hovered ? root.titleBarFg : root.titleBarMuted)
                colorBg: hovered
                    ? root.titleBarToolHoverBg
                    : (root.monitorDockVisible ? root.titleBarToolActiveBg : "transparent")
                enabled: !root.blockingPromptOpen
                Accessible.name: qsTr("System resources")
                onClicked: {
                    root.monitorDockVisible = !root.monitorDockVisible;
                    if (root.monitorDockVisible && root.monitorDockCollapsed)
                        root.monitorDockCollapsed = false;
                    if (root.appController)
                        root.appController.systemMonitorPanelVisible = root.monitorDockVisible;
                    if (root.monitorController)
                        root.monitorController.setPanelVisible(root.monitorDockVisible);
                }
                HusToolTip { visible: monitorToggleBtn.hovered; text: qsTr("System resources"); position: HusToolTip.Position_Bottom }
            }

            // AI MCP 访问按钮
            HusIconButton {
                id: mcpBtn
                objectName: "titleBarMcpButton"
                width: 28
                height: 28
                leftPadding: 0
                rightPadding: 0
                topPadding: 0
                bottomPadding: 0
                iconSource: HusIcon.RobotOutlined
                iconSize: 15
                radiusBg.all: Tokens.radiusSmall
                type: HusButton.Type_Text
                colorIcon: hovered ? root.titleBarFg : root.titleBarMuted
                colorBg: hovered ? root.titleBarToolHoverBg : "transparent"
                enabled: !root.blockingPromptOpen
                Accessible.name: qsTr("AI MCP access")
                onClicked: root.openRegularModal(mcpSettingsDialog)
                HusToolTip { visible: mcpBtn.hovered; text: qsTr("AI MCP access"); position: HusToolTip.Position_Bottom }
            }

            // 历史录制按钮
            HusIconButton {
                id: historyBtn
                objectName: "titleBarHistoryButton"
                width: 28
                height: 28
                leftPadding: 0
                rightPadding: 0
                topPadding: 0
                bottomPadding: 0
                iconSource: HusIcon.HistoryOutlined
                iconSize: 15
                radiusBg.all: Tokens.radiusSmall
                type: HusButton.Type_Text
                colorIcon: hovered ? root.titleBarFg : root.titleBarMuted
                colorBg: hovered ? root.titleBarToolHoverBg : "transparent"
                enabled: !root.blockingPromptOpen
                Accessible.name: qsTr("History recording")
                onClicked: root.openRegularModal(historyRecordingDialog)
                HusToolTip { visible: historyBtn.hovered; text: qsTr("History recording"); position: HusToolTip.Position_Bottom }
            }

            // 设置按钮
            HusIconButton {
                id: settingsBtn
                objectName: "titleBarSettingsButton"
                width: 28
                height: 28
                leftPadding: 0
                rightPadding: 0
                topPadding: 0
                bottomPadding: 0
                iconSource: HusIcon.SettingOutlined
                iconSize: 15
                radiusBg.all: Tokens.radiusSmall
                type: HusButton.Type_Text
                colorIcon: hovered ? root.titleBarFg : root.titleBarMuted
                colorBg: hovered ? root.titleBarToolHoverBg : "transparent"
                enabled: !root.blockingPromptOpen
                Accessible.name: qsTr("Settings")
                onClicked: root.openSettingsModal()
                HusToolTip { visible: settingsBtn.hovered; text: qsTr("Settings"); position: HusToolTip.Position_Bottom }
            }

            // 关于按钮
            HusIconButton {
                id: aboutBtn
                objectName: "titleBarAboutButton"
                width: 28
                height: 28
                leftPadding: 0
                rightPadding: 0
                topPadding: 0
                bottomPadding: 0
                iconSource: HusIcon.InfoCircleOutlined
                iconSize: 15
                radiusBg.all: Tokens.radiusSmall
                type: HusButton.Type_Text
                colorIcon: hovered ? root.titleBarFg : root.titleBarMuted
                colorBg: hovered ? root.titleBarToolHoverBg : "transparent"
                enabled: !root.blockingPromptOpen
                Accessible.name: qsTr("About")
                onClicked: root.openRegularModal(aboutDialog)
                HusToolTip { visible: aboutBtn.hovered; text: qsTr("About"); position: HusToolTip.Position_Bottom }
            }
        }
    }

    // 窗口控制按钮（Windows/Linux 满高 36px 悬停反馈，关闭按钮红底白字）
    captionBar.winButtonsDelegate: Row {
        id: winControlsRow
        spacing: 0
        Component.onCompleted: {
            root.titleBarWinButtonsWidth = width;
            registerSystemButtons();
        }
        onWidthChanged: root.titleBarWinButtonsWidth = width

        function registerSystemButtons() {
            const agent = root.captionBar ? root.captionBar.windowAgent : null;
            if (!agent)
                return;
            agent.setSystemButton(HusWindowAgent.Minimize, minBtn);
            agent.setSystemButton(HusWindowAgent.Maximize, maxBtn);
            agent.setSystemButton(HusWindowAgent.Close, closeBtn);
        }

        Connections {
            target: root.captionBar
            function onWindowAgentChanged() {
                winControlsRow.registerSystemButtons();
            }
        }

        HusCaptionButton {
            id: minBtn
            width: 40
            height: parent.height
            leftPadding: 0
            rightPadding: 0
            // 悬停背景占满 36px 标题栏高度，图标基线与底部 28px 标签行对齐。
            topPadding: 8
            bottomPadding: 0
            visible: root.captionBar.showMinimizeButton
            noDisabledState: true
            iconSource: HusIcon.MinusOutlined
            iconSize: 14
            colorIcon: hovered ? root.titleBarFg : root.titleBarMuted
            colorBg: down ? root.titleBarToolHoverBg : (hovered ? root.titleBarToolHoverBg : "transparent")
            contentDescription: qsTr("Minimize")
            onClicked: root.captionBar.minimizeCallback()
        }

        HusCaptionButton {
            id: maxBtn
            width: 40
            height: parent.height
            leftPadding: 0
            rightPadding: 0
            topPadding: 8
            bottomPadding: 0
            visible: root.captionBar.showMaximizeButton
            noDisabledState: true
            iconSource: root.visibility === Window.Maximized ? HusIcon.SwitcherOutlined : HusIcon.BorderOutlined
            iconSize: 12
            colorIcon: hovered ? root.titleBarFg : root.titleBarMuted
            colorBg: down ? root.titleBarToolHoverBg : (hovered ? root.titleBarToolHoverBg : "transparent")
            contentDescription: root.visibility === Window.Maximized ? qsTr("Restore") : qsTr("Maximize")
            onClicked: root.captionBar.maximizeCallback()
        }

        HusCaptionButton {
            id: closeBtn
            width: 40
            height: parent.height
            leftPadding: 0
            rightPadding: 0
            topPadding: 8
            bottomPadding: 0
            visible: root.captionBar.showCloseButton
            noDisabledState: true
            iconSource: HusIcon.CloseOutlined
            iconSize: 14
            isError: true
            colorIcon: hovered ? Tokens.colorOnDanger : root.titleBarMuted
            colorBg: down ? Qt.darker(root.titleBarDestructive, 1.15) : (hovered ? root.titleBarDestructive : "transparent")
            contentDescription: qsTr("Close")
            onClicked: root.captionBar.closeCallback()
        }
    }

    // 底部对齐于 36px 标题栏内的终端标签条与“+”按钮（顶部保留 8px 拖拽条）
    TitleBarTabs {
        id: titleBarTabs
        anchors.bottom: root.captionBar.bottom
        anchors.left: root.captionBar.left
        anchors.leftMargin: root.titleBarLeftWidth
        anchors.right: root.captionBar.right
        anchors.rightMargin: root.titleBarExtraWidth + root.titleBarWinButtonsWidth
        height: 28
        z: root.captionBar.z + 1
        workspaceController: root.workspaceController
        captionBar: root.captionBar
        actionsEnabled: !root.blockingPromptOpen
        barColor: root.titleBarBg
        activeTabColor: root.titleBarActiveTabBg
        inactiveHoverColor: root.titleBarInactiveTabHoverBg
        activeTextColor: root.titleBarFg
        mutedTextColor: root.titleBarMuted
        connectedActiveColor: root.tabConnectedActiveColor
        connectedInactiveColor: root.tabConnectedInactiveColor
        toolHoverColor: root.titleBarToolHoverBg
        closeHoverBg: Tokens.alpha(root.titleBarDestructive, HusTheme.isDark ? 0.18 : 0.12)
        closeHoverIcon: root.titleBarDestructive
        onNewSessionClicked: function(anchorItem) {
            const pt = anchorItem.mapToItem(root.contentItem, 0, anchorItem.height + 4);
            newSessionMenu.x = Math.max(0, Math.min(pt.x, root.width - newSessionMenu.defaultMenuWidth - 8));
            newSessionMenu.y = Math.max(root.captionBar.height + 2, pt.y);
            newSessionMenu.open();
        }
        onTabActivated: {
            root.sessionsPanelOpen = false;
            sessionSidebar.closeContextMenu();
            root.restoreTerminalFocus();
        }
        onTabContextMenuRequested: function(paneId, connected, canReconnect, sx, sy) {
            root.contextMenuTabPaneId = paneId;
            root.contextMenuTabConnected = connected;
            root.contextMenuTabCanReconnect = canReconnect;
            tabContextMenu.x = Math.max(0, Math.min(sx, root.width - tabContextMenu.defaultMenuWidth - 8));
            tabContextMenu.y = Math.max(root.captionBar.height + 2, Math.min(sy, root.height - 130));
            tabContextMenu.open();
        }
    }

    // 可复用的水平 / 垂直 SplitView 拖拽分隔条（与原 DockResizeHighlight 一致：扩大热区、双向缩放光标与主题主色高亮）
    Component {
        id: hSplitHandle
        Item {
            id: hHandleRoot
            implicitWidth: 5
            implicitHeight: 40
            containmentMask: Item {
                x: (hHandleRoot.width - 10) * 0.5
                y: 0
                width: 10
                height: hHandleRoot.height
            }
            HoverHandler {
                cursorShape: Qt.SplitHCursor
            }
            Rectangle {
                anchors.horizontalCenter: parent.horizontalCenter
                anchors.top: parent.top
                anchors.bottom: parent.bottom
                width: hHandleRoot.SplitHandle.hovered || hHandleRoot.SplitHandle.pressed ? 3 : 0
                color: HusTheme.Primary.colorPrimary
            }
        }
    }

    Component {
        id: vSplitHandle
        Item {
            id: vHandleRoot
            implicitWidth: 40
            implicitHeight: 5
            containmentMask: Item {
                x: 0
                y: (vHandleRoot.height - 10) * 0.5
                width: vHandleRoot.width
                height: 10
            }
            HoverHandler {
                cursorShape: Qt.SplitVCursor
            }
            Rectangle {
                anchors.verticalCenter: parent.verticalCenter
                anchors.left: parent.left
                anchors.right: parent.right
                height: vHandleRoot.SplitHandle.hovered || vHandleRoot.SplitHandle.pressed ? 3 : 0
                color: HusTheme.Primary.colorPrimary
            }
        }
    }

    // 停靠面板隐藏时的暂存容器（保证移动或隐藏时保留内部控件实例与实时状态）
    Item {
        id: dockParking
        visible: false

        // SFTP 文件传输 / 串口文件传输自动切换停靠面板
        Item {
            id: fileTransferDock
            objectName: "fileTransferDock"
            readonly property bool showSerial: root.serialTransferBridge !== null
                && root.serialTransferBridge.serialSession

            SftpPane {
                id: sftpDockPane
                anchors.fill: parent
                visible: !fileTransferDock.showSerial
                controller: root.sftpController
                onPermissionsRequested: function(path, mode) {
                    sftpPermissions.remotePath = path;
                    sftpPermissions.mode = mode & 0xfff;
                    root.openRegularModal(sftpPermissions);
                }
                dockArea: root.sftpDockArea
                collapsed: root.sftpDockCollapsed
                onDragStarted: function(sx, sy) {
                    const label = root.sftpController && root.sftpController.sessionLabel.length > 0
                        ? (qsTr("SFTP transfer") + " — " + root.sftpController.sessionLabel)
                        : qsTr("SFTP transfer");
                    root.beginDockDrag("sftp", label, sx, sy);
                }
                onDragMoved: function(sx, sy) { root.updateDockDrag(sx, sy); }
                onDragFinished: function(sx, sy) { root.finishDockDrag(sx, sy); }
                onToggleCollapseRequested: root.sftpDockCollapsed = !root.sftpDockCollapsed
                onCloseRequested: {
                    root.sftpDockVisible = false;
                    if (root.appController)
                        root.appController.sftpPanelVisible = false;
                }
            }

            SerialTransferPane {
                anchors.fill: parent
                visible: fileTransferDock.showSerial
                bridge: root.serialTransferBridge
                dockArea: root.sftpDockArea
                collapsed: root.sftpDockCollapsed
                onDragStarted: function(sx, sy) {
                    const label = root.serialTransferBridge && root.serialTransferBridge.sessionLabel.length > 0
                        ? (qsTr("Serial file transfer") + " — " + root.serialTransferBridge.sessionLabel)
                        : qsTr("Serial file transfer");
                    root.beginDockDrag("sftp", label, sx, sy);
                }
                onDragMoved: function(sx, sy) { root.updateDockDrag(sx, sy); }
                onDragFinished: function(sx, sy) { root.finishDockDrag(sx, sy); }
                onToggleCollapseRequested: root.sftpDockCollapsed = !root.sftpDockCollapsed
                onCloseRequested: {
                    root.sftpDockVisible = false;
                    if (root.appController)
                        root.appController.sftpPanelVisible = false;
                }
                onOpenWindowRequested: root.openRegularModal(serialFileTransferDialog)
            }
        }

        // 系统资源监视停靠面板
        Item {
            id: monitorDock
            objectName: "monitorDock"

            SystemMonitorPane {
                id: monitorPane
                anchors.fill: parent
                controller: root.monitorController
                dockArea: root.monitorDockArea
                collapsed: root.monitorDockCollapsed
                onDragStarted: function(sx, sy) {
                    const label = root.monitorController && root.monitorController.sessionLabel.length > 0
                        ? (qsTr("System resources") + " — " + root.monitorController.sessionLabel)
                        : qsTr("System resources");
                    root.beginDockDrag("monitor", label, sx, sy);
                }
                onDragMoved: function(sx, sy) { root.updateDockDrag(sx, sy); }
                onDragFinished: function(sx, sy) { root.finishDockDrag(sx, sy); }
                onToggleCollapseRequested: root.monitorDockCollapsed = !root.monitorDockCollapsed
                onCloseRequested: {
                    root.monitorDockVisible = false;
                    if (root.appController)
                        root.appController.systemMonitorPanelVisible = false;
                    if (root.monitorController)
                        root.monitorController.setPanelVisible(false);
                }
                onSystemInfoRequested: root.openRegularModal(systemInfoDialog)
            }
        }
    }

    // ── 主体可拖拽分隔与四边停靠工作区（1:1 复刻 MainWindow::setupDocks + DraggableDockWidget）──
    SplitView {
        id: mainSplit
        anchors.top: root.captionBar.bottom
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        orientation: Qt.Horizontal
        handle: hSplitHandle

        onResizingChanged: {
            if (resizing)
                return;
            if (leftDockSlot.visible && leftDockSlot.width >= 200)
                root.leftDockExpandedWidth = Math.round(leftDockSlot.width);
            if (rightDockSlot.visible && rightDockSlot.width >= 200)
                root.rightDockExpandedWidth = Math.round(rightDockSlot.width);
        }

        // 1 号区域：左停靠槽（默认承载 SFTP / 串口传输面板；支持多面板垂直分隔）
        Item {
            id: leftDockSlot
            objectName: "leftDockSlot"
            visible: false
            SplitView.preferredWidth: 260
            SplitView.minimumWidth: 200
            SplitView.maximumWidth: 560
            SplitView.fillHeight: true

            SplitView {
                id: leftDockSplit
                anchors.fill: parent
                orientation: Qt.Vertical
                handle: vSplitHandle

                Item {
                    id: leftSlotA
                    visible: false
                    clip: true
                    SplitView.fillWidth: true
                    SplitView.fillHeight: true
                }
                Item {
                    id: leftSlotB
                    visible: false
                    clip: true
                    SplitView.fillWidth: true
                    SplitView.fillHeight: true
                }
            }
        }

        // 3 号区域：中央垂直分隔区（上停靠槽 | 中央终端标签页 | 下停靠槽）
        SplitView {
            id: centerSplit
            SplitView.fillWidth: true
            SplitView.minimumWidth: 200
            SplitView.fillHeight: true
            orientation: Qt.Vertical
            handle: vSplitHandle

            onResizingChanged: {
                if (resizing)
                    return;
                if (topDockSlot.visible && topDockSlot.height >= 120)
                    root.topDockExpandedHeight = Math.round(topDockSlot.height);
                if (bottomDockSlot.visible && bottomDockSlot.height >= 120)
                    root.bottomDockExpandedHeight = Math.round(bottomDockSlot.height);
            }

            // 上停靠槽（支持多面板水平并排分隔）
            Item {
                id: topDockSlot
                objectName: "topDockSlot"
                visible: false
                SplitView.fillWidth: true
                SplitView.preferredHeight: 220
                SplitView.minimumHeight: 140
                SplitView.maximumHeight: 420

                SplitView {
                    id: topDockSplit
                    anchors.fill: parent
                    orientation: Qt.Horizontal
                    handle: hSplitHandle

                    Item {
                        id: topSlotA
                        visible: false
                        clip: true
                        SplitView.fillWidth: true
                        SplitView.fillHeight: true
                    }
                    Item {
                        id: topSlotB
                        visible: false
                        clip: true
                        SplitView.fillWidth: true
                        SplitView.fillHeight: true
                    }
                }
            }

            // 中央终端视口（标签栏已整合至顶部标题栏）
            Item {
                id: terminalCenter
                SplitView.fillWidth: true
                SplitView.fillHeight: true
                SplitView.minimumHeight: 160

            ColumnLayout {
                anchors.fill: parent
                spacing: 0

                // 终端渲染视口 / 空工作台状态
                Item {
                    Layout.fillWidth: true
                    Layout.fillHeight: true

                    TerminalPane {
                        id: terminalPane
                        anchors.fill: parent
                        visible: root.workspaceController !== null && root.workspaceController.count > 0
                        paneController: root.workspaceController ? root.workspaceController.activePane : null
                        copyOnDoubleClick: root.appController ? root.appController.copyOnDoubleClick : true
                        terminalBackground: root.appController
                            ? root.appController.terminalBackgroundColor
                            : "#161920"

                        onContextMenuRequested: function(px, py, linkUrl) {
                            root.contextMenuLinkUrl = linkUrl;
                            root.contextMenuCanPaste = !(terminalPane.terminalItem
                                && terminalPane.terminalItem.isInputBlocked());
                            const pt = terminalPane.mapToItem(root.contentItem, px, py);
                            const estHeight = linkUrl.length > 0 ? 400 : 330;
                            terminalContextMenu.x = Math.max(0, Math.min(pt.x, root.width - terminalContextMenu.defaultMenuWidth - 12));
                            terminalContextMenu.y = Math.max(root.captionBar.height + 2, Math.min(pt.y, root.height - estHeight));
                            terminalContextMenu.open();
                        }
                        onClearAllFailed: {
                            if (root.promptService) {
                                root.promptService.notify(
                                    qsTranslate("TerminalView", "Clear All Failed"),
                                    qsTranslate("TerminalView", "The terminal is busy. Please try clearing it again shortly."),
                                    root.workspaceController ? root.workspaceController.activePaneId : "");
                            }
                        }
                    }

                    // 活动会话的连接/认证错误提示条：会话未连接且有错误文本时浮在终端底部，
                    // 数据来自 TerminalPaneController.lastError（连接成功时自动清空）。
                    Rectangle {
                        id: paneErrorBanner
                        objectName: "paneErrorBanner"
                        readonly property var pane: root.workspaceController ? root.workspaceController.activePane : null
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.bottom: parent.bottom
                        anchors.margins: 8
                        z: 5
                        visible: terminalPane.visible && pane !== null
                            && !pane.connected && pane.lastError.length > 0
                        height: errorBannerRow.implicitHeight + 16
                        radius: Tokens.radiusControl
                        color: HusTheme.Primary.colorErrorBg
                        border.width: 1
                        border.color: HusTheme.Primary.colorErrorBorder

                        RowLayout {
                            id: errorBannerRow
                            anchors.fill: parent
                            anchors.leftMargin: 10
                            anchors.rightMargin: 8
                            spacing: 8

                            HusIconText {
                                iconSource: HusIcon.ExclamationCircleOutlined
                                iconSize: 14
                                colorIcon: HusTheme.Primary.colorError
                            }
                            HusText {
                                objectName: "paneErrorText"
                                Layout.fillWidth: true
                                text: paneErrorBanner.pane ? paneErrorBanner.pane.lastError : ""
                                wrapMode: Text.WordWrap
                                maximumLineCount: 3
                                elide: Text.ElideRight
                                font.pixelSize: Tokens.fontBody
                            }
                            HusButton {
                                visible: paneErrorBanner.pane !== null && paneErrorBanner.pane.canReconnect
                                text: qsTr("Reconnect")
                                onClicked: {
                                    if (root.workspaceController && paneErrorBanner.pane)
                                        root.workspaceController.reconnectPane(paneErrorBanner.pane.paneId);
                                }
                            }
                        }
                    }

                    // 无活动标签时的空状态引导
                    Rectangle {
                        anchors.fill: parent
                        visible: !terminalPane.visible
                        color: HusTheme.Primary.colorBgLayout

                        ColumnLayout {
                            anchors.centerIn: parent
                            spacing: 12

                            Image {
                                Layout.alignment: Qt.AlignHCenter
                                Layout.preferredWidth: 56
                                Layout.preferredHeight: 56
                                source: "qrc:/icons/app_logo.svg"
                                sourceSize.width: 112
                                sourceSize.height: 112
                                opacity: 0.85
                            }

                            HusText {
                                Layout.alignment: Qt.AlignHCenter
                                text: qsTr("No active terminal sessions")
                                font.pixelSize: Tokens.fontTitle
                                font.weight: Font.DemiBold
                            }

                            RowLayout {
                                Layout.alignment: Qt.AlignHCenter
                                spacing: 10

                                HusButton {
                                    type: HusButton.Type_Primary
                                    colorText: Tokens.colorOnPrimary
                                    text: qsTr("New Session")
                                    onClicked: root.openConnectionNew(0)
                                }
                                HusButton {
                                    text: qsTr("Local Shell")
                                    onClicked: if (root.workspaceController) root.workspaceController.createLocalShellTab()
                                }
                            }
                        }
                    }
                }
            }
        }

            // 下停靠槽（支持多面板水平并排分隔）
            Item {
                id: bottomDockSlot
                objectName: "bottomDockSlot"
                visible: false
                SplitView.fillWidth: true
                SplitView.preferredHeight: 220
                SplitView.minimumHeight: 140
                SplitView.maximumHeight: 420

                SplitView {
                    id: bottomDockSplit
                    anchors.fill: parent
                    orientation: Qt.Horizontal
                    handle: hSplitHandle

                    Item {
                        id: bottomSlotA
                        visible: false
                        clip: true
                        SplitView.fillWidth: true
                        SplitView.fillHeight: true
                    }
                    Item {
                        id: bottomSlotB
                        visible: false
                        clip: true
                        SplitView.fillWidth: true
                        SplitView.fillHeight: true
                    }
                }
            }
        }

        // 4 号区域：右停靠槽（默认承载系统资源监视面板；支持多面板垂直分隔）
        Item {
            id: rightDockSlot
            objectName: "rightDockSlot"
            visible: false
            SplitView.preferredWidth: 290
            SplitView.minimumWidth: 200
            SplitView.maximumWidth: 560
            SplitView.fillHeight: true

            SplitView {
                id: rightDockSplit
                anchors.fill: parent
                orientation: Qt.Vertical
                handle: vSplitHandle

                Item {
                    id: rightSlotA
                    visible: false
                    clip: true
                    SplitView.fillWidth: true
                    SplitView.fillHeight: true
                }
                Item {
                    id: rightSlotB
                    visible: false
                    clip: true
                    SplitView.fillWidth: true
                    SplitView.fillHeight: true
                }
            }
        }
    }

    // 停靠面板拖动投放预览层（覆盖整个主工作区）
    DockDropOverlay {
        id: dockDropOverlay
        anchors.top: root.captionBar.bottom
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
    }

    // 统一按顶层优先级分发 Esc，杜绝多弹窗/拖拽叠加时出现 Ambiguous shortcut overload
    Shortcut {
        sequences: [StandardKey.Cancel]
        enabled: newSessionMenu.opened
            || tabContextMenu.opened
            || terminalContextMenu.opened
            || sftpDockPane.contextMenuOpen
            || exitConfirmDialog.open
            || hostKeyOverlay.visible
            || root.draggingDockId.length > 0
            || mcpSettingsDialog.open
            || historyRecordingDialog.open
            || sftpPermissions.open
            || systemInfoDialog.open
            || serialFileTransferDialog.open
            || aboutDialog.open
            || settingsDialog.open
            || connectionDialog.open
            || root.sessionsPanelOpen
        onActivated: {
            if (newSessionMenu.opened) {
                newSessionMenu.close();
            } else if (tabContextMenu.opened) {
                tabContextMenu.close();
            } else if (terminalContextMenu.opened) {
                terminalContextMenu.close();
            } else if (sftpDockPane.contextMenuOpen) {
                sftpDockPane.dismissContextMenu();
            } else if (exitConfirmDialog.open) {
                exitConfirmDialog.open = false;
            } else if (hostKeyOverlay.visible) {
                if (root.promptService && root.promptService.hasActivePrompt)
                    root.promptService.respond(root.promptService.activeRequestId, false);
            } else if (root.draggingDockId.length > 0) {
                root.draggingDockId = "";
                dockDropOverlay.cancel();
            } else if (mcpSettingsDialog.open) {
                if (!mcpSettingsDialog.dismissActivePopup() && !mcpSettingsDialog.dismissInlineCard())
                    mcpSettingsDialog.open = false;
            } else if (historyRecordingDialog.open) {
                historyRecordingDialog.open = false;
            } else if (sftpPermissions.open) {
                sftpPermissions.open = false;
            } else if (systemInfoDialog.open) {
                systemInfoDialog.open = false;
            } else if (serialFileTransferDialog.open) {
                serialFileTransferDialog.open = false;
            } else if (aboutDialog.open) {
                aboutDialog.open = false;
            } else if (settingsDialog.open) {
                if (!settingsDialog.dismissActivePopup())
                    settingsDialog.open = false;
            } else if (connectionDialog.open) {
                if (!connectionDialog.dismissActivePopup())
                    connectionDialog.open = false;
            } else if (root.sessionsPanelOpen) {
                if (!sessionSidebar.dismissContextMenu()) {
                    root.sessionsPanelOpen = false;
                    root.scheduleRestoreTerminalFocus();
                }
            }
        }
    }

    // ── 标题栏 “+” 新建会话下拉菜单（1:1 复刻 MainWindow::buildNewSessionMenu）──
    HusContextMenu {
        id: newSessionMenu
        objectName: "newSessionDropdownMenu"
        focus: true
        defaultMenuWidth: 140
        initModel: [
            { label: qsTr("Local"), key: "local" },
            { label: qsTr("SSH"), key: "ssh" },
            { label: qsTr("Serial"), key: "serial" },
            { label: qsTr("Telnet"), key: "telnet" }
        ]
        onClickMenu: function(deep, menuKey, keyPath, menuData) {
            if (menuKey === "local") root.openConnectionNew(0);
            else if (menuKey === "ssh") root.openConnectionNew(1);
            else if (menuKey === "serial") root.openConnectionNew(2);
            else if (menuKey === "telnet") root.openConnectionNew(3);
        }
        onClosed: Qt.callLater(root.restoreFocusAfterMenu)
    }

    // ── 标签右键菜单 ───────────────────────────────────────────
    HusContextMenu {
        id: tabContextMenu
        objectName: "tabContextMenu"
        focus: true
        defaultMenuWidth: 172
        initModel: {
            const items = [];
            if (root.contextMenuTabCanReconnect) {
                if (root.contextMenuTabConnected)
                    items.push({ label: qsTr("Disconnect"), key: "disconnect", iconSource: HusIcon.PoweroffOutlined });
                else
                    items.push({ label: qsTr("Reconnect"), key: "reconnect", iconSource: HusIcon.ReloadOutlined });
            }
            items.push({ label: qsTranslate("SessionSidebar", "Edit"), key: "edit", iconSource: HusIcon.EditOutlined });
            items.push({ type: "divider" });
            items.push({ label: qsTr("Close"), key: "close", iconSource: HusIcon.CloseOutlined });
            if (titleBarTabs.tabCount > 1)
                items.push({ label: qsTr("Close Others"), key: "closeOthers", iconSource: HusIcon.CloseOutlined });
            return items;
        }
        onClickMenu: function(deep, menuKey, keyPath, menuData) {
            if (!root.workspaceController || root.contextMenuTabPaneId.length === 0)
                return;
            if (menuKey === "disconnect")
                root.workspaceController.disconnectPane(root.contextMenuTabPaneId);
            else if (menuKey === "reconnect")
                root.workspaceController.reconnectPane(root.contextMenuTabPaneId);
            else if (menuKey === "edit")
                root.openConnectionEdit(root.workspaceController.paneDataForEdit(root.contextMenuTabPaneId));
            else if (menuKey === "close")
                root.workspaceController.closePane(root.contextMenuTabPaneId);
            else if (menuKey === "closeOthers")
                root.workspaceController.closeOtherPanes(root.contextMenuTabPaneId);
        }
        onClosed: Qt.callLater(root.restoreFocusAfterMenu)
    }

    // ── 终端视口右键菜单（含链接打开/复制、复制、粘贴、查找、全选、清屏、缩放）──
    HusContextMenu {
        id: terminalContextMenu
        objectName: "terminalContextMenu"
        focus: true
        defaultMenuWidth: 196
        initModel: {
            const items = [];
            if (root.contextMenuLinkUrl.length > 0) {
                items.push({ label: qsTr("Open Link"), key: "openLink", iconSource: HusIcon.LinkOutlined });
                items.push({ label: qsTr("Copy Link"), key: "copyLink", iconSource: HusIcon.CopyOutlined });
                items.push({ type: "divider" });
            }
            items.push({ label: qsTr("Copy (Ctrl+Shift+C)"), key: "copy", iconSource: HusIcon.CopyOutlined });
            items.push({ label: qsTr("Paste (Ctrl+Shift+V)"), key: "paste", iconSource: HusIcon.SnippetsOutlined, enabled: root.contextMenuCanPaste });
            items.push({ type: "divider" });
            if (terminalPane.paneController && terminalPane.paneController.canTransferFiles) {
                items.push({ label: qsTranslate("TerminalView", "Serial File Transfer"), key: "transfer", iconSource: HusIcon.SwapOutlined });
                items.push({ type: "divider" });
            }
            items.push({ label: qsTr("Find (Ctrl+F)"), key: "find", iconSource: HusIcon.SearchOutlined });
            items.push({ label: qsTr("Select All"), key: "selectAll", iconSource: HusIcon.SelectOutlined });
            items.push({ type: "divider" });
            items.push({ label: qsTranslate("TerminalView", "Scroll to Top"), key: "scrollTop", iconSource: HusIcon.VerticalAlignTopOutlined,
                         enabled: !terminalContextMenu.visible || terminalPane.terminalItem.scrollOffset < terminalPane.terminalItem.maximumScrollOffset });
            items.push({ label: qsTranslate("TerminalView", "Scroll to Bottom"), key: "scrollBottom", iconSource: HusIcon.VerticalAlignBottomOutlined,
                         enabled: !terminalContextMenu.visible || terminalPane.terminalItem.scrollOffset > 0 });
            items.push({ label: qsTr("Clear Scrollback"), key: "clearScrollback", iconSource: HusIcon.ClearOutlined });
            items.push({ label: qsTr("Clear All"), key: "clearAll", iconSource: HusIcon.DeleteOutlined });
            items.push({ type: "divider" });
            items.push({ label: qsTr("Zoom In (Ctrl++)"), key: "zoomIn", iconSource: HusIcon.ZoomInOutlined });
            items.push({ label: qsTr("Zoom Out (Ctrl+-)"), key: "zoomOut", iconSource: HusIcon.ZoomOutOutlined });
            items.push({ label: qsTr("Reset Zoom (Ctrl+0)"), key: "zoomReset", iconSource: HusIcon.ReloadOutlined });
            return items;
        }
        onClickMenu: function(deep, menuKey, keyPath, menuData) {
            if (menuKey === "openLink" && root.contextMenuLinkUrl.length > 0)
                terminalPane.terminalItem.openLink(root.contextMenuLinkUrl);
            else if (menuKey === "copyLink" && root.contextMenuLinkUrl.length > 0)
                terminalPane.terminalItem.copyText(root.contextMenuLinkUrl);
            else if (menuKey === "copy")
                terminalPane.terminalItem.copySelection();
            else if (menuKey === "paste")
                terminalPane.terminalItem.pasteFromClipboard();
            else if (menuKey === "find")
                terminalPane.openSearchBar();
            else if (menuKey === "selectAll")
                terminalPane.terminalItem.selectAll();
            else if (menuKey === "transfer")
                root.openRegularModal(serialFileTransferDialog);
            else if (menuKey === "scrollTop")
                terminalPane.terminalItem.scrollToTop();
            else if (menuKey === "scrollBottom")
                terminalPane.terminalItem.scrollToBottom();
            else if (menuKey === "clearScrollback")
                terminalPane.terminalItem.clearScrollback();
            else if (menuKey === "clearAll")
                terminalPane.terminalItem.clearAll();
            else if (menuKey === "zoomIn")
                terminalPane.terminalItem.zoomIn();
            else if (menuKey === "zoomOut")
                terminalPane.terminalItem.zoomOut();
            else if (menuKey === "zoomReset")
                terminalPane.terminalItem.zoomReset();
        }
        onClosed: Qt.callLater(root.restoreFocusAfterMenu)
    }

    // ── 所有业务模态窗口（置于标题栏下方，避免小窗时顶部被 36px captionBar 遮挡）──
    readonly property bool anyModalOpen: connectionDialog.open
        || settingsDialog.open
        || aboutDialog.open
        || mcpSettingsDialog.open
        || historyRecordingDialog.open
        || sftpPermissions.open
        || systemInfoDialog.open
        || serialFileTransferDialog.open
        || exitConfirmDialog.open
        || hostKeyOverlay.visible

    function restoreTerminalFocus() {
        if (!root.anyModalOpen && !root.sessionsPanelOpen && terminalPane.visible)
            terminalPane.terminalItem.forceActiveFocus();
    }

    function restoreFocusAfterMenu() {
        // 菜单退场期间用户可能已点击其他控件，或通过菜单打开了终端查找框。
        const item = root.activeFocusItem;
        if (!item || item === root.contentItem || item === titleBarTabs.newSessionButton
            || !item.visible || !item.enabled)
            root.restoreTerminalFocus();
    }

    function scheduleRestoreTerminalFocus() {
        Qt.callLater(root.restoreTerminalFocus);
    }

    // 标题栏右侧“历史会话”下拉面板（点击外部区域或按 Esc 收起）
    Item {
        id: sessionsPanelOverlay
        objectName: "sessionsPanelOverlay"
        visible: root.sessionsPanelOpen
        enabled: root.sessionsPanelOpen
        anchors.top: root.captionBar.bottom
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        z: 1050

        onVisibleChanged: {
            if (visible && HusTheme.animationEnabled)
                sessionsPopoverEnter.restart();
        }

        MouseArea {
            anchors.fill: parent
            acceptedButtons: Qt.AllButtons
            onClicked: {
                root.sessionsPanelOpen = false;
                sessionSidebar.closeContextMenu();
                root.restoreTerminalFocus();
            }
        }

        // 下拉面板进场：淡入并自上方轻移 6px，阴影与面板共用同一位移。
        Translate { id: sessionsPopoverShift }
        ParallelAnimation {
            id: sessionsPopoverEnter
            NumberAnimation { target: sessionSidebar; property: "opacity"; from: 0; to: 1; duration: Tokens.durationMid; easing.type: Tokens.easing }
            NumberAnimation { target: sessionsPopoverShift; property: "y"; from: -6; to: 0; duration: Tokens.durationMid; easing.type: Tokens.easing }
        }

        ElevationShadow {
            anchors.fill: sessionSidebar
            radius: sessionSidebar.radius
            fill: sessionSidebar.color
            opacity: sessionSidebar.opacity
            transform: sessionsPopoverShift
        }

        SessionSidebar {
            id: sessionSidebar
            transform: sessionsPopoverShift
            anchors.top: parent.top
            anchors.right: parent.right
            anchors.topMargin: 6
            anchors.rightMargin: 8
            width: Math.min(320, Math.max(240, parent.width - 16))
            height: Math.min(540, Math.max(220, parent.height - 16))
            historyModel: root.historyModel
            onNewSessionRequested: root.openConnectionNew(0)
            onOpenSessionRequested: function(sessionId) {
                root.sessionsPanelOpen = false;
                sessionSidebar.closeContextMenu();
                if (root.workspaceController)
                    root.workspaceController.openSavedSession(sessionId);
                root.restoreTerminalFocus();
            }
            onOpenSessionsRequested: function(sessionIds) {
                root.sessionsPanelOpen = false;
                sessionSidebar.closeContextMenu();
                root.pendingSessionIds = sessionIds.slice();
                root.openNextSessions();
            }
            onEditSessionRequested: function(sessionId) {
                if (root.historyModel) {
                    const data = root.historyModel.sessionDataForEdit(sessionId);
                    root.openConnectionEdit(data);
                }
            }
            onDeleteSessionRequested: function(sessionId) {
                root.sessionsPanelOpen = false;
                sessionSidebar.closeContextMenu();
                // 删除会同时清除密钥环中的已保存凭据，需经 C++ 侧危险确认。
                if (root.workspaceController)
                    root.workspaceController.requestRemoveSavedSession(sessionId);
            }
            onDeleteSessionsRequested: function(sessionIds) {
                root.sessionsPanelOpen = false;
                sessionSidebar.closeContextMenu();
                if (root.workspaceController)
                    root.workspaceController.requestRemoveSavedSessions(sessionIds);
            }
            onCloseRequested: {
                root.sessionsPanelOpen = false;
                sessionSidebar.closeContextMenu();
                root.restoreTerminalFocus();
            }
        }
    }

    Item {
        id: modalOverlayHost
        anchors.top: root.captionBar.bottom
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        z: 1100

        ConnectionDialog {
            id: connectionDialog
            enabled: open
            escapeShortcutEnabled: false
            historyModel: root.historyModel
            appController: root.appController
            workspaceController: root.workspaceController
            onClosed: {
                if (root.pendingSessionIds.length)
                    Qt.callLater(root.openNextSessions);
                else
                    root.scheduleRestoreTerminalFocus();
            }
        }

        SettingsDialog {
            id: settingsDialog
            enabled: open
            escapeShortcutEnabled: false
            appController: root.appController
            onOpenMcpRequested: root.openRegularModal(mcpSettingsDialog)
            onOpenAboutRequested: root.openRegularModal(aboutDialog)
            onOpenHistoryRequested: root.openRegularModal(historyRecordingDialog)
            onClosed: root.scheduleRestoreTerminalFocus()
        }

        AboutDialog {
            id: aboutDialog
            enabled: open
            escapeShortcutEnabled: false
            appController: root.appController
            onClosed: root.scheduleRestoreTerminalFocus()
        }

        McpSettingsDialog {
            id: mcpSettingsDialog
            enabled: open
            escapeShortcutEnabled: false
            controller: root.mcpController
            onClosed: root.scheduleRestoreTerminalFocus()
        }

        HistoryRecordingDialog {
            id: historyRecordingDialog
            enabled: open
            escapeShortcutEnabled: false
            controller: root.historyRecordingController
            onClosed: root.scheduleRestoreTerminalFocus()
        }

        SftpPermissionsDialog {
            id: sftpPermissions
            enabled: open && !root.blockingPromptOpen
            controller: root.sftpController
            onOpenChanged: {
                if (!open)
                    root.scheduleRestoreTerminalFocus();
            }
        }

        SystemInformationDialog {
            id: systemInfoDialog
            enabled: open
            escapeShortcutEnabled: false
            controller: root.monitorController
            onClosed: root.scheduleRestoreTerminalFocus()
        }

        SerialFileTransferDialog {
            id: serialFileTransferDialog
            enabled: open
            escapeShortcutEnabled: false
            bridge: root.serialTransferBridge
            onClosed: root.scheduleRestoreTerminalFocus()
        }

        ExitConfirmDialog {
            id: exitConfirmDialog
            enabled: open
            escapeShortcutEnabled: false
            onMinimizeRequested: root.showMinimized()
            onExitConfirmed: function(dontAskAgain) {
                if (dontAskAgain && root.appController)
                    root.appController.setConfirmExit(false);
                root.forceCloseApproved = true;
                root.close();
            }
            onClosed: root.scheduleRestoreTerminalFocus()
        }

        HostKeyConfirmation {
            id: hostKeyOverlay
            enabled: visible
            escapeShortcutEnabled: false
            promptService: root.promptService
            monoFontFamily: root.appController ? root.appController.terminalFontFamily : "monospace"
            onClosed: root.scheduleRestoreTerminalFocus()
        }
    }
}
