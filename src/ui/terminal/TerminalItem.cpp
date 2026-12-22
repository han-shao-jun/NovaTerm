#include "TerminalItem.h"

#include "core/terminal/TerminalCore.h"
#include "renderer/RenderScheduler.h"
#include "renderer/TerminalDocument.h"
#include <QFutureWatcher>
#include "renderer/scenegraph/TerminalRenderNode.h"
#include "core/search/SearchEngine.h"

#include <QClipboard>
#include <QCoreApplication>
#include <QCursor>
#include <QDesktopServices>
#include <QFontMetricsF>
#include <QGuiApplication>
#include <QHoverEvent>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QKeySequence>
#include <QMouseEvent>
#include <QQuickWindow>
#include <QScreen>
#include <QTimer>
#include <QUrl>
#include <QWheelEvent>
#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace {

/// 与 AppController 外观设置的字号范围一致。
constexpr int MinimumFontPointSize = 8;
constexpr int MaximumFontPointSize = 48;
constexpr int DefaultFontPointSize = 12;
// 保留原有屏幕总容量，宽屏和竖屏可按实际比例分配行列。
constexpr int MaxGridCells = 512 * 256;
/// 查找输入去抖：连续输入只提交最后一次。
constexpr int SearchDebounceMs = 150;
constexpr int CursorBlinkIntervalMs = 530;
constexpr NovaTerm::isize SearchBatchSize = 128;
constexpr NovaTerm::isize SearchMaximumResults = 100'000;

int basePointSize(const QFont& font)
{
    const int size = font.pointSize() > 0 ? font.pointSize() : DefaultFontPointSize;
    return std::clamp(size, MinimumFontPointSize, MaximumFontPointSize);
}

bool isModifierOnlyKey(int key)
{
    switch (key) {
    case Qt::Key_Control:
    case Qt::Key_Shift:
    case Qt::Key_Alt:
    case Qt::Key_AltGr:
    case Qt::Key_Meta:
    case Qt::Key_Super_L:
    case Qt::Key_Super_R:
    case Qt::Key_Hyper_L:
    case Qt::Key_Hyper_R:
    case Qt::Key_CapsLock:
    case Qt::Key_NumLock:
    case Qt::Key_ScrollLock:
        return true;
    default:
        return false;
    }
}

/// 拼接一行可搜索文本；columns 记录每个 UTF-16 单元所属的单元格首列，
/// 宽字、组合字符和 BMP 外字符的文本位置与列号不一一对应。
QString cellsToSearchText(const std::vector<NovaTerm::Cell>& cells, QVector<int>& columns)
{
    QString text;
    text.reserve(static_cast<qsizetype>(cells.size()));
    columns.clear();
    columns.reserve(static_cast<qsizetype>(cells.size()));
    for (std::size_t c = 0; c < cells.size(); ++c) {
        const auto& cell = cells[c];
        if (cell.isWideContinuation())
            continue;
        if (!cell.chars[0]) {
            text.append(QLatin1Char(' '));
            columns.append(int(c));
            continue;
        }
        for (uint32_t cp : cell.chars) {
            if (!cp)
                break;
            const qsizetype before = text.size();
            text.append(QChar::fromUcs4(cp));
            for (qsizetype i = before; i < text.size(); ++i)
                columns.append(int(c));
        }
    }
    return text;
}

} // namespace

TerminalItem::TerminalItem(QQuickItem* parent)
    : QQuickItem(parent)
    , _counters(std::make_shared<NovaTerm::TerminalSgSharedCounters>())
{
    setFlag(ItemHasContents, true);
    setFlag(ItemAcceptsInputMethod, true);
    setAcceptHoverEvents(true);
    setAcceptedMouseButtons(Qt::LeftButton | Qt::MiddleButton | Qt::RightButton);
    setFocus(true);
    setActiveFocusOnTab(true);

    _baseFont = QFont(QStringLiteral("DejaVu Sans Mono"));
    _baseFont.setStyleHint(QFont::Monospace);
    _baseFont.setPointSize(DefaultFontPointSize);
    _font = _baseFont;
    recalculateCellMetrics();

    // 渲染线程回调只复制 QPointer（原子引用计数）并投递到 QCoreApplication，
    // 在 GUI 线程再判断视图是否存活；绝不在渲染线程解引用或向视图本身投递。
    const QPointer<TerminalItem> self(this);
    _receiptSink = [self](const NovaTerm::SgFrameReceipt& receipt) {
        if (QCoreApplication* app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(app, [self, receipt]() {
                if (self)
                    self->handleReceipt(receipt);
            }, Qt::QueuedConnection);
        }
    };
    _frameRequestSink = [self]() {
        if (QCoreApplication* app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(app, [self]() {
                if (!self)
                    return;
                self->_handoff.recordOverlayChange();
                self->requestScheduledFrame();
            }, Qt::QueuedConnection);
        }
    };

    _searchDebounce = new QTimer(this);
    _searchDebounce->setSingleShot(true);
    _searchDebounce->setInterval(SearchDebounceMs);
    connect(_searchDebounce, &QTimer::timeout, this, &TerminalItem::submitSearch);

    _scheduler = new NovaTerm::RenderScheduler(this);
    connect(_scheduler, &NovaTerm::RenderScheduler::frameRequested, this, [this]() {
        if (_paintingActive)
            update();
    });

    _blinkTimer = new QTimer(this);
    _blinkTimer->setInterval(CursorBlinkIntervalMs);
    connect(_blinkTimer, &QTimer::timeout, this, [this]() {
        if (!canBlinkCursor()) {
            syncBlinkTimer(/*resetPhase=*/false);
            return;
        }
        _cursorBlinkVisible = !_cursorBlinkVisible;
        update();
    });
    followWindow(window());
}

TerminalItem::~TerminalItem()
{
    _copyFuture.cancel();
    if (_core && _reflowPending)
        _core->cancelScrollbackReflow(_reflowGeneration);
}

TerminalCore* TerminalItem::core() const noexcept
{
    return _core.data();
}

void TerminalItem::setCore(TerminalCore* core)
{
    if (_core == core)
        return;

    for (const auto& conn : std::as_const(_coreConnections))
        disconnect(conn);
    _coreConnections.clear();

    if (_core && _reflowPending)
        _core->cancelScrollbackReflow(_reflowGeneration);
    _copyFuture.cancel();
    _layoutQueued = false;
    _reflowPending = false;
    _layout.clear();
    _pendingLayout.clear();
    _layoutColumns = 0;
    clearSearch();
    _vtMouseButtons = {};
    _core = core;
    _scrollOffset = 0;
    _scrollAnchorLine = 0;
    _anchorCell = 0;
    _handoff.recordScroll(0, 0, 0);
    invalidateLinkHoverCache();
    if (!_preeditText.isEmpty()) {
        _preeditText.clear();
        emit preeditTextChanged();
    }
    if (!_hoveredLink.isEmpty()) {
        _hoveredLink.clear();
        setCursor(Qt::IBeamCursor);
        emit hoveredLinkChanged();
    }
    _handoff.invalidateInFlight(/*bumpSessionGeneration=*/true);

    if (_core) {
        _handoff.setViewportGrid(_gridColumns, _gridRows);
        _coreConnections.push_back(connect(
            _core, &TerminalCore::damage, this,
            [this](NovaTerm::DirtyRegion region, NovaTerm::u64 revision) {
                if (_core && _layoutColumns != _core->columns())
                    refreshLayout();
                // damage 是活动屏幕行号；回看时活动屏幕位于视口历史行之下。
                if (_scrollOffset > 0) {
                    const int shift = std::min(_scrollOffset, _gridRows);
                    region.startRow += shift;
                    region.endRow += shift;
                }
                _handoff.recordDamage(region, revision);
                invalidateLinkHoverCache();
                requestScheduledFrame();
            }));
        _coreConnections.push_back(connect(
            _core, &TerminalCore::cursorMoved, this, [this]() {
                syncBlinkTimer(/*resetPhase=*/false);
                _handoff.recordOverlayChange();
                requestScheduledFrame();
                // 输入法候选框跟随光标。
                updateImeCursor();
            }));
        _coreConnections.push_back(connect(
            _core, &TerminalCore::scrollbackChanged, this, [this] {
                // 合并同轮解析发布，避免为每个输入批次重复复制、折算历史尾部。
                if (_layoutQueued)
                    return;
                _layoutQueued = true;
                QMetaObject::invokeMethod(this, [this, source = _core] {
                    if (_layoutQueued && source && source == _core)
                        refreshLayout();
                }, Qt::QueuedConnection);
            }));
        _coreConnections.push_back(connect(
            _core, &TerminalCore::reflowBatchReady, this, &TerminalItem::acceptReflow));
        _coreConnections.push_back(connect(
            _core, &TerminalCore::screenScrolled, this, [this](int rows) {
                if (_selection.active && rows > 0) {
                    _selection.startRow -= rows;
                    _selection.endRow -= rows;
                    projectSelection();
                }
            }));
        _coreConnections.push_back(connect(
            _core, &TerminalCore::historyDataReady, this, [this]() {
                _handoff.recordFullRebuild();
                requestScheduledFrame();
            }));
        _coreConnections.push_back(connect(
            _core, &TerminalCore::alternateScreenChanged, this, [this](bool /*active*/) {
                _scrollOffset = 0;
                _scrollAnchorLine = 0;
                clearSelection();
                invalidateLinkHoverCache();
                _handoff.recordScroll(0, 0, 0);
                syncBlinkTimer(/*resetPhase=*/true);
                refreshLayout();
                requestScheduledFrame();
            }));
        _coreConnections.push_back(connect(
            _core, &TerminalCore::searchResultsReady, this,
            [this](const NovaTerm::SearchBatch& batch) { handleSearchBatch(batch); }));
        _handoff.recordFullRebuild();
        requestScheduledFrame();
    } else {
        // 解绑后节点在下一次 sync 丢弃已应用行，只画背景。
        update();
    }
    syncBlinkTimer(/*resetPhase=*/true);
    refreshLayout();
}

void TerminalItem::setInputGate(std::function<bool()> isBlocked)
{
    _inputBlockedCheck = std::move(isBlocked);
}

bool TerminalItem::isInputBlocked() const
{
    return _inputBlockedCheck && _inputBlockedCheck();
}

void TerminalItem::setColorScheme(const TerminalColorScheme& scheme)
{
    _scheme = scheme;
    _backgroundColor = scheme.background;
    ++_schemeGeneration;
    ++_frameSequence;
    _handoff.setSchemeGeneration(_schemeGeneration);
    emit backgroundColorChanged();
    update();
}

void TerminalItem::setFont(const QFont& font)
{
    // 外观配置给出的是基准字体；保留用户当前的缩放步数。
    _baseFont = font;
    applyEffectiveFont();
}

void TerminalItem::followWindow(QQuickWindow* target)
{
    disconnect(_screenChanged);
    disconnect(_windowVisibilityChanged);
    if (target) {
        _screenChanged = connect(target, &QWindow::screenChanged, this, &TerminalItem::followScreen);
        _windowVisibilityChanged = connect(target, &QWindow::visibilityChanged, this,
                                           [this](QWindow::Visibility) { updatePaintingActive(); });
    }
    followScreen(target ? target->screen() : nullptr);
    updatePaintingActive();
}

bool TerminalItem::canBlinkCursor() const
{
    if (!_core || !_paintingActive || !hasActiveFocus() || _scrollOffset != 0)
        return false;
    const auto cursor = _core->cursorState();
    return cursor.visible && cursor.blink;
}

void TerminalItem::syncBlinkTimer(bool resetPhase)
{
    const bool active = canBlinkCursor();
    const bool prevVisible = _cursorBlinkVisible;
    if (!active) {
        if (_blinkTimer && _blinkTimer->isActive())
            _blinkTimer->stop();
        _cursorBlinkVisible = true;
    } else if (resetPhase) {
        _cursorBlinkVisible = true;
        if (_blinkTimer)
            _blinkTimer->start();
    } else if (_blinkTimer && !_blinkTimer->isActive()) {
        _cursorBlinkVisible = true;
        _blinkTimer->start();
    }
    if (prevVisible != _cursorBlinkVisible && _paintingActive)
        update();
}

void TerminalItem::updatePaintingActive()
{
    const auto visibility = window() ? window()->visibility() : QWindow::Hidden;
    const bool active = isVisible() && visibility != QWindow::Hidden
        && visibility != QWindow::Minimized;
    if (_paintingActive == active)
        return;
    _paintingActive = active;
    if (_scheduler)
        _scheduler->setEnabled(active);
    if (!active) {
        _handoff.invalidateInFlight(/*bumpSessionGeneration=*/false);
        syncBlinkTimer(/*resetPhase=*/false);
    } else {
        _handoff.recordFullRebuild();
        syncBlinkTimer(/*resetPhase=*/true);
        requestScheduledFrame();
    }
}

void TerminalItem::followScreen(QScreen* screen)
{
    disconnect(_logicalDpiChanged);
    if (!screen)
        return;
    _logicalDpiChanged = connect(screen, &QScreen::logicalDotsPerInchChanged,
                                 this, &TerminalItem::applyEffectiveFont);
    applyEffectiveFont();
}

void TerminalItem::applyEffectiveFont()
{
    QFont font = _baseFont;
    const int points = std::clamp(basePointSize(_baseFont) + _zoomSteps,
                                  MinimumFontPointSize, MaximumFontPointSize);
    // 视口、命中测试和渲染节点共用逻辑像素字号，DPR 只参与字形栅格化。
    if (const auto* screen = window() ? window()->screen() : nullptr)
        font.setPixelSize(qRound(points * screen->logicalDotsPerInchY() / 72.0));
    else
        font.setPointSize(points);
    if (_font == font)
        return;
    _font = font;
    ++_fontGeneration;
    ++_frameSequence;
    recalculateCellMetrics();
    invalidateLinkHoverCache();
    _handoff.setFontGeneration(_fontGeneration);
    updateImeCursor();
    updateGridDimensions();
    update();
}

void TerminalItem::setBackgroundColor(const QColor& color)
{
    if (_backgroundColor == color)
        return;
    _backgroundColor = color;
    _scheme.background = color;
    ++_schemeGeneration;
    ++_frameSequence;
    _handoff.setSchemeGeneration(_schemeGeneration);
    emit backgroundColorChanged();
    update();
}

void TerminalItem::refreshMaximumScrollOffset()
{
    _maximumScrollOffset = (!_core || _core->isAlternateScreen()) ? 0
        : (_layout.isEmpty() ? _core->scrollbackLineCount() : int(_layout.size()));
}

void TerminalItem::refreshLayout()
{
    _layoutQueued = false;
    const int columns = _core ? _core->columns() : 0;
    const int previous = _maximumScrollOffset;
    // 已有同列宽布局时尾部增量本身包含行数，避免每次发布重复获取模型锁。
    const bool empty = !_core || _core->isAlternateScreen()
        || ((_layout.isEmpty() || columns != _layoutColumns) && !_core->scrollbackLineCount());
    if (empty || columns != _layoutColumns) {
        if (_reflowPending && _core)
            _core->cancelScrollbackReflow(_reflowGeneration);
        _reflowPending = false;
        _pendingLayout.clear();
        _layout.clear();
        if (columns != _layoutColumns)
            clearSelection();
        _layoutColumns = columns;
    }
    if (!empty && !_reflowPending) {
        if (!_layout.isEmpty()) {
            const auto tail = _core->scrollbackTail(_layout.constLast().lineId, 4096);
            if (!tail.lineCount) {
                _layout.clear();
                _maximumScrollOffset = 0;
                clearSelection();
                applyScroll(0);
                return;
            }
            if (tail.resync)
                _layout.clear();
            else
                _layout.applyTail(tail, columns);
        }
        if (_layout.isEmpty()) {
            // 核心可能在多个窗格之间换绑；提交代际在 GUI 线程跨视图递增。
            static NovaTerm::u64 nextGeneration = 0;
            _reflowGeneration = ++nextGeneration;
            _reflowPending = true;
            _core->requestScrollbackReflow(columns, _reflowGeneration, 256);
        }
    }
    refreshMaximumScrollOffset();
    int next = _scrollOffset;
    if (next && !_reflowPending && !_layout.isEmpty()) {
        const auto row = _layout.findCell(_scrollAnchorLine, _anchorCell);
        next = row >= 0 ? int(_layout.size() - row)
                        : (_scrollAnchorLine || next == previous ? _maximumScrollOffset : next);
    }
    if (_selection.active && std::min(_selection.startRow, _selection.endRow) < -_maximumScrollOffset)
        clearSelection();
    applyScroll(std::clamp(next, 0, _maximumScrollOffset));
}

void TerminalItem::acceptReflow(const NovaTerm::ReflowBatch& batch)
{
    if (!_reflowPending || batch.generation != _reflowGeneration || batch.cancelled)
        return;
    for (const auto& row : batch.rows)
        _pendingLayout.append(row);
    if (!batch.completed)
        return;
    _reflowPending = false;
    if (!batch.error.empty()) {
        qWarning() << "TerminalItem: reflow failed" << QString::fromStdString(batch.error);
        _pendingLayout.clear();
        return;
    }
    _layout = std::move(_pendingLayout);
    invalidateLinkHoverCache();
    // 将后台快照之后新写入的尾部接上，避免连续输出时反复取消全量重排。
    refreshLayout();
    if (_reflowPending)
        return;
    if (_scrollOffset > 0) {
        _handoff.recordFullRebuild();
        requestScheduledFrame();
    }
    if (_selectAllPending) {
        _selectAllPending = false;
        selectAll();
        if (std::exchange(_copyPending, false))
            copySelection();
    } else if (_searchCurrentIndex >= 0) {
        jumpToSearchMatch(_searchCurrentIndex);
    }
}

void TerminalItem::emitScrollStateIfChanged()
{
    // scrollbackChanged 每个解析批次都会到达；数值未变时不惊动 QML 绑定。
    if (_emittedMaximumScrollOffset == _maximumScrollOffset
        && _emittedScrollOffset == _scrollOffset) {
        return;
    }
    _emittedMaximumScrollOffset = _maximumScrollOffset;
    _emittedScrollOffset = _scrollOffset;
    emit scrollStateChanged(_maximumScrollOffset, _scrollOffset);
}

void TerminalItem::scrollToLine(int line)
{
    if (_layoutQueued)
        refreshLayout();
    else
        refreshMaximumScrollOffset();
    applyScroll(std::clamp(line, 0, _maximumScrollOffset));
}

void TerminalItem::applyScroll(int offset)
{
    const int previous = _scrollOffset;
    const auto oldAnchor = _scrollAnchorLine;
    const auto oldCell = _anchorCell;
    _scrollOffset = offset;
    NovaTerm::isize wrap = 0;
    if (!offset) {
        _scrollAnchorLine = 0;
        _anchorCell = 0;
    } else if (offset <= _layout.size()) {
        const auto& row = _layout[_layout.size() - offset];
        _scrollAnchorLine = row.lineId;
        _anchorCell = row.startCell;
        wrap = row.wrapIndex;
    } else if (offset != previous) {
        _scrollAnchorLine = 0;
    }
    if (!_reflowPending && offset >= _gridRows && previous >= _gridRows && oldAnchor
        && oldAnchor == _scrollAnchorLine && oldCell == _anchorCell && previous != offset) {
        _handoff.rebaseScrollOffset(offset);
        projectSelection();
        requestScheduledFrame();
    } else if (previous != offset || oldAnchor != _scrollAnchorLine || oldCell != _anchorCell) {
        invalidateLinkHoverCache();
        _handoff.recordScroll(offset, _scrollAnchorLine, wrap);
        projectSelection();
        requestScheduledFrame();
    } else if (offset > 0 && !_reflowPending) {
        // 列宽变化时首格可能不变，但折行序号已变化。
        _handoff.recordScroll(offset, _scrollAnchorLine, wrap);
    }
    if (offset > 0 && _core && _core->historyCompressionAvailable() && offset <= _layout.size()) {
        const auto first = _layout.size() - offset;
        const auto count = std::min(offset, _gridRows);
        _core->prepareHistoryRange(_layout[first].lineId, _layout[first + count - 1].lineId, count);
    }
    if (previous != _scrollOffset && !_preeditText.isEmpty())
        updateImeCursor();
    if ((previous == 0) != (_scrollOffset == 0))
        syncBlinkTimer(/*resetPhase=*/_scrollOffset == 0);
    emitScrollStateIfChanged();
}

void TerminalItem::scrollLines(int delta)
{
    scrollToLine(_scrollOffset + delta);
}

void TerminalItem::scrollToTop()
{
    scrollToLine(std::numeric_limits<int>::max());
}

void TerminalItem::scrollToBottom()
{
    scrollToLine(0);
}

void TerminalItem::clearSelection()
{
    _selectAllPending = false;
    _copyPending = false;
    _selecting = false;
    if (!_selection.active)
        return;
    _selection.active = false;
    projectSelection();
    update();
}

void TerminalItem::projectSelection()
{
    auto visible = _selection;
    visible.startRow += _scrollOffset;
    visible.endRow += _scrollOffset;
    _handoff.setSelection(visible);
}

void TerminalItem::copySelection()
{
    if (_layoutQueued)
        refreshLayout();
    if (_selectAllPending) {
        _copyPending = true;
        return;
    }
    if (!_core || !_selection.active || _copyFuture.isRunning())
        return;
    NovaTerm::Position first{_selection.startRow, _selection.startCol};
    NovaTerm::Position last{_selection.endRow, _selection.endCol};
    if (last < first)
        std::swap(first, last);
    const auto history = first.row < 0 ? _core->scrollbackSnapshot() : NovaTerm::ScrollbackSnapshot{};
    const bool background = history.requiresBackgroundRead() || last.row - first.row > 4096;
    _copyFuture = NovaTerm::copyDocument(*_core, history, _layout, first, last, background);
    const auto finish = [this, future = _copyFuture] {
        if (future.isCanceled() || !future.resultCount())
            return;
        const auto result = future.result();
        if (result.second.isEmpty())
            copyText(result.first);
        else
            qWarning() << "TerminalItem: copy failed" << result.second;
    };
    if (!background) {
        finish();
        return;
    }
    auto* watcher = new QFutureWatcher<QPair<QString, QString>>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [watcher, finish] {
        watcher->deleteLater();
        finish();
    });
    watcher->setFuture(_copyFuture);
}

void TerminalItem::pasteFromClipboard()
{
    if (!_core || isInputBlocked() || !QGuiApplication::clipboard())
        return;
    const QString text = QGuiApplication::clipboard()->text();
    if (text.isEmpty())
        return;
    clearSelection();
    scrollToBottom();
    _core->pasteText(text);
}

void TerminalItem::selectAll()
{
    if (!_core)
        return;
    if (_layoutQueued || (_layout.isEmpty() && !_reflowPending && _core->scrollbackLineCount() && !_core->isAlternateScreen()))
        refreshLayout();
    if (_reflowPending) {
        _selectAllPending = true;
        return;
    }
    // 终点固定到已有内容，避免新的输出落入原本空白的末行。
    const auto screen = _core->snapshot();
    int endRow = screen.rows - 1;
    int endCol = screen.columns - 1;
    while (endRow >= 0) {
        const auto* cell = screen.cellAt(endRow, endCol);
        if (cell && (cell->chars[0] || cell->isWideContinuation()))
            break;
        if (--endCol < 0) {
            --endRow;
            endCol = screen.columns - 1;
        }
    }
    if (endRow < 0 && _layout.isEmpty()) {
        clearSelection();
        return;
    }
    _selection = {true, -int(_layout.size()), 0, endRow, endCol};
    projectSelection();
    update();
}

bool TerminalItem::clearScrollback()
{
    if (!_core)
        return false;
    const bool ok = _core->clearScrollback();
    if (ok) {
        scrollToBottom();
        _handoff.recordFullRebuild();
        requestScheduledFrame();
    }
    return ok;
}

bool TerminalItem::clearAll()
{
    if (!_core)
        return false;
    const bool ok = _core->clearAll();
    if (ok) {
        clearSelection();
        clearSearch();
        scrollToBottom();
        _handoff.recordFullRebuild();
        requestScheduledFrame();
    } else {
        emit clearAllFailed();
    }
    return ok;
}

void TerminalItem::pasteText(const QString& text)
{
    if (!_core || isInputBlocked() || text.isEmpty())
        return;
    clearSelection();
    scrollToBottom();
    _core->pasteText(text);
}

void TerminalItem::submitText(const QString& command)
{
    if (!_core || isInputBlocked() || command.isEmpty())
        return;
    clearSelection();
    scrollToBottom();
    // 括号粘贴模式下，回车必须在粘贴结束后单独发送。
    _core->pasteText(command);
    QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier, QStringLiteral("\r"));
    _core->processKeyPress(&enter);
}

void TerminalItem::zoomIn()
{
    adjustZoom(1);
}

void TerminalItem::zoomOut()
{
    adjustZoom(-1);
}

void TerminalItem::adjustZoom(int steps)
{
    const int base = basePointSize(_baseFont);
    _zoomSteps = std::clamp(_zoomSteps + steps, MinimumFontPointSize - base, MaximumFontPointSize - base);
    applyEffectiveFont();
}

void TerminalItem::zoomReset()
{
    _zoomSteps = 0;
    applyEffectiveFont();
}

QString TerminalItem::linkAt(qreal x, qreal y) const
{
    if (!_core || width() <= 0.0 || height() <= 0.0)
        return {};
    const QPoint cell = itemPosToCell(QPointF(x, y));
    return NovaTerm::documentLink(*_core, _layout, _layoutColumns,
                                  QPoint(cell.x(), cell.y() - _scrollOffset)).address;
}

bool TerminalItem::openLink(const QString& url) const
{
    const QUrl parsed(url, QUrl::StrictMode);
    if (!NovaTerm::TerminalLinkDetector::isWebUrl(parsed))
        return false;
    return QDesktopServices::openUrl(parsed);
}

void TerminalItem::copyText(const QString& text) const
{
    if (QClipboard* cb = QGuiApplication::clipboard(); cb && !text.isEmpty())
        cb->setText(text);
}

void TerminalItem::setSearchActive(bool active)
{
    if (_searchActive == active)
        return;
    _searchActive = active;
    emit searchActiveChanged();
}

void TerminalItem::findText(const QString& query, bool caseSensitive)
{
    _searchDebounce->stop();
    // 立即取消上一代：去抖等待期间也不再接纳旧结果。
    if (_core && _searchGeneration > 0)
        _core->cancelSearch(_searchGeneration);
    ++_searchGeneration;
    _searchMatches.clear();
    _historyMatchCount = 0;
    _searchCurrentIndex = -1;
    _searchBackwardsOnFirstMatch = false;
    _searchJumpPending = false;
    _preferredSearchIndex = 0;
    _searchQuery = query;
    _searchCaseSensitive = caseSensitive;
    if (_core && !query.isEmpty())
        _searchDebounce->start();
    emit searchStateChanged();
}

void TerminalItem::findTextNow(const QString& query, bool caseSensitive, int preferredIndex)
{
    findText(query, caseSensitive);
    _preferredSearchIndex = std::max(0, preferredIndex);
    if (_core && !query.isEmpty())
        submitSearch();
}

void TerminalItem::submitSearch()
{
    _searchDebounce->stop();
    if (!_core || _searchQuery.isEmpty())
        return;

    // 当前屏只有一屏数据：一次快照同步扫描。
    const Qt::CaseSensitivity cs = _searchCaseSensitive ? Qt::CaseSensitive : Qt::CaseInsensitive;
    const int scrollbackCount = _core->scrollbackLineCount();
    std::vector<bool> allDirty(static_cast<size_t>(_gridRows), true);
    const auto snap = _core->rendererSnapshot(allDirty, 0, 0, 0, 0, _gridColumns);
    QVector<int> columns;
    for (int r = 0; r < static_cast<int>(snap.visibleRows.size()); ++r) {
        if (!snap.visibleRows[static_cast<size_t>(r)])
            continue;
        const auto& cells = *snap.visibleRows[static_cast<size_t>(r)];
        const QString text = cellsToSearchText(cells, columns);
        qsizetype pos = 0;
        while ((pos = text.indexOf(_searchQuery, pos, cs)) >= 0) {
            SearchHit hit;
            hit.docLine = scrollbackCount + r;
            hit.startCol = columns[pos];
            // 末列取最后一个单元所在格，宽字覆盖到它的第二格。
            const int lastCol = columns[pos + _searchQuery.size() - 1];
            hit.endCol = lastCol + std::max(1, int(cells[static_cast<size_t>(lastCol)].width)) - 1;
            _searchMatches.append(hit);
            pos += std::max<qsizetype>(1, _searchQuery.size());
        }
    }

    // 滚动历史交给后台搜索引擎分批返回（带 generation，可取消）。
    NovaTerm::SearchRequest request;
    request.query = _searchQuery.toStdString();
    request.caseSensitive = _searchCaseSensitive;
    request.generation = _searchGeneration;
    request.resultBatchSize = SearchBatchSize;
    request.maximumResults = SearchMaximumResults;
    _core->searchScrollback(std::move(request));

    if (!_searchMatches.isEmpty() && _searchBackwardsOnFirstMatch) {
        // 反向查找可直接定位最末条（当前屏最后一条命中）。
        jumpToSearchMatch(static_cast<int>(_searchMatches.size()) - 1);
    } else {
        // 正向查找等历史首批或搜索完成，避免先跳屏幕命中再被历史插入推后。
        _searchJumpPending = true;
        emit searchStateChanged();
    }
}

void TerminalItem::handleSearchBatch(const NovaTerm::SearchBatch& batch)
{
    if (batch.generation != _searchGeneration || batch.cancelled)
        return;

    if (!batch.matches.empty()) {
        // 引擎按行号升序扫描，批次依次追加即保持有序；历史命中排在屏幕命中之前。
        QVector<SearchHit> incoming;
        incoming.reserve(static_cast<qsizetype>(batch.matches.size()));
        for (const NovaTerm::SearchMatch& match : batch.matches) {
            SearchHit hit;
            hit.lineId = match.lineId;
            hit.startCol = static_cast<int>(match.startCell);
            hit.endCol = static_cast<int>(std::max(match.startCell, match.endCell - 1));
            incoming.append(hit);
        }
        _searchMatches.insert(_historyMatchCount, incoming.size(), SearchHit{});
        std::copy(incoming.cbegin(), incoming.cend(), _searchMatches.begin() + _historyMatchCount);
        // 当前项若是屏幕命中，随插入整体后移，保持用户正在看的命中不变。
        if (_searchCurrentIndex >= _historyMatchCount)
            _searchCurrentIndex += static_cast<int>(incoming.size());
        _historyMatchCount += static_cast<int>(incoming.size());
    }

    if (_searchJumpPending && !_searchMatches.isEmpty()) {
        if (_searchBackwardsOnFirstMatch) {
            _searchJumpPending = false;
            jumpToSearchMatch(static_cast<int>(_searchMatches.size()) - 1);
            return;
        }
        if (_historyMatchCount > _preferredSearchIndex || batch.completed) {
            _searchJumpPending = false;
            jumpToSearchMatch(std::min(_preferredSearchIndex, searchMatchCount() - 1));
            return;
        }
    }
    if (!batch.matches.empty())
        emit searchStateChanged();
}

void TerminalItem::findNext()
{
    if (_searchDebounce->isActive()) {
        // 去抖期间按 Enter/F3：立即提交并按本次方向定位首条命中。
        _searchBackwardsOnFirstMatch = false;
        submitSearch();
        return;
    }
    const int count = static_cast<int>(_searchMatches.size());
    if (count == 0)
        return;
    int index = _searchCurrentIndex;
    for (int tried = 0; tried < count; ++tried) {
        index = (index + 1) % count;
        if (jumpToSearchMatch(index))
            return;
    }
}

void TerminalItem::findPrevious()
{
    if (_searchDebounce->isActive()) {
        // 去抖期间按 Shift+Enter/Shift+F3：立即提交并按本次方向定位末条命中。
        _searchBackwardsOnFirstMatch = true;
        submitSearch();
        return;
    }
    const int count = static_cast<int>(_searchMatches.size());
    if (count == 0)
        return;
    int index = _searchCurrentIndex < 0 ? 0 : _searchCurrentIndex;
    for (int tried = 0; tried < count; ++tried) {
        index = (index - 1 + count) % count;
        if (jumpToSearchMatch(index))
            return;
    }
}

void TerminalItem::clearSearch()
{
    _searchDebounce->stop();
    if (_core && _searchGeneration > 0)
        _core->cancelSearch(_searchGeneration);
    ++_searchGeneration;
    _searchMatches.clear();
    _historyMatchCount = 0;
    _searchCurrentIndex = -1;
    _searchBackwardsOnFirstMatch = false;
    _searchJumpPending = false;
    _searchQuery.clear();
    clearSelection();
    emit searchStateChanged();
}

bool TerminalItem::jumpToSearchMatch(int matchIndex)
{
    if (!_core || matchIndex < 0 || matchIndex >= _searchMatches.size())
        return false;
    if (_layoutQueued)
        refreshLayout();
    const SearchHit& hit = _searchMatches.at(matchIndex);
    int row = hit.docLine - _core->scrollbackLineCount();
    int endRow = row;
    int first = hit.startCol;
    int last = hit.endCol;
    if (hit.lineId) {
        if (_reflowPending) {
            _searchCurrentIndex = matchIndex;
            emit searchStateChanged();
            return true;
        }
        const auto begin = _layout.findCell(hit.lineId, first);
        const auto end = _layout.findCell(hit.lineId, last);
        if (begin < 0 || end < 0 || last >= _layout[end].endCell)
            return false;
        row = int(begin - _layout.size());
        endRow = int(end - _layout.size());
        first -= int(_layout[begin].startCell);
        last -= int(_layout[end].startCell);
    }
    _searchCurrentIndex = matchIndex;
    scrollToLine(_gridRows / 2 - row);
    _selection = {true, row, first, endRow, last};
    projectSelection();
    update();
    emit searchStateChanged();
    return true;
}

quint64 TerminalItem::framesRendered() const noexcept
{
    return _counters ? _counters->framesRendered.load(std::memory_order_relaxed) : 0;
}

quint64 TerminalItem::resourceGeneration() const noexcept
{
    return _counters ? _counters->resourceGeneration.load(std::memory_order_relaxed) : 0;
}

quint64 TerminalItem::releaseCount() const noexcept
{
    return _counters ? _counters->releaseCount.load(std::memory_order_relaxed) : 0;
}

quint64 TerminalItem::lastInstanceCount() const noexcept
{
    return _counters ? _counters->lastInstanceCount.load(std::memory_order_relaxed) : 0;
}

void TerminalItem::recalculateCellMetrics()
{
    const QFontMetricsF fm(_font);
    _cellWidth = std::max<qreal>(4.0, fm.horizontalAdvance(QChar(u'M')));
    _cellHeight = std::max<qreal>(8.0, std::ceil(fm.height()));
}

void TerminalItem::updateGridDimensions(bool restored)
{
    if (width() <= 0.0 || height() <= 0.0)
        return;
    const int visibleRows = std::max(1, qFloor(height() / _cellHeight));
    const int newCols = std::clamp(qFloor(width() / _cellWidth), 2,
                                   MaxGridCells / std::min(visibleRows, 256));
    const int newRows = std::min(visibleRows, MaxGridCells / newCols);
    // 零尺寸期间可能切换了会话，恢复时即使行列数相同也要通知当前窗格。
    if (!restored && newCols == _gridColumns && newRows == _gridRows)
        return;
    _gridColumns = newCols;
    _gridRows = newRows;
    _handoff.setViewportGrid(_gridColumns, _gridRows);
    if (_scheduler)
        _scheduler->setViewport(_gridColumns, _gridRows);
    emit terminalSizeChanged(_gridColumns, _gridRows);
}

void TerminalItem::requestScheduledFrame()
{
    if (!_paintingActive)
        return;
    if (_scheduler)
        _scheduler->scheduleFullFrame();
    else
        update();
}

void TerminalItem::handleReceipt(const NovaTerm::SgFrameReceipt& receipt)
{
    const NovaTerm::u64 staleBefore = _handoff.staleReceiptsDropped();
    bool needsFrame = _handoff.acknowledgeReceipt(receipt);
    const bool accepted = _handoff.staleReceiptsDropped() == staleBefore;
    if (receipt.hasPendingGlyphs) {
        // 图集上传超出每帧预算：再推进一帧，让节点继续上传剩余字形。
        _handoff.recordOverlayChange();
        needsFrame = true;
    }
    // 回看时锁定首个可见历史行：此后历史增长或淘汰都不再推动可见内容。
    // 只采纳与当前视口映射一致的回执；按偏移定位与按该锚点定位得到同一视口，
    // 因此无需重建。
    if (accepted && receipt.applied && _scrollOffset > 0 && receipt.appliedHistoryAnchor != 0
        && receipt.appliedHistoryAnchor != _scrollAnchorLine
        && _handoff.completedViewportRevision() == _handoff.viewportMappingRevision()) {
        _scrollAnchorLine = receipt.appliedHistoryAnchor;
        _handoff.adoptScrollAnchor(_scrollAnchorLine);
    }
    if (needsFrame)
        requestScheduledFrame();
}

void TerminalItem::invalidateLinkHoverCache()
{
    _linkHoverCacheValid = false;
}

QSGNode* TerminalItem::updatePaintNode(QSGNode* oldNode, UpdatePaintNodeData* /*data*/)
{
    auto* node = static_cast<NovaTerm::TerminalRenderNode*>(oldNode);
    if (size().isEmpty()) {
        if (node) {
            // 节点连同其未消费的包一起销毁：不会再有回执，作废在途帧。
            delete node;
            _handoff.invalidateInFlight(/*bumpSessionGeneration=*/false);
        }
        return nullptr;
    }
    if (!node) {
        // 新节点（首次、尺寸恢复、换窗口或场景图重建）没有任何已应用行：
        // 作废在途帧并以 GUI 侧单调代际强制下一包为全量帧。
        node = new NovaTerm::TerminalRenderNode();
        _handoff.invalidateInFlight(/*bumpSessionGeneration=*/false);
        _handoff.setNodeResourceGeneration(++_nodeGeneration);
    }

    NovaTerm::TerminalSgSyncState state;
    state.itemSize = size();
    state.devicePixelRatio = window() ? window()->effectiveDevicePixelRatio() : 1.0;
    state.font = _font;
    state.highlightRules = _highlightRules;
    state.scheme = _scheme;
    state.scheme.background = _backgroundColor;
    state.frameSequence = _frameSequence;
    state.cursorVisibleOverride = _cursorBlinkVisible;
    state.contentBound = !_core.isNull();
    state.receiptCallback = _receiptSink;
    state.frameRequestCallback = _frameRequestSink;
    state.counters = _counters;

    if (_core && _handoff.hasPendingChanges() && !_handoff.hasInFlightFrame()) {
        TerminalCore* corePtr = _core.data();
        state.framePacket = _handoff.prepareFramePacket(
            [corePtr](const std::vector<bool>& dirtyRows,
                      int scrollLine,
                      NovaTerm::LineId anchorLine,
                      NovaTerm::isize anchorWrap,
                      NovaTerm::u64 baseRev,
                      int expectedCols) {
                return corePtr->rendererSnapshot(
                    dirtyRows, scrollLine, anchorLine, anchorWrap, baseRev, expectedCols);
            });
    }

    node->sync(state);
    node->markDirty(QSGNode::DirtyMaterial);
    return node;
}

void TerminalItem::geometryChange(const QRectF& newGeometry, const QRectF& oldGeometry)
{
    QQuickItem::geometryChange(newGeometry, oldGeometry);
    if (newGeometry.size() != oldGeometry.size()) {
        ++_frameSequence;
        invalidateLinkHoverCache();
        updateGridDimensions(oldGeometry.isEmpty());
        update();
    }
}

void TerminalItem::itemChange(ItemChange change, const ItemChangeData& value)
{
    QQuickItem::itemChange(change, value);
    // 跨屏时逻辑几何可能完全不变，仍需让节点按新 DPR 更新字形图集。
    if (change == ItemDevicePixelRatioHasChanged)
        update();
    if (change == ItemSceneChange) {
        followWindow(value.window);
        // 换窗口时旧窗口销毁节点，其未消费的包不会再回执。
        _handoff.invalidateInFlight(/*bumpSessionGeneration=*/false);
        if (value.window)
            requestScheduledFrame();
    }
    if (change == ItemVisibleHasChanged)
        updatePaintingActive();
}

bool TerminalItem::event(QEvent* event)
{
    // Tab / Shift+Tab 必须送给终端应用，不能被 QML 焦点导航截获。
    if (event && event->type() == QEvent::KeyPress) {
        auto* ke = static_cast<QKeyEvent*>(event);
        if (ke->key() == Qt::Key_Tab || ke->key() == Qt::Key_Backtab) {
            keyPressEvent(ke);
            return true;
        }
    }
    return QQuickItem::event(event);
}

void TerminalItem::keyPressEvent(QKeyEvent* event)
{
    if (!event)
        return;

    const auto mods = event->modifiers();
    // 必须在文件传输输入门禁之前处理；这些键仅控制本地搜索视图（对齐 TerminalView::eventFilter）。
    auto navMods = mods;
    navMods.setFlag(Qt::KeypadModifier, false);
    const bool navigationModifiers = (navMods == Qt::NoModifier || navMods == Qt::ShiftModifier);
    if (_searchActive && navigationModifiers && event->key() == Qt::Key_F3) {
        if (navMods == Qt::ShiftModifier)
            findPrevious();
        else
            findNext();
        event->accept();
        return;
    }

    const bool blocked = isInputBlocked();
    // Shift+F10 在正常模式下仍交给终端程序。回看时光标可能已不在视口内。
    if ((event->key() == Qt::Key_Menu && (blocked || mods == Qt::NoModifier))
        || (blocked && event->key() == Qt::Key_F10 && mods == Qt::ShiftModifier)) {
        const auto caret = cursorCellRect();
        if (boundingRect().intersects(caret))
            emit contextMenuRequested(caret.left(), caret.bottom(), linkAt(caret.center().x(), caret.center().y()));
        else
            emit contextMenuRequested(width() * 0.5, height() * 0.5, {});
        event->accept();
        return;
    }

    // 文件传输激活期间阻断远端键盘输入，仅保留本地查找、菜单、复制与回看导航。
    if (blocked) {
        if (event->matches(QKeySequence::Find)) {
            emit findRequested();
        } else if (event->matches(QKeySequence::Copy)
                   || (event->key() == Qt::Key_C
                       && mods == (Qt::ControlModifier | Qt::ShiftModifier))) {
            copySelection();
        } else if (mods == Qt::ShiftModifier
                   && (event->key() == Qt::Key_PageUp || event->key() == Qt::Key_PageDown)) {
            scrollLines(event->key() == Qt::Key_PageUp ? _gridRows : -_gridRows);
        } else if (mods == Qt::ShiftModifier && event->key() == Qt::Key_Home) {
            scrollToTop();
        } else if (mods == Qt::ShiftModifier && event->key() == Qt::Key_End) {
            scrollToBottom();
        }
        event->accept();
        return;
    }

    // 1:1 还原重构前搜索快捷键：QKeySequence::Find（Linux/Windows 为 Ctrl+F，macOS 为 Cmd+F）。
    if (event->matches(QKeySequence::Find)) {
        emit findRequested();
        event->accept();
        return;
    }

    if (mods == Qt::ShiftModifier) {
        if (event->key() == Qt::Key_PageUp || event->key() == Qt::Key_PageDown) {
            scrollLines(event->key() == Qt::Key_PageUp ? _gridRows : -_gridRows);
            event->accept();
            return;
        }
        if (event->key() == Qt::Key_Home) {
            scrollToTop();
            event->accept();
            return;
        }
        if (event->key() == Qt::Key_End) {
            scrollToBottom();
            event->accept();
            return;
        }
    }

    // 保留 QML 既有且不与重构前冲突的复制/粘贴与缩放快捷键，严格排除 Alt/Meta 组合。
    if (mods == (Qt::ControlModifier | Qt::ShiftModifier)) {
        if (event->key() == Qt::Key_C) {
            copySelection();
            event->accept();
            return;
        }
        if (event->key() == Qt::Key_V) {
            pasteFromClipboard();
            event->accept();
            return;
        }
    }
    // 部分键盘布局需要 Shift 才能输入加号。
    if ((mods & Qt::ControlModifier) && !(mods & Qt::AltModifier) && !(mods & Qt::MetaModifier)
        && (!(mods & Qt::ShiftModifier) || event->key() == Qt::Key_Plus)) {
        if (event->key() == Qt::Key_Plus || event->key() == Qt::Key_Equal) {
            zoomIn();
            event->accept();
            return;
        }
        if (event->key() == Qt::Key_Minus) {
            zoomOut();
            event->accept();
            return;
        }
        if (event->key() == Qt::Key_0) {
            zoomReset();
            event->accept();
            return;
        }
    }

    if (event->key() == Qt::Key_Control && _pointerInside)
        updateLinkHover(_lastPointerPos, mods | Qt::ControlModifier);
    else if (event->key() == Qt::Key_Shift)
        clearLinkHover();

    if (!_core) {
        event->ignore();
        return;
    }

    if (!isModifierOnlyKey(event->key())) {
        clearSelection();
        if (_scrollOffset > 0)
            scrollToBottom();
        syncBlinkTimer(/*resetPhase=*/true);
    }

    _core->processKeyPress(event);
    event->accept();
}

void TerminalItem::keyReleaseEvent(QKeyEvent* event)
{
    if (!event)
        return;
    if (event->key() == Qt::Key_Control)
        clearLinkHover();
    else if (event->key() == Qt::Key_Shift && _pointerInside)
        // Qt 6 构造/派发 Key_Shift 的 KeyRelease 时 modifiers 仍可能包含 ShiftModifier。
        updateLinkHover(_lastPointerPos, event->modifiers() & ~Qt::ShiftModifier);
    QQuickItem::keyReleaseEvent(event);
}

void TerminalItem::inputMethodEvent(QInputMethodEvent* event)
{
    if (!event)
        return;

    if (!event->preeditString().isEmpty() && _scrollOffset > 0 && _core && !isInputBlocked())
        scrollToBottom();
    if (_preeditText != event->preeditString()) {
        _preeditText = event->preeditString();
        emit preeditTextChanged();
    }

    if (!event->commitString().isEmpty() && _core && !isInputBlocked()) {
        clearSelection();
        if (_scrollOffset > 0)
            scrollToBottom();
        syncBlinkTimer(/*resetPhase=*/true);
        _core->processTextInput(event->commitString(), Qt::NoModifier);
    }
    updateImeCursor();
    event->accept();
}

void TerminalItem::updateImeCursor()
{
    updateInputMethod(Qt::ImCursorRectangle);
    if (!_preeditText.isEmpty())
        emit preeditCursorRectChanged();
}

QRectF TerminalItem::cursorCellRect() const
{
    if (!_core)
        return {};
    const auto pos = _core->cursorPosition();
    return {pos.col * _cellWidth, (pos.row + _scrollOffset) * _cellHeight, _cellWidth, _cellHeight};
}

QVariant TerminalItem::inputMethodQuery(Qt::InputMethodQuery query) const
{
    if (query == Qt::ImCursorRectangle && _core)
        return cursorCellRect();
    if (query == Qt::ImEnabled)
        return true;
    return QQuickItem::inputMethodQuery(query);
}

QPoint TerminalItem::itemPosToCell(const QPointF& pos) const
{
    const int col = std::clamp(int(std::floor(pos.x() / _cellWidth)), 0, std::max(0, _gridColumns - 1));
    const int row = std::clamp(int(std::floor(pos.y() / _cellHeight)), 0, std::max(0, _gridRows - 1));
    return {col, row};
}

void TerminalItem::mouseDoubleClickEvent(QMouseEvent* event)
{
    if (!_core || event->button() != Qt::LeftButton
        || (!event->modifiers().testFlag(Qt::ShiftModifier)
            && _core->mouseTrackingMode() != NovaTerm::MouseTrackingMode::None)) {
        // 第二次点击的按下已由 mousePressEvent 处理（含 VT 鼠标上报），这里不再重复转发。
        QQuickItem::mouseDoubleClickEvent(event);
        return;
    }
    if (_layoutQueued)
        refreshLayout();
    const QPoint cell = itemPosToCell(event->position());
    const int row = cell.y() - _scrollOffset;
    const auto selectWord = [this, row, col = cell.x()](const NovaTerm::Cell* cells, int count) {
        const auto inWord = [cells](int i) {
            return cells[i].isWideContinuation() || (cells[i].chars[0] && cells[i].chars[0] != ' ');
        };
        if (col >= count || !inWord(col))
            return;
        int first = col, last = col;
        while (first > 0 && inWord(first - 1))
            --first;
        while (last + 1 < count && inWord(last + 1))
            ++last;
        _selection = {true, row, first, row, last};
        projectSelection();
        if (_copyOnDoubleClick)
            copySelection();
        update();
    };
    clearSelection();
    if (row >= 0) {
        const auto cells = _core->screenRowSnapshot(row);
        selectWord(cells.data(), static_cast<int>(cells.size()));
    } else if (-row <= _layout.size()) {
        const auto& part = _layout[_layout.size() + row];
        const auto line = _core->scrollbackSnapshot().lineById(part.lineId, NovaTerm::HistoryReadMode::CacheOnly);
        if (line && part.endCell <= qsizetype(line->cells.size()) && part.endCell > part.startCell)
            selectWord(line->cells.data() + part.startCell, int(part.endCell - part.startCell));
    }
    event->accept();
}

void TerminalItem::mousePressEvent(QMouseEvent* event)
{
    forceActiveFocus(Qt::MouseFocusReason);
    if (!event)
        return;

    const QPoint cell = itemPosToCell(event->position());
    const bool shiftHeld = (event->modifiers() & Qt::ShiftModifier) != 0;
    const bool ctrlHeld = (event->modifiers() & Qt::ControlModifier) != 0;

    if (event->button() == Qt::LeftButton && ctrlHeld && !shiftHeld) {
        const QString url = linkAt(event->position().x(), event->position().y());
        if (!url.isEmpty()) {
            openLink(url);
            event->accept();
            return;
        }
    }

    if (_core && !shiftHeld && !isInputBlocked()
        && _core->mouseTrackingMode() != NovaTerm::MouseTrackingMode::None) {
        _vtMouseButtons |= event->button();
        _core->processMousePress(event, cell.y(), cell.x());
        event->accept();
        return;
    }

    if (event->button() == Qt::MiddleButton) {
        pasteFromClipboard();
        event->accept();
        return;
    }

    if (event->button() == Qt::LeftButton) {
        clearSelection();
        _selecting = true;
        _selection = {true, cell.y() - _scrollOffset, cell.x(), cell.y() - _scrollOffset, cell.x()};
        projectSelection();
        update();
        event->accept();
        return;
    }
    event->ignore();
}

void TerminalItem::mouseMoveEvent(QMouseEvent* event)
{
    if (!event)
        return;
    const QPoint cell = itemPosToCell(event->position());
    if (_vtMouseButtons && _core && !isInputBlocked()) {
        _core->processMouseMove(event, cell.y(), cell.x());
        event->accept();
        return;
    }
    if (_selecting) {
        _selection.endRow = cell.y() - _scrollOffset;
        _selection.endCol = cell.x();
        projectSelection();
        update();
        event->accept();
        return;
    }
    event->ignore();
}

void TerminalItem::mouseReleaseEvent(QMouseEvent* event)
{
    if (!event)
        return;
    if (event->button() == Qt::MiddleButton && !_vtMouseButtons.testFlag(Qt::MiddleButton)) {
        event->accept();
        return;
    }
    const QPoint cell = itemPosToCell(event->position());
    if (_vtMouseButtons.testFlag(event->button())) {
        _vtMouseButtons.setFlag(event->button(), false);
        if (_core && !isInputBlocked())
            _core->processMouseRelease(event, cell.y(), cell.x());
        event->accept();
        return;
    }
    if (_selecting && event->button() == Qt::LeftButton) {
        _selecting = false;
        _selection.endRow = cell.y() - _scrollOffset;
        _selection.endCol = cell.x();
        if (_selection.startRow == _selection.endRow && _selection.startCol == _selection.endCol)
            _selection.active = false;
        projectSelection();
        update();
        event->accept();
        return;
    }
    event->ignore();
}

void TerminalItem::clearLinkHover()
{
    _linkHoverCacheValid = false;
    if (!_hoveredLink.isEmpty()) {
        _hoveredLink.clear();
        setCursor(Qt::IBeamCursor);
        emit hoveredLinkChanged();
    }
}

void TerminalItem::updateLinkHover(const QPointF& position, Qt::KeyboardModifiers modifiers)
{
    if (!(modifiers & Qt::ControlModifier) || (modifiers & Qt::ShiftModifier)
        || !QRectF(0.0, 0.0, width(), height()).contains(position)) {
        clearLinkHover();
        return;
    }
    // 同一单元格内移动复用上次探测结果；内容、滚动或尺寸变化时缓存失效。
    const QPoint cell = itemPosToCell(position);
    if (_linkHoverCacheValid && cell == _linkHoverCell)
        return;
    const QString url = linkAt(position.x(), position.y());
    const bool rowChanged = cell.y() != _linkHoverCell.y();
    _linkHoverCell = cell;
    _linkHoverCacheValid = true;
    if (_hoveredLink != url) {
        _hoveredLink = url;
        setCursor(_hoveredLink.isEmpty() ? Qt::IBeamCursor : Qt::PointingHandCursor);
        emit hoveredLinkChanged();
    } else if (rowChanged && !url.isEmpty()) {
        emit hoveredLinkChanged();
    }
}

void TerminalItem::hoverMoveEvent(QHoverEvent* event)
{
    if (!event)
        return;
    _pointerInside = true;
    _lastPointerPos = event->position();
    updateLinkHover(_lastPointerPos, event->modifiers());
    if (_core && !_scrollOffset && !isInputBlocked() && !event->modifiers().testFlag(Qt::ShiftModifier)
        && _core->mouseTrackingMode() == NovaTerm::MouseTrackingMode::Move) {
        const auto cell = itemPosToCell(_lastPointerPos);
        QMouseEvent move(QEvent::MouseMove, _lastPointerPos, event->globalPosition(),
                         Qt::NoButton, Qt::NoButton, event->modifiers());
        _core->processMouseMove(&move, cell.y(), cell.x());
    }
}

void TerminalItem::hoverLeaveEvent(QHoverEvent* /*event*/)
{
    _pointerInside = false;
    clearLinkHover();
}

void TerminalItem::wheelEvent(QWheelEvent* event)
{
    if (!event)
        return;
    const int angle = event->angleDelta().y();
    const int dy = angle != 0 ? angle : event->pixelDelta().y() * 3;
    if (dy == 0) {
        event->ignore();
        return;
    }
    const bool zooming = event->modifiers().testFlag(Qt::ControlModifier);
    if (zooming != _wheelZooming) {
        _wheelZooming = zooming;
        _wheelAccum = 0;
    }
    _wheelAccum += dy;
    const int steps = _wheelAccum / 120;
    if (steps == 0) {
        event->accept();
        return;
    }
    _wheelAccum -= steps * 120;

    if (zooming) {
        adjustZoom(steps);
        event->accept();
        return;
    }

    // 按住 Shift 强制走本地回看（VT 鼠标跟踪/备用屏期间的逃生口）。
    const bool shift = event->modifiers().testFlag(Qt::ShiftModifier);

    if (!shift && _core && !isInputBlocked()
        && _core->mouseTrackingMode() != NovaTerm::MouseTrackingMode::None) {
        const QPoint cell = itemPosToCell(event->position());
        const bool up = steps > 0;
        for (int i = 0; i < std::abs(steps); ++i)
            _core->processWheel(up, cell.y(), cell.x(), event->modifiers());
        event->accept();
        return;
    }

    if (!shift && _core && !isInputBlocked() && _core->isAlternateScreen()) {
        _core->sendAlternateScroll(steps > 0, std::abs(steps) * 3);
        event->accept();
        return;
    }

    scrollLines(steps * 3);
    event->accept();
}

void TerminalItem::focusInEvent(QFocusEvent* event)
{
    QQuickItem::focusInEvent(event);
    syncBlinkTimer(/*resetPhase=*/true);
    if (_core)
        _core->focusIn();
}

void TerminalItem::focusOutEvent(QFocusEvent* event)
{
    clearLinkHover();
    QQuickItem::focusOutEvent(event);
    if (_blinkTimer && _blinkTimer->isActive())
        _blinkTimer->stop();
    if (!_cursorBlinkVisible) {
        _cursorBlinkVisible = true;
        if (_paintingActive)
            update();
    }
    if (_core)
        _core->focusOut();
}
