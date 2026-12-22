#include "FrameHandoffCoordinator.h"

#include <algorithm>

namespace NovaTerm {

void FrameHandoffCoordinator::PendingChanges::reset(int rows)
{
    fullRebuild = false;
    overlayDirty = false;
    dirtyRows.assign(static_cast<std::size_t>(std::max(0, rows)), false);
    maxDamageRevision = 0;
}

bool FrameHandoffCoordinator::PendingChanges::anyDirtyRow() const noexcept
{
    return std::any_of(dirtyRows.cbegin(), dirtyRows.cend(), [](bool d) { return d; });
}

FrameHandoffCoordinator::FrameHandoffCoordinator(std::string sessionId)
    : _sessionId(std::move(sessionId))
{
    _pending.dirtyRows.assign(static_cast<std::size_t>(_rows), true);
    _pending.fullRebuild = true;
    _pending.overlayDirty = true;
    _knownRowIdentities.assign(static_cast<std::size_t>(_rows), 0);
}

void FrameHandoffCoordinator::setViewportGrid(int columns, int rows)
{
    const int safeCols = std::max(1, columns);
    const int safeRows = std::max(1, rows);
    if (_columns == safeCols && _rows == safeRows)
        return;
    _columns = safeCols;
    _rows = safeRows;
    ++_viewportMappingRevision;
    _pending.dirtyRows.assign(static_cast<std::size_t>(_rows), true);
    _pending.fullRebuild = true;
    _pending.overlayDirty = true;
    _knownRowIdentities.assign(static_cast<std::size_t>(_rows), 0);
}

void FrameHandoffCoordinator::setFontGeneration(uint64_t gen)
{
    if (_fontGeneration == gen)
        return;
    _fontGeneration = gen;
    recordFullRebuild();
}

void FrameHandoffCoordinator::setSchemeGeneration(uint64_t gen)
{
    if (_schemeGeneration == gen)
        return;
    _schemeGeneration = gen;
    recordFullRebuild();
}

void FrameHandoffCoordinator::setNodeResourceGeneration(uint64_t gen)
{
    if (_nodeResourceGeneration == gen)
        return;
    _nodeResourceGeneration = gen;
    _hasEstablishedBase = false;
    recordFullRebuild();
}

void FrameHandoffCoordinator::setSelection(const SgSelectionRange& selection)
{
    if (_selection.active == selection.active
        && _selection.startRow == selection.startRow
        && _selection.startCol == selection.startCol
        && _selection.endRow == selection.endRow
        && _selection.endCol == selection.endCol) {
        return;
    }
    _selection = selection;
    recordOverlayChange();
}

void FrameHandoffCoordinator::recordDamage(const DirtyRegion& region, u64 revision)
{
    if (_pending.dirtyRows.size() != static_cast<std::size_t>(_rows))
        _pending.dirtyRows.assign(static_cast<std::size_t>(_rows), _pending.fullRebuild);

    const int start = std::clamp(region.startRow, 0, _rows);
    const int end = std::clamp(region.endRow, 0, _rows);
    for (int r = start; r < end; ++r)
        _pending.dirtyRows[static_cast<std::size_t>(r)] = true;
    _pending.maxDamageRevision = std::max(_pending.maxDamageRevision, revision);
}

void FrameHandoffCoordinator::recordScroll(int scrollOffset, LineId anchorLine, isize anchorWrap)
{
    if (_scrollOffset == scrollOffset
        && _scrollAnchorLine == anchorLine
        && _scrollAnchorWrap == anchorWrap) {
        return;
    }
    _scrollOffset = std::max(0, scrollOffset);
    _scrollAnchorLine = anchorLine;
    _scrollAnchorWrap = anchorWrap;
    ++_viewportMappingRevision;
    _pending.fullRebuild = true;
    _pending.overlayDirty = true;
    _pending.dirtyRows.assign(static_cast<std::size_t>(_rows), true);
}

void FrameHandoffCoordinator::adoptScrollAnchor(LineId anchorLine)
{
    if (_scrollOffset <= 0)
        return;
    _scrollAnchorLine = anchorLine;
    _scrollAnchorWrap = 0;
}

void FrameHandoffCoordinator::rebaseScrollOffset(int scrollOffset)
{
    _scrollOffset = std::max(0, scrollOffset);
}

void FrameHandoffCoordinator::recordOverlayChange()
{
    _pending.overlayDirty = true;
}

void FrameHandoffCoordinator::recordGlyphReady(int row)
{
    if (row >= 0 && row < _rows) {
        if (_pending.dirtyRows.size() != static_cast<std::size_t>(_rows))
            _pending.dirtyRows.assign(static_cast<std::size_t>(_rows), _pending.fullRebuild);
        _pending.dirtyRows[static_cast<std::size_t>(row)] = true;
    } else {
        recordFullRebuild();
    }
}

void FrameHandoffCoordinator::recordFullRebuild()
{
    _pending.fullRebuild = true;
    _pending.overlayDirty = true;
    _pending.dirtyRows.assign(static_cast<std::size_t>(_rows), true);
}

void FrameHandoffCoordinator::invalidateInFlight(bool bumpSessionGeneration)
{
    _inFlight.reset();
    _inFlightRowIdentities.clear();
    _inFlightDirtyRows.clear();
    _inFlightFullFrame = false;
    _inFlightOverlayOnly = false;
    _hasEstablishedBase = false;
    if (bumpSessionGeneration) {
        ++_sessionGeneration;
        _baseRevision = 0;
        _contentHistoryAnchor = 0;
        _contentViewportRevision = 0;
    }
    recordFullRebuild();
}

bool FrameHandoffCoordinator::hasPendingChanges() const noexcept
{
    return _pending.fullRebuild || _pending.overlayDirty || _pending.anyDirtyRow();
}

std::shared_ptr<const SgFramePacket> FrameHandoffCoordinator::prepareFramePacket(
    const SnapshotProvider& provider)
{
    if (!provider || !hasPendingChanges())
        return nullptr;

    // 切分当前待处理集合：等待期间到达的新变更继续写入新的 _pending，绝不丢失。
    bool fullFrame = _pending.fullRebuild || !_hasEstablishedBase;
    const bool overlayDirty = _pending.overlayDirty;
    std::vector<bool> dirtyRows = _pending.dirtyRows;
    if (dirtyRows.size() != static_cast<std::size_t>(_rows))
        dirtyRows.assign(static_cast<std::size_t>(_rows), fullFrame);
    if (fullFrame)
        std::fill(dirtyRows.begin(), dirtyRows.end(), true);

    const u64 requestedDamageRevision = std::max(_pending.maxDamageRevision, _baseRevision);
    bool anyContentDirty = fullFrame || _pending.anyDirtyRow();
    _pending.reset(_rows);

    RendererSnapshot screen;
    const auto readSnapshot = [&]() {
        screen = provider(dirtyRows, _scrollOffset, _scrollAnchorLine, _scrollAnchorWrap,
                          _baseRevision, _columns);
        if (!screen.historyPending)
            return true;
        // 历史尚未就绪：保留重绘需求，待 historyDataReady 通知后重试。
        ++_historyPendingFrames;
        recordFullRebuild();
        return false;
    };
    if (!readSnapshot())
        return nullptr;

    bool needFullSnapshot = screen.rows != _rows || screen.columns != _columns
        || (!fullFrame && _contentViewportRevision == _viewportMappingRevision
            && screen.historyAnchor != _contentHistoryAnchor);

    // 快照版本领先于已收到的 damage（含 overlayOnly 期间并发到达的新内容）：
    // 按逐行 revision 与内容身份补行，避免光标抢跑正文或跳过未绘行的 revision。
    if (!fullFrame && !needFullSnapshot && screen.revision > requestedDamageRevision) {
        uint64_t recovered = 0;
        for (int r = 0; r < _rows; ++r) {
            const auto idx = static_cast<std::size_t>(r);
            const u64 rowRev = idx < screen.visibleRowRevisions.size()
                ? screen.visibleRowRevisions[idx] : screen.revision;
            const u64 rowId = idx < screen.visibleRowIdentities.size()
                ? screen.visibleRowIdentities[idx] : 0;
            const u64 knownId = idx < _knownRowIdentities.size()
                ? _knownRowIdentities[idx] : 0;
            if (rowRev <= requestedDamageRevision || (rowId != 0 && rowId == knownId))
                continue;
            if (!dirtyRows[idx])
                ++recovered;
            dirtyRows[idx] = true;
        }
        if (recovered > 0) {
            anyContentDirty = true;
            _revisionRecoveredRows += recovered;
            const auto revision = screen.revision;
            const auto anchor = screen.historyAnchor;
            if (!readSnapshot())
                return nullptr;
            // 补行期间模型又推进时，旧脏行集合已不可靠。只再取一次全帧，避免持续输出下反复追赶。
            needFullSnapshot = screen.revision != revision || screen.historyAnchor != anchor
                || screen.rows != _rows || screen.columns != _columns;
        }
    }

    if (needFullSnapshot) {
        dirtyRows.assign(static_cast<std::size_t>(std::max(1, screen.rows)), true);
        if (!readSnapshot())
            return nullptr;
        fullFrame = true;
        anyContentDirty = true;
        _rows = std::max(1, screen.rows);
        _columns = std::max(1, screen.columns);
        dirtyRows.resize(static_cast<std::size_t>(_rows), true);
    }

    auto packet = std::make_shared<SgFramePacket>();
    ++_frameSequence;
    packet->identity.sessionId = _sessionId;
    packet->identity.sessionGeneration = _sessionGeneration;
    packet->identity.viewportMappingRevision = _viewportMappingRevision;
    packet->identity.fontGeneration = _fontGeneration;
    packet->identity.schemeGeneration = _schemeGeneration;
    packet->identity.nodeResourceGeneration = _nodeResourceGeneration;
    packet->identity.frameSequence = _frameSequence;
    packet->identity.baseRevision = _baseRevision;
    packet->identity.targetRevision = screen.revision;

    packet->fullFrame = fullFrame;
    packet->overlayOnly = !anyContentDirty && overlayDirty;
    packet->rows = screen.rows;
    packet->columns = screen.columns;
    packet->scrollOffset = _scrollOffset;
    packet->historyAnchor = screen.historyAnchor;
    packet->historyVersion = screen.historyVersion;
    packet->alternateScreen = screen.alternateScreen;
    packet->cursor = screen.cursor;
    packet->selection = _selection;
    packet->dirtyRows = std::move(dirtyRows);
    packet->rowRevisions = screen.visibleRowRevisions;
    packet->rowIdentities = screen.visibleRowIdentities;
    packet->rowCells = screen.visibleRows;

    _inFlight = packet->identity;
    _inFlightRowIdentities = packet->rowIdentities;
    _inFlightDirtyRows = packet->dirtyRows;
    _inFlightFullFrame = packet->fullFrame;
    _inFlightOverlayOnly = packet->overlayOnly;
    _inFlightHistoryAnchor = packet->historyAnchor;
    _inFlightScrollOffset = _scrollOffset;
    return packet;
}

bool FrameHandoffCoordinator::acknowledgeReceipt(const SgFrameReceipt& receipt)
{
    if (!_inFlight.has_value()) {
        ++_staleReceiptsDropped;
        return hasPendingChanges();
    }

    const FrameIdentity& expected = *_inFlight;
    const bool identityMatches =
        receipt.identity.sessionId == expected.sessionId
        && receipt.identity.sessionGeneration == expected.sessionGeneration
        && receipt.identity.frameSequence == expected.frameSequence;
    if (!identityMatches) {
        ++_staleReceiptsDropped;
        return hasPendingChanges();
    }

    const auto viewportRevision = expected.viewportMappingRevision;
    _inFlight.reset();

    if (receipt.needsFullRebuild || !receipt.applied) {
        _hasEstablishedBase = false;
        recordFullRebuild();
        return true;
    }

    _baseRevision = receipt.appliedRevision;
    _hasEstablishedBase = true;
    _contentHistoryAnchor = receipt.appliedHistoryAnchor;
    _contentViewportRevision = viewportRevision;
    if (_inFlightFullFrame) {
        _knownRowIdentities = _inFlightRowIdentities;
    } else if (!_inFlightOverlayOnly && !_inFlightRowIdentities.empty()) {
        if (_knownRowIdentities.size() != _inFlightRowIdentities.size())
            _knownRowIdentities.resize(_inFlightRowIdentities.size(), 0);
        const std::size_t limit = std::min(_inFlightDirtyRows.size(), _inFlightRowIdentities.size());
        for (std::size_t r = 0; r < limit; ++r) {
            if (_inFlightDirtyRows[r])
                _knownRowIdentities[r] = _inFlightRowIdentities[r];
        }
    }

    if (!receipt.hasPendingGlyphs
        && viewportRevision == _viewportMappingRevision
        && receipt.appliedHistoryAnchor == _contentHistoryAnchor) {
        _completedViewportRevision = _viewportMappingRevision;
        _completedScrollOffset = _inFlightScrollOffset;
        _completedHistoryAnchor = _contentHistoryAnchor;
    }

    return hasPendingChanges();
}

// ── SgRowStateTracker ────────────────────────────────────────────────

void SgRowStateTracker::reset(uint64_t nodeResourceGeneration)
{
    _nodeResourceGeneration = nodeResourceGeneration;
    _hasBase = false;
    _rows = 0;
    _columns = 0;
    _appliedRevision = 0;
    _appliedHistoryAnchor = 0;
    _appliedRowIdentities.clear();
    _appliedRows.clear();
}

SgFrameReceipt SgRowStateTracker::applyPacket(const SgFramePacket& packet,
                                              bool hasPendingGlyphs)
{
    SgFrameReceipt receipt;
    receipt.identity = packet.identity;
    receipt.identity.nodeResourceGeneration = _nodeResourceGeneration;
    receipt.hasPendingGlyphs = hasPendingGlyphs;

    if (!packet.fullFrame) {
        const bool baseMatches = _hasBase
            && packet.identity.baseRevision == _appliedRevision
            && packet.rows == _rows
            && packet.columns == _columns
            && packet.historyAnchor == _appliedHistoryAnchor;
        if (!baseMatches) {
            receipt.applied = false;
            receipt.needsFullRebuild = true;
            return receipt;
        }
    } else {
        _rows = packet.rows;
        _columns = packet.columns;
        _appliedRows.assign(static_cast<std::size_t>(std::max(0, _rows)), nullptr);
        _appliedRowIdentities.assign(static_cast<std::size_t>(std::max(0, _rows)), 0);
        _hasBase = true;
    }

    for (int r = 0; r < _rows; ++r) {
        const auto idx = static_cast<std::size_t>(r);
        const bool isDirty = packet.fullFrame
            || (!packet.overlayOnly && idx < packet.dirtyRows.size() && packet.dirtyRows[idx]);
        if (isDirty) {
            if (idx < packet.rowCells.size() && packet.rowCells[idx])
                _appliedRows[idx] = packet.rowCells[idx];
            if (idx < packet.rowIdentities.size())
                _appliedRowIdentities[idx] = packet.rowIdentities[idx];
        }
    }

    _appliedRevision = packet.identity.targetRevision;
    _appliedHistoryAnchor = packet.historyAnchor;

    receipt.applied = true;
    receipt.needsFullRebuild = false;
    receipt.appliedRevision = _appliedRevision;
    receipt.appliedHistoryAnchor = _appliedHistoryAnchor;
    return receipt;
}

} // namespace NovaTerm
