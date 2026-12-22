#include "renderer/engine/FrameHandoffCoordinator.h"

#include <QTest>
#include <memory>
#include <vector>

using namespace NovaTerm;

namespace {

struct FakeModel
{
    int rows{6};
    int columns{16};
    u64 revision{99};
    LineId historyAnchor{0};
    bool historyPending{false};
    std::vector<u64> rowRevs;
    std::vector<u64> rowIds;
    std::vector<std::shared_ptr<std::vector<Cell>>> grid;
    mutable int lastScrollLine{-1};
    mutable LineId lastAnchorLine{0};

    FakeModel()
    {
        rowRevs.assign(static_cast<std::size_t>(rows), revision);
        rowIds.resize(static_cast<std::size_t>(rows));
        grid.resize(static_cast<std::size_t>(rows));
        for (int r = 0; r < rows; ++r) {
            auto row = std::make_shared<std::vector<Cell>>(static_cast<std::size_t>(columns));
            (*row)[0].chars[0] = static_cast<uint32_t>('A' + r);
            (*row)[0].width = 1;
            grid[static_cast<std::size_t>(r)] = row;
            rowIds[static_cast<std::size_t>(r)] = static_cast<u64>(1000 + r);
        }
    }

    void mutateRow(int r, char ch, u64 newRev)
    {
        revision = newRev;
        auto row = std::make_shared<std::vector<Cell>>(static_cast<std::size_t>(columns));
        (*row)[0].chars[0] = static_cast<uint32_t>(ch);
        (*row)[0].width = 1;
        grid[static_cast<std::size_t>(r)] = row;
        rowRevs[static_cast<std::size_t>(r)] = newRev;
        rowIds[static_cast<std::size_t>(r)] = newRev * 100 + static_cast<u64>(r);
    }

    RendererSnapshot snapshot(const std::vector<bool>& dirtyRows,
                              int scrollLine,
                              LineId anchorLine,
                              isize /*anchorWrap*/,
                              u64 /*rendererContentRevision*/,
                              int /*expectedColumns*/) const
    {
        lastScrollLine = scrollLine;
        lastAnchorLine = anchorLine;
        RendererSnapshot snap;
        snap.rows = rows;
        snap.columns = columns;
        snap.revision = revision;
        snap.historyAnchor = historyAnchor;
        snap.historyPending = historyPending;
        snap.visibleRowRevisions = rowRevs;
        snap.visibleRowIdentities = rowIds;
        snap.visibleRows.resize(static_cast<std::size_t>(rows));
        for (int r = 0; r < rows; ++r) {
            const auto idx = static_cast<std::size_t>(r);
            if (idx < dirtyRows.size() && dirtyRows[idx])
                snap.visibleRows[idx] = grid[idx];
        }
        return snap;
    }

    FrameHandoffCoordinator::SnapshotProvider provider() const
    {
        return [this](const std::vector<bool>& d, int s, LineId a, isize w, u64 r, int c) {
            return snapshot(d, s, a, w, r, c);
        };
    }
};

char rowChar(const SgRowStateTracker& tracker, int r)
{
    const auto& rows = tracker.appliedRows();
    if (r < 0 || static_cast<std::size_t>(r) >= rows.size() || !rows[static_cast<std::size_t>(r)])
        return '\0';
    return static_cast<char>((*rows[static_cast<std::size_t>(r)])[0].chars[0]);
}

} // namespace

class FrameHandoffTests : public QObject
{
    Q_OBJECT

private slots:
    void skipFrames99To102MergesAllThreeRows()
    {
        FakeModel model;
        FrameHandoffCoordinator gui("sess-1");
        gui.setViewportGrid(model.columns, model.rows);
        SgRowStateTracker sg;
        sg.reset(1);
        gui.setNodeResourceGeneration(1);

        // 建立基准 rev 99。
        auto basePkt = gui.prepareFramePacket(model.provider());
        QVERIFY(basePkt != nullptr);
        QVERIFY(basePkt->fullFrame);
        QCOMPARE(basePkt->identity.targetRevision, 99ull);
        auto baseReceipt = sg.applyPacket(*basePkt);
        QVERIFY(baseReceipt.applied);
        QVERIFY(!gui.acknowledgeReceipt(baseReceipt));
        QCOMPARE(gui.baseRevision(), 99ull);
        QCOMPARE(gui.completedViewportRevision(), gui.viewportMappingRevision());

        // 100/101/102 分别修改第 1、2、3 行，跳过前两次显示。
        model.mutateRow(1, 'X', 100);
        gui.recordDamage({1, 2, 0, model.columns}, 100);
        model.mutateRow(2, 'Y', 101);
        gui.recordDamage({2, 3, 0, model.columns}, 101);
        model.mutateRow(3, 'Z', 102);
        gui.recordDamage({3, 4, 0, model.columns}, 102);

        auto pkt102 = gui.prepareFramePacket(model.provider());
        QVERIFY(pkt102 != nullptr);
        QVERIFY(!pkt102->fullFrame);
        QCOMPARE(pkt102->identity.baseRevision, 99ull);
        QCOMPARE(pkt102->identity.targetRevision, 102ull);

        auto r102 = sg.applyPacket(*pkt102);
        QVERIFY(r102.applied);
        QVERIFY(!gui.acknowledgeReceipt(r102));

        QCOMPARE(rowChar(sg, 0), 'A');
        QCOMPARE(rowChar(sg, 1), 'X');
        QCOMPARE(rowChar(sg, 2), 'Y');
        QCOMPARE(rowChar(sg, 3), 'Z');
        QCOMPARE(rowChar(sg, 4), 'E');
        QCOMPARE(gui.baseRevision(), 102ull);
    }

    void sameRowModifiedWhileFrameInFlight()
    {
        FakeModel model;
        FrameHandoffCoordinator gui("sess-2");
        gui.setViewportGrid(model.columns, model.rows);
        SgRowStateTracker sg;
        sg.reset(1);

        auto basePkt = gui.prepareFramePacket(model.provider());
        QVERIFY(basePkt != nullptr);
        gui.acknowledgeReceipt(sg.applyPacket(*basePkt));

        // 100 修改第 1 行为 '1' 并发出在途帧。
        model.mutateRow(1, '1', 100);
        gui.recordDamage({1, 2, 0, model.columns}, 100);
        auto pkt100 = gui.prepareFramePacket(model.provider());
        QVERIFY(pkt100 != nullptr);
        QVERIFY(gui.hasInFlightFrame());

        // 在途期间第 1 行再次被 101 修改为 '2'。
        model.mutateRow(1, '2', 101);
        gui.recordDamage({1, 2, 0, model.columns}, 101);
        QVERIFY(gui.hasPendingChanges());

        // 100 回执到达：必须返回 true 提示继续调度 101。
        auto r100 = sg.applyPacket(*pkt100);
        QVERIFY(gui.acknowledgeReceipt(r100));
        QCOMPARE(rowChar(sg, 1), '1');

        auto pkt101 = gui.prepareFramePacket(model.provider());
        QVERIFY(pkt101 != nullptr);
        QCOMPARE(pkt101->identity.baseRevision, 100ull);
        QCOMPARE(pkt101->identity.targetRevision, 101ull);
        QVERIFY(!gui.acknowledgeReceipt(sg.applyPacket(*pkt101)));
        QCOMPARE(rowChar(sg, 1), '2');
    }

    void baseMismatchTriggersFullRebuild()
    {
        FakeModel model;
        FrameHandoffCoordinator gui("sess-3");
        gui.setViewportGrid(model.columns, model.rows);
        SgRowStateTracker sg;
        sg.reset(1);

        auto basePkt = gui.prepareFramePacket(model.provider());
        gui.acknowledgeReceipt(sg.applyPacket(*basePkt));

        // 模拟 SG 节点丢失基准（例如设备重置）。
        sg.reset(2);

        model.mutateRow(2, 'M', 100);
        gui.recordDamage({2, 3, 0, model.columns}, 100);
        auto incPkt = gui.prepareFramePacket(model.provider());
        QVERIFY(incPkt != nullptr);
        QVERIFY(!incPkt->fullFrame);

        auto mismatchReceipt = sg.applyPacket(*incPkt);
        QVERIFY(!mismatchReceipt.applied);
        QVERIFY(mismatchReceipt.needsFullRebuild);

        // GUI 收到不匹配回执后必须自动请求全量重建，无需额外用户输入。
        QVERIFY(gui.acknowledgeReceipt(mismatchReceipt));
        auto rebuildPkt = gui.prepareFramePacket(model.provider());
        QVERIFY(rebuildPkt != nullptr);
        QVERIFY(rebuildPkt->fullFrame);
        QVERIFY(!gui.acknowledgeReceipt(sg.applyPacket(*rebuildPkt)));
        QCOMPARE(rowChar(sg, 2), 'M');
        QCOMPARE(rowChar(sg, 0), 'A');
    }

    void snapshotAheadOfDamageNotificationRecoversMissedRows()
    {
        FakeModel model;
        FrameHandoffCoordinator gui("sess-4");
        gui.setViewportGrid(model.columns, model.rows);
        SgRowStateTracker sg;
        sg.reset(1);

        gui.acknowledgeReceipt(sg.applyPacket(*gui.prepareFramePacket(model.provider())));

        // 仅通知了第 1 行 rev 100，但快照实际已到 rev 102 且第 4 行也发生变化。
        model.mutateRow(1, 'P', 100);
        gui.recordDamage({1, 2, 0, model.columns}, 100);
        model.mutateRow(4, 'Q', 102);

        auto pkt = gui.prepareFramePacket(model.provider());
        QVERIFY(pkt != nullptr);
        QVERIFY(gui.revisionRecoveredRows() >= 1);
        QVERIFY(!gui.acknowledgeReceipt(sg.applyPacket(*pkt)));
        QCOMPARE(rowChar(sg, 1), 'P');
        QCOMPARE(rowChar(sg, 4), 'Q');
    }

    void historyPendingAndAnchorEvictionAndStaleReceipt()
    {
        FakeModel model;
        FrameHandoffCoordinator gui("sess-5");
        gui.setViewportGrid(model.columns, model.rows);
        SgRowStateTracker sg;
        sg.reset(1);

        gui.acknowledgeReceipt(sg.applyPacket(*gui.prepareFramePacket(model.provider())));
        const uint64_t prevCompleted = gui.completedViewportRevision();

        // 1. 历史未就绪时不得提前推进 completedViewportRevision。
        model.historyPending = true;
        gui.recordScroll(5, 10, 0);
        QVERIFY(gui.prepareFramePacket(model.provider()) == nullptr);
        QCOMPARE(gui.historyPendingFrames(), 1ull);
        QCOMPARE(gui.completedViewportRevision(), prevCompleted);

        // 2. 历史就绪后完成重建。
        model.historyPending = false;
        model.historyAnchor = 10;
        auto scrollPkt = gui.prepareFramePacket(model.provider());
        QVERIFY(scrollPkt != nullptr);
        QVERIFY(scrollPkt->fullFrame);
        gui.acknowledgeReceipt(sg.applyPacket(*scrollPkt));
        QCOMPARE(gui.completedHistoryAnchor(), 10ull);
        QCOMPARE(gui.completedViewportRevision(), gui.viewportMappingRevision());

        // 3. 历史淘汰改变实际锚点：增量请求自动提升为全量帧。
        model.historyAnchor = 25;
        model.mutateRow(0, 'H', 105);
        gui.recordDamage({0, 1, 0, model.columns}, 105);
        auto evictPkt = gui.prepareFramePacket(model.provider());
        QVERIFY(evictPkt != nullptr);
        QVERIFY(evictPkt->fullFrame);
        gui.acknowledgeReceipt(sg.applyPacket(*evictPkt));
        QCOMPARE(gui.completedHistoryAnchor(), 25ull);

        // 4. 隐藏/重连作废在途帧后，旧回执必须被丢弃；待补字形未完成时不推进完成版本。
        model.mutateRow(1, 'K', 106);
        gui.recordDamage({1, 2, 0, model.columns}, 106);
        auto inFlightPkt = gui.prepareFramePacket(model.provider());
        QVERIFY(inFlightPkt != nullptr);
        auto staleReceipt = sg.applyPacket(*inFlightPkt);

        gui.invalidateInFlight(true);
        gui.acknowledgeReceipt(staleReceipt);
        QCOMPARE(gui.staleReceiptsDropped(), 1ull);

        const uint64_t completedBeforeGlyph = gui.completedViewportRevision();
        auto postInvalidatePkt = gui.prepareFramePacket(model.provider());
        QVERIFY(postInvalidatePkt != nullptr);
        QVERIFY(postInvalidatePkt->fullFrame);
        // 尚有待补字形：不得推进 completedViewportRevision。
        gui.acknowledgeReceipt(sg.applyPacket(*postInvalidatePkt, /*hasPendingGlyphs=*/true));
        QCOMPARE(gui.completedViewportRevision(), completedBeforeGlyph);

        // 字形就绪后补帧完成：推进 completedViewportRevision。
        gui.recordGlyphReady(1);
        auto glyphDonePkt = gui.prepareFramePacket(model.provider());
        QVERIFY(glyphDonePkt != nullptr);
        gui.acknowledgeReceipt(sg.applyPacket(*glyphDonePkt, /*hasPendingGlyphs=*/false));
        QCOMPARE(gui.completedViewportRevision(), gui.viewportMappingRevision());
    }

    void adoptedScrollAnchorPinsViewportWithoutRebuild()
    {
        FakeModel model;
        FrameHandoffCoordinator gui("sess-6");
        gui.setViewportGrid(model.columns, model.rows);
        SgRowStateTracker sg;
        sg.reset(1);
        gui.acknowledgeReceipt(sg.applyPacket(*gui.prepareFramePacket(model.provider())));

        // 按偏移进入回看：首帧不带锚点。
        model.historyAnchor = 40;
        gui.recordScroll(30, 0, 0);
        auto scrollPkt = gui.prepareFramePacket(model.provider());
        QVERIFY(scrollPkt != nullptr);
        QCOMPARE(model.lastScrollLine, 30);
        QCOMPARE(model.lastAnchorLine, 0ull);
        gui.acknowledgeReceipt(sg.applyPacket(*scrollPkt));
        QVERIFY(!gui.hasPendingChanges());
        const uint64_t mapping = gui.viewportMappingRevision();

        // 采纳回执锚点、随历史增长同步偏移：都不推进视口映射，也不产生重建。
        gui.adoptScrollAnchor(40);
        gui.rebaseScrollOffset(45);
        QCOMPARE(gui.viewportMappingRevision(), mapping);
        QVERIFY(!gui.hasPendingChanges());

        // 后续帧按锁定的锚点与同步后的偏移取快照。
        gui.recordOverlayChange();
        auto overlayPkt = gui.prepareFramePacket(model.provider());
        QVERIFY(overlayPkt != nullptr);
        QVERIFY(overlayPkt->overlayOnly);
        QCOMPARE(model.lastScrollLine, 45);
        QCOMPARE(model.lastAnchorLine, 40ull);
        gui.acknowledgeReceipt(sg.applyPacket(*overlayPkt));

        // 回到底部后不再接受锚点。
        gui.recordScroll(0, 0, 0);
        gui.adoptScrollAnchor(99);
        auto livePkt = gui.prepareFramePacket(model.provider());
        QVERIFY(livePkt != nullptr);
        QCOMPARE(model.lastAnchorLine, 0ull);
    }

    void revisionAdvancesDuringRecovery()
    {
        FakeModel model;
        FrameHandoffCoordinator gui("recovery");
        gui.setViewportGrid(model.columns, model.rows);
        SgRowStateTracker sg;
        sg.reset(1);
        const auto base = gui.prepareFramePacket(model.provider());
        QVERIFY(base);
        QVERIFY(!gui.acknowledgeReceipt(sg.applyPacket(*base)));

        gui.recordOverlayChange();
        int calls = 0;
        const auto packet = gui.prepareFramePacket([&](const auto&... args) {
            ++calls;
            if (calls == 1)
                model.mutateRow(2, 'R', 100);
            else if (calls == 2)
                model.mutateRow(3, 'S', 101);
            return model.snapshot(args...);
        });
        QVERIFY(packet);
        QVERIFY(calls <= 3);
        QVERIFY(!gui.acknowledgeReceipt(sg.applyPacket(*packet)));
        QCOMPARE(gui.baseRevision(), 101ull);
        QCOMPARE(rowChar(sg, 2), 'R');
        QCOMPARE(rowChar(sg, 3), 'S');
    }

    void overlayOnlyRecoversConcurrentContentAndPreservesRowIdentities()
    {
        FakeModel model;
        FrameHandoffCoordinator gui("sess-7");
        gui.setViewportGrid(model.columns, model.rows);
        SgRowStateTracker sg;
        sg.reset(1);

        // 模拟真实 TerminalCore::rendererSnapshot：未脏且 rowRev <= baseRev 的行返回 identity=0。
        auto coreLikeProvider = [&model](const std::vector<bool>& dirtyRows,
                                         int scrollLine,
                                         LineId anchorLine,
                                         isize anchorWrap,
                                         u64 baseRev,
                                         int expectedCols) {
            RendererSnapshot snap = model.snapshot(
                dirtyRows, scrollLine, anchorLine, anchorWrap, baseRev, expectedCols);
            for (int r = 0; r < snap.rows; ++r) {
                const auto idx = static_cast<std::size_t>(r);
                const bool isDirty = idx < dirtyRows.size() && dirtyRows[idx];
                if (!isDirty && snap.visibleRowRevisions[idx] <= baseRev)
                    snap.visibleRowIdentities[idx] = 0;
            }
            return snap;
        };

        // 1. 建立基准 rev 99。
        auto basePkt = gui.prepareFramePacket(coreLikeProvider);
        QVERIFY(basePkt != nullptr);
        QVERIFY(basePkt->fullFrame);
        QVERIFY(!gui.acknowledgeReceipt(sg.applyPacket(*basePkt)));
        QCOMPARE(gui.baseRevision(), 99ull);

        // 2. 纯光标移动（model.revision 推进到 100，但没有任何行变更）：保持 overlayOnly，不破坏已知行身份。
        model.revision = 100;
        gui.recordOverlayChange();
        auto cursorOnlyPkt = gui.prepareFramePacket(coreLikeProvider);
        QVERIFY(cursorOnlyPkt != nullptr);
        QVERIFY(cursorOnlyPkt->overlayOnly);
        QCOMPARE(gui.revisionRecoveredRows(), 0ull);
        QVERIFY(!gui.acknowledgeReceipt(sg.applyPacket(*cursorOnlyPkt)));

        // 3. 并发新内容到达第 2 行（damage 尚未派发）时收到 overlay 变更：自动补行，光标不抢跑正文。
        model.mutateRow(2, 'R', 101);
        gui.recordOverlayChange();
        auto recoveredPkt = gui.prepareFramePacket(coreLikeProvider);
        QVERIFY(recoveredPkt != nullptr);
        QVERIFY(!recoveredPkt->overlayOnly);
        QVERIFY(recoveredPkt->dirtyRows[2]);
        QCOMPARE(gui.revisionRecoveredRows(), 1ull);
        QVERIFY(!gui.acknowledgeReceipt(sg.applyPacket(*recoveredPkt)));
        QCOMPARE(rowChar(sg, 2), 'R');
        QCOMPARE(gui.baseRevision(), 101ull);

        // 4. 增量更新第 1 行后，第 0 行的已知身份不能被置零（后续第 0 行 rowRev 前进但内容未变时不误补行）。
        model.mutateRow(1, 'S', 102);
        gui.recordDamage({1, 2, 0, model.columns}, 102);
        auto incPkt = gui.prepareFramePacket(coreLikeProvider);
        QVERIFY(incPkt != nullptr);
        QVERIFY(!gui.acknowledgeReceipt(sg.applyPacket(*incPkt)));
        QCOMPARE(rowChar(sg, 1), 'S');

        const uint64_t recoveredBefore = gui.revisionRecoveredRows();
        model.revision = 103;
        model.rowRevs[0] = 103; // 内容身份仍为 1000，与基准一致
        gui.recordOverlayChange();
        auto sameIdPkt = gui.prepareFramePacket(coreLikeProvider);
        QVERIFY(sameIdPkt != nullptr);
        QVERIFY(sameIdPkt->overlayOnly);
        QCOMPARE(gui.revisionRecoveredRows(), recoveredBefore);
        QVERIFY(!gui.acknowledgeReceipt(sg.applyPacket(*sameIdPkt)));
    }
};

QTEST_MAIN(FrameHandoffTests)
#include "FrameHandoffTests.moc"
