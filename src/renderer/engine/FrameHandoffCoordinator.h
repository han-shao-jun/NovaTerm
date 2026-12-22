/**
 * @file FrameHandoffCoordinator.h
 * @brief M2 NTQ-201/202 GUI ↔ Scene Graph 不可变帧交接、跳帧合并与回执状态机（§4.2.1）。
 *
 * 严格分离 GUI 线程状态与 SG 线程状态：
 * - FrameHandoffCoordinator 仅在 GUI 线程使用，维护至多 1 份在途帧与 1 份
 *   有界待处理变更集，生成不可变 SgFramePacket 交给 SG sync。
 * - SgRowStateTracker 仅在 SG 线程使用，校验增量基准（baseRevision/映射/锚点），
 *   增量或全量更新已应用行快照并产出 SgFrameReceipt 回执给 GUI。
 */
#pragma once

#include "core/terminal/ScreenBuffer.h"
#include "core/terminal/TerminalTypes.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace NovaTerm {

struct FrameIdentity
{
    std::string sessionId;
    uint64_t sessionGeneration{1};
    uint64_t viewportMappingRevision{1};
    uint64_t fontGeneration{1};
    uint64_t schemeGeneration{1};
    uint64_t nodeResourceGeneration{0};
    uint64_t frameSequence{0};
    uint64_t baseRevision{0};
    uint64_t targetRevision{0};
};

struct SgSelectionRange
{
    bool active{false};
    int startRow{0};
    int startCol{0};
    int endRow{0};
    int endCol{0};
};

/**
 * @brief GUI → SG 不可变帧数据包（SG 线程只读消费，绝不回读 TerminalCore）。
 */
struct SgFramePacket
{
    FrameIdentity identity;
    bool fullFrame{false};
    bool overlayOnly{false};
    int rows{0};
    int columns{0};
    int scrollOffset{0};
    LineId historyAnchor{0};
    u64 historyVersion{0};
    bool alternateScreen{false};
    CursorState cursor;
    SgSelectionRange selection;
    std::vector<bool> dirtyRows;
    std::vector<u64> rowRevisions;
    std::vector<u64> rowIdentities;
    std::vector<std::shared_ptr<const std::vector<Cell>>> rowCells;
};

/**
 * @brief SG → GUI 帧应用回执（独立于可丢弃的性能统计）。
 */
struct SgFrameReceipt
{
    FrameIdentity identity;
    uint64_t appliedRevision{0};
    LineId appliedHistoryAnchor{0};
    bool applied{false};
    bool needsFullRebuild{false};
    bool hasPendingGlyphs{false};
};

/**
 * @brief GUI 线程帧交接协调器（实现 §4.2.1 全部状态迁移）。
 */
class FrameHandoffCoordinator
{
public:
    using SnapshotProvider = std::function<RendererSnapshot(
        const std::vector<bool>& dirtyRows,
        int scrollLine,
        LineId anchorLine,
        isize anchorWrap,
        u64 rendererContentRevision,
        int expectedColumns)>;

    explicit FrameHandoffCoordinator(std::string sessionId = {});

    void setViewportGrid(int columns, int rows);
    void setFontGeneration(uint64_t gen);
    void setSchemeGeneration(uint64_t gen);
    void setNodeResourceGeneration(uint64_t gen);
    void setSelection(const SgSelectionRange& selection);

    void recordDamage(const DirtyRegion& region, u64 revision);
    void recordScroll(int scrollOffset, LineId anchorLine, isize anchorWrap);
    /**
     * @brief 采纳回执给出的首个可见历史行作为滚动锚点，不推进视口映射、不重建。
     *
     * 仅当当前锚点为 0（按偏移定位）或已被淘汰时调用：按偏移定位得到的视口
     * 与按该锚点定位得到的视口相同，因此可见内容不变。
     */
    void adoptScrollAnchor(LineId anchorLine);
    /**
     * @brief 锚点已锁定且整屏均为历史时，历史增长只需同步偏移（供锚点淘汰后的
     *        回退定位使用）；可见内容不变，不推进视口映射、不重建。
     */
    void rebaseScrollOffset(int scrollOffset);
    void recordOverlayChange();
    void recordGlyphReady(int row);
    void recordFullRebuild();

    /**
     * @brief 隐藏、节点销毁、重连或窗口重建时作废当前在途帧，
     *        恢复后直接全量重建，不等待旧回执。
     */
    void invalidateInFlight(bool bumpSessionGeneration = false);

    [[nodiscard]] bool hasPendingChanges() const noexcept;
    [[nodiscard]] bool hasInFlightFrame() const noexcept { return _inFlight.has_value(); }

    /**
     * @brief 基于累计变更集获取一致快照并切出不可变 SgFramePacket。
     * @return 无变更或 historyPending 时返回 nullptr。
     */
    [[nodiscard]] std::shared_ptr<const SgFramePacket> prepareFramePacket(
        const SnapshotProvider& provider);

    /**
     * @brief 处理 SG 回执；拒绝过期/不匹配身份的回执。
     * @return true 表示仍有待处理变更或需要全量重建，调用方应调度下一帧。
     */
    bool acknowledgeReceipt(const SgFrameReceipt& receipt);

    [[nodiscard]] uint64_t sessionGeneration() const noexcept { return _sessionGeneration; }
    [[nodiscard]] uint64_t viewportMappingRevision() const noexcept { return _viewportMappingRevision; }
    [[nodiscard]] uint64_t baseRevision() const noexcept { return _baseRevision; }
    [[nodiscard]] uint64_t completedViewportRevision() const noexcept { return _completedViewportRevision; }
    [[nodiscard]] int completedScrollOffset() const noexcept { return _completedScrollOffset; }
    [[nodiscard]] LineId completedHistoryAnchor() const noexcept { return _completedHistoryAnchor; }
    [[nodiscard]] uint64_t revisionRecoveredRows() const noexcept { return _revisionRecoveredRows; }
    [[nodiscard]] uint64_t historyPendingFrames() const noexcept { return _historyPendingFrames; }
    [[nodiscard]] uint64_t staleReceiptsDropped() const noexcept { return _staleReceiptsDropped; }

private:
    struct PendingChanges
    {
        bool fullRebuild{true};
        bool overlayDirty{true};
        std::vector<bool> dirtyRows;
        u64 maxDamageRevision{0};

        void reset(int rows);
        [[nodiscard]] bool anyDirtyRow() const noexcept;
    };

    std::string _sessionId;
    uint64_t _sessionGeneration{1};
    uint64_t _viewportMappingRevision{1};
    uint64_t _fontGeneration{1};
    uint64_t _schemeGeneration{1};
    uint64_t _nodeResourceGeneration{0};
    uint64_t _frameSequence{0};

    int _columns{80};
    int _rows{24};
    int _scrollOffset{0};
    LineId _scrollAnchorLine{0};
    isize _scrollAnchorWrap{0};
    SgSelectionRange _selection;

    uint64_t _baseRevision{0};
    bool _hasEstablishedBase{false};
    LineId _contentHistoryAnchor{0};
    uint64_t _contentViewportRevision{0};
    std::vector<u64> _knownRowIdentities;

    PendingChanges _pending;
    std::optional<FrameIdentity> _inFlight;
    std::vector<u64> _inFlightRowIdentities;
    std::vector<bool> _inFlightDirtyRows;
    bool _inFlightFullFrame{false};
    bool _inFlightOverlayOnly{false};
    LineId _inFlightHistoryAnchor{0};
    int _inFlightScrollOffset{0};

    uint64_t _completedViewportRevision{0};
    int _completedScrollOffset{-1};
    LineId _completedHistoryAnchor{0};
    uint64_t _revisionRecoveredRows{0};
    uint64_t _historyPendingFrames{0};
    uint64_t _staleReceiptsDropped{0};
};

/**
 * @brief SG 线程行状态跟踪器：维护已应用行基准并校验增量包。
 */
class SgRowStateTracker
{
public:
    void reset(uint64_t nodeResourceGeneration);

    [[nodiscard]] SgFrameReceipt applyPacket(const SgFramePacket& packet,
                                             bool hasPendingGlyphs = false);

    [[nodiscard]] int rows() const noexcept { return _rows; }
    [[nodiscard]] int columns() const noexcept { return _columns; }
    [[nodiscard]] uint64_t appliedRevision() const noexcept { return _appliedRevision; }
    [[nodiscard]] LineId appliedHistoryAnchor() const noexcept { return _appliedHistoryAnchor; }
    [[nodiscard]] const std::vector<std::shared_ptr<const std::vector<Cell>>>& appliedRows() const noexcept
    {
        return _appliedRows;
    }

private:
    uint64_t _nodeResourceGeneration{0};
    bool _hasBase{false};
    int _rows{0};
    int _columns{0};
    uint64_t _appliedRevision{0};
    LineId _appliedHistoryAnchor{0};
    std::vector<u64> _appliedRowIdentities;
    std::vector<std::shared_ptr<const std::vector<Cell>>> _appliedRows;
};

} // namespace NovaTerm
