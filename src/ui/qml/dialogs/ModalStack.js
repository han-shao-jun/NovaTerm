.pragma library

// 维护已挂载的 ModalFrame 实例，按同窗口实际视觉叠放顺序（最近公共祖先的 z 与子项顺序）
// 判定最顶层可见模态，不依赖 parent.parent 层级结构。
var _modals = [];

function register(modal) {
    if (!modal || _modals.indexOf(modal) >= 0)
        return;
    _modals.push(modal);
}

function unregister(modal) {
    const idx = _modals.indexOf(modal);
    if (idx >= 0)
        _modals.splice(idx, 1);
}

function isStackedAbove(a, b) {
    if (!a || !b || a === b)
        return false;
    const pathA = [];
    for (let p = a; p; p = p.parent)
        pathA.push(p);
    const pathB = [];
    for (let p = b; p; p = p.parent)
        pathB.push(p);
    let ia = pathA.length - 1;
    let ib = pathB.length - 1;
    if (pathA[ia] !== pathB[ib])
        return false;
    while (ia > 0 && ib > 0 && pathA[ia - 1] === pathB[ib - 1]) {
        --ia;
        --ib;
    }
    if (ia === 0)
        return ib > 0 && pathB[ib - 1].z >= 0;
    if (ib === 0)
        return pathA[ia - 1].z < 0;
    const lca = pathA[ia];
    const childA = pathA[ia - 1];
    const childB = pathB[ib - 1];
    if (childB.z !== childA.z)
        return childB.z > childA.z;
    const kids = lca.children;
    let idxA = -1;
    let idxB = -1;
    for (let i = 0; i < kids.length; ++i) {
        if (kids[i] === childA)
            idxA = i;
        if (kids[i] === childB)
            idxB = i;
    }
    return idxB > idxA;
}

function isTopVisible(modal) {
    if (!modal || !modal.visible)
        return false;
    const win = modal._ownerWindow;
    for (let i = 0; i < _modals.length; ++i) {
        const other = _modals[i];
        if (!other || other === modal || !other.visible)
            continue;
        if (other._ownerWindow !== win)
            continue;
        if (isStackedAbove(modal, other))
            return false;
    }
    return true;
}
