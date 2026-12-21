pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import HuskarUI.Basic
import NovaTerm.App
import ".."

// 模态弹窗统一外壳：遮罩、居中卡片、阴影与打开动画。
// 显隐由宿主的 visible 控制；点击遮罩只发出 dismissRequested，关闭语义由宿主决定。
// 子项放入卡片内容区（与卡片同尺寸），滚轮事件不会穿透到下层工作区。
Item {
    id: frame

    property real cardWidth: 480
    property real cardHeight: 320
    property color cardColor: HusTheme.Primary.colorBgContainer
    property color borderColor: HusTheme.Primary.colorBorder
    readonly property alias card: card
    default property alias contentData: content.data

    signal dismissRequested()

    // 最近一次位于卡片内的焦点项，用于判断焦点离开卡片时的 Tab 方向。
    property Item _lastFocusInCard: null

    anchors.fill: parent
    enabled: visible

    onVisibleChanged: {
        _lastFocusInCard = null;
        if (visible && HusTheme.animationEnabled)
            enterAnim.restart();
    }

    function _isWithin(item, ancestor) {
        for (let p = item; p; p = p.parent) {
            if (p === ancestor)
                return true;
        }
        return false;
    }

    /** @brief 卡片内按 Tab 顺序排列的可聚焦项（Tab 链按项树顺序，卡片内各项连续）。 */
    function _cardFocusItems() {
        const items = [];
        let it = card.nextItemInFocusChain(true);
        while (it && _isWithin(it, card) && items.indexOf(it) < 0) {
            items.push(it);
            it = it.nextItemInFocusChain(true);
        }
        return items;
    }

    // 模态期间把键盘焦点留在弹窗内：Qt Quick 的 Tab 链遍历整个窗口，
    // 不拦截会走到标题栏或被背后的终端吞掉。多个模态叠加时仅由最顶层模态接管，
    // 防止两个 ModalFrame 互相抢焦点导致递归栈溢出。
    function _isTopVisibleModal() {
        const host = frame.parent && frame.parent.parent ? frame.parent.parent : null;
        if (!host)
            return true;
        const myZ = frame.parent.z;
        let myIdx = -1;
        for (let i = 0; i < host.children.length; ++i) {
            if (host.children[i] === frame.parent)
                myIdx = i;
        }
        for (let i = 0; i < host.children.length; ++i) {
            const sib = host.children[i];
            if (sib === frame.parent || !sib.visible)
                continue;
            if (sib.z > myZ || (sib.z === myZ && i > myIdx))
                return false;
        }
        return true;
    }

    function _containFocus(item) {
        if (!item || !visible || !_isTopVisibleModal())
            return;
        if (_isWithin(item, frame.parent)) {
            if (_isWithin(item, card))
                _lastFocusInCard = item;
            return;
        }
        if (_isWithin(item, frame.Overlay.overlay))
            return;
        const items = _cardFocusItems();
        if (items.length === 0)
            return;
        // 从首项离开只可能是 Shift+Tab，回到末项；其余情况（含首次 Tab）进入首项。
        const target = _lastFocusInCard === items[0] && items.length > 1
            ? items[items.length - 1] : items[0];
        target.forceActiveFocus(Qt.TabFocusReason);
    }

    Connections {
        target: frame.Window.window
        enabled: frame.visible
        function onActiveFocusItemChanged() {
            frame._containFocus(frame.Window.activeFocusItem);
        }
    }

    Rectangle {
        id: backdrop
        anchors.fill: parent
        color: Tokens.colorBackdrop

        MouseArea {
            anchors.fill: parent
            hoverEnabled: true
            onClicked: frame.dismissRequested()
            onWheel: function(wheel) { wheel.accepted = true; }
        }
    }

    Item {
        id: body
        anchors.centerIn: parent
        width: frame.cardWidth
        height: frame.cardHeight

        ElevationShadow {
            anchors.fill: parent
            radius: card.radius
            fill: frame.cardColor
            offsetY: 12
            blurMax: 48
        }

        Rectangle {
            id: card
            anchors.fill: parent
            radius: Tokens.radiusDialog
            color: frame.cardColor
            border.width: 1
            border.color: frame.borderColor
            clip: true

            MouseArea {
                anchors.fill: parent
                hoverEnabled: true
                onWheel: function(wheel) { wheel.accepted = true; }
            }

            Item {
                id: content
                anchors.fill: parent
            }
        }
    }

    ParallelAnimation {
        id: enterAnim
        NumberAnimation { target: backdrop; property: "opacity"; from: 0; to: 1; duration: Tokens.durationMid; easing.type: Tokens.easing }
        NumberAnimation { target: body; property: "opacity"; from: 0; to: 1; duration: Tokens.durationMid; easing.type: Tokens.easing }
        NumberAnimation { target: body; property: "scale"; from: 0.96; to: 1; duration: Tokens.durationMid; easing.type: Tokens.easing }
    }
}
