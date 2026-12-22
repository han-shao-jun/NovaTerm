pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import HuskarUI.Basic
import NovaTerm.App

// TerminalPane: 直接参与 Scene Graph 的 TerminalItem + 右侧 16px 滚动条 + IME 浮层 + Ctrl+F 内联搜索栏。
Item {
    id: paneRoot
    objectName: "terminalPane"

    property TerminalPaneController paneController: null
    property color terminalBackground: "#161920"
    property TerminalPaneController displayedPane: null
    property bool searchVisible: false
    property bool searchCaseSensitive: false
    property alias copyOnDoubleClick: terminalViewport.copyOnDoubleClick
    readonly property alias terminalItem: terminalViewport

    signal contextMenuRequested(real x, real y, string linkUrl)

    function openSearchBar() {
        const reopening = !searchVisible;
        searchVisible = true;
        searchField.forceActiveFocus();
        searchField.selectAll();
        if (reopening && searchField.text.length > 0)
            terminalViewport.findTextNow(searchField.text, paneRoot.searchCaseSensitive);
    }

    function closeSearchBar() {
        searchVisible = false;
        terminalViewport.clearSearch();
        terminalViewport.forceActiveFocus();
    }

    onPaneControllerChanged: {
        if (displayedPane) {
            displayedPane.savedSearch = { query: searchField.text, visible: searchVisible,
                                          matchCase: searchCaseSensitive, index: terminalViewport.searchCurrentIndex };
        }
        displayedPane = paneController;
        searchVisible = false;
        if (!paneController)
            return;
        paneController.bindView(terminalViewport);
        const saved = paneController.savedSearch;
        searchField.text = saved.query ?? "";
        searchCaseSensitive = saved.matchCase ?? false;
        searchVisible = saved.visible ?? false;
        if (searchVisible && searchField.text.length)
            terminalViewport.findTextNow(searchField.text, searchCaseSensitive, saved.index);
        terminalViewport.forceActiveFocus();
    }

    Rectangle {
        id: terminalFrame
        anchors.fill: parent
        color: paneRoot.terminalBackground
        clip: true

        TerminalItem {
            id: terminalViewport
            objectName: "terminalViewport"
            anchors.top: terminalFrame.top
            anchors.bottom: terminalFrame.bottom
            anchors.left: terminalFrame.left
            anchors.right: historyScrollTrack.left
            anchors.margins: 6
            backgroundColor: paneRoot.terminalBackground
            searchActive: paneRoot.searchVisible

            onFindRequested: paneRoot.openSearchBar()
            onContextMenuRequested: function(px, py, linkUrl) {
                const pt = mapToItem(paneRoot, px, py);
                paneRoot.contextMenuRequested(pt.x, pt.y, linkUrl);
            }
        }

        // 右键菜单捕获（仅拦截右键，不干扰 TerminalItem 左键选区/中键粘贴/Ctrl+左键打开链接）
        MouseArea {
            anchors.fill: terminalViewport
            acceptedButtons: Qt.RightButton
            propagateComposedEvents: true
            onClicked: function(mouse) {
                if (mouse.button === Qt.RightButton) {
                    const link = terminalViewport.linkAt(mouse.x, mouse.y);
                    const pt = mapToItem(paneRoot, mouse.x, mouse.y);
                    paneRoot.contextMenuRequested(pt.x, pt.y, link);
                    mouse.accepted = true;
                }
            }
        }

        // 右侧 16px 历史滚动条：始终占位（同 Widgets 版），否则出现/清空历史会改变列数并触发 PTY 调整。
        Item {
            id: historyScrollTrack
            objectName: "terminalScrollBar"
            readonly property bool hasHistory: terminalViewport.maximumScrollOffset > 0
            opacity: hasHistory ? 1 : 0
            enabled: hasHistory
            anchors.top: terminalFrame.top
            anchors.bottom: terminalFrame.bottom
            anchors.right: terminalFrame.right
            anchors.margins: 2
            width: 16

            readonly property real ratio: terminalViewport.maximumScrollOffset > 0
                ? (1.0 - (terminalViewport.scrollOffset / terminalViewport.maximumScrollOffset))
                : 1.0
            readonly property real thumbHeight: Math.max(24, height * 0.18)

            Rectangle {
                id: scrollThumb
                anchors.horizontalCenter: parent.horizontalCenter
                width: scrollMouse.containsMouse || scrollMouse.pressed ? 10 : 6
                height: historyScrollTrack.thumbHeight
                y: historyScrollTrack.ratio * (historyScrollTrack.height - height)
                radius: width * 0.5
                color: scrollMouse.pressed ? HusTheme.Primary.colorPrimary : HusTheme.Primary.colorTextSecondary
                opacity: scrollMouse.containsMouse || scrollMouse.pressed ? 0.85 : 0.45
            }

            MouseArea {
                id: scrollMouse
                anchors.fill: parent
                hoverEnabled: true

                function updateScrollFromY(mouseY) {
                    if (terminalViewport.maximumScrollOffset <= 0)
                        return;
                    const usable = Math.max(1, historyScrollTrack.height - historyScrollTrack.thumbHeight);
                    const norm = Math.max(0.0, Math.min(1.0, (mouseY - historyScrollTrack.thumbHeight * 0.5) / usable));
                    terminalViewport.scrollToLine(Math.round((1.0 - norm) * terminalViewport.maximumScrollOffset));
                }

                onPositionChanged: function(mouse) {
                    if (pressed)
                        updateScrollFromY(mouse.y);
                }
                onPressed: function(mouse) {
                    updateScrollFromY(mouse.y);
                }
            }
        }

        // Ctrl+F 内联终端搜索栏
        Rectangle {
            id: inlineSearchBar
            objectName: "terminalInlineSearchBar"
            visible: paneRoot.searchVisible
            anchors.top: terminalFrame.top
            anchors.right: historyScrollTrack.left
            anchors.margins: 10
            width: Math.max(180, Math.min(380, terminalFrame.width - historyScrollTrack.width - 24))
            height: 40
            radius: Tokens.radiusControl
            color: HusTheme.Primary.colorBgElevated
            border.width: 1
            border.color: HusTheme.Primary.colorBorder
            Keys.onPressed: function(event) {
                const navMods = event.modifiers & ~Qt.KeypadModifier;
                if ((navMods === Qt.NoModifier || navMods === Qt.ShiftModifier)
                    && event.key === Qt.Key_F3) {
                    if (navMods === Qt.ShiftModifier)
                        terminalViewport.findPrevious();
                    else
                        terminalViewport.findNext();
                    event.accepted = true;
                }
            }
            Keys.onEscapePressed: function(event) {
                paneRoot.closeSearchBar();
                event.accepted = true;
            }

            MouseArea {
                anchors.fill: parent
                hoverEnabled: true
                onWheel: function(wheel) { wheel.accepted = true; }
            }

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 8
                anchors.rightMargin: 6
                spacing: 4

                HusInput {
                    id: searchField
                    objectName: "terminalSearchInput"
                    Layout.fillWidth: true
                    Layout.preferredHeight: 28
                    placeholderText: qsTr("Find in terminal")
                    onTextChanged: if (paneRoot.searchVisible) terminalViewport.findText(text, paneRoot.searchCaseSensitive)
                    Keys.onPressed: function(event) {
                        const navMods = event.modifiers & ~Qt.KeypadModifier;
                        if (navMods !== Qt.NoModifier && navMods !== Qt.ShiftModifier)
                            return;
                        if (event.key === Qt.Key_F3
                            || event.key === Qt.Key_Return
                            || event.key === Qt.Key_Enter) {
                            if (navMods === Qt.ShiftModifier)
                                terminalViewport.findPrevious();
                            else
                                terminalViewport.findNext();
                            event.accepted = true;
                        }
                    }
                    Keys.onEscapePressed: function(event) {
                        paneRoot.closeSearchBar();
                        event.accepted = true;
                    }
                }

                HusText {
                    text: terminalViewport.searchMatchCount > 0
                        ? ((terminalViewport.searchCurrentIndex + 1) + "/" + terminalViewport.searchMatchCount)
                        : "0/0"
                    font.pixelSize: Tokens.fontCaption
                    color: HusTheme.Primary.colorTextSecondary
                }

                HusButton {
                    id: matchCaseBtn
                    Layout.preferredWidth: 34
                    Layout.preferredHeight: 26
                    leftPadding: 4
                    rightPadding: 4
                    text: "Aa"
                    type: paneRoot.searchCaseSensitive ? HusButton.Type_Primary : HusButton.Type_Text
                    Accessible.name: qsTr("Match case")
                    onClicked: {
                        paneRoot.searchCaseSensitive = !paneRoot.searchCaseSensitive;
                        terminalViewport.findText(searchField.text, paneRoot.searchCaseSensitive);
                    }
                    HusToolTip {
                        visible: matchCaseBtn.hovered
                        text: qsTr("Match case")
                        position: HusToolTip.Position_Bottom
                    }
                }

                HusIconButton {
                    id: findPrevBtn
                    Layout.preferredWidth: 24
                    Layout.preferredHeight: 24
                    iconSource: HusIcon.UpOutlined
                    iconSize: 11
                    type: HusButton.Type_Text
                    Accessible.name: qsTr("Previous match")
                    onClicked: terminalViewport.findPrevious()
                    HusToolTip {
                        visible: findPrevBtn.hovered
                        text: qsTr("Previous match (Shift+Enter / Shift+F3)")
                        position: HusToolTip.Position_Bottom
                    }
                }

                HusIconButton {
                    id: findNextBtn
                    Layout.preferredWidth: 24
                    Layout.preferredHeight: 24
                    iconSource: HusIcon.DownOutlined
                    iconSize: 11
                    type: HusButton.Type_Text
                    Accessible.name: qsTr("Next match")
                    onClicked: terminalViewport.findNext()
                    HusToolTip {
                        visible: findNextBtn.hovered
                        text: qsTr("Next match (Enter / F3)")
                        position: HusToolTip.Position_Bottom
                    }
                }

                HusIconButton {
                    id: closeSearchBtn
                    Layout.preferredWidth: 24
                    Layout.preferredHeight: 24
                    iconSource: HusIcon.CloseOutlined
                    iconSize: 11
                    type: HusButton.Type_Text
                    Accessible.name: qsTr("Close")
                    onClicked: paneRoot.closeSearchBar()
                    HusToolTip {
                        visible: closeSearchBtn.hovered
                        text: qsTr("Close search (Esc)")
                        position: HusToolTip.Position_Bottom
                    }
                }
            }
        }

        // Ctrl+Hover 链接提示条
        Rectangle {
            objectName: "linkHintBar"
            visible: terminalViewport.hoveredLink.length > 0
            anchors.left: terminalFrame.left
            anchors.leftMargin: 8
            // 仅在提示会遮住悬停行时移到顶部，避免随鼠标逐像素移动。
            y: terminalViewport.y + terminalViewport.hoveredLinkBottom > terminalFrame.height - height - 8
               ? 8 : terminalFrame.height - height - 8
            width: Math.max(40, Math.min(terminalFrame.width - 16, linkHintLabel.implicitWidth + 14))
            height: linkHintLabel.implicitHeight + 6
            radius: Tokens.radiusSmall
            color: HusTheme.Primary.colorBgElevated
            border.width: 1
            border.color: HusTheme.Primary.colorBorder

            HusText {
                id: linkHintLabel
                anchors.verticalCenter: parent.verticalCenter
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.leftMargin: 8
                anchors.rightMargin: 8
                elide: Text.ElideMiddle
                text: qsTr("Ctrl+Click: %1").arg(terminalViewport.hoveredLink)
                font.pixelSize: Tokens.fontCaption
            }
        }

        // 中文/CJK IME 预编辑浮层
        Rectangle {
            objectName: "imePreeditOverlay"
            readonly property rect caret: terminalViewport.activeFocus && terminalViewport.preeditText.length > 0
                                          ? terminalViewport.preeditCursorRect : Qt.rect(0, 0, 0, 0)
            visible: caret.height > 0 && caret.y < terminalViewport.height
            // 使用视口内的逻辑坐标，右侧放不下时向左收，底边不侵入系统候选窗。
            width: Math.min(terminalViewport.width, preeditLabel.implicitWidth + 16)
            height: Math.min(terminalViewport.height, Math.max(caret.height, preeditLabel.implicitHeight + 2))
            x: terminalViewport.x + Math.max(0, Math.min(caret.x, terminalViewport.width - width))
            y: terminalViewport.y + Math.max(0, Math.min(caret.y + caret.height, terminalViewport.height) - height)
            radius: Tokens.radiusSmall
            color: HusTheme.Primary.colorBgElevated
            border.width: 1
            border.color: HusTheme.Primary.colorPrimary

            HusText {
                id: preeditLabel
                anchors.verticalCenter: parent.verticalCenter
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.leftMargin: 8
                anchors.rightMargin: 8
                elide: Text.ElideRight
                text: terminalViewport.preeditText
            }
        }
    }
}
