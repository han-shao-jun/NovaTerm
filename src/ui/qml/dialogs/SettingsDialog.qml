pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import HuskarUI.Basic
import NovaTerm.App
import ".."

// 双栏设置对话框（按预览图重构）：
// - 左侧分类导航（常规 / 外观与主题 / 终端配色与字体 / 历史与录制 + 快捷入口：AI MCP 接入 / 关于）+ 轻量搜索；
// - 右侧分组内容区（主题模式三段式切换、7 套 Core 迷你预览卡、可折叠 55 套双色扩展色块、18 套强调色 + 取色器、终端配置与实时预览）；
// - 底部固定吸底操作栏（“界面主题与终端配色相互独立” + 恢复默认 + 保存并应用），杜绝小窗裁切。
Item {
    id: settingsOverlay
    objectName: "settingsDialog"

    property bool open: false
    property bool escapeShortcutEnabled: true
    property var appController: null

    property string activeCategory: "appearance" // "general" | "appearance" | "terminal" | "history"
    property string searchQuery: ""
    property bool extendedThemesExpanded: true

    property string draftAppearance: "dark"
    property string draftSchemeName: ""
    property string draftFontFamily: "DejaVu Sans Mono"
    property int draftFontSize: 12
    property bool appearanceAppliedNotice: false

    function dismissActivePopup(): bool {
        if (langSelect.popup.opened) { langSelect.popup.close(); return true; }
        if (schemeSelect.popup.opened) { schemeSelect.popup.close(); return true; }
        return false;
    }

    // 界面配色统一取自 HusTheme（由 UiThemeStore 按所选 UI 主题生成）。
    readonly property bool isDark: appController ? appController.uiDark : HusTheme.isDark
    readonly property color primaryTextColor: Tokens.colorOnPrimary
    readonly property color railBg: HusTheme.Primary.colorBgContainer
    readonly property color paneBg: isDark ? Qt.lighter(HusTheme.Primary.colorBgContainer, 1.18) : HusTheme.Primary.colorBgElevated
    readonly property color cardBg: HusTheme.Primary.colorBgElevated
    readonly property color subtleHoverBg: Tokens.alpha(HusTheme.Primary.colorTextBase, isDark ? 0.06 : 0.05)

    readonly property var visibleUiThemes: appController
        ? (appController.uiDark ? appController.darkUiThemes : appController.lightUiThemes)
        : []
    readonly property var coreUiThemes: {
        const out = [];
        for (let i = 0; i < visibleUiThemes.length; ++i) {
            if (visibleUiThemes[i].core)
                out.push(visibleUiThemes[i]);
        }
        return out;
    }
    readonly property var extendedUiThemes: {
        const out = [];
        for (let i = 0; i < visibleUiThemes.length; ++i) {
            if (!visibleUiThemes[i].core)
                out.push(visibleUiThemes[i]);
        }
        return out;
    }
    readonly property string activeUiThemeId: appController ? appController.activeUiThemeId : ""
    readonly property string activeUiThemeName: appController ? appController.activeUiThemeName : ""
    readonly property bool customAccentEnabled: appController !== null && appController.accentMode === "custom"
    readonly property var accentPresetsList: appController ? appController.accentPresets : []
    readonly property string currentAccentHsl: appController ? appController.customAccent : ""
    readonly property color currentAccentColor: HusTheme.Primary.colorPrimary

    readonly property bool selectedIsExtended: {
        for (let i = 0; i < extendedUiThemes.length; ++i) {
            if (extendedUiThemes[i].id === activeUiThemeId)
                return true;
        }
        return false;
    }

    // 未取得预览前的占位配色；取得后由 AppController::previewScheme 提供完整字段。
    property var schemePreview: ({
        background: "#161920",
        foreground: "#E6EDF3",
        cursorColor: "#3DDC97",
        selectionColor: "#264F78",
        selectionInk: "#FFFFFF",
        isDark: true,
        isBuiltin: true,
        palette: []
    })

    readonly property var navItems: [
        { key: "general", label: qsTr("General"), icon: HusIcon.ControlOutlined,
          keywords: "general language locale english chinese exit confirm copy clipboard double click 语言 常规 退出 确认 双击 复制 剪贴板" },
        { key: "appearance", label: qsTr("Appearance & Theme"), icon: HusIcon.BgColorsOutlined,
          keywords: "appearance theme mode dark light auto system color accent custom 外观 主题 深色 浅色 跟随 强调色 配色 预设" },
        { key: "terminal", label: qsTr("Terminal & Font"), icon: HusIcon.CodeOutlined,
          keywords: "terminal font scheme color size palette preview duplicate delete 终端 字体 配色 方案 字号 预览" },
        { key: "history", label: qsTr("History & Recording"), icon: HusIcon.HistoryOutlined,
          keywords: "history recording compress experimental 历史 录制 压缩 实验" }
    ]

    signal closed()
    signal openMcpRequested()
    signal openAboutRequested()
    signal openHistoryRequested()

    anchors.fill: parent
    visible: open
    focus: open
    z: 950

    onOpenChanged: {
        if (open)
            forceActiveFocus();
        else
            closed();
    }

    Connections {
        target: settingsOverlay.appController
        function onUiThemeChanged() {
            if (settingsOverlay.open && settingsOverlay.appController) {
                settingsOverlay.schemePreview = settingsOverlay.appController.previewScheme(
                    settingsOverlay.draftSchemeName);
            }
        }
        function onSchemeDeleted(schemeName) {
            if (!settingsOverlay.appController || settingsOverlay.draftSchemeName !== schemeName)
                return;
            settingsOverlay.draftSchemeName = settingsOverlay.appController.terminalSchemeName;
            settingsOverlay.schemePreview = settingsOverlay.appController.previewScheme(settingsOverlay.draftSchemeName);
        }
    }

    onSearchQueryChanged: {
        const q = searchQuery.trim().toLowerCase();
        if (q.length === 0)
            return;
        for (let i = 0; i < navItems.length; ++i) {
            if (navItems[i].keywords.toLowerCase().indexOf(q) >= 0
                || navItems[i].label.toLowerCase().indexOf(q) >= 0) {
                activeCategory = navItems[i].key;
                settingsFlick.contentY = 0;
                return;
            }
        }
    }

    Shortcut {
        sequences: [StandardKey.Cancel]
        enabled: settingsOverlay.escapeShortcutEnabled && settingsOverlay.open
        onActivated: {
            if (!settingsOverlay.dismissActivePopup())
                settingsOverlay.open = false;
        }
    }

    // Qt 6 会在 HusSelect 下拉框（CloseOnEscape）展开时拦截窗口级 Shortcut；
    // 这里在 AfterItem 兜底处理 Esc，先关闭下拉框再关闭设置窗。
    Keys.priority: Keys.AfterItem
    Keys.onPressed: function(event) {
        if (!settingsOverlay.open || event.isAutoRepeat)
            return;
        const mods = event.modifiers & ~Qt.KeypadModifier;
        if (mods === Qt.NoModifier && event.key === Qt.Key_Escape) {
            if (!settingsOverlay.dismissActivePopup())
                settingsOverlay.open = false;
            event.accepted = true;
        }
    }

    function categoryMatches(item: var): bool {
        const q = searchQuery.trim().toLowerCase();
        if (q.length === 0)
            return true;
        return item.keywords.toLowerCase().indexOf(q) >= 0
            || item.label.toLowerCase().indexOf(q) >= 0;
    }

    function currentCategoryTitle(): string {
        for (let i = 0; i < navItems.length; ++i) {
            if (navItems[i].key === activeCategory)
                return navItems[i].label;
        }
        return qsTr("Settings");
    }

    function restoreCurrentCategoryDefaults() {
        if (!appController)
            return;
        if (activeCategory === "appearance") {
            if (appController.uiDark)
                appController.setDarkUiThemeId("midnight");
            else
                appController.setLightUiThemeId("snow");
            appController.setAccentMode("theme");
            appController.setCustomAccent("221.2 83.2% 53.3%");
        } else if (activeCategory === "general") {
            appController.setConfirmExit(true);
            appController.copyOnDoubleClick = true;
        } else if (activeCategory === "history") {
            appController.setHistoryCompressionEnabled(false);
        } else if (activeCategory === "terminal") {
            const names = appController.availableSchemeNames;
            const fallback = names.indexOf("Campbell") >= 0
                ? "Campbell"
                : (names.length > 0 ? names[0] : draftSchemeName);
            draftSchemeName = fallback;
            draftFontFamily = "DejaVu Sans Mono";
            draftFontSize = 12;
            schemePreview = appController.previewScheme(draftSchemeName);
            draftAppearance = schemePreview.schemeIsDark ? "dark" : "light";
            fontFamilyInput.text = draftFontFamily;
            fontSizeSpin.value = draftFontSize;
            schemeSelect.syncCurrentIndex();
            appearanceAppliedNotice = false;
        }
    }

    /** @brief 预览方案 ANSI 色；占位方案无调色板时回落到前景色。 */
    function previewPaletteColor(index) {
        const pal = schemePreview.palette;
        return pal && pal.length > index ? pal[index] : schemePreview.foreground;
    }

    function openSettings() {
        appearanceAppliedNotice = false;
        searchQuery = "";
        if (appController) {
            draftAppearance = appController.terminalAppearance;
            draftSchemeName = appController.terminalSchemeName;
            draftFontFamily = appController.terminalFontFamily;
            draftFontSize = appController.terminalFontSize;
            schemePreview = appController.previewScheme(draftSchemeName);
            fontFamilyInput.text = draftFontFamily;
            fontSizeSpin.value = draftFontSize;
            langSelect.syncCurrentIndex();
            schemeSelect.syncCurrentIndex();
        }
        settingsFlick.contentY = 0;
        open = true;
    }

    // 弹窗主体（双栏）
    ModalFrame {
        id: modalShell
        cardWidth: Math.min(940, parent.width - 36)
        cardHeight: Math.min(680, parent.height - 28)
        cardColor: settingsOverlay.paneBg
        onDismissRequested: settingsOverlay.open = false

        RowLayout {
            anchors.fill: parent
            spacing: 0

            // ── 左侧导航栏 ───────────────────────────────────────────
            Rectangle {
                id: navRail
                Layout.preferredWidth: modalShell.cardWidth < 820 ? 168 : 200
                Layout.fillHeight: true
                color: settingsOverlay.railBg

                ColumnLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 12
                    anchors.rightMargin: 12
                    anchors.topMargin: 16
                    anchors.bottomMargin: 16
                    spacing: 10

                    RowLayout {
                        Layout.fillWidth: true
                        Layout.leftMargin: 4
                        spacing: 8

                        HusIconText {
                            iconSource: HusIcon.SettingOutlined
                            iconSize: 16
                            colorIcon: HusTheme.Primary.colorTextBase
                        }
                        HusText {
                            text: qsTr("Settings")
                            font.pixelSize: Tokens.fontTitle
                            font.weight: Font.DemiBold
                        }
                    }

                    HusInput {
                        id: settingsSearchInput
                        objectName: "settingsSearchInput"
                        Layout.fillWidth: true
                        Layout.preferredHeight: 32
                        placeholderText: qsTr("Search settings…")
                        clearEnabled: true
                        iconSource: HusIcon.SearchOutlined
                        onTextChanged: settingsOverlay.searchQuery = text
                    }

                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 4

                        Repeater {
                            model: settingsOverlay.navItems
                            delegate: Rectangle {
                                id: navRow
                                required property var modelData
                                readonly property bool active: settingsOverlay.activeCategory === modelData.key
                                visible: settingsOverlay.categoryMatches(modelData)
                                Layout.fillWidth: true
                                Layout.preferredHeight: 34
                                radius: Tokens.radiusControl
                                color: active
                                    ? HusTheme.Primary.colorPrimaryBg
                                    : (navMouse.containsMouse ? settingsOverlay.subtleHoverBg : "transparent")
                                Behavior on color { ColorAnimation { duration: Tokens.durationFast } }
                                activeFocusOnTab: true
                                Accessible.role: Accessible.PageTab
                                Accessible.name: navRow.modelData.label
                                Keys.onPressed: function(event) {
                                    if (event.key === Qt.Key_Space || event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
                                        navMouse.clicked(null);
                                        event.accepted = true;
                                    }
                                }

                                FocusRing { baseRadius: navRow.radius }

                                RowLayout {
                                    anchors.fill: parent
                                    anchors.leftMargin: 10
                                    anchors.rightMargin: 10
                                    spacing: 8

                                    HusIconText {
                                        iconSource: navRow.modelData.icon
                                        iconSize: 14
                                        colorIcon: navRow.active
                                            ? HusTheme.Primary.colorPrimary
                                            : HusTheme.Primary.colorTextSecondary
                                    }

                                    HusText {
                                        Layout.fillWidth: true
                                        text: navRow.modelData.label
                                        elide: Text.ElideRight
                                        font.pixelSize: Tokens.fontEmphasis
                                        font.weight: navRow.active ? Font.DemiBold : Font.Normal
                                        color: navRow.active
                                            ? HusTheme.Primary.colorTextBase
                                            : HusTheme.Primary.colorTextSecondary
                                    }
                                }

                                MouseArea {
                                    id: navMouse
                                    anchors.fill: parent
                                    hoverEnabled: true
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: {
                                        settingsOverlay.activeCategory = navRow.modelData.key;
                                        settingsFlick.contentY = 0;
                                    }
                                }
                            }
                        }
                    }

                    Rectangle {
                        Layout.fillWidth: true
                        Layout.preferredHeight: 1
                        Layout.topMargin: 4
                        Layout.bottomMargin: 2
                        color: HusTheme.Primary.colorBorderSecondary
                    }

                    // 快捷跳转到独立业务弹窗（复用已有对话框，无死按钮）
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 4

                        Rectangle {
                            id: mcpJumpRow
                            Layout.fillWidth: true
                            Layout.preferredHeight: 34
                            radius: Tokens.radiusControl
                            color: mcpJumpMouse.containsMouse ? settingsOverlay.subtleHoverBg : "transparent"
                            Behavior on color { ColorAnimation { duration: Tokens.durationFast } }
                            activeFocusOnTab: true
                            Accessible.role: Accessible.Button
                            Accessible.name: qsTr("AI MCP access")
                            Keys.onPressed: function(event) {
                                if (event.key === Qt.Key_Space || event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
                                    mcpJumpMouse.clicked(null);
                                    event.accepted = true;
                                }
                            }

                            FocusRing { baseRadius: mcpJumpRow.radius }

                            RowLayout {
                                anchors.fill: parent
                                anchors.leftMargin: 10
                                anchors.rightMargin: 10
                                spacing: 8

                                HusIconText {
                                    iconSource: HusIcon.RobotOutlined
                                    iconSize: 14
                                    colorIcon: HusTheme.Primary.colorTextSecondary
                                }
                                HusText {
                                    Layout.fillWidth: true
                                    text: qsTr("AI MCP access")
                                    elide: Text.ElideRight
                                    font.pixelSize: Tokens.fontEmphasis
                                    color: HusTheme.Primary.colorTextSecondary
                                }
                            }

                            MouseArea {
                                id: mcpJumpMouse
                                anchors.fill: parent
                                hoverEnabled: true
                                cursorShape: Qt.PointingHandCursor
                                onClicked: settingsOverlay.openMcpRequested()
                            }
                        }

                        Rectangle {
                            id: aboutJumpRow
                            Layout.fillWidth: true
                            Layout.preferredHeight: 34
                            radius: Tokens.radiusControl
                            color: aboutJumpMouse.containsMouse ? settingsOverlay.subtleHoverBg : "transparent"
                            Behavior on color { ColorAnimation { duration: Tokens.durationFast } }
                            activeFocusOnTab: true
                            Accessible.role: Accessible.Button
                            Accessible.name: qsTr("About")
                            Keys.onPressed: function(event) {
                                if (event.key === Qt.Key_Space || event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
                                    aboutJumpMouse.clicked(null);
                                    event.accepted = true;
                                }
                            }

                            FocusRing { baseRadius: aboutJumpRow.radius }

                            RowLayout {
                                anchors.fill: parent
                                anchors.leftMargin: 10
                                anchors.rightMargin: 10
                                spacing: 8

                                HusIconText {
                                    iconSource: HusIcon.InfoCircleOutlined
                                    iconSize: 14
                                    colorIcon: HusTheme.Primary.colorTextSecondary
                                }
                                HusText {
                                    Layout.fillWidth: true
                                    text: qsTr("About")
                                    elide: Text.ElideRight
                                    font.pixelSize: Tokens.fontEmphasis
                                    color: HusTheme.Primary.colorTextSecondary
                                }
                            }

                            MouseArea {
                                id: aboutJumpMouse
                                anchors.fill: parent
                                hoverEnabled: true
                                cursorShape: Qt.PointingHandCursor
                                onClicked: settingsOverlay.openAboutRequested()
                            }
                        }
                    }

                    Item { Layout.fillHeight: true }
                }
            }

            // 单向 1px 纵向分隔线
            Rectangle {
                Layout.preferredWidth: 1
                Layout.fillHeight: true
                color: HusTheme.Primary.colorBorderSecondary
            }

            // ── 右侧内容区 + 固定吸底栏 ──────────────────────────────
            ColumnLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                spacing: 0

                // 顶部标题栏
                RowLayout {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 50
                    Layout.leftMargin: 24
                    Layout.rightMargin: 16

                    HusText {
                        Layout.fillWidth: true
                        text: settingsOverlay.currentCategoryTitle()
                        font.pixelSize: Tokens.fontTitle
                        font.weight: Font.DemiBold
                    }

                    HusIconButton {
                        id: settingsCloseBtn
                        objectName: "settingsCloseButton"
                        Layout.preferredWidth: 30
                        Layout.preferredHeight: 30
                        leftPadding: 0
                        rightPadding: 0
                        topPadding: 0
                        bottomPadding: 0
                        iconSource: HusIcon.CloseOutlined
                        iconSize: 13
                        radiusBg.all: Tokens.radiusControl
                        type: HusButton.Type_Text
                        colorIcon: hovered ? HusTheme.Primary.colorTextBase : HusTheme.Primary.colorTextSecondary
                        colorBg: hovered ? settingsOverlay.subtleHoverBg : "transparent"
                        Accessible.name: qsTr("Close")
                        onClicked: settingsOverlay.open = false
                        HusToolTip {
                            visible: settingsCloseBtn.hovered
                            text: qsTr("Close")
                            position: HusToolTip.Position_Bottom
                        }
                    }
                }

                Rectangle {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 1
                    color: HusTheme.Primary.colorBorderSecondary
                }

                // 中部可滚动内容（各分组通过 visible 切换，保持全部 objectName 始终可查询）
                Flickable {
                    id: settingsFlick
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    contentWidth: width
                    contentHeight: contentStack.implicitHeight + 32
                    boundsBehavior: Flickable.StopAtBounds
                    clip: true
                    ScrollBar.vertical: HusScrollBar { policy: ScrollBar.AsNeeded }

                    ColumnLayout {
                        id: contentStack
                        width: settingsFlick.width - 48
                        x: 24
                        y: 14
                        spacing: 12

                        // ══════ 常规══════
                        Rectangle {
                            visible: settingsOverlay.activeCategory === "general"
                            Layout.fillWidth: true
                            implicitHeight: generalCol.implicitHeight + 12
                            radius: Tokens.radiusCard
                            color: settingsOverlay.cardBg
                            border.width: 1
                            border.color: HusTheme.Primary.colorBorderSecondary

                            ColumnLayout {
                                id: generalCol
                                anchors.fill: parent
                                anchors.leftMargin: 20
                                anchors.rightMargin: 20
                                anchors.topMargin: 6
                                anchors.bottomMargin: 6
                                spacing: 0

                                RowLayout {
                                    Layout.fillWidth: true
                                    Layout.preferredHeight: 50
                                    spacing: 12

                                    HusIconText {
                                        iconSource: HusIcon.GlobalOutlined
                                        iconSize: 16
                                        colorIcon: HusTheme.Primary.colorPrimary
                                    }
                                    HusText {
                                        Layout.fillWidth: true
                                        text: qsTr("Language")
                                        font.pixelSize: Tokens.fontEmphasis
                                    }
                                    HusSelect {
                                        id: langSelect
                                        objectName: "settingsLanguageSelect"
                                        Layout.preferredWidth: 180
                                        clearEnabled: false
                                        model: [
                                            { label: "English", value: "en" },
                                            { label: "简体中文", value: "zh_CN" }
                                        ]
                                        function syncCurrentIndex() {
                                            currentIndex = (settingsOverlay.appController && settingsOverlay.appController.language === "en") ? 0 : 1;
                                        }
                                        onModelChanged: syncCurrentIndex()
                                        Binding on currentIndex {
                                            value: settingsOverlay.appController && settingsOverlay.appController.language === "en" ? 0 : 1
                                        }
                                        onActivated: function(idx) {
                                            if (settingsOverlay.appController)
                                                settingsOverlay.appController.setLanguage(idx === 0 ? "en" : "zh_CN");
                                        }
                                    }
                                }

                                Rectangle {
                                    Layout.fillWidth: true
                                    Layout.preferredHeight: 1
                                    color: HusTheme.Primary.colorBorderSecondary
                                }

                                RowLayout {
                                    Layout.fillWidth: true
                                    Layout.preferredHeight: 52
                                    spacing: 12

                                    ColumnLayout {
                                        Layout.fillWidth: true
                                        spacing: 1

                                        HusText {
                                            text: qsTr("Confirm before exiting")
                                            font.pixelSize: Tokens.fontEmphasis
                                        }
                                        HusText {
                                            text: qsTr("Ask for confirmation before closing the main window.")
                                            font.pixelSize: Tokens.fontCaption
                                            color: HusTheme.Primary.colorTextSecondary
                                        }
                                    }

                                    HusSwitch {
                                        id: confirmExitSwitch
                                        objectName: "settingsConfirmExitSwitch"
                                        Binding on checked {
                                            value: settingsOverlay.appController ? settingsOverlay.appController.confirmExit : true
                                        }
                                        onToggled: {
                                            if (settingsOverlay.appController)
                                                settingsOverlay.appController.setConfirmExit(checked);
                                        }
                                    }
                                }

                                RowLayout {
                                    Layout.fillWidth: true
                                    Layout.preferredHeight: 52
                                    HusText {
                                        Layout.fillWidth: true
                                        text: qsTr("Copy word on double-click in terminal")
                                        font.pixelSize: Tokens.fontEmphasis
                                    }
                                    HusSwitch {
                                        objectName: "settingsCopyOnDoubleClickSwitch"
                                        Binding on checked {
                                            value: settingsOverlay.appController ? settingsOverlay.appController.copyOnDoubleClick : true
                                        }
                                        onToggled: {
                                            if (settingsOverlay.appController)
                                                settingsOverlay.appController.copyOnDoubleClick = checked;
                                        }
                                    }
                                }
                            }
                        }

                        // ══════ 外观与主题（默认页，对齐预览图）══════
                        Rectangle {
                            visible: settingsOverlay.activeCategory === "appearance"
                            Layout.fillWidth: true
                            implicitHeight: appearanceCol.implicitHeight + 12
                            radius: Tokens.radiusCard
                            color: settingsOverlay.cardBg
                            border.width: 1
                            border.color: HusTheme.Primary.colorBorderSecondary

                            ColumnLayout {
                                id: appearanceCol
                                anchors.fill: parent
                                anchors.leftMargin: 20
                                anchors.rightMargin: 20
                                anchors.topMargin: 6
                                anchors.bottomMargin: 6
                                spacing: 0

                                // 1. 主题模式三段式切换（保留 objectName="settingsThemeSelect" 与 currentIndex: 0=light, 1=dark, 2=auto）
                                RowLayout {
                                    Layout.fillWidth: true
                                    Layout.preferredHeight: 50
                                    spacing: 12

                                    HusText {
                                        Layout.fillWidth: true
                                        text: qsTr("Theme Mode")
                                        font.pixelSize: Tokens.fontEmphasis
                                        font.weight: Font.Medium
                                    }

                                    Rectangle {
                                        id: themeSelect
                                        objectName: "settingsThemeSelect"
                                        readonly property int currentIndex: {
                                            if (!settingsOverlay.appController)
                                                return 1;
                                            const t = settingsOverlay.appController.uiTheme;
                                            return t === "light" ? 0 : (t === "dark" ? 1 : 2);
                                        }
                                        implicitWidth: segRow.implicitWidth + 6
                                        implicitHeight: 32
                                        radius: Tokens.radiusCard
                                        color: settingsOverlay.railBg
                                        border.width: 1
                                        border.color: HusTheme.Primary.colorBorderSecondary

                                        Row {
                                            id: segRow
                                            anchors.centerIn: parent
                                            spacing: 2

                                            Repeater {
                                                model: [
                                                    { value: "light", label: qsTr("Light"), icon: HusIcon.SunOutlined },
                                                    { value: "auto", label: qsTr("Follow System"), icon: HusIcon.DesktopOutlined },
                                                    { value: "dark", label: qsTr("Dark"), icon: HusIcon.MoonOutlined }
                                                ]
                                                delegate: Rectangle {
                                                    id: segBtn
                                                    required property var modelData
                                                    readonly property bool active: settingsOverlay.appController
                                                        ? settingsOverlay.appController.uiTheme === modelData.value
                                                        : modelData.value === "dark"
                                                    implicitWidth: segInner.implicitWidth + 18
                                                    height: 26
                                                    radius: Tokens.radiusControl
                                                    color: active
                                                        ? settingsOverlay.cardBg
                                                        : (segMouse.containsMouse ? settingsOverlay.subtleHoverBg : "transparent")
                                                    Behavior on color { ColorAnimation { duration: Tokens.durationFast } }
                                                    border.width: active ? 1 : 0
                                                    border.color: HusTheme.Primary.colorBorder

                                                    Row {
                                                        id: segInner
                                                        anchors.centerIn: parent
                                                        spacing: 4

                                                        HusIconText {
                                                            anchors.verticalCenter: parent.verticalCenter
                                                            iconSource: segBtn.modelData.icon
                                                            iconSize: 12
                                                            colorIcon: segBtn.active
                                                                ? HusTheme.Primary.colorTextBase
                                                                : HusTheme.Primary.colorTextSecondary
                                                        }
                                                        HusText {
                                                            anchors.verticalCenter: parent.verticalCenter
                                                            text: segBtn.modelData.label
                                                            font.pixelSize: Tokens.fontBody
                                                            font.weight: segBtn.active ? Font.DemiBold : Font.Normal
                                                            color: segBtn.active
                                                                ? HusTheme.Primary.colorTextBase
                                                                : HusTheme.Primary.colorTextSecondary
                                                        }
                                                    }

                                                    MouseArea {
                                                        id: segMouse
                                                        anchors.fill: parent
                                                        hoverEnabled: true
                                                        cursorShape: Qt.PointingHandCursor
                                                        onClicked: {
                                                            if (settingsOverlay.appController)
                                                                settingsOverlay.appController.setUiTheme(segBtn.modelData.value);
                                                        }
                                                    }
                                                }
                                            }
                                        }
                                    }
                                }

                                Rectangle {
                                    Layout.fillWidth: true
                                    Layout.preferredHeight: 1
                                    color: HusTheme.Primary.colorBorderSecondary
                                }

                                // 2. 深色 / 浅色界面主题（7 Core 迷你预览卡 + 可折叠 55 双色圆点）
                                ColumnLayout {
                                    id: uiThemeSwatchesSection
                                    objectName: "settingsUiThemeSwatches"
                                    Layout.fillWidth: true
                                    Layout.topMargin: 12
                                    Layout.bottomMargin: 16
                                    spacing: 10

                                    RowLayout {
                                        Layout.fillWidth: true
                                        spacing: 8

                                        HusText {
                                            text: (settingsOverlay.isDark
                                                ? qsTr("Dark Theme Color")
                                                : qsTr("Light Theme Color"))
                                                + (settingsOverlay.activeUiThemeName.length > 0
                                                    ? (" · " + settingsOverlay.activeUiThemeName) : "")
                                            font.pixelSize: Tokens.fontEmphasis
                                            font.weight: Font.Medium
                                        }

                                        Rectangle {
                                            implicitWidth: countTxt.implicitWidth + 12
                                            implicitHeight: 20
                                            radius: Tokens.radiusCard
                                            color: HusTheme.Primary.colorPrimaryBg

                                            HusText {
                                                id: countTxt
                                                anchors.centerIn: parent
                                                text: qsTr("%1 presets").arg(settingsOverlay.visibleUiThemes.length)
                                                font.pixelSize: Tokens.fontCaption
                                                font.weight: Font.Medium
                                                color: HusTheme.Primary.colorPrimary
                                            }
                                        }

                                        Item { Layout.fillWidth: true }
                                    }

                                    // 7 套 Core 迷你预览卡
                                    RowLayout {
                                        Layout.fillWidth: true
                                        spacing: 8

                                        Repeater {
                                            model: settingsOverlay.coreUiThemes
                                            delegate: Item {
                                                id: coreCard
                                                required property var modelData
                                                readonly property bool selected: modelData.id === settingsOverlay.activeUiThemeId
                                                Layout.fillWidth: true
                                                Layout.preferredHeight: 68

                                                ColumnLayout {
                                                    anchors.fill: parent
                                                    spacing: 4

                                                    Rectangle {
                                                        Layout.fillWidth: true
                                                        Layout.preferredHeight: 46
                                                        radius: Tokens.radiusControl
                                                        color: coreCard.modelData.background
                                                        border.width: coreCard.selected ? 2 : 1
                                                        border.color: coreCard.selected
                                                            ? HusTheme.Primary.colorPrimary
                                                            : (coreMouse.containsMouse
                                                                ? HusTheme.Primary.colorTextSecondary
                                                                : HusTheme.Primary.colorBorder)
                                                        clip: true

                                                        // 迷你标题栏条
                                                        Rectangle {
                                                            anchors.top: parent.top
                                                            anchors.left: parent.left
                                                            anchors.right: parent.right
                                                            height: 13
                                                            color: coreCard.modelData.secondary

                                                            Rectangle {
                                                                anchors.left: parent.left
                                                                anchors.leftMargin: 6
                                                                anchors.verticalCenter: parent.verticalCenter
                                                                width: 6
                                                                height: 6
                                                                radius: Tokens.radiusSmall
                                                                color: coreCard.modelData.primary
                                                            }
                                                        }

                                                        // 模拟文本细条
                                                        Rectangle {
                                                            anchors.left: parent.left
                                                            anchors.leftMargin: 7
                                                            anchors.top: parent.top
                                                            anchors.topMargin: 21
                                                            width: parent.width * 0.56
                                                            height: 3
                                                            radius: 1.5
                                                            color: coreCard.modelData.foreground
                                                            opacity: 0.5
                                                        }
                                                        Rectangle {
                                                            anchors.left: parent.left
                                                            anchors.leftMargin: 7
                                                            anchors.top: parent.top
                                                            anchors.topMargin: 28
                                                            width: parent.width * 0.36
                                                            height: 3
                                                            radius: 1.5
                                                            color: coreCard.modelData.primary
                                                            opacity: 0.72
                                                        }

                                                        // 选中角标
                                                        Rectangle {
                                                            visible: coreCard.selected
                                                            anchors.top: parent.top
                                                            anchors.right: parent.right
                                                            anchors.margins: 4
                                                            width: 14
                                                            height: 14
                                                            radius: Tokens.radiusControl
                                                            color: HusTheme.Primary.colorPrimary

                                                            HusIconText {
                                                                anchors.centerIn: parent
                                                                iconSource: HusIcon.CheckOutlined
                                                                iconSize: 8
                                                                colorIcon: settingsOverlay.primaryTextColor
                                                            }
                                                        }
                                                    }

                                                    HusText {
                                                        Layout.fillWidth: true
                                                        horizontalAlignment: Text.AlignHCenter
                                                        elide: Text.ElideRight
                                                        text: coreCard.modelData.name
                                                        font.pixelSize: Tokens.fontCaption
                                                        font.weight: coreCard.selected ? Font.DemiBold : Font.Normal
                                                        color: coreCard.selected
                                                            ? HusTheme.Primary.colorTextBase
                                                            : HusTheme.Primary.colorTextSecondary
                                                    }
                                                }

                                                MouseArea {
                                                    id: coreMouse
                                                    anchors.fill: parent
                                                    hoverEnabled: true
                                                    cursorShape: Qt.PointingHandCursor
                                                    onClicked: {
                                                        if (!settingsOverlay.appController)
                                                            return;
                                                        if (settingsOverlay.appController.uiDark)
                                                            settingsOverlay.appController.setDarkUiThemeId(coreCard.modelData.id);
                                                        else
                                                            settingsOverlay.appController.setLightUiThemeId(coreCard.modelData.id);
                                                    }
                                                }
                                            }
                                        }
                                    }

                                    // 可折叠扩展主题（55 套双色对角分色圆点）
                                    Item {
                                        Layout.fillWidth: true
                                        Layout.preferredHeight: 24

                                        Row {
                                            anchors.left: parent.left
                                            anchors.verticalCenter: parent.verticalCenter
                                            spacing: 4

                                            HusIconText {
                                                anchors.verticalCenter: parent.verticalCenter
                                                iconSource: settingsOverlay.extendedThemesExpanded
                                                    ? HusIcon.DownOutlined
                                                    : HusIcon.RightOutlined
                                                iconSize: 10
                                                colorIcon: HusTheme.Primary.colorTextSecondary
                                            }

                                            HusText {
                                                anchors.verticalCenter: parent.verticalCenter
                                                text: qsTr("More Extended Themes (%1)").arg(settingsOverlay.extendedUiThemes.length)
                                                font.pixelSize: Tokens.fontBody
                                                color: extHeaderMouse.containsMouse
                                                    ? HusTheme.Primary.colorTextBase
                                                    : HusTheme.Primary.colorTextSecondary
                                            }

                                            HusText {
                                                visible: !settingsOverlay.extendedThemesExpanded && settingsOverlay.selectedIsExtended
                                                anchors.verticalCenter: parent.verticalCenter
                                                text: "· " + settingsOverlay.activeUiThemeName
                                                font.pixelSize: Tokens.fontCaption
                                                color: HusTheme.Primary.colorPrimary
                                            }
                                        }

                                        MouseArea {
                                            id: extHeaderMouse
                                            anchors.fill: parent
                                            hoverEnabled: true
                                            cursorShape: Qt.PointingHandCursor
                                            onClicked: settingsOverlay.extendedThemesExpanded = !settingsOverlay.extendedThemesExpanded
                                        }
                                    }

                                    Flow {
                                        visible: settingsOverlay.extendedThemesExpanded
                                        Layout.fillWidth: true
                                        spacing: 8

                                        Repeater {
                                            model: settingsOverlay.extendedUiThemes
                                            delegate: Rectangle {
                                                id: extSwatch
                                                required property var modelData
                                                readonly property bool selected: modelData.id === settingsOverlay.activeUiThemeId
                                                width: 22
                                                height: 22
                                                radius: 11
                                                color: "transparent"
                                                border.width: selected ? 2 : 1
                                                border.color: selected
                                                    ? HusTheme.Primary.colorPrimary
                                                    : HusTheme.Primary.colorBorder

                                                scale: extSwatchMouse.containsMouse && !selected ? 1.1 : (selected ? 1.12 : 1.0)
                                                Behavior on scale { NumberAnimation { duration: Tokens.durationFast; easing.type: Tokens.easing } }

                                                Canvas {
                                                    anchors.fill: parent
                                                    anchors.margins: extSwatch.selected ? 2 : 1
                                                    antialiasing: true
                                                    property color bgCol: extSwatch.modelData.background
                                                    property color acCol: extSwatch.modelData.primary
                                                    onBgColChanged: requestPaint()
                                                    onAcColChanged: requestPaint()
                                                    onPaint: {
                                                        const ctx = getContext("2d");
                                                        const w = width;
                                                        const h = height;
                                                        const r = Math.min(w, h) * 0.5;
                                                        ctx.clearRect(0, 0, w, h);
                                                        ctx.save();
                                                        ctx.beginPath();
                                                        ctx.arc(w * 0.5, h * 0.5, r, 0, Math.PI * 2);
                                                        ctx.clip();
                                                        ctx.fillStyle = bgCol;
                                                        ctx.fillRect(0, 0, w, h);
                                                        ctx.beginPath();
                                                        ctx.moveTo(w, 0);
                                                        ctx.lineTo(w, h);
                                                        ctx.lineTo(0, h);
                                                        ctx.closePath();
                                                        ctx.fillStyle = acCol;
                                                        ctx.fill();
                                                        ctx.restore();
                                                    }
                                                }

                                                Rectangle {
                                                    visible: extSwatch.selected
                                                    anchors.centerIn: parent
                                                    width: 11
                                                    height: 11
                                                    radius: 5.5
                                                    color: "#99000000"

                                                    HusIconText {
                                                        anchors.centerIn: parent
                                                        iconSource: HusIcon.CheckOutlined
                                                        iconSize: 7
                                                        colorIcon: "#ffffff"
                                                    }
                                                }

                                                MouseArea {
                                                    id: extSwatchMouse
                                                    anchors.fill: parent
                                                    hoverEnabled: true
                                                    cursorShape: Qt.PointingHandCursor
                                                    onClicked: {
                                                        if (!settingsOverlay.appController)
                                                            return;
                                                        if (settingsOverlay.appController.uiDark)
                                                            settingsOverlay.appController.setDarkUiThemeId(extSwatch.modelData.id);
                                                        else
                                                            settingsOverlay.appController.setLightUiThemeId(extSwatch.modelData.id);
                                                    }
                                                }

                                                HusToolTip {
                                                    visible: extSwatchMouse.containsMouse
                                                    text: extSwatch.modelData.name
                                                    position: HusToolTip.Position_Top
                                                }
                                            }
                                        }
                                    }
                                }

                                Rectangle {
                                    Layout.fillWidth: true
                                    Layout.preferredHeight: 1
                                    color: HusTheme.Primary.colorBorderSecondary
                                }

                                // 3. 自定义强调色开关 + 18 色块 + 取色器
                                RowLayout {
                                    Layout.fillWidth: true
                                    Layout.preferredHeight: 54
                                    spacing: 12

                                    ColumnLayout {
                                        Layout.fillWidth: true
                                        spacing: 1

                                        HusText {
                                            text: qsTr("Custom Accent Color")
                                            font.pixelSize: Tokens.fontEmphasis
                                            font.weight: Font.Medium
                                        }
                                        HusText {
                                            Layout.fillWidth: true
                                            text: qsTr("Override button, highlight and focus ring colors.")
                                            font.pixelSize: Tokens.fontCaption
                                            elide: Text.ElideRight
                                            color: HusTheme.Primary.colorTextSecondary
                                        }
                                    }

                                    HusSwitch {
                                        id: customAccentSwitch
                                        objectName: "settingsCustomAccentSwitch"
                                        Binding on checked {
                                            value: settingsOverlay.customAccentEnabled
                                        }
                                        onToggled: {
                                            if (settingsOverlay.appController)
                                                settingsOverlay.appController.setAccentMode(checked ? "custom" : "theme");
                                        }
                                    }
                                }

                                Flow {
                                    visible: settingsOverlay.customAccentEnabled
                                    Layout.fillWidth: true
                                    Layout.topMargin: 2
                                    Layout.bottomMargin: 12
                                    spacing: 6

                                    Repeater {
                                        model: settingsOverlay.accentPresetsList
                                        delegate: Rectangle {
                                            id: accentSwatch
                                            required property var modelData
                                            readonly property bool selected: modelData.value === settingsOverlay.currentAccentHsl
                                            width: 22
                                            height: 22
                                            radius: 11
                                            color: modelData.color
                                            border.width: selected ? 2 : 0
                                            border.color: HusTheme.Primary.colorTextBase

                                            scale: accentSwatchMouse.containsMouse && !selected ? 1.08 : (selected ? 1.1 : 1.0)
                                            Behavior on scale { NumberAnimation { duration: Tokens.durationFast; easing.type: Tokens.easing } }

                                            HusIconText {
                                                anchors.centerIn: parent
                                                visible: accentSwatch.selected
                                                iconSource: HusIcon.CheckOutlined
                                                iconSize: 10
                                                colorIcon: accentSwatch.modelData.checkColor
                                            }

                                            MouseArea {
                                                id: accentSwatchMouse
                                                anchors.fill: parent
                                                hoverEnabled: true
                                                cursorShape: Qt.PointingHandCursor
                                                onClicked: {
                                                    if (settingsOverlay.appController)
                                                        settingsOverlay.appController.setCustomAccent(accentSwatch.modelData.value);
                                                }
                                            }

                                            HusToolTip {
                                                visible: accentSwatchMouse.containsMouse
                                                text: accentSwatch.modelData.name
                                                position: HusToolTip.Position_Top
                                            }
                                        }
                                    }

                                    HusColorPicker {
                                        id: customAccentPicker
                                        objectName: "settingsCustomAccentPicker"
                                        height: 24
                                        showText: true
                                        format: "hex"
                                        alphaEnabled: false
                                        autoChange: true
                                        defaultValue: settingsOverlay.currentAccentColor
                                        onChange: function(color) {
                                            if (settingsOverlay.appController && settingsOverlay.open
                                                && settingsOverlay.customAccentEnabled) {
                                                settingsOverlay.appController.setCustomAccent(color.toString());
                                            }
                                        }
                                    }
                                }
                            }
                        }

                        // 外观页紧凑实时终端预览卡（直观对照主题与终端独立性）
                        Rectangle {
                            visible: settingsOverlay.activeCategory === "appearance"
                            Layout.fillWidth: true
                            implicitHeight: miniPreviewCol.implicitHeight + 22
                            radius: Tokens.radiusCard
                            color: settingsOverlay.cardBg
                            border.width: 1
                            border.color: HusTheme.Primary.colorBorderSecondary

                            ColumnLayout {
                                id: miniPreviewCol
                                anchors.fill: parent
                                anchors.margins: 12
                                spacing: 8

                                HusText {
                                    text: qsTr("Live Preview")
                                    font.pixelSize: Tokens.fontBody
                                    color: HusTheme.Primary.colorTextSecondary
                                }

                                Rectangle {
                                    Layout.fillWidth: true
                                    Layout.preferredHeight: 62
                                    radius: Tokens.radiusControl
                                    color: settingsOverlay.schemePreview.background
                                    border.width: 1
                                    border.color: HusTheme.Primary.colorBorder

                                    ColumnLayout {
                                        anchors.fill: parent
                                        anchors.margins: 10
                                        spacing: 6

                                        Row {
                                            spacing: 6
                                            Text {
                                                text: "user@novaterm"
                                                font.family: settingsOverlay.draftFontFamily
                                                font.pixelSize: Tokens.fontBody
                                                color: settingsOverlay.previewPaletteColor(2)
                                            }
                                            Text {
                                                text: "~/project $"
                                                font.family: settingsOverlay.draftFontFamily
                                                font.pixelSize: Tokens.fontBody
                                                color: settingsOverlay.schemePreview.foreground
                                            }
                                            Rectangle {
                                                implicitWidth: miniCmdTxt.implicitWidth + 8
                                                implicitHeight: miniCmdTxt.implicitHeight + 2
                                                radius: 2
                                                color: settingsOverlay.schemePreview.selectionColor
                                                Text {
                                                    id: miniCmdTxt
                                                    anchors.centerIn: parent
                                                    text: "git status"
                                                    font.family: settingsOverlay.draftFontFamily
                                                    font.pixelSize: Tokens.fontBody
                                                    color: settingsOverlay.schemePreview.selectionInk
                                                }
                                            }
                                        }

                                        Row {
                                            spacing: 4
                                            Repeater {
                                                model: settingsOverlay.schemePreview.palette || []
                                                delegate: Rectangle {
                                                    required property string modelData
                                                    width: 14
                                                    height: 12
                                                    radius: 2
                                                    color: modelData
                                                }
                                            }
                                        }
                                    }
                                }
                            }
                        }

                        // ══════ 终端配色与字体 ══════
                        Rectangle {
                            visible: settingsOverlay.activeCategory === "terminal"
                            Layout.fillWidth: true
                            implicitHeight: schemeCol.implicitHeight + 28
                            radius: Tokens.radiusCard
                            color: settingsOverlay.cardBg
                            border.width: 1
                            border.color: HusTheme.Primary.colorBorderSecondary

                            ColumnLayout {
                                id: schemeCol
                                anchors.fill: parent
                                anchors.margins: 16
                                spacing: 10

                                HusText {
                                    Layout.fillWidth: true
                                    text: qsTr("Background, foreground and cursor follow the active UI theme; ANSI palette and font apply immediately without reconnecting.")
                                    wrapMode: Text.WordWrap
                                    font.pixelSize: Tokens.fontBody
                                    color: HusTheme.Primary.colorTextSecondary
                                }

                                GridLayout {
                                    Layout.fillWidth: true
                                    columns: 2
                                    columnSpacing: 12
                                    rowSpacing: 10

                                    HusText { text: qsTr("Scheme"); Layout.preferredWidth: 110 }
                                    HusSelect {
                                        id: schemeSelect
                                        objectName: "settingsSchemeSelect"
                                        Layout.fillWidth: true
                                        clearEnabled: false
                                        model: {
                                            if (!settingsOverlay.appController) return [];
                                            const names = settingsOverlay.appController.availableSchemeNames;
                                            const out = [];
                                            for (let i = 0; i < names.length; ++i)
                                                out.push({ label: names[i], value: names[i] });
                                            return out;
                                        }
                                        function syncCurrentIndex() {
                                            if (!settingsOverlay.appController) {
                                                currentIndex = -1;
                                                return;
                                            }
                                            currentIndex = settingsOverlay.appController.availableSchemeNames.indexOf(settingsOverlay.draftSchemeName);
                                        }
                                        onModelChanged: syncCurrentIndex()
                                        Binding on currentIndex {
                                            value: {
                                                if (!settingsOverlay.appController) return -1;
                                                return settingsOverlay.appController.availableSchemeNames.indexOf(settingsOverlay.draftSchemeName);
                                            }
                                        }
                                        onActivated: function(idx) {
                                            if (!settingsOverlay.appController || idx < 0) return;
                                            const name = settingsOverlay.appController.availableSchemeNames[idx];
                                            settingsOverlay.draftSchemeName = name;
                                            settingsOverlay.schemePreview = settingsOverlay.appController.previewScheme(name);
                                            settingsOverlay.draftAppearance = settingsOverlay.schemePreview.schemeIsDark ? "dark" : "light";
                                            settingsOverlay.appearanceAppliedNotice = false;
                                        }
                                    }

                                    HusText { text: qsTr("Font Family"); Layout.preferredWidth: 110 }
                                    RowLayout {
                                        Layout.fillWidth: true
                                        spacing: 8
                                        HusInput {
                                            id: fontFamilyInput
                                            objectName: "settingsFontFamilyInput"
                                            Layout.fillWidth: true
                                            onTextChanged: {
                                                if (settingsOverlay.draftFontFamily !== text) {
                                                    settingsOverlay.draftFontFamily = text;
                                                    settingsOverlay.appearanceAppliedNotice = false;
                                                }
                                            }
                                        }
                                        HusText { text: qsTr("Size") }
                                        HusInputInteger {
                                            id: fontSizeSpin
                                            objectName: "settingsFontSizeSpin"
                                            Layout.preferredWidth: 96
                                            min: 6
                                            max: 96
                                            onValueModified: {
                                                settingsOverlay.draftFontSize = value;
                                                settingsOverlay.appearanceAppliedNotice = false;
                                            }
                                        }
                                    }
                                }

                                // 完整终端预览框
                                Rectangle {
                                    id: previewBox
                                    readonly property int previewPixelSize: Math.max(10, Math.min(20, Math.round(settingsOverlay.draftFontSize * 1.08)))
                                    Layout.fillWidth: true
                                    Layout.preferredHeight: Math.max(148, previewCol.implicitHeight + 24)
                                    radius: Tokens.radiusCard
                                    clip: true
                                    color: settingsOverlay.schemePreview.background
                                    border.width: 1
                                    border.color: HusTheme.Primary.colorBorder

                                    ColumnLayout {
                                        id: previewCol
                                        anchors.fill: parent
                                        anchors.margins: 12
                                        spacing: 6

                                        RowLayout {
                                            spacing: 6
                                            Text {
                                                text: "user@novaterm"
                                                font.family: settingsOverlay.draftFontFamily
                                                font.pixelSize: previewBox.previewPixelSize
                                                color: settingsOverlay.previewPaletteColor(2)
                                            }
                                            Text {
                                                text: "~/project"
                                                font.family: settingsOverlay.draftFontFamily
                                                font.pixelSize: previewBox.previewPixelSize
                                                color: settingsOverlay.previewPaletteColor(4)
                                            }
                                        }

                                        Text {
                                            text: "$ git status --short"
                                            font.family: settingsOverlay.draftFontFamily
                                            font.pixelSize: previewBox.previewPixelSize
                                            color: settingsOverlay.schemePreview.foreground
                                        }

                                        RowLayout {
                                            spacing: 28
                                            Text {
                                                text: "A  src/main.cpp"
                                                font.family: settingsOverlay.draftFontFamily
                                                font.pixelSize: previewBox.previewPixelSize
                                                color: settingsOverlay.previewPaletteColor(2)
                                            }
                                            Text {
                                                text: "M  README.md"
                                                font.family: settingsOverlay.draftFontFamily
                                                font.pixelSize: previewBox.previewPixelSize
                                                color: settingsOverlay.previewPaletteColor(1)
                                            }
                                        }

                                        RowLayout {
                                            spacing: 12
                                            Rectangle {
                                                implicitWidth: selTxt.implicitWidth + 8
                                                implicitHeight: selTxt.implicitHeight + 2
                                                color: settingsOverlay.schemePreview.selectionColor
                                                Text {
                                                    id: selTxt
                                                    anchors.centerIn: parent
                                                    text: "Selected text / 选中文本"
                                                    font.family: settingsOverlay.draftFontFamily
                                                    font.pixelSize: previewBox.previewPixelSize
                                                    color: settingsOverlay.schemePreview.selectionInk
                                                }
                                            }
                                            Item { Layout.fillWidth: true }
                                            Rectangle {
                                                Layout.preferredWidth: 9
                                                Layout.preferredHeight: Math.max(14, previewBox.previewPixelSize + 3)
                                                color: settingsOverlay.schemePreview.cursorColor
                                            }
                                        }

                                        Item { Layout.fillHeight: true }

                                        RowLayout {
                                            Layout.fillWidth: true
                                            spacing: 2
                                            Repeater {
                                                model: settingsOverlay.schemePreview.palette || []
                                                delegate: Rectangle {
                                                    required property string modelData
                                                    Layout.fillWidth: true
                                                    Layout.preferredHeight: 20
                                                    radius: 2
                                                    color: modelData
                                                }
                                            }
                                        }
                                    }
                                }

                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 8

                                    HusButton {
                                        text: qsTr("Duplicate")
                                        onClicked: {
                                            if (!settingsOverlay.appController) return;
                                            const created = settingsOverlay.appController.duplicateScheme(
                                                settingsOverlay.draftSchemeName,
                                                settingsOverlay.draftSchemeName + " Copy");
                                            if (created.length > 0) {
                                                settingsOverlay.draftSchemeName = created;
                                                settingsOverlay.schemePreview = settingsOverlay.appController.previewScheme(created);
                                            }
                                        }
                                    }

                                    DangerButton {
                                        text: qsTr("Delete")
                                        enabled: settingsOverlay.schemePreview.isBuiltin !== true
                                        onClicked: {
                                            if (settingsOverlay.appController)
                                                settingsOverlay.appController.confirmDeleteScheme(settingsOverlay.draftSchemeName);
                                        }
                                    }

                                    Item { Layout.fillWidth: true }
                                }
                            }
                        }

                        // ══════ 历史与录制 ══════
                        Rectangle {
                            visible: settingsOverlay.activeCategory === "history"
                            Layout.fillWidth: true
                            implicitHeight: historyCol.implicitHeight + 12
                            radius: Tokens.radiusCard
                            color: settingsOverlay.cardBg
                            border.width: 1
                            border.color: HusTheme.Primary.colorBorderSecondary

                            ColumnLayout {
                                id: historyCol
                                anchors.fill: parent
                                anchors.leftMargin: 20
                                anchors.rightMargin: 20
                                anchors.topMargin: 6
                                anchors.bottomMargin: 6
                                spacing: 0

                                RowLayout {
                                    Layout.fillWidth: true
                                    Layout.minimumHeight: 54
                                    spacing: 12

                                    HusIconText {
                                        iconSource: HusIcon.DatabaseOutlined
                                        iconSize: 16
                                        colorIcon: HusTheme.Primary.colorPrimary
                                    }
                                    HusText {
                                        Layout.fillWidth: true
                                        text: qsTr("Compress terminal history (all terminal types, experimental)")
                                        wrapMode: Text.WordWrap
                                        font.pixelSize: Tokens.fontEmphasis
                                    }
                                    HusSwitch {
                                        id: historyCompSwitch
                                        objectName: "settingsHistoryCompressionSwitch"
                                        Binding on checked {
                                            value: settingsOverlay.appController ? settingsOverlay.appController.historyCompressionEnabled : false
                                        }
                                        onToggled: {
                                            if (settingsOverlay.appController)
                                                settingsOverlay.appController.setHistoryCompressionEnabled(checked);
                                        }
                                    }
                                }

                                Rectangle {
                                    Layout.fillWidth: true
                                    Layout.preferredHeight: 1
                                    color: HusTheme.Primary.colorBorderSecondary
                                }

                                RowLayout {
                                    Layout.fillWidth: true
                                    Layout.preferredHeight: 52
                                    spacing: 12

                                    HusText {
                                        Layout.fillWidth: true
                                        text: qsTr("Manage session history recordings and offline search.")
                                        font.pixelSize: Tokens.fontBody
                                        color: HusTheme.Primary.colorTextSecondary
                                    }

                                    HusButton {
                                        text: qsTr("History recording")
                                        onClicked: settingsOverlay.openHistoryRequested()
                                    }
                                }
                            }
                        }
                    }
                }

                // ── 固定吸底操作栏 ───────────────────────────────────
                Rectangle {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 1
                    color: HusTheme.Primary.colorBorderSecondary
                }

                Rectangle {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 54
                    color: settingsOverlay.railBg

                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 24
                        anchors.rightMargin: 20
                        spacing: 10

                        HusText {
                            visible: !settingsOverlay.appearanceAppliedNotice
                            Layout.fillWidth: true
                            text: qsTr("Terminal background and cursor follow the active UI theme.")
                            elide: Text.ElideRight
                            font.pixelSize: Tokens.fontBody
                            color: HusTheme.Primary.colorTextSecondary
                        }

                        HusText {
                            visible: settingsOverlay.appearanceAppliedNotice
                            Layout.fillWidth: true
                            text: qsTr("Applied")
                            font.pixelSize: Tokens.fontBody
                            font.weight: Font.Medium
                            color: HusTheme.Primary.colorSuccess
                        }

                        HusButton {
                            objectName: "settingsRestoreDefaultsButton"
                            text: qsTr("Restore Defaults")
                            onClicked: settingsOverlay.restoreCurrentCategoryDefaults()
                        }

                        HusButton {
                            objectName: "applyTerminalAppearanceButton"
                            type: HusButton.Type_Primary
                            colorText: settingsOverlay.primaryTextColor
                            text: qsTr("Save & Apply")
                            onClicked: {
                                if (settingsOverlay.appController) {
                                    const ok = settingsOverlay.appController.applyTerminalAppearance(
                                        settingsOverlay.draftAppearance,
                                        settingsOverlay.draftSchemeName,
                                        settingsOverlay.draftFontFamily,
                                        settingsOverlay.draftFontSize);
                                    settingsOverlay.appearanceAppliedNotice = ok;
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}
