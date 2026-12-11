#include "core/terminal/BoundedByteQueue.h"
#include "core/terminal/KeyMapper.h"
#include "core/terminal/ScrollbackBuffer.h"
#include "core/terminal/TerminalCore.h"
#include "core/terminal/VTAdapter.h"

#include <QElapsedTimer>
#include <QSignalSpy>
#include <QtTest>
#include <vterm.h>

#include <algorithm>
#include <memory>
#include <atomic>
#include <cstring>
#include <thread>
#include <vector>

class TerminalCoreTests final : public QObject
{
    Q_OBJECT

private slots:
    void utf8SplitAfterAsciiPreservesDecoderState() {
        const QByteArray input = QStringLiteral("1. 检查插件更新\r\n2. 安装插件\r\n3. 卸载插件\r\n").toUtf8();
        const auto render = [&input](int chunkSize) {
            const auto destroy = [](VTerm* term) { vterm_free(term); };
            std::unique_ptr<VTerm, decltype(destroy)> term(vterm_new(5, 80), destroy);
            vterm_set_utf8(term.get(), 1);
            auto* screen = vterm_obtain_screen(term.get());
            vterm_screen_reset(screen, 1);
            for (qsizetype offset = 0; offset < input.size(); offset += chunkSize) {
                const auto count = qMin<qsizetype>(chunkSize, input.size() - offset);
                vterm_input_write(term.get(), input.constData() + offset, size_t(count));
            }
            std::vector<uint32_t> result;
            for (int row = 0; row < 3; ++row) {
                for (int col = 0; col < 80; ++col) {
                    VTermScreenCell cell{};
                    vterm_screen_get_cell(screen, VTermPos{row, col}, &cell);
                    result.push_back(cell.chars[0]);
                }
            }
            return result;
        };
        const auto expected = render(input.size());
        QVERIFY(std::find(expected.begin(), expected.end(), uint32_t(0x68c0)) != expected.end()); // 检
        QVERIFY(std::find(expected.begin(), expected.end(), uint32_t(0xfffd)) == expected.end());
        for (int chunkSize = 1; chunkSize <= 32; ++chunkSize)
            QVERIFY2(render(chunkSize) == expected, qPrintable(QStringLiteral("chunk size %1").arg(chunkSize)));
    }
    void bulkCellExportMatchesSingleAfterScrollAndResize() {
        const auto destroy = [](VTerm* value) { vterm_free(value); };
        std::unique_ptr<VTerm, decltype(destroy)> term(vterm_new(4, 12), destroy);
        QVERIFY(term);
        vterm_set_utf8(term.get(), 1);
        auto* screen = vterm_obtain_screen(term.get());
        vterm_screen_enable_altscreen(screen, 1);
        vterm_screen_reset(screen, 1);
        const auto compare = [&] {
            int rows = 0, columns = 0; vterm_get_size(term.get(), &rows, &columns);
            for (int row = 0; row < rows; ++row) {
                std::vector<VTermScreenCell> batch(std::size_t(columns), VTermScreenCell{});
                QCOMPARE(vterm_screen_get_cells(screen, row, 0, columns, batch.data()), columns);
                for (int column = 0; column < columns; ++column) {
                    VTermScreenCell single{};
                    QVERIFY(vterm_screen_get_cell(screen, VTermPos{row,column}, &single));
                    const auto& item = batch[std::size_t(column)];
                    for (int i=0; i<VTERM_MAX_CHARS_PER_CELL; ++i) QCOMPARE(item.chars[i], single.chars[i]);
                    QCOMPARE(item.width, single.width);
                    QVERIFY(std::memcmp(&item.attrs, &single.attrs, sizeof(single.attrs)) == 0);
                    QVERIFY(vterm_color_is_equal(&item.fg, &single.fg));
                    QVERIFY(vterm_color_is_equal(&item.bg, &single.bg));
                }
            }
        };
        for (int round = 0; round < 20; ++round) {
            const QByteArray input = QString::fromUtf8("\x1b[1;3;4;7;38;2;12;34;56m界é\x1b[0m\r\n").toUtf8();
            QCOMPARE(vterm_input_write(term.get(), input.constData(), size_t(input.size())), size_t(input.size()));
            vterm_screen_flush_damage(screen); compare();
        }
        vterm_set_size(term.get(), 3, 8); compare();
        vterm_set_size(term.get(), 5, 16); compare();
        const QByteArray alternate("\x1b[?1049hALT\r\n\x1b[?5h");
        vterm_input_write(term.get(), alternate.constData(), size_t(alternate.size()));
        vterm_screen_flush_damage(screen); compare();
    }
    void localInputAdmissionPrecedesOutputAndSurvivesReset();
    void rejectedAndNonLocalCommandsDoNotCountAsLocalInput();
    void logReadKeepsActiveScreenAndAlternateScreenSeparate();
    void logReadPassesAbandonedSoftHistoryAfterConnectionReset();
    void compressedHistorySupportsColdViewportSearchAndResize();
    void agentBatchEncodingUsesTerminalModesWithoutUserOutput();
    void parsesUtf8AndAttributes();
    void parsesAnsiIndexedAndTrueColors();
    void parsesFragmentedUtf8();
    void lfImpliesCrChangesOnlyLfCursorBehavior();
    void lfModeSwitchHonorsByteBarrierInsideBatch();
    void lfModeCommandReportsFullQueue();
    void reportsDamage();
    void ctrlCProducesInterruptCharacter();
    void largeBracketedPasteIsBatchedAndOrdered();
    void pasteNormalizesNewlinesToCarriageReturn();
    void resizesScreen();
    void resizePublishesFullDamageWithoutLiveScroll();
    void narrowerResizeReflowsExistingContent();
    void resizeRoundTripRestoresLogicalLines_data();
    void resizeRoundTripRestoresLogicalLines();
    void resizePreservesStyledBlankHistoryCells();
    void snapshotsAreStableValues();
    void modelPublicationsHaveMonotonicRevisions();
    void publishedContextIsDemandDrivenAndImmutable();
    void rendererSnapshotCopiesOnlyDirtyRows();
    void rendererSnapshotPublishesPerRowRevisions();
    void rendererSnapshotPublishesBlockIdentities();
    void wideCharacterWidthSurvivesBatchedSync();
    void rendererSnapshotRowsRemainImmutableAcrossPublication();
    void publishesTerminalTitle();
    void cursorPropertiesPublishWithoutFollowingMovement();
    void scrollbackKeepsNewestLines();
    void defaultHistoryKeepsEarliestLogBeyondTenThousandLines();
    void clearTransactionPublishesCompletedFacts();
    void clearTransactionPreservesBaselineAtEachExecutionPoint();
    void clearTransactionCancellationAndStaleAreNoOps();
    void clearTransactionCancelledWhileQueuedIsNotApplied();
    void cacheGenerationTracksEveryInvalidation();
    void clearAllHonorsByteBarrierAndPreservesModes();
    void connectionResetPreservesHostConfigurationAndHistory();
    void clearAllReportsFullQueueAndAllowsRetry();
    void softWrappedRowsBecomeOneLogicalHistoryLine();
    void softWrapKeepsTrailingSpaces();
    void wideWrapLogPreservesText_data();
    void wideWrapLogPreservesText();
    void softWrapPreservesCursorGapAfterResize();
    void wideWrapPaddingSurvivesEditsAndResize_data();
    void wideWrapPaddingSurvivesEditsAndResize();
    void rowContinuationTracksAutoWrap();
    void popLineReturnsNewestRowWithoutLoss();
    void popLineTreatsEmptyHistoryLineAsBlankRow();
    void wideCharMarksContinuationCell();
    void rendererSnapshotUsesLogicalWrapAnchor();
    void rendererSnapshotFallsBackWhenAnchorEvicted();
    void rendererSnapshotHistoryRowsCarryStableIdentity();
    void rendererSnapshotReusesViewportPins_data();
    void rendererSnapshotReusesViewportPins();
    void liveRendererSnapshotDoesNotPublishHistoryTail();
    void fullScreenScrollPreservesContent();
    void batchedScreenEditsMatchIncrementalInput();
    void reverseIndexScrollPreservesContent();
    void partialScrollRegionPreservesOutsideRows();
    void alternateScreenKeepsIndependentRowRing();
    void alternateResizeRestoresVisibleCursor();
    void alternateResizeBackfillKeepsShellCursor();
    void alternateWidthChangeKeepsShellCursor();
    void alternateResetKeepsCursorSlotsSeparate();
    void alternateSnapshotIgnoresHistoryOffset();
    void resizedSparseSnapshotContainsEveryRow();
    void alternateCornersPublishSparseDamage();
    void wideHalfOverwriteIsIndependentOfFlush();
    void nonprintingCodepointKeepsTextPosition();
    void eraseEitherHalfOfWideGlyph();
    void alternateScreenPreservesSavedCursor_data();
    void alternateScreenPreservesSavedCursor();
    void ansiCursorSaveRestoreDoesNotMoveOrDamage();
    void cursorSaveRespectsLeftRightMarginMode();
    void cursorProbeBeforeAlternateScreenRestoresShellPosition();
    void boundedByteQueuePreservesOrderAndBackpressure();
    void boundedByteQueueWakesBlockedProducer();
    void boundedByteQueueWakesIdleConsumer();
    void parserInputBackpressureDoesNotBlockCaller();
    void parserWorkerBatchesAndPublishes();
    void resizeAndShutdownUnderLoad();
    void closingDoesNotDrainPendingInput();
    void keyMapperMapsSpecialKeysAndModifiers();
    void keyMapperMapsControlCharacters();
    void altGrProducesPrintableCharacterNotControlCode();
    void shiftSpaceSendsPlainSpace();
    void altLetterSendsMetaEscapePrefix();
    void mouseTrackingModeFollowsParserState();
    void wheelReportsMouseButtonsWithCellCoordinates();
    void mousePressCarriesCellCoordinates();
    void mouseMoveReportsPositionInMoveMode();
    void alternateScrollSendsCursorKeys();
    void osc52WriteDecodesAndEmitsClipboardSignal();
    void osc52QueryAnswerEncodesClipboardAsBase64();
    void osc52QueryIsNotAnsweredByDefault();
    void tmuxPassthroughOsc52ReachesClipboard();
    void tmuxPassthroughSurvivesFragmentedInput();
    void tmuxPassthroughProbeMismatchPassesBytesThrough();
    void tmuxPassthroughSplitInsidePayloadReachesClipboard();
    void tmuxPassthroughSplitAtEveryBoundaryIsByteExact();
    void tmuxPassthroughSplitAtEscapeBoundaryDoesNotDuplicateBytes();
    void screenSizeStaysAConsistentPairUnderConcurrentResize();
};

void TerminalCoreTests::logReadKeepsActiveScreenAndAlternateScreenSeparate()
{
    using namespace NovaTerm;
    TerminalCore core(40, 2);
    QVERIFY(core.writeInput("repeat\r\nrepeat\r\nprompt").fullyAccepted()); QVERIFY(core.waitForIdle());
    LogRequest query;
    auto read = core.tryReadLog(query); QVERIFY(read);
    QCOMPARE(read->fragments.size(), size_t(1)); QCOMPARE(read->fragments[0].text, std::string("repeat\n"));
    query.cursor = LogCursor{read->generation, read->next};
    QVERIFY(core.writeInput("\rNEW").fullyAccepted()); QVERIFY(core.waitForIdle());
    read = core.tryReadLog(query); QVERIFY(read); QVERIFY(read->caughtUp); QVERIFY(read->fragments.empty());
    const auto screen = core.tryTerminalState(); QVERIFY(screen); QVERIFY(!screen->viewport.empty());
    QVERIFY(QString::fromStdString(screen->viewport.back().text).contains("NEW"));
    QVERIFY(core.writeInput("\x1b[?1049hTOP\r\nUPDATE\r\n").fullyAccepted()); QVERIFY(core.waitForIdle());
    QVERIFY(core.isAlternateScreen());
    read = core.tryReadLog(query); QVERIFY(read); QVERIFY(read->caughtUp); QVERIFY(read->fragments.empty());
    QVERIFY(core.writeInput("\x1b[?1049l").fullyAccepted()); QVERIFY(core.waitForIdle());
    core.resize(40, 8); QVERIFY(core.waitForIdle());
    read = core.tryReadLog(query); QVERIFY(read); QCOMPARE(read->status, LogStatus::Invalidated);
    query.cursor.reset(); read = core.tryReadLog(query); QVERIFY(read);
    query.cursor = LogCursor{read->generation, read->next};
    core.clearScrollback(); QVERIFY(core.waitForIdle());
    read = core.tryReadLog(query); QVERIFY(read); QCOMPARE(read->status, LogStatus::Invalidated);
}

void TerminalCoreTests::logReadPassesAbandonedSoftHistoryAfterConnectionReset()
{
    using namespace NovaTerm;
    TerminalCore core(4, 2);
    QVERIFY(core.writeInput("abcdefghijkl").fullyAccepted()); QVERIFY(core.waitForIdle());
    QVERIFY(core.scrollbackLineCount() > 0);
    const auto before = core.scrollbackSnapshot();
    QVERIFY(!before.lineInfoAt(0).hardBreak);
    QVERIFY(core.resetForConnection()); QVERIFY(core.waitForIdle());
    LogRequest query;
    const auto bookmark = core.tryReadLog(query); QVERIFY(bookmark); QVERIFY(bookmark->caughtUp);
    QVERIFY(core.writeInput("X\r\nY\r\nZ\r\n").fullyAccepted()); QVERIFY(core.waitForIdle());
    const auto page = core.tryReadLog(query); QVERIFY(page);
    QCOMPARE(page->status, LogStatus::Ok); QVERIFY(page->caughtUp);
    QVERIFY(page->fragments.size() >= 2);
    QCOMPARE(page->fragments[0].text, std::string("abcd"));
    QVERIFY(page->fragments[0].lineComplete); QVERIFY(!page->fragments[0].hardBreak);
    query.cursor = LogCursor{bookmark->generation, bookmark->next};
    const auto continued = core.tryReadLog(query); QVERIFY(continued);
    QCOMPARE(continued->status, LogStatus::Ok); QVERIFY(continued->caughtUp);
}

namespace {

// 把 QByteArray 作为 ByteView 喂给 VTAdapter（core 接口已去 Qt）。
void writeBytes(NovaTerm::VTAdapter& adapter, const QByteArray& data)
{
    adapter.writeInput(NovaTerm::ByteView(data.constData(), data.size()));
}

} // namespace

void TerminalCoreTests::compressedHistorySupportsColdViewportSearchAndResize()
{
    auto historyRuntime = std::make_shared<NovaTerm::HistoryCompressionService>();
    TerminalCore core(80, 4);
    NovaTerm::HistoryCompressionPolicy policy; policy.enabled = true; policy.hotBytes = 0;
    QVERIFY(core.configureHistory(historyRuntime, policy));
    QVERIFY(core.waitForIdle());
    QVERIFY(core.historyCompressionAvailable());
    QByteArray input;
    for (int i = 0; i < 2500; ++i) input += QByteArray::number(i).rightJustified(6, '0') + " needle " + QByteArray(55, 'x') + "\r\n";
    QVERIFY(core.writeInput(input).fullyAccepted()); QVERIFY(core.waitForIdle(10000));
    QTRY_VERIFY_WITH_TIMEOUT(core.scrollbackStatistics().compressedBlocks > 0, 5000);
    const auto frozen = core.scrollbackSnapshot();
    auto cold = core.rendererSnapshot(std::vector<bool>(4, true), 20, frozen.firstLineId(), 0);
    if (cold.historyPending) QTRY_VERIFY_WITH_TIMEOUT(!core.rendererSnapshot(std::vector<bool>(4, true), 20, frozen.firstLineId(), 0).historyPending, 5000);
    cold = core.rendererSnapshot(std::vector<bool>(4, true), 20, frozen.firstLineId(), 0);
    QVERIFY(!cold.historyPending); QVERIFY(cold.cellAt(0, 0)); QCOMPARE(cold.cellAt(0, 0)->chars[0], uint32_t('0'));
    QSignalSpy results(&core, &TerminalCore::searchResultsReady);
    NovaTerm::SearchRequest search; search.query = "needle"; search.generation = 1; search.maximumResults = 10000;
    core.searchScrollback(search);
    QTRY_VERIFY_WITH_TIMEOUT(!results.isEmpty() && qvariant_cast<NovaTerm::SearchBatch>(results.last().first()).completed, 10000);
    qsizetype matches = 0; for (const auto& row : results) { const auto batch = qvariant_cast<NovaTerm::SearchBatch>(row.first()); QVERIFY(batch.error.empty()); matches += qsizetype(batch.matches.size()); }
    QCOMPARE(matches, qsizetype(frozen.lineCount()));
    const auto allCharacters = [&core] {
        std::vector<uint32_t> text; const auto history = core.scrollbackSnapshot(); NovaTerm::HistoryReadCursor cursor(history);
        for (NovaTerm::isize row = 0; row < history.lineCount(); ++row) {
            const auto line = cursor.lineAt(row); if (!line) return std::vector<uint32_t>{};
            for (const auto& cell : line->cells) if (cell.chars[0]) text.push_back(cell.chars[0]);
        }
        for (const auto& cell : core.snapshot().visibleCells) if (cell.chars[0]) text.push_back(cell.chars[0]);
        return text;
    };
    const auto before = allCharacters(); QVERIFY(!before.empty());
    policy.enabled = false; QVERIFY(core.configureHistory(historyRuntime, policy)); QVERIFY(core.waitForIdle());
    core.resize(80, 350); QVERIFY(core.waitForIdle(10000));
    core.resize(80, 4); QVERIFY(core.waitForIdle(10000));
    QCOMPARE(allCharacters(), before);
    QCOMPARE(frozen.lineAt(0)->cells[0].chars[0], uint32_t('0'));
    core.clearScrollback(); QVERIFY(core.waitForIdle()); QCOMPARE(core.scrollbackLineCount(), 0);
    QVERIFY(frozen.lineAt(0));
}

void TerminalCoreTests::parsesUtf8AndAttributes()
{
    TerminalCore core(20, 4);

    core.writeInput(QByteArrayLiteral("\x1b[31mA"));
    QVERIFY(core.waitForIdle());

    NovaTerm::Cell cell;
    QVERIFY(core.getCell(0, 0, cell));
    QCOMPARE(cell.chars[0], uint32_t('A'));
    QCOMPARE(cell.foreground.type, NovaTerm::ColorType::Indexed);
    QCOMPARE(cell.foreground.index, uint8_t(1));

    core.writeInput(QString::fromUtf8(u8"中").toUtf8());
    QVERIFY(core.waitForIdle());

    QVERIFY(core.getCell(0, 1, cell));
    QCOMPARE(cell.chars[0], uint32_t(0x4E2D));
    QCOMPARE(int(cell.width), 2);
}

void TerminalCoreTests::connectionResetPreservesHostConfigurationAndHistory()
{
    TerminalCore core(20, 4);
    QSignalSpy output(&core, &TerminalCore::outputData);
    QVERIFY(core.setLfImpliesCr(true));
    core.writeInput("history\r\nhistory\r\nhistory\r\nhistory\r\n");
    QVERIFY(core.waitForIdle());
    const auto historyLines = core.scrollbackLineCount();
    QVERIFY(historyLines > 0);
    // 排队旧字节、重置与新字节，中间不等待，验证 Parser 的字节屏障。
    core.writeInput("\x1b[?1049h\x1b[?1003h\x1b[?2004h\x1b(0\x1b]2;partial");
    QVERIFY(core.resetForConnection());
    core.writeInput("abc\ndef");
    QVERIFY(core.waitForIdle());
    QCOMPARE(core.columns(), 20);
    QCOMPARE(core.rows(), 4);
    QCOMPARE(core.scrollbackLineCount(), historyLines);
    QVERIFY(!core.isAlternateScreen());
    QCOMPARE(core.mouseTrackingMode(), NovaTerm::MouseTrackingMode::None);
    NovaTerm::Cell cell;
    QVERIFY(core.getCell(0, 0, cell));
    QCOMPARE(cell.chars[0], uint32_t('a'));
    QCOMPARE(cell.foreground.type, NovaTerm::ColorType::Default);
    QCOMPARE(cell.background.type, NovaTerm::ColorType::Default);
    QVERIFY(core.getCell(1, 0, cell));
    QCOMPARE(cell.chars[0], uint32_t('d')); // 宿主 LF 兼容配置仍有效。
    QCoreApplication::processEvents();
    QVERIFY(output.isEmpty()); // 重置不会向新连接发送 RIS 或其他控制字节。
}

void TerminalCoreTests::clearTransactionPublishesCompletedFacts()
{
    TerminalCore core(20, 4);
    QSignalSpy completed(&core, &TerminalCore::clearCompleted);
    QSignalSpy invalidated(&core, &TerminalCore::cacheInvalidated);
    QSignalSpy output(&core, &TerminalCore::outputData);
    const auto initial = core.cacheGeneration();
    QVERIFY(initial != 0);
    QVERIFY(!core.requestClear(0, true, initial, {}));
    QVERIFY(core.writeInput("before\r\nold\r\nold\r\nold\r\n").fullyAccepted());
    QVERIFY(core.requestClear(71, true, initial, {}));
    QVERIFY(core.writeInput("after").fullyAccepted());
    QVERIFY(core.requestClear(72, false, initial, {}));
    QVERIFY(core.requestClear(73, false, initial + 1, {}));
    QVERIFY(core.waitForIdle());
    // Publication is visible before queued GUI completion delivery.
    QVERIFY(completed.empty());
    const auto generation = core.cacheGeneration(); QVERIFY(generation > initial);
    QCOMPARE(core.terminalState().cacheGeneration, generation);
    QCOMPARE(core.scrollbackLineCount(), 0);
    NovaTerm::Cell cell; QVERIFY(core.getCell(0, 0, cell)); QCOMPARE(cell.chars[0], uint32_t('a'));
    QTRY_COMPARE(completed.size(), 3);
    QCOMPARE(completed.at(0).at(0).toULongLong(), quint64(71));
    QCOMPARE(completed.at(0).at(1).toULongLong(), initial + 1);
    QCOMPARE(completed.at(0).at(2).toInt(), 0);
    QCOMPARE(completed.at(1).at(0).toULongLong(), quint64(72));
    QCOMPARE(completed.at(1).at(1).toULongLong(), initial + 1);
    QCOMPARE(completed.at(1).at(2).toInt(), 2);
    QCOMPARE(completed.at(2).at(0).toULongLong(), quint64(73));
    QCOMPARE(completed.at(2).at(1).toULongLong(), generation);
    QCOMPARE(completed.at(2).at(2).toInt(), 0);
    NovaTerm::LogRequest tail;
    tail.start = NovaTerm::LogStart::Tail;
    const auto baseline = core.tryReadLog(tail); QVERIFY(baseline);
    QCOMPARE(completed.at(0).at(3).toULongLong(), baseline->sampledEnd.line);
    QCOMPARE(completed.at(2).at(3).toULongLong(), baseline->sampledEnd.line);
    QCOMPARE(generation, initial + 2);
    QCOMPARE(invalidated.size(), 2); QVERIFY(output.empty());
}

void TerminalCoreTests::clearTransactionPreservesBaselineAtEachExecutionPoint()
{
    TerminalCore core(20, 4);
    QSignalSpy completed(&core, &TerminalCore::clearCompleted);
    QVERIFY(core.writeInput("old\r\nold\r\nold\r\nold\r\nold\r\n").fullyAccepted());
    QVERIFY(core.waitForIdle());
    NovaTerm::LogRequest tail;
    tail.start = NovaTerm::LogStart::Tail;
    const auto before = core.tryReadLog(tail); QVERIFY(before);
    const auto generation = core.cacheGeneration();
    QVERIFY(core.requestClear(101, true, generation, {}));
    QVERIFY(core.writeInput("between\r\nnew\r\nnew\r\nnew\r\nnew\r\nnew\r\n").fullyAccepted());
    QVERIFY(core.requestClear(102, true, generation + 1, {}));
    QVERIFY(core.waitForIdle());
    const auto after = core.tryReadLog(tail); QVERIFY(after);
    QVERIFY(after->sampledEnd.line > before->sampledEnd.line);
    QCOMPARE(after->earliest.line, after->sampledEnd.line);
    QTRY_COMPARE(completed.size(), 2);
    QCOMPARE(completed.at(0).at(0).toULongLong(), quint64(101));
    QCOMPARE(completed.at(0).at(3).toULongLong(), before->sampledEnd.line);
    QCOMPARE(completed.at(1).at(0).toULongLong(), quint64(102));
    QCOMPARE(completed.at(1).at(3).toULongLong(), after->sampledEnd.line);
}

void TerminalCoreTests::clearTransactionCancellationAndStaleAreNoOps()
{
    TerminalCore core(20, 4);
    QVERIFY(core.writeInput("retained\r\na\r\nb\r\nc\r\nd").fullyAccepted());
    QVERIFY(core.waitForIdle());
    const auto before = core.terminalState();
    const auto history = core.scrollbackLineCount();
    auto cancelled = std::make_shared<std::atomic_bool>(true);
    QSignalSpy completed(&core, &TerminalCore::clearCompleted);
    QVERIFY(core.requestClear(81, true, core.cacheGeneration(), cancelled));
    QVERIFY(core.requestClear(82, true, core.cacheGeneration() + 1, {}));
    QVERIFY(core.waitForIdle());
    QCOMPARE(core.terminalState().revision, before.revision);
    QCOMPARE(core.scrollbackLineCount(), history);
    QCOMPARE(core.cacheGeneration(), before.cacheGeneration);
    QTRY_COMPARE(completed.size(), 2);
    QCOMPARE(completed.at(0).at(2).toInt(), 1);
    QCOMPARE(completed.at(1).at(2).toInt(), 2);
}

void TerminalCoreTests::clearTransactionCancelledWhileQueuedIsNotApplied()
{
    TerminalCore core(20, 4);
    QSignalSpy completed(&core, &TerminalCore::clearCompleted);
    auto cancelled = std::make_shared<std::atomic_bool>(false);
    const auto generation = core.cacheGeneration();
    QVERIFY(core.writeInput(QByteArray(6 * 1024 * 1024, 'q')).fullyAccepted());
    QVERIFY(core.requestClear(91, true, generation, cancelled));
    cancelled->store(true, std::memory_order_release);
    QVERIFY(core.waitForIdle(15000));
    QCOMPARE(core.cacheGeneration(), generation);
    QVERIFY(core.scrollbackLineCount() > 0);
    QTRY_COMPARE(completed.size(), 1);
    QCOMPARE(completed.front().at(0).toULongLong(), quint64(91));
    QCOMPARE(completed.front().at(1).toULongLong(), generation);
    QCOMPARE(completed.front().at(2).toInt(), 1);
}
void TerminalCoreTests::cacheGenerationTracksEveryInvalidation()
{
    TerminalCore core(20, 3);
    QVERIFY(core.writeInput("a\r\nb\r\nc\r\nd\r\ne\r\n").fullyAccepted());
    QVERIFY(core.waitForIdle());
    auto previous = core.cacheGeneration();
    core.resize(20, 6); QVERIFY(core.waitForIdle());
    QVERIFY(core.cacheGeneration() > previous); previous = core.cacheGeneration();
    QVERIFY(core.clearScrollback()); QVERIFY(core.waitForIdle());
    QVERIFY(core.cacheGeneration() > previous); previous = core.cacheGeneration();
    QVERIFY(core.writeInput("\x1b[3J").fullyAccepted()); QVERIFY(core.waitForIdle());
    QVERIFY(core.cacheGeneration() > previous);
    NovaTerm::LogRequest query; query.start = NovaTerm::LogStart::Oldest;
    const auto log = core.tryReadLog(query); QVERIFY(log);
    QCOMPARE(log->generation, core.cacheGeneration());
}
void TerminalCoreTests::clearAllHonorsByteBarrierAndPreservesModes()
{
    TerminalCore core(20, 4);
    QSignalSpy output(&core, &TerminalCore::outputData);
    core.writeInput(QByteArrayLiteral("old\r\nold\r\nold\r\nold\r\nold"));
    QVERIFY(core.waitForIdle());
    QVERIFY(core.scrollbackLineCount() > 0);
    core.writeInput(QByteArrayLiteral("\x1b[31m\x1b[?1000hbefore\x1b]2;partial"));
    QVERIFY(core.clearAll());
    QVERIFY(core.waitForIdle());
    QCOMPARE(core.scrollbackLineCount(), 0);
    QCOMPARE(core.cursorState().position.row, 0);
    QCOMPARE(core.cursorState().position.col, 0);
    QCOMPARE(core.mouseTrackingMode(), NovaTerm::MouseTrackingMode::Click);
    for (int row = 0; row < core.rows(); ++row) {
        for (int col = 0; col < core.columns(); ++col) {
            NovaTerm::Cell cell;
            QVERIFY(core.getCell(row, col, cell));
            QVERIFY(cell.chars[0] == 0 || cell.chars[0] == uint32_t(' '));
        }
    }
    core.writeInput(QByteArrayLiteral("after"));
    QVERIFY(core.waitForIdle());
    NovaTerm::Cell cell;
    QVERIFY(core.getCell(0, 0, cell));
    QCOMPARE(cell.chars[0], uint32_t('a'));
    QCOMPARE(cell.foreground.index, uint8_t(1));
    QCoreApplication::processEvents();
    QVERIFY(output.isEmpty());
}

void TerminalCoreTests::clearAllReportsFullQueueAndAllowsRetry()
{
    TerminalCore core(20, 4);
    // 与模式命令的拒绝测试共用饱和条件：旧字节屏障阻止键盘命令消费。
    QVERIFY(core.writeInput(QByteArray(6 * 1024 * 1024, 'x')).fullyAccepted());
    for (int index = 0; index < 4096; ++index)
        core.processTextInput(QStringLiteral("x"));
    QVERIFY(!core.clearAll());
    QVERIFY(!core.clearScrollback());
    QSignalSpy completion(&core, &TerminalCore::clearCompleted);
    QVERIFY(!core.requestClear(99, true, core.cacheGeneration(), {}));
    QVERIFY(!core.resetForConnection());
    QVERIFY(core.waitForIdle(15'000));
    QCoreApplication::processEvents();
    QVERIFY(completion.empty());
    // 被拒绝的清除不能在队列恢复后偷偷执行；内容应保持可见。
    QVERIFY(core.scrollbackLineCount() > 0);
    NovaTerm::Cell cell;
    QVERIFY(core.getCell(0, 0, cell));
    QCOMPARE(cell.chars[0], uint32_t('x'));
    // 用户稍后重试可以正常清除，不引入无界重试队列。
    QVERIFY(core.clearAll());
    QVERIFY(core.waitForIdle());
    QCOMPARE(core.scrollbackLineCount(), 0);
    QVERIFY(core.getCell(0, 0, cell));
    QVERIFY(cell.chars[0] == 0 || cell.chars[0] == uint32_t(' '));
}

void TerminalCoreTests::reportsDamage()
{
    TerminalCore core(20, 4);
    QSignalSpy damageSpy(&core, &TerminalCore::damage);

    core.writeInput(QByteArrayLiteral("damage"));
    QVERIFY(core.waitForIdle());
    QTRY_VERIFY(!damageSpy.isEmpty());
}

void TerminalCoreTests::ctrlCProducesInterruptCharacter()
{
    for (const QString& platformText : {QStringLiteral("c"),
                                        QString(QChar(0x03)), QString()}) {
        TerminalCore core(20, 4);
        QSignalSpy outputSpy(&core, &TerminalCore::outputData);
        QKeyEvent event(QEvent::KeyPress, Qt::Key_C,
                        Qt::ControlModifier, platformText);

        core.processKeyPress(&event);
        QVERIFY(core.waitForIdle());
        QTRY_VERIFY(!outputSpy.isEmpty());

        QByteArray output;
        for (const auto& arguments : outputSpy)
            output += arguments.at(0).toByteArray();
        QCOMPARE(output, QByteArray(1, '\x03'));
    }
}

void TerminalCoreTests::parsesFragmentedUtf8()
{
    TerminalCore core(20, 4);
    const QByteArray text = QString::fromUtf8(u8"中").toUtf8();

    core.writeInput(text.left(1));
    core.writeInput(text.mid(1, 1));
    core.writeInput(text.mid(2));
    QVERIFY(core.waitForIdle());

    NovaTerm::Cell cell;
    QVERIFY(core.getCell(0, 0, cell));
    QCOMPARE(cell.chars[0], uint32_t(0x4E2D));
    QCOMPARE(cell.width, uint8_t(2));
}

void TerminalCoreTests::lfImpliesCrChangesOnlyLfCursorBehavior()
{
    TerminalCore strict(20, 4);
    strict.writeInput(QByteArrayLiteral("A\nB"));
    QVERIFY(strict.waitForIdle());
    QCOMPARE(strict.cursorPosition().col, 2);

    TerminalCore compatible(20, 4);
    QVERIFY(compatible.setLfImpliesCr(true));
    compatible.writeInput(QByteArrayLiteral("A\nB"));
    QVERIFY(compatible.waitForIdle());
    QCOMPARE(compatible.cursorPosition().col, 1);
    NovaTerm::Cell cell;
    QVERIFY(compatible.getCell(1, 0, cell));
    QCOMPARE(cell.chars[0], uint32_t('B'));

    // 兼容选项不能借用 ANSI LNM；键盘 Enter 仍只发 CR。
    QSignalSpy outputSpy(&compatible, &TerminalCore::outputData);
    QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
    compatible.processKeyPress(&enter);
    QVERIFY(compatible.waitForIdle());
    QTRY_VERIFY(!outputSpy.isEmpty());
    QCOMPARE(outputSpy.takeFirst().at(0).toByteArray(), QByteArrayLiteral("\r"));

    QVERIFY(compatible.setLfImpliesCr(false));
    compatible.writeInput(QByteArrayLiteral("C\nD"));
    QVERIFY(compatible.waitForIdle());
    QCOMPARE(compatible.cursorPosition().col, 3);
    QVERIFY(compatible.getCell(2, 2, cell));
    QCOMPARE(cell.chars[0], uint32_t('D'));

    TerminalCore controls(20, 4);
    QVERIFY(controls.setLfImpliesCr(true));
    controls.writeInput(QByteArrayLiteral("\x1b[2;5H\vX"));
    QVERIFY(controls.waitForIdle());
    QVERIFY(controls.getCell(2, 4, cell));
    QCOMPARE(cell.chars[0], uint32_t('X'));
}

void TerminalCoreTests::lfModeSwitchHonorsByteBarrierInsideBatch()
{
    TerminalCore core(20, 4);
    // 旧字节数故意比 64 KiB 批次多一字节：最后一次 take 会把新字节
    // 与旧字节合并，模式命令必须恰在两者之间执行。
    const QByteArray oldBytes(6 * 1024 * 1024 + 1, 'x');
    QVERIFY(core.writeInput(oldBytes).fullyAccepted());
    QVERIFY(core.setLfImpliesCr(true));
    QVERIFY(core.writeInput(QByteArrayLiteral("\x1b[1;5H\nZ")).fullyAccepted());
    QVERIFY(core.waitForIdle(15'000));

    NovaTerm::Cell cell;
    QVERIFY(core.getCell(1, 0, cell));
    QCOMPARE(cell.chars[0], uint32_t('Z'));
}

void TerminalCoreTests::lfModeCommandReportsFullQueue()
{
    TerminalCore core(20, 4);
    // 先让 Parser 忙于旧字节；后续键盘命令的屏障使它们暂时不能消费。
    QVERIFY(core.writeInput(QByteArray(6 * 1024 * 1024, 'x')).fullyAccepted());
    for (int index = 0; index < 4096; ++index)
        core.processTextInput(QStringLiteral("x"));
    QVERIFY(!core.setLfImpliesCr(true));
}

void TerminalCoreTests::resizesScreen()
{
    TerminalCore core(80, 24);

    core.resize(132, 40);
    QVERIFY(core.waitForIdle());

    QCOMPARE(core.columns(), 132);
    QCOMPARE(core.rows(), 40);
}

// 屏幕尺寸是 GUI 线程每帧都要问的量（每个 damage 区域、每个选中行、每个搜索
// 匹配各一次），所以它必须能无锁读：TerminalCore 把 (列, 行) 打包进**单个**
// 原子字发布。若退回两个独立原子，两次 load 之间夹一次 resize 就会读到
// 「列来自本次、行来自下次」的组合 —— 与两个 SSH 待定尺寸曾有的撕裂同类。
// 本用例在持续输出的同时反复 resize，断言读到的永远是某一组**请求过的**
// 尺寸，而不是两组的混合。
void TerminalCoreTests::screenSizeStaysAConsistentPairUnderConcurrentResize()
{
    TerminalCore core(80, 24);
    // 两组列行都不同，任一混合都能被下面的集合判定抓住。构造时的初始尺寸
    // 也要算进去：第一个 Resize 命令生效前它就是合法观察值。
    const QList<QPair<int, int>> sizes = {
        {80, 24}, {132, 40}, {97, 31}, {200, 50}, {64, 20}
    };

    std::atomic<bool> stop{false};
    std::atomic<bool> sawTornPair{false};
    std::atomic<int> reads{0};
    // 读取侧：不停问尺寸，记录任何"不在请求集合里"的组合。
    std::thread reader([&] {
        while (!stop.load(std::memory_order_acquire)) {
            // 必须用 screenSize()（单次 load）：两次独立调用 columns() 与
            // rows() 仍可能落在两次发布之间，那正是本用例最初抓到的问题 ——
            // 打包只保证「发布」原子，成对读取要靠单次 load 的访问器。
            const auto [c, r] = core.screenSize();
            bool known = false;
            for (const auto& size : sizes) {
                if (c == size.first && r == size.second) {
                    known = true;
                    break;
                }
            }
            if (!known) {
                // 记录一次撕裂；不停机，让其余循环继续（便于统计）。
                sawTornPair.store(true, std::memory_order_release);
                return;
            }
            reads.fetch_add(1, std::memory_order_relaxed);
            // 读侧不能把 GUI 线程饿死：waitForIdle 需要 GUI 线程真正跑起来
            // 才能观察到队列排空。
            if ((reads.load(std::memory_order_relaxed) & 0x3ff) == 0)
                std::this_thread::yield();
        }
    });

    // 写入侧：持续喂输出并反复 resize。
    //
    // 关键点：同类型 Resize 会在队列里被合并（只保留最新值），所以连续发
    // resize 几乎不会真的执行 —— 变异验证时 79 个用例全绿正是这个原因：
    // 12 轮 × 5 个尺寸只产生几十次发布，对百万次读取的命中概率约 0.006。
    // 必须用 flushDamage() 把每个 Resize 隔开，强制它们逐个执行，
    // 发布次数才上得去。
    QByteArray burst(4 * 1024, '\n');
    for (int round = 0; round < 60 && !stop.load(std::memory_order_acquire);
         ++round) {
        core.writeInput(burst);
        for (const auto& size : sizes) {
            core.flushDamage();  // 非 Resize 命令，使队尾不再是 Resize
            core.resize(size.first, size.second);
        }
    }
    QVERIFY(core.waitForIdle());
    stop.store(true, std::memory_order_release);
    reader.join();

    // 读到的组合必须始终是某一组**请求过的**尺寸，绝不是两组混合。
    QVERIFY2(!sawTornPair.load(std::memory_order_acquire),
             "screenSize() returned a pair that was never requested — "
             "the pair is not being read from one atomic word");
    QVERIFY(reads.load(std::memory_order_acquire) > 0);
    // 末态必须正好是最后一次请求的尺寸。
    QCOMPARE(core.columns(), sizes.last().first);
    QCOMPARE(core.rows(), sizes.last().second);
    // 单字段访问器也必须与成对访问器一致（它们共用同一次发布）。
    QCOMPARE(core.screenSize().first, core.columns());
    QCOMPARE(core.screenSize().second, core.rows());
}

void TerminalCoreTests::resizePublishesFullDamageWithoutLiveScroll()
{
    TerminalCore core(24, 5);
    core.writeInput(QByteArrayLiteral(
        "line-1-abcdefghijklmnop\r\n"
        "line-2-abcdefghijklmnop\r\n"
        "line-3-abcdefghijklmnop\r\n"
        "line-4-abcdefghijklmnop"));
    QVERIFY(core.waitForIdle());
    QCoreApplication::processEvents();

    QSignalSpy damageSpy(&core, &TerminalCore::damage);
    QSignalSpy scrollSpy(&core, &TerminalCore::screenScrolled);
    core.resize(10, 5);
    QVERIFY(core.waitForIdle());
    QTRY_VERIFY(!damageSpy.isEmpty());

    bool hasFullResizeDamage = false;
    for (const QList<QVariant>& arguments : damageSpy) {
        const auto region =
            qvariant_cast<NovaTerm::DirtyRegion>(arguments.at(0));
        if (region.startRow == 0 && region.endRow == 5
            && region.startColumn == 0 && region.endColumn == 10) {
            hasFullResizeDamage = true;
            break;
        }
    }
    QVERIFY(hasFullResizeDamage);
    QCOMPARE(scrollSpy.count(), 0);
}

void TerminalCoreTests::parsesAnsiIndexedAndTrueColors()
{
    TerminalCore core(20, 4);
    core.writeInput(QByteArrayLiteral(
        "\x1b[31mR\x1b[38;5;214mI\x1b[38;2;12;34;56mT"));
    QVERIFY(core.waitForIdle());

    NovaTerm::Cell cell;
    QVERIFY(core.getCell(0, 0, cell));
    QCOMPARE(cell.foreground.type, NovaTerm::ColorType::Indexed);
    QCOMPARE(cell.foreground.index, uint8_t(1));

    QVERIFY(core.getCell(0, 1, cell));
    QCOMPARE(cell.foreground.type, NovaTerm::ColorType::Indexed);
    QCOMPARE(cell.foreground.index, uint8_t(214));

    QVERIFY(core.getCell(0, 2, cell));
    QCOMPARE(cell.foreground.type, NovaTerm::ColorType::Rgb);
    QCOMPARE(cell.foreground.red, uint8_t(12));
    QCOMPARE(cell.foreground.green, uint8_t(34));
    QCOMPARE(cell.foreground.blue, uint8_t(56));

    core.writeInput(QByteArrayLiteral("\x1b[0mD"));
    QVERIFY(core.waitForIdle());
    QVERIFY(core.getCell(0, 3, cell));
    QCOMPARE(cell.foreground.type, NovaTerm::ColorType::Default);
}

void TerminalCoreTests::narrowerResizeReflowsExistingContent()
{
    TerminalCore core(20, 6);
    core.writeInput(QByteArrayLiteral("123456789012345"));
    QVERIFY(core.waitForIdle());

    core.resize(8, 6);
    QVERIFY(core.waitForIdle());

    const auto snapshot = core.snapshot();
    QStringList populatedRows;
    for (int row = 0; row < snapshot.rows; ++row) {
        QString text;
        for (int column = 0; column < snapshot.columns; ++column) {
            const auto* cell = snapshot.cellAt(row, column);
            if (!cell || cell->chars[0] == 0)
                break;
            text.append(QChar(cell->chars[0]));
        }
        if (!text.isEmpty())
            populatedRows.push_back(text);
    }

    QCOMPARE(populatedRows,
             QStringList({QStringLiteral("12345678"),
                          QStringLiteral("9012345")}));
}

void TerminalCoreTests::resizeRoundTripRestoresLogicalLines_data()
{
    QTest::addColumn<int>("narrowRows");
    QTest::addColumn<int>("lineLength");
    QTest::addColumn<int>("narrowColumns");
    QTest::addColumn<int>("lineCount");
    QTest::newRow("visible-only") << 12 << 15 << 8 << 5;
    QTest::newRow("with-scrollback") << 5 << 15 << 8 << 5;
    QTest::newRow("already-wrapped") << 5 << 35 << 8 << 5;
    QTest::newRow("partial-tail") << 5 << 35 << 13 << 5;
    QTest::newRow("larger-than-viewport") << 5 << 95 << 8 << 1;
    QTest::newRow("empty-lines") << 2 << 0 << 8 << 5;
}

void TerminalCoreTests::resizeRoundTripRestoresLogicalLines()
{
    QFETCH(int, narrowRows);
    QFETCH(int, lineLength);
    QFETCH(int, narrowColumns);
    QFETCH(int, lineCount);
    TerminalCore core(20, 12);
    QByteArray input;
    for (int row = 0; row < lineCount; ++row) {
        if (row != 0)
            input += "\r\n";
        for (int col = 0; col < lineLength; ++col)
            input += char('A' + row * 3 + col % 3);
    }
    core.writeInput(input);
    QVERIFY(core.waitForIdle());
    const auto before = core.snapshot();
    std::vector<bool> continuations;
    for (int row = 0; row < before.rows; ++row)
        continuations.push_back(core.rowContinuation(row));
    // 字体缩放同时改变列数和行数；连续往返也不能积累错误折行。
    for (int iteration = 0; iteration < 3; ++iteration) {
        core.resize(narrowColumns, narrowRows);
        QVERIFY(core.waitForIdle());
        if (lineCount == 1 && lineLength > narrowColumns * narrowRows) {
            QCOMPARE(core.snapshot().cursor.position.row, narrowRows - 1);
            QCOMPARE(core.snapshot().cursor.position.col, lineLength % narrowColumns);
        }
        core.resize(20, 12);
        QVERIFY(core.waitForIdle());
        const auto after = core.snapshot();
        for (int row = 0; row < before.rows; ++row) {
            for (int col = 0; col < before.columns; ++col) {
                QCOMPARE(after.cellAt(row, col)->chars[0],
                         before.cellAt(row, col)->chars[0]);
            }
            QCOMPARE(core.rowContinuation(row), bool(continuations[row]));
        }
        QCOMPARE(after.cursor.position.row, before.cursor.position.row);
        QCOMPARE(after.cursor.position.col, before.cursor.position.col);
        QCOMPARE(core.scrollbackSnapshot().lineCount(), NovaTerm::isize(0));
    }
}

void TerminalCoreTests::resizePreservesStyledBlankHistoryCells()
{
    TerminalCore core(20, 4);
    core.writeInput(QByteArrayLiteral(
        "\x1b[44mA\x1b[K\x1b[0m\r\n"
        "abcdefghijklmnopq\r\n"
        "ABCDEFGHIJKLMNOPQ\r\n"
        "12345678901234567"));
    QVERIFY(core.waitForIdle());
    core.resize(8, 4);
    QVERIFY(core.waitForIdle());
    const auto history = core.scrollbackSnapshot();
    QVERIFY(history.lineCount() > 0);
    const auto line = history.lineAt(0);
    QVERIFY(line);
    QCOMPARE(line->cells.size(), NovaTerm::isize(20));
    const auto& blank = line->cells.back();
    QCOMPARE(blank.chars[0], uint32_t(0));
    QCOMPARE(blank.background.type, NovaTerm::ColorType::Indexed);
    QCOMPARE(blank.background.index, uint8_t(4));
}

void TerminalCoreTests::snapshotsAreStableValues()
{
    TerminalCore core(20, 4);
    core.writeInput(QByteArrayLiteral("A"));
    QVERIFY(core.waitForIdle());
    const NovaTerm::TerminalSnapshot before = core.snapshot();

    core.writeInput(QByteArrayLiteral("\rB"));
    QVERIFY(core.waitForIdle());
    const NovaTerm::TerminalSnapshot after = core.snapshot();

    QVERIFY(before.cellAt(0, 0));
    QVERIFY(after.cellAt(0, 0));
    QCOMPARE(before.cellAt(0, 0)->chars[0], uint32_t('A'));
    QCOMPARE(after.cellAt(0, 0)->chars[0], uint32_t('B'));
    QVERIFY(after.revision > before.revision);
}

void TerminalCoreTests::publishedContextIsDemandDrivenAndImmutable()
{
    TerminalCore core(20, 4);
    QCOMPARE(core.publishedContextStatistics().publishCount, quint64{0});

    QVERIFY(!core.requestPublishedTerminalState());
    QVERIFY(core.waitForIdle());
    const auto first = core.requestPublishedTerminalState();
    QVERIFY(first);
    QCOMPARE(core.publishedContextStatistics().publishCount, quint64{1});
    QCOMPARE(core.requestPublishedTerminalState(), first);

    core.writeInput(QByteArrayLiteral("published\r\n"));
    QVERIFY(core.waitForIdle());
    QTest::qWait(260);
    QCOMPARE(core.requestPublishedTerminalState(), first);
    QVERIFY(core.waitForIdle());
    const auto second = core.requestPublishedTerminalState();
    QVERIFY(second);
    QVERIFY(second != first);
    QVERIFY(second->state.revision > first->state.revision);
    QVERIFY(first->state.viewport.front().text.empty());
}

void TerminalCoreTests::modelPublicationsHaveMonotonicRevisions()
{
    TerminalCore core(20, 4);
    QSignalSpy damageSpy(&core, &TerminalCore::damage);

    core.writeInput(QByteArrayLiteral("A"));
    QVERIFY(core.waitForIdle());
    QTRY_VERIFY(!damageSpy.isEmpty());
    const quint64 firstSignalRevision =
        damageSpy.last().at(1).toULongLong();
    const quint64 firstSnapshotRevision = core.snapshot().revision;
    QCOMPARE(firstSignalRevision, firstSnapshotRevision);

    damageSpy.clear();
    core.writeInput(QByteArrayLiteral("B"));
    QVERIFY(core.waitForIdle());
    QTRY_VERIFY(!damageSpy.isEmpty());
    const quint64 secondSignalRevision =
        damageSpy.last().at(1).toULongLong();
    QVERIFY(secondSignalRevision > firstSignalRevision);
    QCOMPARE(core.modelRevision(), secondSignalRevision);
}

void TerminalCoreTests::rendererSnapshotCopiesOnlyDirtyRows()
{
    TerminalCore core(20, 4);
    core.writeInput(QByteArrayLiteral("\x1b[2;1HX"));
    QVERIFY(core.waitForIdle());

    std::vector<bool> dirtyRows(4, false);
    dirtyRows[1] = true;
    const NovaTerm::RendererSnapshot snapshot =
        core.rendererSnapshot(dirtyRows, 0);

    QCOMPARE(snapshot.columns, 20);
    QCOMPARE(snapshot.rows, 4);
    QVERIFY(snapshot.cellAt(0, 0) == nullptr);
    QVERIFY(snapshot.cellAt(1, 0));
    QCOMPARE(snapshot.cellAt(1, 0)->chars[0], uint32_t('X'));
    QVERIFY(snapshot.cellAt(2, 0) == nullptr);
}

void TerminalCoreTests::rendererSnapshotPublishesPerRowRevisions()
{
    TerminalCore core(20, 4);
    core.writeInput(QByteArrayLiteral("A"));
    QVERIFY(core.waitForIdle());
    const quint64 firstRevision = core.modelRevision();

    core.writeInput(QByteArrayLiteral("\x1b[3;1HZ"));
    QVERIFY(core.waitForIdle());
    std::vector<bool> dirtyRows(4, true);
    const auto snapshot = core.rendererSnapshot(dirtyRows, 0);

    QCOMPARE(snapshot.visibleRowRevisions.size(), 4);
    QVERIFY(snapshot.revision > firstRevision);
    QCOMPARE(snapshot.visibleRowRevisions[2], snapshot.revision);
    QVERIFY(snapshot.visibleRowRevisions[1] < snapshot.revision);
}

void TerminalCoreTests::rendererSnapshotRowsRemainImmutableAcrossPublication()
{
    TerminalCore core(20, 4);
    core.writeInput(QByteArrayLiteral("A"));
    QVERIFY(core.waitForIdle());
    std::vector<bool> dirtyRows(4, false);
    dirtyRows[0] = true;
    const auto before = core.rendererSnapshot(dirtyRows, 0);
    QVERIFY(before.visibleRows[0]);
    const auto retainedRow = before.visibleRows[0];
    const quint64 beforeIdentity = before.visibleRowIdentities[0];

    core.writeInput(QByteArrayLiteral("\rB"));
    QVERIFY(core.waitForIdle());
    const auto after = core.rendererSnapshot(dirtyRows, 0);

    QCOMPARE(retainedRow->at(0).chars[0], uint32_t('A'));
    QCOMPARE(before.cellAt(0, 0)->chars[0], uint32_t('A'));
    QCOMPARE(after.cellAt(0, 0)->chars[0], uint32_t('B'));
    QVERIFY(after.visibleRows[0] != retainedRow);
    QVERIFY(after.visibleRowIdentities[0] != beforeIdentity);
    QVERIFY(after.revision > before.revision);
}

void TerminalCoreTests::publishesTerminalTitle()
{
    TerminalCore core(20, 4);
    QSignalSpy titleSpy(&core, &TerminalCore::titleChanged);

    core.writeInput(QByteArrayLiteral("\x1b]2;P1 adapter title\x07"));
    QVERIFY(core.waitForIdle());

    QCOMPARE(core.title(), QStringLiteral("P1 adapter title"));
    QTRY_COMPARE(titleSpy.size(), 1);
}

void TerminalCoreTests::largeBracketedPasteIsBatchedAndOrdered()
{
    TerminalCore core(80, 24);
    core.writeInput(QByteArrayLiteral("\x1b[?2004h"));
    QVERIFY(core.waitForIdle());

    QSignalSpy outputSpy(&core, &TerminalCore::outputData);
    const QString text(1024 * 1024, QLatin1Char('P'));
    core.pasteText(text);
    QVERIFY(core.waitForIdle(10000));
    QTRY_VERIFY_WITH_TIMEOUT(!outputSpy.isEmpty(), 5000);

    QByteArray output;
    for (const QList<QVariant>& arguments : outputSpy)
        output.append(arguments.at(0).toByteArray());
    QCOMPARE(output, QByteArrayLiteral("\x1b[200~") + text.toUtf8()
                         + QByteArrayLiteral("\x1b[201~"));
    QVERIFY2(outputSpy.size() <= 20,
             "large paste generated character-sized output signals");
}

void TerminalCoreTests::pasteNormalizesNewlinesToCarriageReturn()
{
    TerminalCore core(80, 24);
    QVERIFY(core.waitForIdle());

    QSignalSpy outputSpy(&core, &TerminalCore::outputData);
    // 混合 CRLF（Windows 剪贴板）、孤立 LF（Unix）与孤立 CR。
    core.pasteText(QStringLiteral("a\r\nb\nc\rd"));
    QVERIFY(core.waitForIdle(10'000));
    QTRY_VERIFY_WITH_TIMEOUT(!outputSpy.isEmpty(), 5000);

    QByteArray output;
    for (const QList<QVariant>& arguments : outputSpy)
        output.append(arguments.at(0).toByteArray());
    // 所有换行统一为单个 \r；不得残留 \n 或 \r\n（否则 raw 模式 PTY
    // 会把 \r\n 当作两次回车，导致粘贴行重复）。
    QCOMPARE(output, QByteArrayLiteral("a\rb\rc\rd"));
    QVERIFY(!output.contains('\n'));
    QVERIFY(!output.contains(QByteArrayLiteral("\r\n")));
}

void TerminalCoreTests::cursorPropertiesPublishWithoutFollowingMovement()
{
    TerminalCore core(20, 4);
    QSignalSpy cursorSpy(&core, &TerminalCore::cursorMoved);

    // Local line editors may temporarily select a steady cursor, move it,
    // then restore blinking without another cursor movement. The final
    // property callback must therefore publish independently of movecursor.
    core.writeInput(QByteArrayLiteral(
        "\x1b[6 q"       // steady bar
        "\x1b[2C"        // move right while the cursor is steady
        "\x1b[5 q"));    // blinking bar, with no following movement
    QVERIFY(core.waitForIdle());

    QTRY_VERIFY(!cursorSpy.isEmpty());
    const NovaTerm::CursorState cursor = core.cursorState();
    QCOMPARE(cursor.position.col, 2);
    QCOMPARE(cursor.shape, NovaTerm::CursorShape::BarLeft);
    QVERIFY(cursor.visible);
    QVERIFY(cursor.blink);

    const int publications = cursorSpy.size();
    core.writeInput(QByteArrayLiteral("\x1b[?25l"));
    QVERIFY(core.waitForIdle());
    QTRY_VERIFY(cursorSpy.size() > publications);
    QVERIFY(!core.cursorState().visible);
}

void TerminalCoreTests::defaultHistoryKeepsEarliestLogBeyondTenThousandLines()
{
    TerminalCore core(80, 24);
    QByteArray input;
    for (int index = 0; index < 12000; ++index)
        input += "history-" + QByteArray::number(index).rightJustified(5, '0') + "\r\n";
    QVERIFY(core.writeInput(input).fullyAccepted());
    QVERIFY(core.waitForIdle(10000));
    const auto history = core.scrollbackSnapshot();
    QCOMPARE(history.lineCount(), NovaTerm::isize(11977));
    QCOMPARE(history.firstLineId(), NovaTerm::LineId(1));
    std::vector<bool> dirty(24, true);
    const auto viewport = core.rendererSnapshot(dirty, int(history.lineCount()), history.firstLineId(), 0);
    const auto* cell = viewport.cellAt(0, 0);
    QVERIFY(cell); QCOMPARE(cell->chars[0], uint32_t('h'));
    for (int column = 8; column < 13; ++column) {
        const auto* digit = viewport.cellAt(0, column);
        QVERIFY(digit); QCOMPARE(digit->chars[0], uint32_t('0'));
    }
}

void TerminalCoreTests::scrollbackKeepsNewestLines()
{
    ScrollbackBuffer buffer(3);
    std::vector<NovaTerm::Cell> cells(2);

    for (uint32_t value = 'A'; value <= 'D'; ++value) {
        cells.assign(cells.size(), NovaTerm::Cell{});
        cells[0].chars[0] = value;
        cells[0].width = 1;
        buffer.pushLine(cells.data(), int(cells.size()));
    }

    QCOMPARE(buffer.lineCount(), 3);
    QCOMPARE(buffer.columns(), 2);
    QCOMPARE(buffer.lineAt(0)[0].chars[0], uint32_t('B'));
    QCOMPARE(buffer.lineAt(1)[0].chars[0], uint32_t('C'));
    QCOMPARE(buffer.lineAt(2)[0].chars[0], uint32_t('D'));
}

void TerminalCoreTests::softWrappedRowsBecomeOneLogicalHistoryLine()
{
    TerminalCore core(4, 2);
    core.setScrollbackLimit(100);
    QVERIFY(core.waitForIdle());
    core.writeInput(QByteArrayLiteral("abcdefghijklmnopqr"));
    QVERIFY(core.waitForIdle());

    const auto history = core.scrollbackSnapshot();
    QCOMPARE(history.lineCount(), qsizetype(1));
    const auto line = history.lineAt(0);
    QVERIFY(line);
    QCOMPARE(line->cells.size(), qsizetype(12));
    QString text;
    for (const auto& cell : line->cells)
        text += QChar(cell.chars[0]);
    QCOMPARE(text, QStringLiteral("abcdefghijkl"));
    QVERIFY(!line->hardBreak);
}

// 软换行行的行尾空格是有效内容 —— 下一行的文本紧接其后。旧实现无条件裁剪
// 行尾空 Cell，逻辑行会短掉那几格，按新列宽重排后后续文本整体左移。
void TerminalCoreTests::softWrapKeepsTrailingSpaces()
{
    TerminalCore core(4, 2);
    core.setScrollbackLimit(100);
    QVERIFY(core.waitForIdle());
    // 4 列下依次产生 "ab  "、"cdef"、"ghij"、"kl"；前两行滚入历史并合成
    // 一条逻辑行。第一行填满 4 列因而是软换行，其行尾两个空格必须保留。
    core.writeInput(QByteArrayLiteral("ab  cdefghijkl"));
    QVERIFY(core.waitForIdle());

    const auto history = core.scrollbackSnapshot();
    QCOMPARE(history.lineCount(), qsizetype(1));
    const auto line = history.lineAt(0);
    QVERIFY(line);
    QCOMPARE(line->cells.size(), qsizetype(8));
    QString text;
    for (const auto& cell : line->cells) {
        text += cell.chars[0] ? QChar(cell.chars[0]) : QLatin1Char(' ');
    }
    QCOMPARE(text, QStringLiteral("ab  cdef"));
    QVERIFY(!line->hardBreak);
}

void TerminalCoreTests::wideWrapLogPreservesText_data()
{
    QTest::addColumn<int>("columns");
    QTest::addColumn<int>("pageBytes");
    QTest::addColumn<QString>("text");
    for (const int columns : {195, 196, 197}) {
        for (const int pageBytes : {4, 512, 65536}) {
            const QByteArray name = QByteArray::number(columns) + '-'
                + QByteArray::number(pageBytes);
            QTest::newRow(name.constData()) << columns << pageBytes
                << (QStringLiteral("LONG-") + QString(300, QChar(0x754c))
                    + QStringLiteral(" END"));
        }
    }
    QTest::newRow("explicit-space-at-wrap") << 6 << 4
        << QString::fromUtf8("abcde \xe7\x95\x8c\xe7\x95\x8c END");
    QTest::newRow("space-before-padding") << 6 << 4
        << QString::fromUtf8("abcd \xe7\x95\x8c\xe7\x95\x8c END");
}

void TerminalCoreTests::wideWrapLogPreservesText()
{
    QFETCH(int, columns);
    QFETCH(int, pageBytes);
    QFETCH(QString, text);
    TerminalCore core(columns, 3);
    const QByteArray expected = text.toUtf8() + '\n';
    QVERIFY(core.writeInput(text.toUtf8() + "\r\n\r\n\r\n").fullyAccepted());
    QVERIFY(core.waitForIdle());

    NovaTerm::LogRequest request;
    request.maxBytes = std::size_t(pageBytes);
    QByteArray actual;
    bool complete = false;
    for (int pageIndex = 0; pageIndex < expected.size() + 1 && !complete; ++pageIndex) {
        const auto page = core.tryReadLog(request);
        QVERIFY(page);
        QCOMPARE(page->status, NovaTerm::LogStatus::Ok);
        QVERIFY(!page->fragments.empty());
        for (const auto& fragment : page->fragments) {
            if (fragment.line != page->earliest.line)
                break;
            QCOMPARE(fragment.byteOffset, NovaTerm::u64(actual.size()));
            actual += QByteArray::fromStdString(fragment.text);
            complete = fragment.lineComplete;
        }
        request.cursor = NovaTerm::LogCursor{page->generation, page->next};
    }
    QVERIFY(complete);
    QCOMPARE(actual, expected);
}

void TerminalCoreTests::softWrapPreservesCursorGapAfterResize()
{
    TerminalCore core(4, 3);
    QVERIFY(core.writeInput("ab\x1b[4Gdefgh").fullyAccepted());
    QVERIFY(core.waitForIdle());
    core.resize(3, 3);
    QVERIFY(core.waitForIdle());
    QVERIFY(core.writeInput("\x1b[3;1H\n\n\n").fullyAccepted());
    QVERIFY(core.waitForIdle());
    const auto page = core.tryReadLog({});
    QVERIFY(page);
    QVERIFY(!page->fragments.empty());
    QCOMPARE(page->fragments.front().text, std::string("ab defgh\n"));
}

void TerminalCoreTests::wideWrapPaddingSurvivesEditsAndResize_data()
{
    QTest::addColumn<QByteArray>("edit");
    QTest::addColumn<int>("columns");
    QTest::addColumn<QByteArray>("expected");
    const QByteArray wide = QString(QChar(0x754c)).toUtf8();
    QTest::newRow("narrower") << QByteArray() << 4 << ("abcde" + wide + "X\n");
    QTest::newRow("wider") << QByteArray() << 8 << ("abcde" + wide + "X\n");
    QTest::newRow("overwrite-padding") << QByteArray("\x1b[1;6H!") << 6
        << ("abcde!" + wide + "X\n");
    QTest::newRow("overwrite-with-wide") << (QByteArray("\x1b[1;5H") + wide) << 6
        << ("abcd" + wide + wide + "X\n");
}

void TerminalCoreTests::wideWrapPaddingSurvivesEditsAndResize()
{
    QFETCH(QByteArray, edit);
    QFETCH(int, columns);
    QFETCH(QByteArray, expected);
    TerminalCore core(6, 4);
    const QByteArray text = QByteArray("abcde") + QString(QChar(0x754c)).toUtf8() + 'X';
    QVERIFY(core.writeInput(text + edit).fullyAccepted());
    QVERIFY(core.waitForIdle());
    core.resize(columns, 4);
    QVERIFY(core.waitForIdle());
    QVERIFY(core.writeInput("\x1b[4;1H\n\n\n\n").fullyAccepted());
    QVERIFY(core.waitForIdle());
    const auto page = core.tryReadLog({});
    QVERIFY(page);
    QVERIFY(!page->fragments.empty());
    QCOMPARE(QByteArray::fromStdString(page->fragments.front().text), expected);
}

// 活动屏幕的每行软换行标志从 libvterm 的 VTermLineInfo::continuation 同步。
void TerminalCoreTests::rowContinuationTracksAutoWrap()
{
    TerminalCore core(4, 3);
    QVERIFY(core.waitForIdle());
    // 6 个字符在 4 列下自动换行：第 1 行是第 0 行的延续。
    core.writeInput(QByteArrayLiteral("abcdef"));
    QVERIFY(core.waitForIdle());
    QVERIFY(!core.rowContinuation(0));
    QVERIFY(core.rowContinuation(1));
    QVERIFY(!core.rowContinuation(2));
    // 越界不应崩，返回 false。
    QVERIFY(!core.rowContinuation(-1));
    QVERIFY(!core.rowContinuation(100));

    // 对照：真实换行不产生延续标志。
    TerminalCore hard(4, 3);
    QVERIFY(hard.waitForIdle());
    hard.writeInput(QByteArrayLiteral("ab\r\ncd"));
    QVERIFY(hard.waitForIdle());
    QVERIFY(!hard.rowContinuation(0));
    QVERIFY(!hard.rowContinuation(1));
}

// libvterm 在屏幕变高时用 sb_popline 反向取回紧邻屏幕顶部的那一行 —— 是
// 最新的历史行。旧实现取最旧一行，且把整条逻辑行弹出后只回填前 cols 格，
// 其余 Cell 被永久丢弃。
void TerminalCoreTests::popLineReturnsNewestRowWithoutLoss()
{
    ScrollbackBuffer buffer;
    buffer.setMaxLines(100);

    const auto pushRow = [&buffer](const QString& text, bool continuation,
                                   bool hardBreak) {
        std::vector<NovaTerm::Cell>& row =
            buffer.beginPushLine(4, int(text.size()));
        for (int i = 0; i < text.size(); ++i) {
            row[i].chars[0] = text[i].unicode();
            row[i].width = 1;
        }
        buffer.commitPushLine(continuation, hardBreak);
    };

    // 一条由 3 个 4 列屏幕行软换行而成的逻辑行，共 12 格。
    pushRow(QStringLiteral("aaaa"), false, false);
    pushRow(QStringLiteral("bbbb"), true, false);
    pushRow(QStringLiteral("cccc"), true, true);
    QCOMPARE(buffer.lineCount(), 1);
    QCOMPARE(buffer.lineVectorAt(0)->size(), qsizetype(12));

    NovaTerm::Cell popped[4];
    QVERIFY(buffer.popLine(popped, 4));
    // 取回的是最新的屏幕行 "cccc"，不是最旧的 "aaaa"。
    for (const NovaTerm::Cell& cell : popped)
        QCOMPARE(QChar(cell.chars[0]), QLatin1Char('c'));
    // 其余 8 格留在历史中，未随整条逻辑行被丢弃。
    QCOMPARE(buffer.lineCount(), 1);
    QCOMPARE(buffer.lineVectorAt(0)->size(), qsizetype(8));

    // 继续取回：应依次得到 "bbbb"、"aaaa"，然后耗尽。
    QVERIFY(buffer.popLine(popped, 4));
    for (const NovaTerm::Cell& cell : popped)
        QCOMPARE(QChar(cell.chars[0]), QLatin1Char('b'));
    QVERIFY(buffer.popLine(popped, 4));
    for (const NovaTerm::Cell& cell : popped)
        QCOMPARE(QChar(cell.chars[0]), QLatin1Char('a'));
    QCOMPARE(buffer.lineCount(), 0);
    QVERIFY(!buffer.popLine(popped, 4));
}

// 历史中的空行（输出里的空白行，硬换行行被裁到 0 格）不能中断 sb_popline
// 回填。旧实现遇空行 popLine 返回 false，libvterm 随即停止回填 —— 窗口变高
// 时空行以上的历史无法拉回，内容错位。空行应当作一个空白屏幕行取回并继续。
void TerminalCoreTests::popLineTreatsEmptyHistoryLineAsBlankRow()
{
    ScrollbackBuffer buffer;
    buffer.setMaxLines(100);

    const auto pushRow = [&buffer](const QString& text) {
        std::vector<NovaTerm::Cell>& row =
            buffer.beginPushLine(4, int(text.size()));
        for (int i = 0; i < text.size(); ++i) {
            row[i].chars[0] = text[i].unicode();
            row[i].width = 1;
        }
        buffer.commitPushLine(/*continuation=*/false, /*hardBreak=*/true);
    };

    // 三条独立逻辑行：底部 "aaaa"，中间一个空行，顶部 "cccc"（最新）。
    pushRow(QStringLiteral("aaaa"));
    pushRow(QString());  // 空行：storedColumns=0 → 0 格逻辑行
    pushRow(QStringLiteral("cccc"));
    QCOMPARE(buffer.lineCount(), 3);

    NovaTerm::Cell popped[4];
    // 最新行 "cccc"。
    QVERIFY(buffer.popLine(popped, 4));
    QCOMPARE(QChar(popped[0].chars[0]), QLatin1Char('c'));

    // 空行：必须返回 true 并给出一整行空白（旧实现返回 false 中断回填）。
    QVERIFY(buffer.popLine(popped, 4));
    for (const NovaTerm::Cell& cell : popped)
        QCOMPARE(cell.chars[0], uint32_t(0));
    QCOMPARE(buffer.lineCount(), 1);

    // 空行以上的 "aaaa" 仍可回填到 —— 证明回填没被空行中断。
    QVERIFY(buffer.popLine(popped, 4));
    QCOMPARE(QChar(popped[0].chars[0]), QLatin1Char('a'));
    QCOMPARE(buffer.lineCount(), 0);
    QVERIFY(!buffer.popLine(popped, 4));
}

// 双宽字符占两个网格位置，后一格必须携带 WideCharContinuation 哨兵 ——
// Renderer 据此避免为它重复生成字形，LineLayout 据此保证折行不把宽字符
// 劈开，SearchEngine 据此跳过它。
//
// libvterm 内部用 chars[0] = (uint32_t)-1 标记该格（screen.c:198），而
// vterm_screen_get_cell 逐字复制 chars（screen.c:1040-1044），数值恰好等于
// NovaTerm 的 WideCharContinuation，因此 populateCell() 的按零终止符复制
// 会自然把哨兵带过来 —— 不需要额外写入点。本测试锁定这条链路。
void TerminalCoreTests::wideCharMarksContinuationCell()
{
    TerminalCore core(8, 2);
    QVERIFY(core.waitForIdle());
    core.writeInput(QString::fromUtf8(u8"中A").toUtf8());
    QVERIFY(core.waitForIdle());

    // 第 0 列是宽字符本体，width=2。
    NovaTerm::Cell lead;
    QVERIFY(core.getCell(0, 0, lead));
    QCOMPARE(lead.chars[0], uint32_t(0x4E2D));
    QCOMPARE(int(lead.width), 2);
    QVERIFY(!lead.isWideContinuation());

    // 第 1 列是它的视觉延续格。
    NovaTerm::Cell continuation;
    QVERIFY(core.getCell(0, 1, continuation));
    QVERIFY2(continuation.isWideContinuation(),
             "the grid cell behind a double-width glyph must carry "
             "WideCharContinuation");

    // 紧随其后的窄字符落在第 2 列，不是延续格。
    NovaTerm::Cell next;
    QVERIFY(core.getCell(0, 2, next));
    QCOMPARE(next.chars[0], uint32_t('A'));
    QCOMPARE(int(next.width), 1);
    QVERIFY(!next.isWideContinuation());
}

// 回看历史行必须携带真实且稳定的 identity（不能恒为 0）：脏帧与非脏帧对
// 同一历史行要算出相同哈希，否则渲染器会误判内容变化而多余重建。
void TerminalCoreTests::rendererSnapshotHistoryRowsCarryStableIdentity()
{
    TerminalCore core(4, 2);
    core.writeInput(QByteArrayLiteral("abcdefghijklmnopqr"));
    QVERIFY(core.waitForIdle());
    const auto history = core.scrollbackSnapshot();
    QVERIFY(!history.empty());

    // 脏帧：回看 1 行，全部标脏，历史行走"构建 destination + 计算 identity"路径。
    std::vector<bool> dirty(2, true);
    const auto dirtyFrame = core.rendererSnapshot(dirty, 1, history.firstLineId(), 2);
    QVERIFY2(dirtyFrame.visibleRowIdentities[0] != 0,
             "历史行 identity 不应恒为 0");

    // 非脏帧：同样参数但声明第 0 行未脏，走"仅回填 identity"路径。两条路径
    // 对同一历史行必须得到一致的 identity。
    std::vector<bool> clean(2, false);
    const auto cleanFrame = core.rendererSnapshot(clean, 1, history.firstLineId(), 2);
    QCOMPARE(cleanFrame.visibleRowIdentities[0],
             dirtyFrame.visibleRowIdentities[0]);

    // 历史切片同样按可见列数补齐块指纹：4 列 → 1 个 8 列块，两次脏帧结果一致
    // （切片长度不足一块时，补白必须参与哈希而不是省略该块）。
    QCOMPARE(dirtyFrame.visibleRowBlockIdentities[0].size(), std::size_t(1));
    const auto repeatFrame =
        core.rendererSnapshot(dirty, 1, history.firstLineId(), 2);
    QCOMPARE(repeatFrame.visibleRowBlockIdentities[0],
             dirtyFrame.visibleRowBlockIdentities[0]);
}

void TerminalCoreTests::rendererSnapshotReusesViewportPins_data()
{
    QTest::addColumn<int>("dirtyMask");
    QTest::newRow("dirty-history") << 0xf;
    QTest::newRow("clean-history") << 0x0;
    QTest::newRow("mixed-history") << 0x5;
}

void TerminalCoreTests::rendererSnapshotReusesViewportPins()
{
    QFETCH(int, dirtyMask);
    auto runtime = std::make_shared<NovaTerm::HistoryCompressionService>();
    TerminalCore core(16, 4);
    NovaTerm::HistoryCompressionPolicy policy;
    policy.enabled = true;
    policy.hotBytes = 0;
    QVERIFY(core.configureHistory(runtime, policy));
    QVERIFY(core.waitForIdle());
    const QByteArray firstLine = QByteArray(16, 'a') + QByteArray(16, 'b')
        + QByteArray(8, 'c') + "\r\n";
    const QByteArray secondLine = QByteArray(16, 'd') + QByteArray(16, 'e')
        + QByteArray(8, 'f') + "\r\n";
    QVERIFY(core.writeInput((firstLine + secondLine).repeated(1250)).fullyAccepted());
    QVERIFY(core.waitForIdle(10000));
    QTRY_VERIFY_WITH_TIMEOUT(core.scrollbackStatistics().compressedBlocks > 0, 5000);
    QTRY_COMPARE_WITH_TIMEOUT(runtime->statistics().outstandingTasks, std::size_t(0), 5000);
    const auto history = core.scrollbackSnapshot();
    // Preload before measuring reads; the viewport starts inside a wrapped line.
    QVERIFY(history.lineAt(0, NovaTerm::HistoryReadMode::Synchronous));
    QVERIFY(history.lineAt(1, NovaTerm::HistoryReadMode::Synchronous));
    const auto before = runtime->statistics().resources;
    std::vector<bool> dirtyRows(4, false);
    for (int row = 0; row < 4; ++row)
        dirtyRows[std::size_t(row)] = (dirtyMask & (1 << row)) != 0;
    const auto snapshot = core.rendererSnapshot(dirtyRows,
                                                8, history.firstLineId(), 1);
    const auto after = runtime->statistics().resources;
    QVERIFY(!snapshot.historyPending);
    QCOMPARE(snapshot.historyPins.size(), std::size_t(2));
    QCOMPARE(after.cacheMisses, before.cacheMisses);
    // A logical line can supply multiple display rows without another lookup.
    QCOMPARE(after.cacheHits - before.cacheHits, NovaTerm::u64(snapshot.historyPins.size()));
    for (int row = 0; row < 4; ++row) {
        QVERIFY(snapshot.visibleRowIdentities[std::size_t(row)] != 0);
        if (dirtyRows[std::size_t(row)]) {
            const char expected[] = {'b', 'c', 'd', 'e'};
            for (int column = 0; column < 16; ++column) {
                const auto* cell = snapshot.cellAt(row, column);
                QVERIFY(cell);
                const uint32_t character = row == 1 && column >= 8
                    ? 0 : uint32_t(expected[row]);
                QCOMPARE(cell->chars[0], character);
            }
        } else {
            QVERIFY(!snapshot.cellAt(row, 0));
        }
    }
    const auto clean = core.rendererSnapshot(std::vector<bool>(4, false),
                                             8, history.firstLineId(), 1);
    QCOMPARE(clean.visibleRowIdentities, snapshot.visibleRowIdentities);
    // Clearing the store cannot invalidate the pins owned by the snapshot.
    QVERIFY(core.clearAll());
    QVERIFY(core.waitForIdle());
    QCOMPARE(snapshot.historyPins.front()->cells.front().chars[0], uint32_t('a'));
}

// 按行批量同步必须完整保留宽字符语义：宽字符自身 width=2、右邻格是延续标记，
// 且属性/前景色随之一并落到 ScreenBuffer（批量路径的字段拷贝等价性）。
void TerminalCoreTests::wideCharacterWidthSurvivesBatchedSync()
{
    TerminalCore core(8, 2);
    core.writeInput(QByteArrayLiteral("\x1b[1;3H\x1b[1;31m\xe4\xb8\xad\x1b[0mZ"));
    QVERIFY(core.waitForIdle());

    NovaTerm::Cell wide;
    QVERIFY(core.getCell(0, 2, wide));
    QCOMPARE(wide.chars[0], uint32_t(0x4e2d));
    QCOMPARE(wide.width, uint8_t(2));
    QCOMPARE(wide.foreground.type, NovaTerm::ColorType::Indexed);
    QCOMPARE(wide.foreground.index, uint8_t(1));
    QVERIFY(wide.attributes.bold);

    NovaTerm::Cell continuation;
    QVERIFY(core.getCell(0, 3, continuation));
    QVERIFY(continuation.isWideContinuation());

    // 宽字符之后的普通字符仍按其列落位，且继承 reset 后的默认属性。
    NovaTerm::Cell trailing;
    QVERIFY(core.getCell(0, 4, trailing));
    QCOMPARE(trailing.chars[0], uint32_t('Z'));
    QCOMPARE(trailing.width, uint8_t(1));
    QCOMPARE(trailing.foreground.type, NovaTerm::ColorType::Default);

    // 插入一行（整屏下滚）后再批量同步一次：宽字符与延续标记必须一起移动
    // 并保持 width。
    core.writeInput(QByteArrayLiteral("\x1b[T"));
    QVERIFY(core.waitForIdle());
    NovaTerm::Cell scrolled;
    QVERIFY(core.getCell(1, 2, scrolled));
    QCOMPARE(scrolled.chars[0], uint32_t(0x4e2d));
    QCOMPARE(scrolled.width, uint8_t(2));
}

void TerminalCoreTests::rendererSnapshotPublishesBlockIdentities()
{
    TerminalCore core(16, 2);
    core.writeInput(QByteArrayLiteral("\x1b[1;1HA\x1b[1;9HX"));
    QVERIFY(core.waitForIdle());

    const std::vector<bool> dirty(2, true);
    const auto before = core.rendererSnapshot(dirty, 0);
    QCOMPARE(before.visibleRowBlockIdentities[0].size(), std::size_t(2));
    const auto firstBlock = before.visibleRowBlockIdentities[0][0];
    const auto secondBlock = before.visibleRowBlockIdentities[0][1];
    const auto rowIdentity = before.visibleRowIdentities[0];

    // 第 1 行没有任何输出（全部是默认 Cell）：块指纹仍按可见列数给出全部块，
    // 且各块相同。补白参与哈希，而不是"内容不足就省略该块"。
    QCOMPARE(before.visibleRowBlockIdentities[1].size(), std::size_t(2));
    QCOMPARE(before.visibleRowBlockIdentities[1][0],
             before.visibleRowBlockIdentities[1][1]);
    // 第 0 行第 1 列写了 'A'，故其首块必然不同于全默认块。
    QVERIFY(before.visibleRowBlockIdentities[0][0]
            != before.visibleRowBlockIdentities[1][0]);

    // 只改第 0 行第二块：第一块指纹不动、整行 identity 必须变化。
    core.writeInput(QByteArrayLiteral("\x1b[1;9HY"));
    QVERIFY(core.waitForIdle());
    const auto after = core.rendererSnapshot(dirty, 0);

    QCOMPARE(after.visibleRowBlockIdentities[0].size(), std::size_t(2));
    QCOMPARE(after.visibleRowBlockIdentities[0][0], firstBlock);
    QVERIFY(after.visibleRowBlockIdentities[0][1] != secondBlock);
    QVERIFY(after.visibleRowIdentities[0] != rowIdentity);

    // 空白行第二块写入后：只有该块变化，未动的首块仍等于全默认块指纹
    // （历史切片/补白在同一遍历里与整行 identity 保持一致）。
    core.writeInput(QByteArrayLiteral("\x1b[2;9HZ"));
    QVERIFY(core.waitForIdle());
    const auto blankTouched = core.rendererSnapshot(dirty, 0);
    QCOMPARE(blankTouched.visibleRowBlockIdentities[1][0],
             before.visibleRowBlockIdentities[1][0]);
    QVERIFY(blankTouched.visibleRowBlockIdentities[1][1]
            != before.visibleRowBlockIdentities[1][1]);
}

void TerminalCoreTests::rendererSnapshotUsesLogicalWrapAnchor()
{
    TerminalCore core(4, 2);
    core.writeInput(QByteArrayLiteral("abcdefghijklmnopqr"));
    QVERIFY(core.waitForIdle());
    const auto history = core.scrollbackSnapshot();
    QVERIFY(!history.empty());
    std::vector<bool> dirty(2, true);
    const auto rendered = core.rendererSnapshot(
        dirty, 1, history.firstLineId(), 2);
    QVERIFY(rendered.cellAt(0, 0));
    QCOMPARE(rendered.cellAt(0, 0)->chars[0], uint32_t('i'));
    QVERIFY(rendered.cellAt(0, 3));
    QCOMPARE(rendered.cellAt(0, 3)->chars[0], uint32_t('l'));
}

// 回看期间锚点行被淘汰出历史时，回看区不能整片渲染成空白。传入一个早已
// 被淘汰的 anchorLine，快照仍应从当前历史末尾回退填充可见行。
void TerminalCoreTests::rendererSnapshotFallsBackWhenAnchorEvicted()
{
    TerminalCore core(4, 2);
    core.setScrollbackLimit(8);  // 小上限，逼早期行被淘汰
    QVERIFY(core.waitForIdle());
    // 写入远多于上限的行，使最早的历史行（含 lineId 1）被淘汰。
    for (int i = 0; i < 40; ++i)
        core.writeInput(QByteArrayLiteral("row\r\n"));
    QVERIFY(core.waitForIdle());

    const auto history = core.scrollbackSnapshot();
    QVERIFY(!history.empty());
    // lineId 1 是最早的行，此时应已被淘汰，lineById 命不中。
    QVERIFY(history.firstLineId() > 1);

    // 传入早已淘汰的 anchorLine=1，回看 2 行。修复前 historyViewport 为空，
    // 回看行全默认（黑屏）；修复后回退到历史末尾，行内应有真实内容。
    std::vector<bool> dirty(2, true);
    const auto rendered = core.rendererSnapshot(dirty, 2, /*anchorLine=*/1, 0);
    const NovaTerm::Cell* cell = rendered.cellAt(0, 0);
    QVERIFY(cell);
    QCOMPARE(cell->chars[0], uint32_t('r'));  // "row" 的首字符，而非空白
    QCOMPARE(rendered.historyAnchor, history.lineInfoAt(history.lineCount() - 2).id);
    QVERIFY(rendered.historyAnchor != NovaTerm::LineId(1));
    QCOMPARE(core.rendererSnapshot(dirty, 0, 1, 0).historyAnchor, NovaTerm::LineId(0));
}

void TerminalCoreTests::liveRendererSnapshotDoesNotPublishHistoryTail()
{
    TerminalCore core(8, 2);
    core.writeInput(QByteArrayLiteral("first\r\nsecond\r\nthird"));
    QVERIFY(core.waitForIdle());
    const auto before = core.scrollbackStatistics();
    QVERIFY(before.activeLines > 0);

    std::vector<bool> dirty(2, true);
    const auto rendered = core.rendererSnapshot(dirty, 0);
    QVERIFY(rendered.cellAt(0, 0));
    const auto after = core.scrollbackStatistics();
    QCOMPARE(after.activeLines, before.activeLines);
    QCOMPARE(after.sealedChunks, before.sealedChunks);
}

void TerminalCoreTests::batchedScreenEditsMatchIncrementalInput()
{
    constexpr int columns = 40;
    constexpr int rows = 12;
    NovaTerm::ScreenBuffer batched(columns, rows);
    NovaTerm::ScreenBuffer incremental(columns, rows);
    ScrollbackBuffer batchedHistory;
    ScrollbackBuffer incrementalHistory;
    NovaTerm::VTAdapter batchAdapter(columns, rows, batched, batchedHistory, {});
    NovaTerm::VTAdapter incrementalAdapter(
        columns, rows, incremental, incrementalHistory, {});
    const QByteArray initial = "\x1b[2J\x1b[H";
    writeBytes(batchAdapter, initial);
    batchAdapter.flushDamage();
    writeBytes(incrementalAdapter, initial);
    incrementalAdapter.flushDamage();

    // 同一组定位、擦除和滚动操作，改变分批边界不应改变最终屏幕。
    // 字母表额外覆盖宽字符（UTF-8 多字节，跨分批边界）与 SGR 属性/颜色，
    // 用于守住按行批量同步对 width/属性/前景背景色的等价性。
    quint32 seed = 42;
    const auto next = [&seed]() {
        seed = seed * 1664525U + 1013904223U;
        return seed;
    };
    for (int batch = 0; batch < 200; ++batch) {
        QByteArray input;
        for (int operation = 0; operation < 20; ++operation) {
            switch (next() % 12) {
            case 0: input += "\r\n"; break;
            case 1: input += "\x1b[S"; break;
            case 2: input += "\x1b[T"; break;
            case 3: input += "\x1b[K"; break;
            case 4: input += "\x1b[P"; break;
            case 5:
                input += "\x1b[" + QByteArray::number(next() % rows + 1)
                    + ";" + QByteArray::number(next() % columns + 1) + "H";
                break;
            case 6: input += "\x1b[1m"; break;
            case 7: input += "\x1b[4m"; break;
            case 8: input += "\x1b[31;44m"; break;
            case 9: input += "\x1b[0m"; break;
            case 10: input += "\xe4\xb8\xad\xe6\x96\x87"; break; // 中文（宽字符）
            default: input += QByteArray(5, char('A' + next() % 26)); break;
            }
        }
        writeBytes(batchAdapter, input);
        batchAdapter.flushDamage();
        for (char byte : input) {
            writeBytes(incrementalAdapter, QByteArray(1, byte));
            incrementalAdapter.flushDamage();
        }
        for (int row = 0; row < rows; ++row) {
            for (int col = 0; col < columns; ++col) {
                const NovaTerm::Cell* batchedCell = batched.cellAt(row, col);
                const NovaTerm::Cell* incrementalCell =
                    incremental.cellAt(row, col);
                const QByteArray context = "batch=" + QByteArray::number(batch)
                    + " row=" + QByteArray::number(row)
                    + " col=" + QByteArray::number(col)
                    + " input=" + input.toHex();
                QVERIFY2(batchedCell->chars == incrementalCell->chars,
                         context.constData());
                QVERIFY2(batchedCell->width == incrementalCell->width, context.constData());
                QVERIFY2(std::memcmp(&batchedCell->attributes,
                                     &incrementalCell->attributes,
                                     sizeof(NovaTerm::CellAttributes)) == 0,
                         context.constData());
                QVERIFY2(std::memcmp(&batchedCell->foreground,
                                     &incrementalCell->foreground,
                                     sizeof(NovaTerm::TerminalColor)) == 0,
                         context.constData());
                QVERIFY2(std::memcmp(&batchedCell->background,
                                     &incrementalCell->background,
                                     sizeof(NovaTerm::TerminalColor)) == 0,
                         context.constData());
            }
        }
    }
}

void TerminalCoreTests::fullScreenScrollPreservesContent()
{
    TerminalCore core(8, 3);
    core.setScrollbackLimit(10);
    QVERIFY(core.waitForIdle());

    core.writeInput(QByteArrayLiteral(
        "line1\r\nline2\r\nline3\r\nline4"));
    QVERIFY(core.waitForIdle());

    NovaTerm::Cell cell;
    QVERIFY(core.getCell(0, 4, cell));
    QCOMPARE(cell.chars[0], uint32_t('2'));
    QVERIFY(core.getCell(1, 4, cell));
    QCOMPARE(cell.chars[0], uint32_t('3'));
    QVERIFY(core.getCell(2, 4, cell));
    QCOMPARE(cell.chars[0], uint32_t('4'));

    QCOMPARE(core.scrollbackLineCount(), 1);
    QVERIFY(core.getScrollbackCell(0, 4, cell));
    QCOMPARE(cell.chars[0], uint32_t('1'));

    // Resize forces libvterm to normalize its row ring before reallocation.
    core.resize(10, 4);
    QVERIFY(core.waitForIdle());
    QCOMPARE(core.columns(), 10);
    QCOMPARE(core.rows(), 4);
}

void TerminalCoreTests::reverseIndexScrollPreservesContent()
{
    TerminalCore core(8, 3);
    core.writeInput(QByteArrayLiteral(
        "\x1b[1;1HA\x1b[2;1HB\x1b[3;1HC\x1b[1;1H\x1bM"));
    QVERIFY(core.waitForIdle());

    NovaTerm::Cell cell;
    QVERIFY(core.getCell(0, 0, cell));
    QCOMPARE(cell.chars[0], uint32_t(0));
    QVERIFY(core.getCell(1, 0, cell));
    QCOMPARE(cell.chars[0], uint32_t('A'));
    QVERIFY(core.getCell(2, 0, cell));
    QCOMPARE(cell.chars[0], uint32_t('B'));
}

void TerminalCoreTests::partialScrollRegionPreservesOutsideRows()
{
    TerminalCore core(8, 4);
    // First create a non-zero full-screen row offset, then overwrite the
    // visible rows before exercising the conservative partial-scroll path.
    core.writeInput(QByteArrayLiteral(
        "1\r\n2\r\n3\r\n4\r\n5"
        "\x1b[1;1HA\x1b[2;1HB\x1b[3;1HC\x1b[4;1HD"
        "\x1b[2;4r\x1b[4;1H\n"));
    QVERIFY(core.waitForIdle());

    NovaTerm::Cell cell;
    QVERIFY(core.getCell(0, 0, cell));
    QCOMPARE(cell.chars[0], uint32_t('A'));
    QVERIFY(core.getCell(1, 0, cell));
    QCOMPARE(cell.chars[0], uint32_t('C'));
    QVERIFY(core.getCell(2, 0, cell));
    QCOMPARE(cell.chars[0], uint32_t('D'));
    QVERIFY(core.getCell(3, 0, cell));
    QCOMPARE(cell.chars[0], uint32_t(0));
}

void TerminalCoreTests::alternateResizeRestoresVisibleCursor()
{
    TerminalCore core(80, 24);
    core.writeInput("\x1b[24;1H\x1b[?1049h");
    QVERIFY(core.waitForIdle());
    core.resize(80, 12);
    QVERIFY(core.waitForIdle());
    core.writeInput("\x1b[12;1H\x1b[?1049l");
    QVERIFY(core.waitForIdle());
    QCOMPARE(core.rendererSnapshot({}, 0).cursor.position.row, 11);
}

void TerminalCoreTests::alternateResizeBackfillKeepsShellCursor()
{
    TerminalCore core(40, 4);
    core.writeInput("1\r\n2\r\n3\r\n4\r\n$ codex\r\n\x1b[?1049h\x1b[HTUI");
    QVERIFY(core.waitForIdle());
    core.resize(40, 6);
    QVERIFY(core.waitForIdle());
    core.writeInput("\x1b[?1049lToken usage");
    QVERIFY(core.waitForIdle());
    const auto screen = core.snapshot();
    QCOMPARE(screen.cellAt(4, 0)->chars[0], uint32_t('$'));
    QCOMPARE(screen.cellAt(5, 0)->chars[0], uint32_t('T'));
    QCOMPARE(screen.cursor.position.row, 5);
}

void TerminalCoreTests::alternateWidthChangeKeepsShellCursor()
{
    TerminalCore core(24, 6);
    core.writeInput("0123456789abcdef\r\n$ codex\r\n\x1b[?1049h\x1b[HTUI");
    QVERIFY(core.waitForIdle());
    core.resize(12, 6);
    QVERIFY(core.waitForIdle());
    core.writeInput("\x1b[?1049lToken usage");
    QVERIFY(core.waitForIdle());
    const auto screen = core.snapshot();
    QCOMPARE(screen.cellAt(2, 0)->chars[0], uint32_t('$'));
    QCOMPARE(screen.cellAt(3, 0)->chars[0], uint32_t('T'));
    QCOMPARE(screen.cursor.position.row, 3);
}

void TerminalCoreTests::alternateResetKeepsCursorSlotsSeparate()
{
    TerminalCore core(20, 12);
    core.writeInput("\x1b[10;1H\x1b[?1049h\x1b[!p\x1b[2;3H\x1b" "7");
    QVERIFY(core.waitForIdle());
    QVERIFY(core.isAlternateScreen());
    core.writeInput("\x1b[?1049l");
    QVERIFY(core.waitForIdle());
    QCOMPARE(core.cursorPosition().row, 9);
    QCOMPARE(core.cursorPosition().col, 0);
    core.writeInput("\x1b[?1049h\x1b" "c");
    QVERIFY(core.waitForIdle());
    QVERIFY(!core.isAlternateScreen());
}

void TerminalCoreTests::resizedSparseSnapshotContainsEveryRow()
{
    TerminalCore core(80, 12);
    const std::vector<bool> dirty(12, false);
    core.writeInput("\x1b[?1049h");
    QVERIFY(core.waitForIdle());
    for (const auto rows : {12, 8, 20}) {
        core.resize(40, rows);
        QVERIFY(core.waitForIdle());
        const auto frame = core.rendererSnapshot(dirty, 0, 0, 0, core.modelRevision(), 80);
        QCOMPARE(frame.rows, rows);
        QCOMPARE(frame.columns, 40);
        for (int row = 0; row < rows; ++row)
            QVERIFY(frame.cellAt(row, 39));
    }
}

void TerminalCoreTests::alternateSnapshotIgnoresHistoryOffset()
{
    TerminalCore core(20, 3);
    core.writeInput("H\r\nI\r\nJ\r\nK\x1b[?1049h\x1b[HA\x1b[2;1HB\x1b[3;1HC");
    QVERIFY(core.waitForIdle());
    const auto snapshot = core.rendererSnapshot({}, 1);
    QCOMPARE(snapshot.historyAnchor, 0u);
    QCOMPARE(snapshot.cellAt(0, 0)->chars[0], uint32_t('A'));
    QCOMPARE(snapshot.cellAt(2, 0)->chars[0], uint32_t('C'));
}

void TerminalCoreTests::alternateCornersPublishSparseDamage()
{
    TerminalCore core(120, 40);
    core.writeInput("\x1b[?1049h");
    QVERIFY(core.waitForIdle());
    QCoreApplication::processEvents();
    QSignalSpy damage(&core, &TerminalCore::damage);
    core.writeInput("\x1b[1;1HX\x1b[40;119HY");
    QVERIFY(core.waitForIdle());
    QTRY_VERIFY(!damage.isEmpty());
    int cells = 0;
    for (const auto& call : damage) {
        const auto rect = call[0].value<NovaTerm::DirtyRegion>();
        cells += (rect.endRow - rect.startRow) * (rect.endColumn - rect.startColumn);
    }
    QVERIFY(cells <= 16);
}

void TerminalCoreTests::eraseEitherHalfOfWideGlyph()
{
    for (int column : {8, 9}) {
        TerminalCore core(20, 3);
        core.writeInput("\x1b[?1049h\x1b[1;8H\xe4\xb8\xad");
        QVERIFY(core.waitForIdle());
        core.writeInput(QByteArray("\x1b[1;") + QByteArray::number(column) + "H\x1b[X");
        QVERIFY(core.waitForIdle());
        const auto screen = core.snapshot();
        for (int index : {7, 8}) {
            QCOMPARE(screen.cellAt(0, index)->chars[0], 0u);
            QCOMPARE(screen.cellAt(0, index)->width, 1);
        }
    }
}

void TerminalCoreTests::wideHalfOverwriteIsIndependentOfFlush()
{
    for (const bool split : {false, true}) {
        for (const int column : {8, 9}) {
            TerminalCore core(20, 3);
            QByteArray prefix("\x1b[?1049h\x1b[1;8H\xe4\xb8\xad");
            if (split) {
                core.writeInput(prefix);
                QVERIFY(core.waitForIdle());
                prefix.clear();
            }
            core.writeInput(prefix + "\x1b[1;" + QByteArray::number(column) + "H\x1b[4mX");
            QVERIFY(core.waitForIdle());
            const auto snapshot = core.snapshot();
            for (int col = 8; col <= 9; ++col) {
                const auto* cell = snapshot.cellAt(0, col - 1);
                QCOMPARE(cell->width, 1);
                QCOMPARE(cell->chars[0], col == column ? uint32_t('X') : 0u);
                QCOMPARE(bool(cell->attributes.underline), col == column);
            }
        }
    }
}

void TerminalCoreTests::nonprintingCodepointKeepsTextPosition()
{
    TerminalCore core(20, 3);
    core.writeInput(QStringLiteral("abc\u0080Z").toUtf8());
    QVERIFY(core.waitForIdle());
    const auto screen = core.snapshot();
    QCOMPARE(screen.cellAt(0, 2)->chars[0], uint32_t('c'));
    QCOMPARE(screen.cellAt(0, 3)->chars[0], uint32_t('Z'));
    QCOMPARE(core.cursorPosition().col, 4);
}

void TerminalCoreTests::alternateScreenKeepsIndependentRowRing()
{
    TerminalCore core(8, 3);
    core.writeInput(QByteArrayLiteral(
        "p1\r\np2\r\np3\r\np4"
        "\x1b[?1049h"
        "a1\r\na2\r\na3\r\na4"
        "\x1b[?1049l"));
    QVERIFY(core.waitForIdle());

    NovaTerm::Cell cell;
    QVERIFY(core.getCell(0, 0, cell));
    QCOMPARE(cell.chars[0], uint32_t('p'));
    QVERIFY(core.getCell(0, 1, cell));
    QCOMPARE(cell.chars[0], uint32_t('2'));
    QVERIFY(core.getCell(2, 1, cell));
    QCOMPARE(cell.chars[0], uint32_t('4'));
}

namespace {

// 把字面量入队（BoundedByteQueue 现接收 ByteView）。
bool enqueueLiteral(NovaTerm::BoundedByteQueue& queue, const char* text,
                    int timeoutMs = 0)
{
    return queue.enqueue(
        NovaTerm::ByteView(text, NovaTerm::isize(std::strlen(text))), timeoutMs);
}

// 取出至多 maxBytes 字节为 QByteArray（take 现填充调用方缓冲）。
QByteArray takeBytes(NovaTerm::BoundedByteQueue& queue, NovaTerm::isize maxBytes,
                     int timeoutMs = 0)
{
    QByteArray buffer(maxBytes, Qt::Uninitialized);
    const NovaTerm::isize taken =
        queue.take(buffer.data(), maxBytes, timeoutMs);
    buffer.resize(taken);
    return buffer;
}

} // namespace

void TerminalCoreTests::boundedByteQueuePreservesOrderAndBackpressure()
{
    NovaTerm::BoundedByteQueue queue(8);

    QVERIFY(enqueueLiteral(queue, "abcdef"));
    QCOMPARE(takeBytes(queue, 4), QByteArrayLiteral("abcd"));
    QVERIFY(enqueueLiteral(queue, "WXYZ"));
    QCOMPARE(takeBytes(queue, 8), QByteArrayLiteral("efWXYZ"));

    QVERIFY(enqueueLiteral(queue, "12345678"));
    QVERIFY(!enqueueLiteral(queue, "x"));
    const auto statistics = queue.statistics();
    QCOMPARE(statistics.capacity, NovaTerm::isize(8));
    QCOMPARE(statistics.highWatermark, NovaTerm::isize(8));
    QVERIFY(statistics.producerWaits >= 1);
}

void TerminalCoreTests::boundedByteQueueWakesBlockedProducer()
{
    NovaTerm::BoundedByteQueue queue(8);
    QVERIFY(enqueueLiteral(queue, "12345678"));

    std::atomic<bool> completed{false};
    std::thread producer([&]() {
        const bool accepted = enqueueLiteral(queue, "x", -1);
        completed.store(accepted, std::memory_order_release);
    });

    QTRY_VERIFY_WITH_TIMEOUT(queue.statistics().producerWaits > 0, 1000);
    QVERIFY(!completed.load(std::memory_order_acquire));
    QCOMPARE(takeBytes(queue, 1), QByteArrayLiteral("1"));
    producer.join();
    QVERIFY(completed.load(std::memory_order_acquire));
    QCOMPARE(takeBytes(queue, 8), QByteArrayLiteral("2345678x"));
}

// Parser 同时消费字节与命令。字节队列为空时，命令事件必须能打断无限等待；
// 否则移除 5ms 轮询后，resize、键盘等命令会永久滞留。
void TerminalCoreTests::boundedByteQueueWakesIdleConsumer()
{
    NovaTerm::BoundedByteQueue queue(8);
    std::atomic<bool> entered{false};
    std::atomic<NovaTerm::isize> taken{-1};
    std::thread consumer([&]() {
        char value = 0;
        entered.store(true, std::memory_order_release);
        taken.store(queue.take(&value, 1, -1), std::memory_order_release);
    });

    for (int attempt = 0;
         attempt < 100 && !entered.load(std::memory_order_acquire);
         ++attempt) {
        QTest::qWait(1);
    }
    const bool enteredWait = entered.load(std::memory_order_acquire);
    QTest::qWait(20);
    const bool wasBlocked = taken.load(std::memory_order_acquire) < 0;

    queue.wakeConsumer();
    for (int attempt = 0;
         attempt < 1000 && taken.load(std::memory_order_acquire) < 0;
         ++attempt) {
        QTest::qWait(1);
    }
    if (taken.load(std::memory_order_acquire) < 0)
        queue.stop();
    consumer.join();

    QVERIFY2(enteredWait, "consumer thread did not start");
    QVERIFY2(wasBlocked, "empty queue did not block the consumer");
    QCOMPARE(taken.load(std::memory_order_acquire), NovaTerm::isize(0));
}

void TerminalCoreTests::parserInputBackpressureDoesNotBlockCaller()
{
    TerminalCore core(80, 24);
    QSignalSpy backpressureSpy(
        &core, &TerminalCore::inputBackpressureChanged);

    QElapsedTimer timer;
    timer.start();
    const QByteArray input(64 * 1024 * 1024, 'x');
    TerminalCore::InputWriteResult result = core.writeInput(input);
    QVERIFY(!result.fullyAccepted());
    QVERIFY(result.backpressured);
    QVERIFY(result.acceptedBytes > 0);
    QVERIFY(result.acceptedBytes < input.size());
    QVERIFY2(timer.elapsed() < 1000,
             "writeInput blocked instead of reporting bounded overload");

    qsizetype offset = result.acceptedBytes;
    while (offset < input.size()) {
        result = core.writeInput(QByteArrayView(input).sliced(offset));
        offset += result.acceptedBytes;
        if (!result.fullyAccepted())
            QTest::qWait(1);
    }

    QTRY_VERIFY_WITH_TIMEOUT(backpressureSpy.count() >= 1, 1000);
    QCOMPARE(backpressureSpy.first().at(0).toBool(), true);
    QVERIFY(core.waitForIdle(10'000));
    const auto statistics = core.queueStatistics();
    QCOMPARE(statistics.totalEnqueued, uint64_t(input.size()));
    QCOMPARE(statistics.totalDequeued, uint64_t(input.size()));
    QTRY_VERIFY_WITH_TIMEOUT(
        backpressureSpy.last().at(0).toBool() == false, 1000);
}

void TerminalCoreTests::parserWorkerBatchesAndPublishes()
{
    TerminalCore core(80, 24);
    QByteArray input;
    input.reserve(256 * 1024);
    while (input.size() < 256 * 1024)
        input += QByteArrayLiteral("P2 asynchronous parser line\r\n");

    for (qsizetype offset = 0; offset < input.size(); offset += 4096)
        core.writeInput(input.mid(offset, 4096));

    QVERIFY(core.waitForIdle(10'000));
    const auto statistics = core.queueStatistics();
    QCOMPARE(statistics.totalEnqueued, statistics.totalDequeued);
    QVERIFY(statistics.totalEnqueued >= uint64_t(input.size()));
    QVERIFY(core.scrollbackLineCount() > 0);
}

void TerminalCoreTests::closingDoesNotDrainPendingInput()
{
    auto core = std::make_unique<TerminalCore>(80, 24);
    // 填入远超解析队列容量（8 MiB）的字节：writeInput 触发背压后即返回，
    // 约 8 MiB 留在队列里等待解析。
    core->writeInput(QByteArray(32 * 1024 * 1024, 'x'));

    // 立即销毁并计时。修复前析构会 waitForIdle 排空整个 8 MiB 积压（Debug
    // 下数百毫秒~数秒）；修复后只等 worker 完成当前一批即退出。给一个既
    // 明显低于旧上限 5 秒、又宽于单批解析的界限。
    QElapsedTimer timer;
    timer.start();
    core.reset();
    const qint64 elapsed = timer.elapsed();
    QVERIFY2(elapsed < 1500,
             qPrintable(QStringLiteral("关闭耗时 %1ms，疑似仍在排空队列")
                            .arg(elapsed)));
}

void TerminalCoreTests::resizeAndShutdownUnderLoad()
{
    for (int iteration = 0; iteration < 10; ++iteration) {
        auto core = std::make_unique<TerminalCore>(80, 24);
        core->writeInput(QByteArray(128 * 1024, 'x'));
        core->resize(100 + iteration, 30 + iteration);
        QVERIFY(core->waitForIdle(10'000));
        QCOMPARE(core->columns(), 100 + iteration);
        QCOMPARE(core->rows(), 30 + iteration);
    }
}

// 核心 KeyMapper 不依赖 Qt：直接以核心输入类型（Key/KeyModifier/码点）
// 验证到 libvterm 键码/修饰符/控制字符的映射。此前 KeyMapper 零覆盖。
void TerminalCoreTests::keyMapperMapsSpecialKeysAndModifiers()
{
    VTermKey key = VTERM_KEY_NONE;
    QVERIFY(KeyMapper::keyToVTermKey(NovaTerm::Key::Enter, key));
    QCOMPARE(key, VTERM_KEY_ENTER);
    QVERIFY(KeyMapper::keyToVTermKey(NovaTerm::Key::Up, key));
    QCOMPARE(key, VTERM_KEY_UP);
    QVERIFY(KeyMapper::keyToVTermKey(NovaTerm::Key::PageDown, key));
    QCOMPARE(key, VTERM_KEY_PAGEDOWN);
    QVERIFY(KeyMapper::keyToVTermKey(NovaTerm::Key::F5, key));
    QCOMPARE(key, static_cast<VTermKey>(VTERM_KEY_FUNCTION(5)));
    // None 与文本键无映射，调用方据此回退到字符输入路径。
    QVERIFY(!KeyMapper::keyToVTermKey(NovaTerm::Key::None, key));

    using NovaTerm::KeyModifier;
    QCOMPARE(int(KeyMapper::modToVTermMod(KeyModifier::None)),
             int(VTERM_MOD_NONE));
    QCOMPARE(int(KeyMapper::modToVTermMod(KeyModifier::Ctrl)),
             int(VTERM_MOD_CTRL));
    QCOMPARE(int(KeyMapper::modToVTermMod(
                 KeyModifier::Ctrl | KeyModifier::Shift | KeyModifier::Alt)),
             int(VTERM_MOD_CTRL | VTERM_MOD_SHIFT | VTERM_MOD_ALT));
}

void TerminalCoreTests::keyMapperMapsControlCharacters()
{
    uint32_t codepoint = 0xFFFF;
    // Ctrl+A..Z → 0x01..0x1A（大小写均可）。
    QVERIFY(KeyMapper::codepointToControlCharacter('A', codepoint));
    QCOMPARE(codepoint, uint32_t(0x01));
    QVERIFY(KeyMapper::codepointToControlCharacter('c', codepoint));
    QCOMPARE(codepoint, uint32_t(0x03));  // Ctrl+C → ETX
    // 符号控制字符。
    QVERIFY(KeyMapper::codepointToControlCharacter('[', codepoint));
    QCOMPARE(codepoint, uint32_t(0x1B));  // ESC
    QVERIFY(KeyMapper::codepointToControlCharacter('?', codepoint));
    QCOMPARE(codepoint, uint32_t(0x7F));  // DEL
    QVERIFY(KeyMapper::codepointToControlCharacter(' ', codepoint));
    QCOMPARE(codepoint, uint32_t(0x00));  // Ctrl+Space → NUL
    // 无对应控制字符的普通码点返回 false。
    QVERIFY(!KeyMapper::codepointToControlCharacter('1', codepoint));
}

// AltGr（Windows 上报为 Ctrl+Alt）产生的可打印字符必须原样发送，不能被
// 当成 Ctrl 控制字符。回归 AltGr+Q=@ 误发 0x11(XOFF) 冻结显示的缺陷。
void TerminalCoreTests::altGrProducesPrintableCharacterNotControlCode()
{
    TerminalCore core(20, 4);
    QSignalSpy outputSpy(&core, &TerminalCore::outputData);
    // 德语键盘 AltGr+Q 产生 '@'：物理键仍是 Q，text 是 "@"，修饰符是
    // Ctrl|Alt（Qt 在 Windows 上如此上报 AltGr）。
    QKeyEvent event(QEvent::KeyPress, Qt::Key_Q,
                    Qt::ControlModifier | Qt::AltModifier, QStringLiteral("@"));
    core.processKeyPress(&event);
    QVERIFY(core.waitForIdle());
    QTRY_VERIFY(!outputSpy.isEmpty());

    QByteArray output;
    for (const auto& arguments : outputSpy)
        output += arguments.at(0).toByteArray();
    QCOMPARE(output, QByteArrayLiteral("@"));
    // 断言没有误发 XOFF（0x11 = Ctrl+Q）。
    QVERIFY(!output.contains('\x11'));
}

// Shift+Space 必须发送普通空格，而非 libvterm 对 Shift+Space 特判产生的
// CSI 32;2u。
void TerminalCoreTests::shiftSpaceSendsPlainSpace()
{
    TerminalCore core(20, 4);
    QSignalSpy outputSpy(&core, &TerminalCore::outputData);
    QKeyEvent event(QEvent::KeyPress, Qt::Key_Space,
                    Qt::ShiftModifier, QStringLiteral(" "));
    core.processKeyPress(&event);
    QVERIFY(core.waitForIdle());
    QTRY_VERIFY(!outputSpy.isEmpty());

    QByteArray output;
    for (const auto& arguments : outputSpy)
        output += arguments.at(0).toByteArray();
    QCOMPARE(output, QByteArrayLiteral(" "));
}

// 单独的 Alt+字母仍应作为 meta，即以 ESC 前缀发送 —— 确认 AltGr 修复没有
// 误伤真正的 Alt 组合。
void TerminalCoreTests::altLetterSendsMetaEscapePrefix()
{
    TerminalCore core(20, 4);
    QSignalSpy outputSpy(&core, &TerminalCore::outputData);
    QKeyEvent event(QEvent::KeyPress, Qt::Key_A,
                    Qt::AltModifier, QStringLiteral("a"));
    core.processKeyPress(&event);
    QVERIFY(core.waitForIdle());
    QTRY_VERIFY(!outputSpy.isEmpty());

    QByteArray output;
    for (const auto& arguments : outputSpy)
        output += arguments.at(0).toByteArray();
    QCOMPARE(output, QByteArrayLiteral("\x1b""a"));
}


void TerminalCoreTests::alternateScreenPreservesSavedCursor_data()
{
    QTest::addColumn<QByteArray>("save");
    QTest::addColumn<QByteArray>("restore");
    QTest::addColumn<bool>("fragmented");
    for (const bool fragmented : {false, true}) {
        const QByteArray suffix = fragmented ? "-fragmented" : "-batched";
        QTest::newRow(("dec" + suffix).constData())
            << QByteArray("\x1b" "7") << QByteArray("\x1b" "8") << fragmented;
        QTest::newRow(("ansi" + suffix).constData())
            << QByteArray("\x1b[s") << QByteArray("\x1b[u") << fragmented;
        QTest::newRow(("1048" + suffix).constData())
            << QByteArray("\x1b[?1048h") << QByteArray("\x1b[?1048l") << fragmented;
    }
}

void TerminalCoreTests::alternateScreenPreservesSavedCursor()
{
    QFETCH(QByteArray, save);
    QFETCH(QByteArray, restore);
    QFETCH(bool, fragmented);
    TerminalCore core(40, 12);
    const auto feed = [&core, fragmented](const QByteArray& bytes) {
        if (!fragmented) {
            core.writeInput(bytes);
            return core.waitForIdle();
        }
        for (const char byte : bytes) {
            core.writeInput(QByteArray(1, byte));
            if (!core.waitForIdle())
                return false;
        }
        return true;
    };
    // 重复进入/退出，验证主屏正文、光标属性、画笔与保存槽均不受备用屏污染。
    for (int iteration = 0; iteration < 2; ++iteration) {
        QVERIFY(feed("\x1b[10;1Hshell$\x1b[31m\x1b[4 q\x1b[?25h"));
        const auto primary = core.snapshot();
        QVERIFY(feed("\x1b[?1049h\x1b[2;3H\x1b[32m\x1b[6 q"
                     + save + "\x1b[5;9H\x1b[34m\x1b[2 q" + restore));
        QVERIFY(core.terminalState().alternateScreen);
        QCOMPARE(core.cursorPosition().row, 1);
        QCOMPARE(core.cursorPosition().col, 2);
        QCOMPARE(core.cursorShape(), NovaTerm::CursorShape::BarLeft);
        QVERIFY(feed("A"));
        QCOMPARE(core.snapshot().cellAt(1, 2)->foreground.index, uint8_t(2));
        QVERIFY(feed("\x1b[?1049l"));
        QVERIFY(!core.terminalState().alternateScreen);
        QCOMPARE(core.cursorPosition().row, 9);
        QCOMPARE(core.cursorPosition().col, 6);
        QCOMPARE(core.cursorShape(), NovaTerm::CursorShape::Underline);
        QVERIFY(core.cursorVisible());
        const auto restored = core.snapshot();
        for (int row = 0; row < primary.rows; ++row) {
            for (int col = 0; col < primary.columns; ++col)
                QCOMPARE(restored.cellAt(row, col)->chars, primary.cellAt(row, col)->chars);
        }
        QVERIFY(feed("X"));
        QCOMPARE(core.snapshot().cellAt(9, 6)->foreground.index, uint8_t(1));
    }
}

void TerminalCoreTests::ansiCursorSaveRestoreDoesNotMoveOrDamage()
{
    TerminalCore core(40, 12);
    core.writeInput(QByteArrayLiteral("\x1b[10;7H"));
    QVERIFY(core.waitForIdle());
    QCoreApplication::processEvents();
    QSignalSpy damage(&core, &TerminalCore::damage);
    core.writeInput(QByteArrayLiteral("\x1b[s"));
    QVERIFY(core.waitForIdle());
    QCOMPARE(core.cursorPosition().row, 9);
    QCOMPARE(core.cursorPosition().col, 6);
    core.writeInput(QByteArrayLiteral("\x1b[H\x1b[u"));
    QVERIFY(core.waitForIdle());
    QCOMPARE(core.cursorPosition().row, 9);
    QCOMPARE(core.cursorPosition().col, 6);
    QCoreApplication::processEvents();
    QCOMPARE(damage.count(), 0);
}


void TerminalCoreTests::cursorSaveRespectsLeftRightMarginMode()
{
    TerminalCore core(40, 12);
    // DECLRMM 开启后 CSI s 仍须设置左右边距；关闭后才解释为保存光标。
    core.writeInput(QByteArrayLiteral("\x1b[?69h\x1b[5;20s\x1b[?6hX"));
    QVERIFY(core.waitForIdle());
    QCOMPARE(core.cursorPosition().col, 5);
    QCOMPARE(core.snapshot().cellAt(0, 4)->chars[0], uint32_t('X'));
    core.writeInput(QByteArrayLiteral("\x1b[?6l\x1b[?69l\x1b[8;9H\x1b[s"));
    QVERIFY(core.waitForIdle());
    // 带私有前缀的 u（例如键盘协议查询）不能被误当成 SCORC。
    core.writeInput(QByteArrayLiteral("\x1b[2;3H\x1b[?u\x1b[>1u\x1b[<u"));
    QVERIFY(core.waitForIdle());
    QCOMPARE(core.cursorPosition().row, 1);
    QCOMPARE(core.cursorPosition().col, 2);
    core.writeInput(QByteArrayLiteral("\x1b[u"));
    QVERIFY(core.waitForIdle());
    QCOMPARE(core.cursorPosition().row, 7);
    QCOMPARE(core.cursorPosition().col, 8);
}


void TerminalCoreTests::cursorProbeBeforeAlternateScreenRestoresShellPosition()
{
    TerminalCore core(40, 12);
    // 模拟通用 TUI 的启动探测：保存位置、临时归位探测、恢复，再进入备用屏。
    // 主屏光标下方刻意留旧正文，确保退出不会把光标插到旧输出前面。
    core.writeInput(QByteArrayLiteral("\x1b[11;1Hprevious-output\x1b[10;1Hshell$"));
    QVERIFY(core.waitForIdle());
    const auto before = core.snapshot();
    core.writeInput(QByteArrayLiteral(
        "\x1b[s\x1b[H\x1b[6n\x1b[u\x1b[s\x1b[?1049h"
        "\x1b[2J\x1b[2;3HTUI\x1b[?1049l"));
    QVERIFY(core.waitForIdle());
    const auto after = core.snapshot();
    QCOMPARE(after.cursor.position.row, before.cursor.position.row);
    QCOMPARE(after.cursor.position.col, before.cursor.position.col);
    QVERIFY(!core.terminalState().alternateScreen);
    for (int row = 0; row < before.rows; ++row) {
        for (int col = 0; col < before.columns; ++col)
            QCOMPARE(after.cellAt(row, col)->chars, before.cellAt(row, col)->chars);
    }
}

void TerminalCoreTests::mouseTrackingModeFollowsParserState()
{
    TerminalCore core(80, 24);
    QCOMPARE(core.mouseTrackingMode(), NovaTerm::MouseTrackingMode::None);
    QVERIFY(!core.isAlternateScreen());

    core.writeInput(QByteArrayLiteral("\x1b[?1000h"));
    QVERIFY(core.waitForIdle());
    QCOMPARE(core.mouseTrackingMode(), NovaTerm::MouseTrackingMode::Click);

    core.writeInput(QByteArrayLiteral("\x1b[?1003h\x1b[?1049h"));
    QVERIFY(core.waitForIdle());
    QCOMPARE(core.mouseTrackingMode(), NovaTerm::MouseTrackingMode::Move);
    QVERIFY(core.isAlternateScreen());

    core.writeInput(QByteArrayLiteral("\x1b[?1003l\x1b[?1049l"));
    QVERIFY(core.waitForIdle());
    QCOMPARE(core.mouseTrackingMode(), NovaTerm::MouseTrackingMode::None);
    QVERIFY(!core.isAlternateScreen());
}

void TerminalCoreTests::wheelReportsMouseButtonsWithCellCoordinates()
{
    TerminalCore core(80, 24);
    core.writeInput(QByteArrayLiteral("\x1b[?1000h"));
    QVERIFY(core.waitForIdle());

    QSignalSpy outputSpy(&core, &TerminalCore::outputData);
    core.processWheel(true, 4, 9);
    QVERIFY(core.waitForIdle());
    QTRY_VERIFY(!outputSpy.isEmpty());

    QByteArray output;
    for (const auto& arguments : outputSpy)
        output += arguments.at(0).toByteArray();
    // X10 编码：滚轮没有配对 release，一次滚动只发按键 4（上滚）press，
    // Cb = (0+0x40)+0x20 = '`'；坐标为 col+0x21、row+0x21
    // （col=9→'*'、row=4→'%'）。SGR 模式下多发 button 4/5 release 会让
    // 部分 TUI 误判为点击释放。
    QCOMPARE(output, QByteArrayLiteral("\x1b[M`*%"));
}

void TerminalCoreTests::mousePressCarriesCellCoordinates()
{
    TerminalCore core(80, 24);
    core.writeInput(QByteArrayLiteral("\x1b[?1000h"));
    QVERIFY(core.waitForIdle());

    QSignalSpy outputSpy(&core, &TerminalCore::outputData);
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(30, 15),
                      QPointF(30, 15), Qt::LeftButton, Qt::LeftButton,
                      Qt::NoModifier);
    QMouseEvent release(QEvent::MouseButtonRelease, QPointF(30, 15),
                        QPointF(30, 15), Qt::LeftButton, Qt::NoButton,
                        Qt::NoModifier);
    core.processMousePress(&press, 1, 3);
    core.processMouseRelease(&release, 1, 3);
    QVERIFY(core.waitForIdle());
    QTRY_VERIFY(!outputSpy.isEmpty());

    QByteArray output;
    for (const auto& arguments : outputSpy)
        output += arguments.at(0).toByteArray();
    // 左键 press Cb=' '、release Cb='#'；坐标必须来自事件（col=3→'$'、
    // row=1→'"'）。旧实现从不调用 vterm_mouse_move，坐标恒为 '!'/' '。
    QCOMPARE(output, QByteArrayLiteral("\x1b[M $\"\x1b[M#$\""));
}

void TerminalCoreTests::mouseMoveReportsPositionInMoveMode()
{
    TerminalCore core(80, 24);
    core.writeInput(QByteArrayLiteral("\x1b[?1003h"));
    QVERIFY(core.waitForIdle());

    QSignalSpy outputSpy(&core, &TerminalCore::outputData);
    QMouseEvent move(QEvent::MouseMove, QPointF(50, 25), QPointF(50, 25),
                     Qt::NoButton, Qt::NoButton, Qt::NoModifier);
    core.processMouseMove(&move, 2, 5);
    QVERIFY(core.waitForIdle());
    QTRY_VERIFY(!outputSpy.isEmpty());

    QByteArray output;
    for (const auto& arguments : outputSpy)
        output += arguments.at(0).toByteArray();
    // MOVE 模式无按键移动：button 字段 4-1+0x20=35，Cb=35+0x20='C'；
    // col=5→'&'、row=2→'#'。
    QCOMPARE(output, QByteArrayLiteral("\x1b[MC&#"));
}

void TerminalCoreTests::alternateScrollSendsCursorKeys()
{
    TerminalCore core(80, 24);
    QSignalSpy outputSpy(&core, &TerminalCore::outputData);
    core.sendAlternateScroll(true, 2);
    core.sendAlternateScroll(false, 1);
    QVERIFY(core.waitForIdle());
    QTRY_VERIFY(!outputSpy.isEmpty());

    QByteArray output;
    for (const auto& arguments : outputSpy)
        output += arguments.at(0).toByteArray();
    // 普通光标键模式（非 application）下 ↑=CSI A、↓=CSI B。
    QCOMPARE(output, QByteArrayLiteral("\x1b[A\x1b[A\x1b[B"));
}

void TerminalCoreTests::osc52WriteDecodesAndEmitsClipboardSignal()
{
    TerminalCore core(80, 24);
    QSignalSpy clipboardSpy(&core, &TerminalCore::clipboardWriteRequested);

    // "hello" 的 base64 为 aGVsbG8=。opencode/htop 等经 OSC 52 写系统
    // 剪贴板；此前 NovaTerm 未注册选区回调，序列被静默丢弃，表现为
    // 应用提示已复制但剪贴板没内容。
    core.writeInput(QByteArrayLiteral("\x1b]52;c;aGVsbG8=\x07"));
    QVERIFY(core.waitForIdle());
    QTRY_COMPARE(clipboardSpy.size(), 1);
    QCOMPARE(clipboardSpy.at(0).at(0).toInt(),
             int(NovaTerm::Selection::Clipboard));
    QCOMPARE(clipboardSpy.at(0).at(1).toString(), QStringLiteral("hello"));

    // 空载荷 = 清除剪贴板。
    core.writeInput(QByteArrayLiteral("\x1b]52;c;\x07"));
    QVERIFY(core.waitForIdle());
    QTRY_COMPARE(clipboardSpy.size(), 2);
    QVERIFY(clipboardSpy.at(1).at(1).toString().isEmpty());
}

void TerminalCoreTests::osc52QueryAnswerEncodesClipboardAsBase64()
{
    NovaTerm::ScreenBuffer screen(40, 12);
    ScrollbackBuffer history;
    std::string output;
    NovaTerm::VTAdapter::Observer observer;
    observer.output = [&output](NovaTerm::ByteView data) {
        output.append(data.data, size_t(data.size));
    };
    NovaTerm::VTAdapter adapter(40, 12, screen, history,
                               std::move(observer));

    // "hi" 的 base64 为 aGk=；应答只保留 Clipboard 位（c），即使查询
    // 带多个目标位。libvterm 以 ST（ESC \）结尾，不是 BEL。
    adapter.sendSelection(int(NovaTerm::Selection::Clipboard)
                              | int(NovaTerm::Selection::Primary),
                          std::string("hi"));
    QCOMPARE(QByteArray(output.data(), int(output.size())),
             QByteArrayLiteral("\x1b]52;c;aGk=\x1b\\"));
}

void TerminalCoreTests::osc52QueryIsNotAnsweredByDefault()
{
    TerminalCore core(80, 24);
    // 默认不回答 OSC 52 读取查询：应答等于允许远端程序读走本机剪贴板，
    // 属剪贴板外泄向量；显式开启后才应答（本测试为 GUI-less 环境，
    // 开启路径的剪贴板读取不可用，编码正确性由上一个用例覆盖）。
    QSignalSpy outputSpy(&core, &TerminalCore::outputData);
    core.writeInput(QByteArrayLiteral("\x1b]52;c;?\x07"));
    QVERIFY(core.waitForIdle());
    QTest::qWait(50);
    QVERIFY2(outputSpy.isEmpty(),
             "OSC 52 query must not be answered unless explicitly enabled");
}

// 构造 tmux DCS passthrough：外层 ESC P "tmux;" + ESC 加倍的载荷 + ST。
static QByteArray tmuxWrap(const QByteArray& inner)
{
    QByteArray escaped = inner;
    escaped.replace('\x1b', QByteArrayLiteral("\x1b\x1b"));
    return QByteArrayLiteral("\x1bPtmux;") + escaped
        + QByteArrayLiteral("\x1b\\");
}

void TerminalCoreTests::tmuxPassthroughOsc52ReachesClipboard()
{
    TerminalCore core(80, 24);
    QSignalSpy clipboardSpy(&core, &TerminalCore::clipboardWriteRequested);

    // vim/nvim 的 osc52 provider、opencode、claude code 在 tmux 内会把
    // OSC 52 自包裹成 DCS passthrough，期望外层终端解开按普通输入处理。
    const QByteArray wrapped = tmuxWrap(
        QByteArrayLiteral("\x1b]52;c;aGVsbG8=\x07"));
    core.writeInput(wrapped);
    QVERIFY(core.waitForIdle());
    QTRY_COMPARE(clipboardSpy.size(), 1);
    QCOMPARE(clipboardSpy.at(0).at(0).toInt(),
             int(NovaTerm::Selection::Clipboard));
    QCOMPARE(clipboardSpy.at(0).at(1).toString(), QStringLiteral("hello"));

    // 包裹序列不得作为正文打印到屏幕上。
    NovaTerm::Cell cell;
    QVERIFY(core.getCell(0, 0, cell));
    QVERIFY(cell.chars[0] == 0 || cell.chars[0] == ' ');
}

void TerminalCoreTests::tmuxPassthroughSurvivesFragmentedInput()
{
    TerminalCore core(80, 24);
    QSignalSpy clipboardSpy(&core, &TerminalCore::clipboardWriteRequested);

    // 传输分片可能切在任意字节边界（含 ESC 加倍对中间与 ST 中间），
    // 扫描器状态必须跨 writeInput 调用保持。
    const QByteArray wrapped = tmuxWrap(
        QByteArrayLiteral("\x1b]52;c;aGVsbG8=\x07"));
    for (const char byte : wrapped)
        core.writeInput(QByteArray(1, byte));
    QVERIFY(core.waitForIdle());
    QTRY_COMPARE(clipboardSpy.size(), 1);
    QCOMPARE(clipboardSpy.at(0).at(1).toString(), QStringLiteral("hello"));
}

void TerminalCoreTests::tmuxPassthroughProbeMismatchPassesBytesThrough()
{
    TerminalCore core(80, 24);

    // 非 tmux 的 DCS（如 DECRQSS）以 ESC P 开头但不是魔法前缀：字节
    // 必须原样透传给 libvterm，不得被预扫描吞掉或错序。
    QSignalSpy damageSpy(&core, &TerminalCore::damage);
    core.writeInput(QByteArrayLiteral("\x1bP$q\"p\x1b\\"));
    // DECRQSS "p 的应答经 output 通道返回；至少不得把字节当正文打印。
    QVERIFY(core.waitForIdle());
    NovaTerm::Cell cell;
    QVERIFY(core.getCell(0, 0, cell));
    QVERIFY(cell.chars[0] == 0 || cell.chars[0] == ' ');
    Q_UNUSED(damageSpy);
}

// ── tmux DCS 预扫描器的跨分片正确性 ────────────────────────────
//
// 下面三个用例必须在**适配器层**驱动分片：TerminalCore 的 parser worker
// 用一次 take() 取走队列里所有待处理字节，多次 core.writeInput() 会被合并
// 成一次 adapter->writeInput()，因此门面层的「逐字节 writeInput」实际上
// 从未把分片喂到扫描器上（旧的 tmuxPassthroughSurvivesFragmentedInput
// 正是这个情况）。

namespace {

// 最小适配器夹具：屏幕/历史/回调收集器先行构造，再交给 VTAdapter，
// 使 observer lambda 捕获的 this 在适配器构造完成时已完全有效。
struct PassthroughProbe {
    NovaTerm::ScreenBuffer screen{80, 6};
    ScrollbackBuffer scrollback{64};
    std::string clipboard;
    int clipboardCalls{0};
    std::string output;

    NovaTerm::VTAdapter::Observer observer()
    {
        NovaTerm::VTAdapter::Observer o;
        o.output = [this](NovaTerm::ByteView v) {
            output.append(v.data, size_t(v.size));
        };
        o.selectionSet = [this](int, const std::string& text) {
            ++clipboardCalls;
            clipboard = text;
        };
        return o;
    }

    // 屏幕某一行的可见文本（遇空 Cell 即止）。
    [[nodiscard]] std::string rowText(int row) const
    {
        std::string text;
        for (int c = 0; c < screen.columns(); ++c) {
            const NovaTerm::Cell* cell = screen.cellAt(row, c);
            if (cell == nullptr || cell->chars[0] == 0)
                break;
            // 窄 ASCII 足够覆盖本组用例的断言。
            text.push_back(char(cell->chars[0] & 0x7f));
        }
        return text;
    }

    // 观察到的等价类：终端响应字节 + 全部行的文本。预扫描器对非 tmux
    // 输入必须字节透明，故「整块输入」与「任意分片」的该值必须完全相同。
    [[nodiscard]] std::string observable() const
    {
        std::string key = output;
        for (int row = 0; row < screen.rows(); ++row) {
            key.push_back('\n');
            key += rowText(row);
        }
        return key;
    }
};

// 把 bytes 按给定的分片长度依次喂进适配器。
void feedFragments(NovaTerm::VTAdapter& adapter, const QByteArray& bytes,
                   const QList<int>& cuts)
{
    int offset = 0;
    for (int cut : cuts) {
        const int length = cut - offset;
        if (length > 0) {
            adapter.writeInput(NovaTerm::ByteView(
                bytes.constData() + offset, NovaTerm::isize(length)));
        }
        offset = cut;
    }
    if (offset < bytes.size()) {
        adapter.writeInput(NovaTerm::ByteView(
            bytes.constData() + offset,
            NovaTerm::isize(bytes.size() - offset)));
    }
    // Cell 只在 flushDamage() 时落到 ScreenBuffer，与 TerminalCore 的
    // parser worker 每次 writeInput 后跟一次 flushDamage 的做法一致。
    adapter.flushDamage();
}

} // namespace

// 分片落在 Payload 态内部（ESC P tmux; 与载荷之间）时，扫描器必须把
// 已扣住的字节真正扣住。回归前导会把 "\x1bPtmux;" 交给 libvterm，
// 使其停在 DCS 字符串态，内层 OSC 52 永远到不了剪贴板。
void TerminalCoreTests::tmuxPassthroughSplitInsidePayloadReachesClipboard()
{
    const QByteArray wrapped = tmuxWrap(
        QByteArrayLiteral("\x1b]52;c;aGVsbG8=\x07"));

    PassthroughProbe probe;
    NovaTerm::VTAdapter adapter(80, 6, probe.screen, probe.scrollback,
                                probe.observer());

    // 三段：magic 恰好结束、载荷、ST。
    // 切点 1：ESC P tmux; 之后（进入 Payload 态）；切点 2：ST 的 ESC 之前。
    feedFragments(adapter, wrapped,
                  {int(wrapped.indexOf(';') + 1), int(wrapped.size() - 2)});

    QCOMPARE(probe.clipboardCalls, 1);
    QCOMPARE(QString::fromStdString(probe.clipboard), QStringLiteral("hello"));
    // 外层包裹序列不得作为正文打印。
    QCOMPARE(QString::fromStdString(probe.rowText(0)), QString());
}

// 穷举所有两段切分点：切在 ESC P 之间、ESC ESC 之间、magic 中间、载荷
// 中间、ST 中间都必须既不丢字节也不重字节，且 OSC 52 恰好触发一次。
void TerminalCoreTests::tmuxPassthroughSplitAtEveryBoundaryIsByteExact()
{
    const QByteArray wrapped = tmuxWrap(
        QByteArrayLiteral("\x1b]52;c;aGVsbG8=\x07"));
    // 叠加一段可见正文：夹在 ST 之后，确保正文与包裹序列都被正确处理。
    const QByteArray stream = wrapped + QByteArrayLiteral("OK");

    for (int cut = 1; cut < stream.size(); ++cut) {
        PassthroughProbe probe;
        NovaTerm::VTAdapter adapter(80, 6, probe.screen, probe.scrollback,
                                    probe.observer());
        feedFragments(adapter, stream, QList<int>{cut});

        QCOMPARE(probe.clipboardCalls, 1);
        QCOMPARE(QString::fromStdString(probe.clipboard),
                 QStringLiteral("hello"));
        QCOMPARE(QString::fromStdString(probe.rowText(0)),
                 QStringLiteral("OK"));
    }

    // 逐字节切分：同样必须恰好一次、且不重字节。
    PassthroughProbe probe;
    NovaTerm::VTAdapter adapter(80, 6, probe.screen, probe.scrollback,
                                probe.observer());
    QList<int> cuts;
    for (int i = 1; i < stream.size(); ++i)
        cuts.append(i);
    feedFragments(adapter, stream, cuts);

    QCOMPARE(probe.clipboardCalls, 1);
    QCOMPARE(QString::fromStdString(probe.clipboard), QStringLiteral("hello"));
    QCOMPARE(QString::fromStdString(probe.rowText(0)), QStringLiteral("OK"));
}

// 预扫描器在跨分片时必须字节透明（见下方注释）。
// 触发条件是分片结束在「已 flushRun 过但游标未推进」的位置：待定 ESC 态、
// 扣住等待后继字节，而不是连同前面的正文再喂一遍。回归前导会在同一次
// writeInput 里先 flushRun(i) 写出前缀、末尾又 flushRun(size()) 把前缀
// 重喂一次，于是 "A" 变成 "AA"。
void TerminalCoreTests::tmuxPassthroughSplitAtEscapeBoundaryDoesNotDuplicateBytes()
{
    // 非 tmux 输入下预扫描器必须字节透明：任何分片方式都要与整块输入
    // 给出完全相同的观察结果。这比逐条断言屏幕文本更强，也更贴近本质
    // ——回归缺陷的本质就是把已写过的字节再写一遍。
    //
    // 触发条件是分片恰好结束在「已 flushRun 过但 runStart 未推进」的位置：
    // 待定 ESC 态、非匹配探针的 passthrough 载荷态。
    const QList<QByteArray> streams = {
        QByteArrayLiteral("\x1b"),                  // 结束于待定 ESC
        QByteArrayLiteral("A\x1b"),                 // 带正文并结束于待定 ESC
        QByteArrayLiteral("A\x1b\x1b"),            // 结束于第二个待定 ESC
        QByteArrayLiteral("AB\x1b[31mC"),            // 普通 CSI
        QByteArrayLiteral("A\x1b\x1b" "B"),        // 连续 ESC
        QByteArrayLiteral("x\x1b"),                  // 正文后紧跟待定 ESC
        QByteArrayLiteral("\x1bP$q\"p\x1b\\"),       // 非 tmux 的 DCS：探针不匹配
        QByteArrayLiteral("y\x1bP1;2|z"),           // 探针不匹配后继续正文
    };
    for (const QByteArray& stream : streams) {
        PassthroughProbe whole;
        NovaTerm::VTAdapter wholeAdapter(80, 6, whole.screen, whole.scrollback,
                                        whole.observer());
        wholeAdapter.writeInput(NovaTerm::ByteView(
            stream.constData(), NovaTerm::isize(stream.size())));
        wholeAdapter.flushDamage();
        const std::string expected = whole.observable();
        const QByteArray tag = "stream=" + stream.toHex(' ');

        // 逐个两段切分点。
        for (int cut = 1; cut < stream.size(); ++cut) {
            PassthroughProbe split;
            NovaTerm::VTAdapter splitAdapter(80, 6, split.screen,
                                             split.scrollback,
                                             split.observer());
            feedFragments(splitAdapter, stream, QList<int>{cut});
            QVERIFY2(split.observable() == expected,
                     qPrintable(QStringLiteral("%1 cut=%2").arg(tag).arg(cut)));
        }
        // 逐字节切分。
        QList<int> perByte;
        for (int i = 1; i < stream.size(); ++i)
            perByte.append(i);
        PassthroughProbe bytes;
        NovaTerm::VTAdapter byteAdapter(80, 6, bytes.screen, bytes.scrollback,
                                        bytes.observer());
        feedFragments(byteAdapter, stream, perByte);
        QVERIFY2(bytes.observable() == expected,
                 qPrintable(QStringLiteral("%1 per-byte").arg(tag)));
    }

    // 跨分片完成一个 CSI：待定 ESC 与后继 '[' 必须合成一个 CSI，
    // 而不是两个独立序列（后者会让 SGR 提前结束、颜色错位）。
    {
        PassthroughProbe probe;
        NovaTerm::VTAdapter adapter(80, 6, probe.screen, probe.scrollback,
                                    probe.observer());
        adapter.writeInput(NovaTerm::ByteView("A\x1b", 2));
        adapter.writeInput(NovaTerm::ByteView("[31mB", 5));
        adapter.flushDamage();
        QCOMPARE(QString::fromStdString(probe.rowText(0)),
                 QStringLiteral("AB"));
        // B 必须带 SGR 31 的前景色，证明 CSI 被完整解析。
        const NovaTerm::Cell* cell = probe.screen.cellAt(0, 1);
        QVERIFY(cell != nullptr);
        QCOMPARE(cell->foreground.type, NovaTerm::ColorType::Indexed);
        QCOMPARE(int(cell->foreground.index), 1);
    }
}

void TerminalCoreTests::agentBatchEncodingUsesTerminalModesWithoutUserOutput()
{
    TerminalCore core(80, 24);
    core.writeInput(QByteArrayLiteral("\x1b[?1h\x1b[?2004h"));
    QVERIFY(core.waitForIdle(1000));
    QSignalSpy encoded(&core, &TerminalCore::agentInputEncoded);
    QSignalSpy userOutput(&core, &TerminalCore::outputData);
    using A = NovaTerm::TerminalInputAction;
    std::vector<A> actions{{A::Kind::Text, "echo ok"},
        {A::Kind::Key, {}, NovaTerm::InputKey::Enter},
        {A::Kind::Key, {}, NovaTerm::InputKey::Up},
        {A::Kind::Paste, "a\r\nb\n"},
        {A::Kind::Key, "c", NovaTerm::InputKey::None, 4}};
    QVERIFY(core.encodeAgentInput(81, actions));
    QTRY_COMPARE(encoded.size(), 1);
    QCOMPARE(encoded.first().at(0).toULongLong(), quint64(81));
    QVERIFY(encoded.first().at(2).toBool());
    QCOMPARE(encoded.first().at(1).toByteArray(), QByteArray("echo ok\r\x1bOA\x1b[200~a\rb\r\x1b[201~\x03"));
    QCOMPARE(userOutput.size(), 0);
    actions = {{A::Kind::Text, std::string(16385, 'a')}};
    QVERIFY(!core.encodeAgentInput(82, actions));
    QCoreApplication::processEvents();
    QCOMPARE(encoded.size(), 1);
    // 宿主添加的设备行尾不消耗原文额度，文本本身仍受 16 KiB 限制。
    actions = {{A::Kind::Text, std::string(16384, 'a')}, {A::Kind::Bytes, "\r\n"}};
    QVERIFY(core.encodeAgentInput(83, actions));
    QTRY_COMPARE(encoded.size(), 2);
    QVERIFY(encoded.last().at(2).toBool());
    QCOMPARE(encoded.last().at(1).toByteArray(), QByteArray(16384, 'a') + "\r\n");
    actions = {{A::Kind::Text, std::string(16384, 'a')},
        {A::Kind::Key, "c", NovaTerm::InputKey::None, 4}};
    QVERIFY(core.encodeAgentInput(84, actions));
    QTRY_COMPARE(encoded.size(), 3);
    QCOMPARE(encoded.last().at(1).toByteArray(), QByteArray(16384, 'a') + '\x03');
}

void TerminalCoreTests::localInputAdmissionPrecedesOutputAndSurvivesReset()
{
    TerminalCore core(80, 24);
    QSignalSpy output(&core, &TerminalCore::routedOutputData);
    QCOMPARE(core.localInputGeneration(), quint64(0));
    core.pasteText("human");
    const auto pasted = core.localInputGeneration();
    QVERIFY(pasted > 0);
    QCOMPARE(output.size(), 0);
    QKeyEvent key(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
    core.processKeyPress(&key);
    QVERIFY(core.localInputGeneration() > pasted);
    const auto keyed = core.localInputGeneration();
    core.processTextInput("IME");
    QVERIFY(core.localInputGeneration() > keyed);
    const auto accepted = core.localInputGeneration();
    QVERIFY(core.waitForIdle(5000));
    QCOMPARE(output.size(), 0);
    QVERIFY(core.resetForConnection());
    QVERIFY(core.waitForIdle(5000));
    QCOMPARE(core.localInputGeneration(), accepted);
}

void TerminalCoreTests::rejectedAndNonLocalCommandsDoNotCountAsLocalInput()
{
    TerminalCore core(80, 24);
    core.pasteText({});
    core.processKeyPress(nullptr);
    core.processTextInput({});
    // Larger than the existing bounded Parser command byte budget: never accepted.
    core.pasteText(QString(4 * 1024 * 1024, 'x'));
    QCOMPARE(core.localInputGeneration(), quint64(0));
    core.resize(100, 25); core.focusIn(); core.focusOut();
    QVERIFY(core.writeInput("\x1b[5n").fullyAccepted());
    using A = NovaTerm::TerminalInputAction;
    QVERIFY(core.encodeAgentInput(85, {{A::Kind::Text, "agent"}}));
    QVERIFY(core.waitForIdle(5000));
    QCOMPARE(core.localInputGeneration(), quint64(0));
}

QTEST_GUILESS_MAIN(TerminalCoreTests)

#include "TerminalCoreTests.moc"
