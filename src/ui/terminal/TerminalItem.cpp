#include "TerminalItem.h"

#include "core/terminal/TerminalCore.h"
#include "renderer/RenderScheduler.h"
#include "renderer/TerminalLinkDetector.h"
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
    if (window())
        followWindow(window());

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
        if (isVisible())
            update();
    });

    _blinkTimer = new QTimer(this);
    _blinkTimer->setInterval(CursorBlinkIntervalMs);
    connect(_blinkTimer, &QTimer::timeout, this, [this]() {
        if (!hasActiveFocus()) {
            _blinkTimer->stop();
            return;
        }
        _cursorBlinkVisible = !_cursorBlinkVisible;
        _handoff.recordOverlayChange();
        update();
    });
}

TerminalItem::~TerminalItem() = default;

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

    _core = core;
    _scrollOffset = 0;
    _scrollAnchorLine = 0;
    _handoff.recordScroll(0, 0, 0);
    invalidateLinkHoverCache();
    clearSearch();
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
                _cursorBlinkVisible = true;
                _handoff.recordOverlayChange();
                requestScheduledFrame();
                // 输入法候选框跟随光标。
                updateInputMethod(Qt::ImCursorRectangle);
            }));
        _coreConnections.push_back(connect(
            _core, &TerminalCore::scrollbackChanged, this, [this]() {
                const int previousMaximum = _maximumScrollOffset;
                refreshMaximumScrollOffset();
                if (_scrollOffset > 0) {
                    // 回看时保持停在原内容：历史增长多少行，偏移就增加多少行。
                    const int grown = std::max(0, _maximumScrollOffset - previousMaximum);
                    const int previousOffset = _scrollOffset;
                    const int nextOffset = std::clamp(previousOffset + grown, 0, _maximumScrollOffset);
                    if (nextOffset != previousOffset) {
                        _scrollOffset = nextOffset;
                        invalidateLinkHoverCache();
                        if (_scrollAnchorLine != 0 && previousOffset >= _gridRows && nextOffset >= _gridRows) {
                            // 锚点已锁定且整屏均为历史：可见内容不变，无需重建。
                            _handoff.rebaseScrollOffset(nextOffset);
                        } else {
                            _handoff.recordScroll(nextOffset, _scrollAnchorLine, 0);
                            requestScheduledFrame();
                        }
                    }
                }
                emitScrollStateIfChanged();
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
                refreshMaximumScrollOffset();
                emitScrollStateIfChanged();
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
    refreshMaximumScrollOffset();
    emitScrollStateIfChanged();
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
    if (target)
        _screenChanged = connect(target, &QWindow::screenChanged, this, &TerminalItem::followScreen);
    followScreen(target ? target->screen() : nullptr);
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
    _maximumScrollOffset = (!_core || _core->isAlternateScreen())
        ? 0 : std::max(0, _core->scrollbackLineCount());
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
    refreshMaximumScrollOffset();
    const int clamped = std::clamp(line, 0, _maximumScrollOffset);
    if (_scrollOffset == clamped) {
        emitScrollStateIfChanged();
        return;
    }
    _scrollOffset = clamped;
    // 新位置首帧按偏移定位，回执确认后锁定首个可见历史行作为锚点。
    _scrollAnchorLine = 0;
    _handoff.recordScroll(_scrollOffset, 0, 0);
    invalidateLinkHoverCache();
    emitScrollStateIfChanged();
    requestScheduledFrame();
}

void TerminalItem::scrollLines(int delta)
{
    scrollToLine(_scrollOffset + delta);
}

void TerminalItem::scrollToTop()
{
    refreshMaximumScrollOffset();
    scrollToLine(_maximumScrollOffset);
}

void TerminalItem::scrollToBottom()
{
    scrollToLine(0);
}

void TerminalItem::clearSelection()
{
    if (!_selection.active)
        return;
    _selection.active = false;
    _handoff.setSelection(_selection);
    update();
}

QString TerminalItem::extractSelectedText() const
{
    if (!_core || !_selection.active)
        return {};

    int r0 = _selection.startRow;
    int c0 = _selection.startCol;
    int r1 = _selection.endRow;
    int c1 = _selection.endCol;
    if (r0 > r1 || (r0 == r1 && c0 > c1)) {
        std::swap(r0, r1);
        std::swap(c0, c1);
    }

    const auto [cols, rows] = _core->screenSize();
    std::vector<bool> dirty(static_cast<std::size_t>(std::max(1, rows)), true);
    const auto snap = _core->rendererSnapshot(dirty, _scrollOffset, _scrollAnchorLine, 0, 0, cols);

    QString out;
    for (int r = std::max(0, r0); r <= std::min(snap.rows - 1, r1); ++r) {
        if (r > r0)
            out.append(u'\n');
        const int startC = (r == r0) ? std::max(0, c0) : 0;
        const int endC = (r == r1) ? std::min(snap.columns - 1, c1) : (snap.columns - 1);
        QString line;
        for (int c = startC; c <= endC; ++c) {
            const NovaTerm::Cell* cell = snap.cellAt(r, c);
            if (!cell || cell->isWideContinuation())
                continue;
            if (cell->chars[0] == 0) {
                line.append(u' ');
            } else {
                for (int k = 0; k < NovaTerm::MaxCharsPerCell && cell->chars[static_cast<std::size_t>(k)] != 0; ++k)
                    line.append(QChar::fromUcs4(cell->chars[static_cast<std::size_t>(k)]));
            }
        }
        while (line.endsWith(u' '))
            line.chop(1);
        out.append(line);
    }
    return out;
}

void TerminalItem::copySelection()
{
    const QString text = extractSelectedText();
    if (!text.isEmpty() && QGuiApplication::clipboard())
        QGuiApplication::clipboard()->setText(text);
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
    _selection = {true, 0, 0, std::max(0, _gridRows - 1), std::max(0, _gridColumns - 1)};
    _handoff.setSelection(_selection);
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
    const int scrollbackCount = _core->scrollbackLineCount();
    const int docRow = scrollbackCount - _scrollOffset + cell.y();
    if (docRow < 0)
        return {};

    NovaTerm::TerminalLinkDetector detector(QPoint(cell.x(), docRow));
    if (docRow < scrollbackCount) {
        for (int c = 0; c < _gridColumns; ++c) {
            NovaTerm::Cell cellData;
            if (_core->getScrollbackCell(docRow, c, cellData))
                detector.append(cellData, docRow, c);
        }
    } else {
        const int screenRow = docRow - scrollbackCount;
        std::vector<bool> dirty(static_cast<size_t>(_gridRows), false);
        if (screenRow >= 0 && screenRow < _gridRows)
            dirty[static_cast<size_t>(screenRow)] = true;
        const auto snap = _core->rendererSnapshot(dirty, 0, -1, 0, 0, _gridColumns);
        if (screenRow >= 0 && screenRow < static_cast<int>(snap.visibleRows.size())
            && snap.visibleRows[static_cast<size_t>(screenRow)]) {
            const auto& rowCells = *snap.visibleRows[static_cast<size_t>(screenRow)];
            for (int c = 0; c < static_cast<int>(rowCells.size()); ++c)
                detector.append(rowCells[static_cast<size_t>(c)], docRow, c);
        }
    }
    const auto resolved = detector.resolve();
    return resolved.address;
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
    _searchQuery = query;
    _searchCaseSensitive = caseSensitive;
    if (_core && !query.isEmpty())
        _searchDebounce->start();
    emit searchStateChanged();
}

void TerminalItem::findTextNow(const QString& query, bool caseSensitive)
{
    findText(query, caseSensitive);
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
        if (_historyMatchCount > 0 || batch.completed) {
            _searchJumpPending = false;
            jumpToSearchMatch(0);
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
    const SearchHit& hit = _searchMatches.at(matchIndex);

    int docLine = hit.docLine;
    int startCol = hit.startCol;
    int endCol = hit.endCol;
    int wrapRows = 0;
    if (hit.lineId != 0) {
        // 历史命中按行 ID 换算当前行号；已淘汰的命中跳过。
        const auto history = _core->scrollbackSnapshot();
        const NovaTerm::isize row = history.rowForLineId(hit.lineId);
        if (row < 0)
            return false;
        docLine = static_cast<int>(row);
        // 逻辑行按列宽折行显示：命中所在的折行行号叠加到视口行。
        const int cols = std::max(1, _gridColumns);
        wrapRows = startCol / cols;
        startCol %= cols;
        endCol = std::max(startCol, endCol - wrapRows * cols);
    }

    _searchCurrentIndex = matchIndex;
    const int scrollbackCount = _core->scrollbackLineCount();
    refreshMaximumScrollOffset();

    // 计算滚动偏移使命中行位于视口中间区域。
    const int targetTopDoc = std::clamp(docLine - _gridRows / 2, 0, scrollbackCount);
    const int desiredOffset = std::clamp(scrollbackCount - targetTopDoc, 0, _maximumScrollOffset);
    scrollToLine(desiredOffset);

    const int viewportRow = docLine - (scrollbackCount - _scrollOffset) + wrapRows;
    if (viewportRow >= 0 && viewportRow < _gridRows) {
        const int lastCol = std::max(0, _gridColumns - 1);
        const int endRow = std::min(_gridRows - 1, viewportRow + endCol / std::max(1, _gridColumns));
        _selection = {true, viewportRow, std::min(startCol, lastCol), endRow,
                      std::min(endCol % std::max(1, _gridColumns), lastCol)};
        _handoff.setSelection(_selection);
        update();
    }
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
    if (!isVisible())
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
    if (change == ItemVisibleHasChanged) {
        if (_scheduler)
            _scheduler->setEnabled(value.boolValue);
        if (!value.boolValue) {
            _handoff.invalidateInFlight(/*bumpSessionGeneration=*/false);
            if (_blinkTimer)
                _blinkTimer->stop();
        } else {
            _handoff.recordFullRebuild();
            requestScheduledFrame();
        }
    }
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

    // 文件传输激活期间阻断远端键盘输入，仅保留本地查找、菜单、复制与回看导航。
    if (isInputBlocked()) {
        if (event->matches(QKeySequence::Find)) {
            emit findRequested();
        } else if (event->key() == Qt::Key_Menu
                   || (event->key() == Qt::Key_F10 && mods == Qt::ShiftModifier)) {
            const qreal cx = width() * 0.5;
            const qreal cy = height() * 0.5;
            emit contextMenuRequested(cx, cy, linkAt(cx, cy));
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

    // 正常终端模式同步支持本地右键菜单键与 Shift+PageUp/PageDown/Home/End 回看导航
    // （Shift+F10 仍仅在文件传输阻塞期间拦截，避免影响少数 TUI）。
    if (event->key() == Qt::Key_Menu && mods == Qt::NoModifier) {
        const qreal cx = width() * 0.5;
        const qreal cy = height() * 0.5;
        emit contextMenuRequested(cx, cy, linkAt(cx, cy));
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
    }

    _cursorBlinkVisible = true;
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

    if (_preeditText != event->preeditString()) {
        _preeditText = event->preeditString();
        emit preeditTextChanged();
    }

    if (!event->commitString().isEmpty() && _core && !isInputBlocked()) {
        clearSelection();
        if (_scrollOffset > 0)
            scrollToBottom();
        _core->processTextInput(event->commitString(), Qt::NoModifier);
    }
    updateInputMethod(Qt::ImCursorRectangle);
    event->accept();
}

QVariant TerminalItem::inputMethodQuery(Qt::InputMethodQuery query) const
{
    if (query == Qt::ImCursorRectangle && _core) {
        const auto pos = _core->cursorPosition();
        // 回看时屏幕内容整体下移 _scrollOffset 行。
        return QRectF(pos.col * _cellWidth, (pos.row + _scrollOffset) * _cellHeight, _cellWidth, _cellHeight);
    }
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

void TerminalItem::mousePressEvent(QMouseEvent* event)
{
    forceActiveFocus(Qt::MouseFocusReason);
    if (!event)
        return;

    if (event->button() == Qt::MiddleButton) {
        pasteFromClipboard();
        event->accept();
        return;
    }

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
        _activeGestureIsVtMouse = true;
        _core->processMousePress(event, cell.y(), cell.x());
        event->accept();
        return;
    }

    if (event->button() == Qt::LeftButton) {
        _activeGestureIsVtMouse = false;
        _selecting = true;
        _selection = {true, cell.y(), cell.x(), cell.y(), cell.x()};
        _handoff.setSelection(_selection);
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
    if (_activeGestureIsVtMouse && _core && !isInputBlocked()) {
        _core->processMouseMove(event, cell.y(), cell.x());
        event->accept();
        return;
    }
    if (_selecting) {
        _selection.endRow = cell.y();
        _selection.endCol = cell.x();
        _handoff.setSelection(_selection);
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
    if (event->button() == Qt::MiddleButton && !_activeGestureIsVtMouse) {
        event->accept();
        return;
    }
    const QPoint cell = itemPosToCell(event->position());
    if (_activeGestureIsVtMouse) {
        _activeGestureIsVtMouse = false;
        if (_core && !isInputBlocked())
            _core->processMouseRelease(event, cell.y(), cell.x());
        event->accept();
        return;
    }
    if (_selecting && event->button() == Qt::LeftButton) {
        _selecting = false;
        _selection.endRow = cell.y();
        _selection.endCol = cell.x();
        if (_selection.startRow == _selection.endRow && _selection.startCol == _selection.endCol)
            _selection.active = false;
        _handoff.setSelection(_selection);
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
    _linkHoverCell = cell;
    _linkHoverCacheValid = true;
    if (_hoveredLink != url) {
        _hoveredLink = url;
        setCursor(_hoveredLink.isEmpty() ? Qt::IBeamCursor : Qt::PointingHandCursor);
        emit hoveredLinkChanged();
    }
}

void TerminalItem::hoverMoveEvent(QHoverEvent* event)
{
    if (!event)
        return;
    _pointerInside = true;
    _lastPointerPos = event->position();
    updateLinkHover(_lastPointerPos, QGuiApplication::keyboardModifiers());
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
    _cursorBlinkVisible = true;
    if (_blinkTimer && !_blinkTimer->isActive())
        _blinkTimer->start();
    if (_core)
        _core->focusIn();
    _handoff.recordOverlayChange();
    update();
}

void TerminalItem::focusOutEvent(QFocusEvent* event)
{
    clearLinkHover();
    QQuickItem::focusOutEvent(event);
    if (_blinkTimer)
        _blinkTimer->stop();
    _cursorBlinkVisible = true;
    if (_core)
        _core->focusOut();
    _handoff.recordOverlayChange();
    update();
}
