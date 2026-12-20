pragma ComponentBehavior: Bound

import HuskarUI.Basic

// 编辑时保留预设列表以外的波特率或终端类型，且切换语言或重开新建窗口时不残留临时自定义项。
HusSelect {
    id: choice

    property var presetModel: []
    property var customOption: null
    property var selectedValue: undefined

    model: customOption !== null ? presetModel.concat([customOption]) : presetModel

    function syncIndex() {
        if (selectedValue === undefined)
            return;
        const idx = indexOfValue(selectedValue);
        if (idx >= 0)
            currentIndex = idx;
    }

    onModelChanged: syncIndex()

    onActivated: function(idx) {
        if (idx >= 0)
            selectedValue = valueAt(idx);
    }

    function restore(value) {
        selectedValue = value;
        let found = -1;
        for (let i = 0; i < presetModel.length; ++i) {
            if (presetModel[i] && presetModel[i].value === value) {
                found = i;
                break;
            }
        }
        customOption = (found >= 0) ? null : ({ label: String(value), value: value });
        syncIndex();
    }
}
