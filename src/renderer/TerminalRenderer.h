#pragma once
#include <QFuture>
#include <QPair>

#include <optional>
#include "HistoryLayout.h"
#include "TerminalLinkDetector.h"
#include <QRhiWidget>
#include <QFont>
#include <QTimer>
#include <QPoint>
#include <QPointer>
#include <QImage>
#include <QMutex>
#include <QHash>
#include <QRect>
#include <QVector>
#include <rhi/qshader.h>
#include <memory>
#include "core/terminal/TerminalTypes.h"
#include "core/search/SearchEngine.h"
#include "core/scrollback/LineLayout.h"
#include "RenderCommandBuffer.h"
#include "RenderScheduler.h"
#include "TerminalColorScheme.h"
#include "TerminalHighlighting.h"
#include "font/FontManager.h"
#include "glyph/GlyphCache.h"
#include "glyph/GlyphRasterizer.h"
#include "gpu/BufferBudget.h"
#include "gpu/RendererCapabilities.h"
#include "gpu/RowSlotMap.h"
#include "RowBlockDamageTracker.h"
#include "ScrollDamageHandoff.h"

class QLabel;
class TerminalCore;
class QRhi;
class QRhiBuffer;
class QRhiCommandBuffer;
class QRhiGraphicsPipeline;
class QRhiResourceUpdateBatch;
class QRhiSampler;
class QRhiShaderResourceBindings;
class QRhiTexture;
namespace NovaTerm {
struct RendererSnapshot;
}
// 基于 QRhi 的终端渲染 Widget。
// 从 TerminalCore 读取活跃屏幕 cell，从 ScrollbackBuffer 读取历史行，
// 使用 GPU 批量四边形和持久字形图集绘制，CPU 仅栅格化缓存未命中的字形。
class TerminalRenderer : public QRhiWidget
{
    Q_OBJECT
public:
    struct RenderStatistics
    {
        NovaTerm::RenderScheduleStatistics scheduler;
        quint64 rowsRebuilt{0};
        quint64 commandsGenerated{0};
        quint64 commandGenerationNanoseconds{0};
        quint64 cpuFrameNanoseconds{0};
        quint64 gpuUploadBytes{0};
        quint64 contentUploadBytes{0};
        quint64 uploadBytesSkipped{0}; ///< 影子缓冲比对相同而省下的上传字节
        quint64 atlasUploadBytes{0};
        quint64 drawCalls{0};
        quint64 vertexBufferReallocations{0};
        quint64 revisionPromotedFullFrames{0};
        quint64 revisionRecoveredRows{0};
        quint64 lastRenderedRevision{0};
        quint64 framesRendered{0};
        quint64 cpuFramesOverBudget{0};
        quint64 cpuFrameP50Nanoseconds{0};
        quint64 cpuFrameP95Nanoseconds{0};
        quint64 cpuFrameP99Nanoseconds{0};
        quint64 dirtyBlocksRebuilt{0};
        quint64 glyphCacheHits{0};
        quint64 glyphCacheMisses{0};
        quint64 glyphRasters{0};
        quint64 glyphEvictions{0};
        quint64 bufferCurrentBytes{0};
        quint64 bufferPeakBytes{0};
        quint64 atlasCurrentBytes{0};
        quint64 atlasPeakBytes{0};
        quint64 memoryCurrentBytes{0};
        quint64 memoryPeakBytes{0};
        quint64 glyphRasterQueueDepth{0};
        quint64 glyphRasterQueuePeakDepth{0};
        quint64 glyphRasterQueueRejected{0};
        quint64 glyphRasterQueueCancelled{0};
        quint64 glyphRasterQueueStaleDropped{0};
        quint64 scrollbackReflowRequests{0};
        /**
         * @brief 走尾部增量路径维护历史显示布局的次数。
         *
         * 每次都要调 `TerminalCore::scrollbackTail()`，它把尾部逻辑行深拷贝
         * 一份。解析按批次发布，该计数用于验证同一事件循环轮次里的多次发布
         * 被合并成一次（见 syncHistoryLayout）。
         */
        quint64 historyLayoutTailUpdates{0};
        quint64 capabilityFallbacks{0};
        quint64 viewportMappingRevision{0};
        /** Last viewport whose content and glyphs reached a completed draw pass.
         * Pending history frames retain these values, even if scrollOffset()
         * already identifies a newer request. frameSubmitted is the submission
         * boundary; these counters do not measure compositor presentation.
         */
        quint64 completedViewportRevision{0};
        int completedScrollOffset{-1};
        NovaTerm::LineId completedHistoryAnchor{0};
        quint64 historyPendingFrames{0};
    };

    struct RenderProgress
    {
        quint64 rowsRebuilt{0};
        quint64 lastRenderedRevision{0};
        quint64 framesRendered{0};
    };

    explicit TerminalRenderer(TerminalCore* core, QWidget* parent = nullptr);
    ~TerminalRenderer() override;

    // ── 外观 ───────────────────────────────────────────────────
    void setColorScheme(const TerminalColorScheme& scheme);
    const TerminalColorScheme& colorScheme() const { return _scheme; }
    /// 设置输出高亮规则。预筛完全依赖各规则的 prefilterLiterals，
    /// 本类不做推导；未填写的规则每帧对每个可见行执行正则。
    void setHighlightRules(
        QVector<NovaTerm::TerminalHighlightRule> rules);

    void setFont(const QFont& font);
    QFont font() const { return _font; }

    void zoomIn();
    void zoomOut();

    // ── 滚动 ───────────────────────────────────────────────────
    int scrollOffset() const { return _scrollLine; }

    /**
     * @brief 滚动历史在当前列宽下占用的显示行数。
     * @note  这就是滚动条量程。布局常驻后它始终是真实显示行数，不再退化成
     *        逻辑行数（逻辑行数在有折行时偏小）。
     */
    [[nodiscard]] qsizetype historyDisplayRowCount() const
    {
        return _historyLayout.size();
    }

    /**
     * @brief 当前允许的最大滚动偏移，即外部滚动条的量程上限。
     * @note  布局常驻时等于 historyDisplayRowCount()；全量重排进行中布局暂
     *        为空，此时回退到逻辑行数 —— 与 scrollToLine() 的钳制口径一致，
     *        滚动条不会在每次列宽变化时先塌缩到 0 再恢复。
     *        备用屏期间恒为 0（备用屏没有回滚区），退出后恢复主屏量程。
     */
    [[nodiscard]] int maximumScrollOffset() const;
    /**
     * @brief 滚动到历史最顶部（偏移 = maximumScrollOffset()）。
     */
    void scrollToTop();
    void scrollToBottom();
    /**
     * @brief 判断按键是否为单独的修饰/锁定键（不产生终端输入）。
     * @param key Qt::Key 值。
     * @return 是修饰键时返回 true；此类按键不会把回看视图拉回实时底部。
     */
    [[nodiscard]] static bool isModifierOnlyKey(int key);
    void scrollToLine(int line);
    void scrollLines(int delta);

    // ── 选区 ───────────────────────────────────────────────────
    QString selectedText() const;
    bool hasSelection() const;
    void copySelection();
    /** @brief 按控件坐标获取已校验、完整编码的网页地址，供右键菜单使用。 */
    [[nodiscard]] QString linkAtPosition(const QPointF& position) const;
    void openNetworkLink(const QString& link);
    /** @brief 选择完整历史与当前屏幕；备用屏仅选择当前屏幕。 */
    void selectAll();
    void clearSelection();

    // ── 从 widget 坐标计算 cell 坐标（供外部使用）─────────────
    QPoint widgetToCell(const QPoint& pos) const;
    QPoint widgetToCell(const QPointF& pos) const;
    // 与 widgetToCell 不同：返回屏幕行（0..rows-1），不随回看滚动偏移，
    // 供鼠标事件上报使用（终端协议上报的是可见屏幕坐标）。
    QPoint widgetToScreenCell(const QPoint& pos) const;
    QPoint widgetToScreenCell(const QPointF& pos) const;
    RenderStatistics renderStatistics() const;
    RenderProgress renderProgress() const;
    void setTargetRefreshRate(int hz);
    void setSearchMatches(std::vector<NovaTerm::SearchMatch> matches,
                          quint64 generation);
    void appendSearchMatches(std::vector<NovaTerm::SearchMatch> matches,
                             quint64 generation);
    void clearSearchMatches();
    /**
     * @brief 垂直滚动，将历史命中的起始显示行定位到当前可视区域中间。
     *        超出滚动量程则保留位置。
     *        重排在途时延迟到布局完成，已淘汰的命中返回 false。
     */
    bool scrollToSearchMatch(const NovaTerm::SearchMatch& match);
    /** @brief 同一次导航复用一份历史快照，避免逐个候选重建快照。 */
    bool scrollToSearchMatch(const NovaTerm::SearchMatch& match,
                             const NovaTerm::ScrollbackSnapshot& history);
    qsizetype searchMatchCount() const;
    qsizetype searchMatchedLineCount() const
    {
        return _searchMatchesByLine.size();
    }

signals:
    void historyReadMessage(const QString& message);
    /** @brief 重排完成前目标被淘汰，通知视图继续查找有效命中。 */
    void searchMatchUnavailable(const NovaTerm::SearchMatch& match);
    void searchJumpFailed(const QString& error);
    void activityDetected();
    void terminalSizeChanged(int columns, int rows);
    /**
     * @brief 滚动量程或当前偏移发生变化。
     * @param maximumOffset 允许的最大滚动偏移，即 maximumScrollOffset()。
     * @param offset        当前偏移，即 scrollOffset()；0 表示实时底部。
     * @note  仅在二者之一真正变化时发出，宿主据此同步外部滚动条即可，不必
     *        轮询。滚轮、键盘回底、历史追加/淘汰与重排完成都会经此发布。
     */
    void scrollStateChanged(int maximumOffset, int offset);
    void linkOpenFailed(const QString& link);

protected:
    void initialize(QRhiCommandBuffer* cb) override;
    void render(QRhiCommandBuffer* cb) override;
    void releaseResources() override;
    void resizeEvent(QResizeEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;
    void changeEvent(QEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void keyReleaseEvent(QKeyEvent* event) override;
    void leaveEvent(QEvent* event) override;
    void inputMethodEvent(QInputMethodEvent* event) override;
    QVariant inputMethodQuery(Qt::InputMethodQuery query) const override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void focusInEvent(QFocusEvent* event) override;
    void focusOutEvent(QFocusEvent* event) override;
    bool focusNextPrevChild(bool next) override;

public:
    /// GPU 顶点实例：背景与内容共用的 16 个 float 布局（64 字节）。
    struct GpuInstance
    {
        float left;
        float top;
        float right;
        float bottom;
        float u0;
        float v0;
        float u1;
        float v1;
        float r;
        float g;
        float b;
        float a;
        float atlasPage;
        float rowSlot;
        float flags;
        float reserved;
    };

    /// 一个列区间装配出的实例数量（单位：instance）。
    struct SpanInstances
    {
        int backgroundCount{0}; ///< 背景：每列 1 个
        int contentCount{0};    ///< 内容：每列 4 个槽位
    };

    /**
     * @brief 把一个列区间内的命令装配成 GpuInstance 序列（纯 CPU，可单测）。
     *
     * @param commands 该行命令；backgrounds/contents 必须按 cellColumn 升序
     *                 （`rebuildCommandRow()` 的 stable_sort 保证）。
     * @param startColumn 区间起始列（含）。
     * @param endColumn 区间结束列（不含）；调用方已裁剪到 [0, columns]。
     * @param slot 该行在 row slot 环中的槽位，写入实例的 rowSlot 字段。
     * @param backgroundScratch 输出：长度 == endColumn-startColumn，每列恰好
     *        一个实例；该列没有背景命令时写全零实例（退化为不绘制）。
     * @param contentScratch 输出：长度 == (endColumn-startColumn)*4；未被命令
     *        占用的槽位保持全零，避免顶点着色器画出上一帧的残留字形。
     * @return 两份 scratch 中实际需要上传的实例数量。
     * @note 只初始化本次上传范围：背景逐列直接覆盖（不预先填充整个区间），
     *       内容只清零本区间的 4 槽位，不触碰保留 stride 的尾部。
     */
    [[nodiscard]] static SpanInstances assembleSpanInstances(
        const NovaTerm::RenderCommandRow& commands, int startColumn,
        int endColumn, int slot, QVector<GpuInstance>& backgroundScratch,
        QVector<GpuInstance>& contentScratch);

    /**
     * @brief 与 GPU 缓冲的 CPU 影子副本比对并同步一段字节（纯 CPU，可单测）。
     *
     * @param shadow 影子缓冲，内容镜像 GPU instance 缓冲已上传的字节。
     * @param offset 该段在缓冲内的字节偏移。
     * @param data 本次要上传的字节。
     * @param bytes 字节数。
     * @return true 表示需要上传（内容不同，或范围越界无法比对；内容不同时
     *         影子已同步为 data）；false 表示与 GPU 现有内容逐字节相同，
     *         可跳过 updateDynamicBuffer。
     * @note 影子在缓冲新建或布局（stride）变化时整体填 0xFF。全 0xFF 的
     *       GpuInstance 是 NaN 浮点，装配结果不可能与之逐字节相同，因此
     *       "未知"状态天然判为不同，无需额外的有效位。
     */
    [[nodiscard]] static bool syncShadowRange(QByteArray& shadow,
                                              qsizetype offset,
                                              const void* data,
                                              qsizetype bytes);

private:
    friend class TerminalRendererTestAccess;
    /** @brief 统一处理隐藏、最小化与恢复时的调度和缓存失效。 */
    void setPaintingEnabled(bool enabled);
    bool prepareHistoryViewport(qsizetype offset);
    // ── 渲染辅助 ──────────────────────────────────────────────
    void recalculateCellSize();
    void resizeTerminalToViewport();
    QPoint cellToWidget(int documentRow, int col) const;
    int cellRowAt(int widgetY) const;
    int cellColAt(int widgetX) const;
    bool isDocumentPositionValid(const NovaTerm::Position& pos) const;
    [[nodiscard]] NovaTerm::TerminalLink networkLinkAt(const QPoint& documentCell) const;
    void updateLinkHover(const QPointF& position, Qt::KeyboardModifiers modifiers);
    void clearLinkHover();
    void promotePendingLinkToSelection(const QPointF& position);

    /**
     * @brief 文档行是否为上一行的软换行延续。
     * @param documentRow 文档行号，负数表示滚动历史，非负表示活动屏幕。
     * @return true 表示该行续接上一行，其间没有真实换行。
     * @note  历史行用 DisplayLine::wrapIndex > 0 判定，活动屏幕行取
     *        TerminalCore::rowContinuation()。复制选区据此决定是否插入
     *        换行，使超宽行拼回单行。
     */
    [[nodiscard]] bool isRowContinuation(int documentRow) const;
    uint32_t documentCellCodepoint(int documentRow, int col) const;

    // ── 帧内阶段辅助（由 render() 顺序调用）──────────────────────
    struct GlyphDrainResult
    {
        bool glyphsReady{false};
        bool hadReadyBitmaps{false};
    };
    struct FramePlan
    {
        QVector<NovaTerm::DirtyRegion> pendingDirtyRegions;
        bool fullFramePending{false};
        bool overlayPending{false};
        bool contentPending{false};
        int pendingLiveScrollRows{0};
        quint64 requestedContentRevision{0};
        int rows{0};
        int columns{0};
    };

    GlyphDrainResult drainReadyGlyphBitmaps();
    FramePlan consumePendingFrameRequests(bool atlasInvalidated);
    void prepareFrameDirtyState(FramePlan& plan, bool glyphsReady);
    NovaTerm::RendererSnapshot acquireConsistentSnapshot(FramePlan& plan);
    void buildFrameCommands(FramePlan& plan, const NovaTerm::RendererSnapshot& screen);
    void submitGpuPass(QRhiCommandBuffer* cb, const QSize& pixelSize,
                       const FramePlan& plan, bool bufferReallocated);
    void finalizeFrameStatistics(const FramePlan& plan,
                                 const NovaTerm::RendererSnapshot& screen,
                                 bool hadReadyBitmaps);

    void rebuildCommandRows(const NovaTerm::RendererSnapshot& screen,
                            const std::vector<bool>& dirtyRows,
                            QVector<QVector<NovaTerm::DirtyColumnSpan>>& dirtySpans,
                            quint64& commandsGenerated);
    // dirtySpans 同时输出实际重建范围，供 GPU 上传使用。
    void rebuildCommandRow(int widgetRow,
                           const NovaTerm::RendererSnapshot& screen,
                           QVector<NovaTerm::DirtyColumnSpan>& dirtySpans);
    quint64 rebuildOverlays(const NovaTerm::CursorState& cursor);
    void appendCellCommands(qreal x, qreal y, const NovaTerm::Cell& cell,
                            const QColor* defaultForegroundOverride,
                            QVector<NovaTerm::RenderCommand>& backgrounds,
                            QVector<NovaTerm::RenderCommand>& contents);
    void appendCursorCommand(QVector<NovaTerm::RenderCommand>& commands,
                             const NovaTerm::CursorState& cursor,
                             int rows, int columns);
    void appendSelectionCommands(QVector<NovaTerm::RenderCommand>& commands,
                                 int rows, int columns);
    /**
     * @brief 在选区覆盖层之上重绘选中单元格的文字。
     *
     * 选区是叠在文字之上的半透明覆盖层，原文字色会被一起冲淡，彩色文字在
     * 选区内普遍只剩 2–3:1。这里把选中单元格的内容命令（字形、下划线、
     * 删除线）按列裁剪到选区矩形后，以「选区叠在该单元格底色之后的实际
     * 颜色」为基准取黑或白重绘一遍，保证选中文字始终可读。
     *
     * @param commands 输出：追加到 overlay 序列。
     * @param rows     视口行数。
     * @param columns  视口列数。
     * @note 必须在选区块与搜索高亮之后调用：搜索色若盖在反色文字上，会把
     *       刚恢复的对比度再冲淡一次。
     */
    void appendSelectionInkCommands(QVector<NovaTerm::RenderCommand>& commands,
                                    int rows, int columns);
    /** @brief 当前生效的选区色；方案未提供时返回回退色。 */
    [[nodiscard]] QColor effectiveSelectionColor() const;
    /**
     * @brief 选区的可见行范围是否覆盖了本帧重建过的行。
     * @param dirtyRows 本帧重建标记。
     * @return true 表示覆盖层必须重建（选区内的字形命令已经变化）。
     */
    [[nodiscard]] bool selectionTouchesDirtyRows(
        const std::vector<bool>& dirtyRows) const;
    void appendSearchCommands(QVector<NovaTerm::RenderCommand>& commands,
                              int rows, int columns);
    NovaTerm::RenderCommand makeSolidCommand(
        NovaTerm::RenderCommandType type,
        const QRectF& rect,
        const QColor& color) const;
    void appendCommandVertices(const NovaTerm::RenderCommand& command,
                               const QSize& pixelSize);
    [[nodiscard]] static GpuInstance makeInstance(const QRectF& rect,
                                                  const QRectF& uvRect,
                                                  const QColor& color);
    /**
     * @brief 就地写入一条实例的几何与颜色字段。
     * @param out 目标实例（其余字段由调用方按需覆盖）。
     * @note  装配热路径专用：避免 `makeInstance()` 返回值再整体赋值带来的
     *        第二次 64 字节写入，也避免逐元素 `QVector::operator[]` 的
     *        detach 检查（调用方先取 `data()` 裸指针）。
     */
    static void fillInstance(GpuInstance& out, const QRectF& rect,
                             const QRectF& uvRect, const QColor& color);
    void appendQuad(const QRectF& rect, const QRectF& uvRect,
                    const QColor& color, const QSize& pixelSize);
    NovaTerm::GlyphLocation ensureGlyph(const QString& text, bool bold,
                                        int cellSpan, bool italic = false);
    void resetGlyphAtlas();


    // ── 颜色转换 ──────────────────────────────────────────────
    QColor terminalColorToQColor(const NovaTerm::TerminalColor& color,
                                 bool foreground) const;
    QColor highlightColor(NovaTerm::TerminalHighlightRole role) const;

    /**
     * @brief 计算每列的关键词高亮角色。
     * @param widgetRow 可见行号。
     * @param screen    本帧快照。
     * @return 每列角色；未命中为 NoHighlightRole，无规则时返回空数组。
     */
    QVector<int> rowHighlightRoles(int widgetRow,
                         const NovaTerm::RendererSnapshot& screen);

    // ── Unicode 转 UTF-8 ──────────────────────────────────────
    static QString cellCharsToString(const uint32_t* chars, int maxCount);
    /// 把一个 Cell 的字符簇追加到目标串，不产生临时 QString。
    static void appendCellChars(QString& out, const uint32_t* chars,
                                int maxCount);
    static QShader loadShader(const QString& path);
    void releaseRhiResources();
    void ensureAtlasTexture();
    void ensurePipeline();
    void requestFullFrame();
    void requestOverlayFrame();
    /**
     * @brief 把历史显示行布局增量维护到与当前 scrollback 快照一致。
     * @note  列宽变化或布局尚未建立时改为发起一次异步全量重排；其余情况
     *        只处理头部淘汰与尾条逻辑行的增长，代价 O(新增内容)。
     */
    void updateHistoryLayout();

    /**
     * @brief 执行一次合并后的历史布局维护（scrollbackChanged 的处理器体）。
     *
     * @note  与 `updateHistoryLayout()` 分开是因为后者要走
     *        `TerminalCore::scrollbackTail()`，它把尾部逻辑行深拷贝一份；
     *        一个事件循环轮次里积压的多个解析批次应共用同一次拷贝，故由
     *        scrollbackChanged 置脏并投递一次 queued 调用到本函数。
     */
    void syncHistoryLayout();

    /**
     * @brief 按 _scrollAnchorLine/_scrollAnchorWrap 把滚动偏移还原到同一内容。
     */
    void restoreScrollFromAnchor();

    /**
     * @brief 量程或偏移相对上次发布有变化时发出 scrollStateChanged。
     * @note  所有改动 _scrollLine 或 _historyLayout 的路径末尾都要调用，
     *        比较两个整数即可，重复调用无副作用。
     */
    void publishScrollState();

    /**
     * @brief 选区端点若已失效则清除。
     * @return true 表示确实清除了选区。
     */
    bool dropInvalidSelection();
    void scheduleReflow();
    std::optional<bool> ensureVertexBuffer(int rows, int columns);
    void resetWidgetRowMapping(int rows);
    void updatePlacementBuffer(QRhiResourceUpdateBatch* updates,
                               const QSize& pixelSize);
    void uploadAtlasChanges(QRhiResourceUpdateBatch* updates);
    void uploadCommands(QRhiResourceUpdateBatch* updates,
                        const QSize& pixelSize,
                        const std::vector<bool>& dirtyRows,
                        const QVector<QVector<NovaTerm::DirtyColumnSpan>>& dirtySpans,
                        bool uploadAllRows,
                        bool overlayDirty);
    void recordCpuFrame(quint64 elapsedNanoseconds);

    TerminalCore* _core;
    TerminalColorScheme _scheme;
    QVector<NovaTerm::TerminalHighlightRule> _highlightRules;

    QFont _font;
    QFontMetricsF* _fm{nullptr};
    NovaTerm::FontManager _fontManager;
    NovaTerm::AsyncGlyphRasterizer _glyphRasterQueue;
    std::vector<bool> _glyphPendingRows;
    int _buildingGlyphRow{-1};
    NovaTerm::GlyphCache _glyphCache;
    // Keep the font's fractional advances.  Rounding every cell separately
    // makes the error accumulate across a line (Cascadia Mono at 16 px is
    // typically 9.6 px wide, not 10 px).
    qreal _cellWidth{0.0};
    qreal _cellHeight{0.0};
    int _cellBaseline1024{0};

    // 滚动
    int _scrollLine{0};   // 当前滚动到 scrollback 中的行偏移（0=底部最新）
    NovaTerm::LineId _scrollAnchorLine{0};
    qsizetype _scrollAnchorWrap{0};
    // 上次经 scrollStateChanged 发布的量程与偏移，用于只在变化时发信号。
    int _publishedMaximumOffset{0};
    int _publishedScrollOffset{0};
    quint64 _reflowGeneration{0};
    /// 有 scrollback 增量待合并（见 syncHistoryLayout 的说明）。
    bool _historyLayoutDirty{false};
    /// 已投递一次合并维护，避免重复排队。
    bool _historyLayoutSyncScheduled{false};
    HistoryLayout _historyLayout;
    QVector<NovaTerm::DisplayLine> _pendingHistoryLayout;
    // _historyLayout 所依据的列宽。0 表示布局未建立。仅当它与当前列宽不一致
    // 时才需要全量重排 —— 行数变化不影响折行。
    int _layoutColumns{0};
    // 正在进行的全量重排所用的列宽，重排完成时提交给 _layoutColumns。
    int _pendingLayoutColumns{0};
    bool _reflowInFlight{false};
    quint64 _searchGeneration{0};
    std::optional<NovaTerm::SearchMatch> _activeSearchMatch;
    std::optional<NovaTerm::SearchMatch> _pendingSearchJump;
    QHash<NovaTerm::LineId, QVector<NovaTerm::SearchMatch>>
        _searchMatchesByLine;

    // 光标闪烁
    // IME composition belongs to the view, never the terminal byte stream.
    QLabel* _preeditLabel{nullptr};
    void updatePreeditOverlay();
    QTimer* _blinkTimer{nullptr};
    QTimer* _reflowDebounce{nullptr};
    NovaTerm::RenderScheduler* _renderScheduler{nullptr};
    bool _cursorBlinkVisible{true};
    bool _paintingEnabled{false}; ///< show/hide 维护，包含自发最小化隐藏
    bool _historyPreparationScheduled{false}; ///< one queued preparation, newest target wins
    int _historyPageStep{0}; ///< 整页移动后，在当前视口完成绘制时预读同方向一页
    quint64 _drawnHistoryVersion{0}; ///< 仅完整历史画面有效，Pending 时清零
    QPointer<QWidget> _renderHostWindow; ///< 宿主最小化恢复的状态通知来源
    bool _colorSchemeApplied{false}; ///< 首次配色仍需同步核心默认色

    // 鼠标选区
    bool _selecting{false};
    bool _autoCopyCurrentSelection{false};
    bool _selectAllPending{false}; // 等待异步历史布局完成后建立全选区。
    // 当前按键手势归属 VT 鼠标（按下时跟踪开启）。release 按此判定转发，
    // 不看 release 时刻的跟踪状态 —— 手势期间应用退出/进入鼠标模式
    // 不能切换半途手势的归属。
    bool _activeGestureIsVtMouse{false};
    std::optional<QPoint> _hoverCell;
    NovaTerm::TerminalLink _hoverLink;
    bool _pendingLinkClick{false};
    QPointF _pendingLinkPressPosition;
    QPoint _pendingLinkSelectionCell;
    QString _pendingLinkUrl;
    QFuture<QPair<QString, QString>> _copyFuture;
    bool _copyInFlight{false};
    int _historyLoadingStatus{0};
    NovaTerm::Position _selStart{-1, -1};
    NovaTerm::Position _selEnd{-1, -1};

    // 用于跟踪 wheel 事件累积
    int _wheelAccum{0};
    int _zoomWheelAccum{0};

    QRhi* _rhi{nullptr};
    quint64 _atlasGeneration{0}; ///< 上次生成正文命令时采用的图集代际。
    qreal _atlasDpr{0.0};
    quint64 _frameNumber{0};
    quint64 _glyphRetryFrame{0}; ///< 队首位图等待图集页退役；0 表示可以立即消费。
    // ── 跨帧复用的暂存缓冲（避免每帧堆分配/释放）────────────────
    /**
     * @brief placement uniform 的 CPU 侧副本，固定 kPlacementFloatCount 项。
     *
     * 只写头部 4 项、修正矩阵 16 项与 `[0, rowCount)` 的行槽位；着色器对
     * `instanceMeta.y >= viewport.w` 的槽位提前返回，根本不索引
     * `rowPlacement[]`，因此槽位表的尾部无需每帧清零。
     */
    QVector<float> _placementScratch;
    /// 本帧脏行标记，容量跨帧保留。
    std::vector<bool> _dirtyRowsScratch;
    /// 本帧每行的脏列区间；内层向量容量跨帧保留。
    QVector<QVector<NovaTerm::DirtyColumnSpan>> _dirtySpansScratch;
    /// overlay 命令的复用缓冲：与命令缓冲交换内容，两侧容量都保留。
    QVector<NovaTerm::RenderCommand> _overlayScratch;
    /// uploadAllRows 时复用的"整行宽"列区间，免去每行一个一元素 QVector。
    QVector<NovaTerm::DirtyColumnSpan> _fullRowSpanScratch;
    /// rowHighlightRoles() 复用的行文本与列偏移暂存缓冲，免去逐行堆分配。
    QString _highlightRowTextScratch;
    QVector<int> _highlightRowOffsetsScratch;
    /**
     * @brief 本帧是否向栅格化队列入队过任务。
     *
     * 用于决定是否需要采样 glyphRasterQueueDepth：该深度来自
     * `AsyncGlyphRasterizer::size()`，会在栅格化互斥锁下线性扫描整张
     * `QHash(GlyphKey,bool>`（上限 MaxPendingTasks = 512）。队列只由
     * enqueue() 增长，所以"深度为 0 且本帧既没入队也没取走结果"必然仍是
     * 0，此时跳过采样；深度非零时继续采样直到归零。
     */
    bool _glyphEnqueuedThisFrame{false};
    QVector<GpuInstance> _instances;
    // 背景/内容分别使用独立的 span scratch：容量跨帧复用（避免每个 span 重新
    // 增长 QList），且两份数据可以分别按实际区间上传，互不干扰。
    QVector<GpuInstance> _backgroundInstances;
    QVector<GpuInstance> _contentInstances;
    // 增量重建时暂存上一帧命令：与目标行向量 swap（只交换指针），使新命令可以
    // 直接写进目标行并复用它已有的容量，同时保留旧命令作为"未脏列"的来源。
    QVector<NovaTerm::RenderCommand> _oldBackgrounds;
    QVector<NovaTerm::RenderCommand> _oldContents;
    NovaTerm::BufferBudget _bufferBudget;
    NovaTerm::RendererCapabilities _capabilities;
    NovaTerm::RowSlotMap _rowSlotMap;
    QVector<quint64> _rowContentIdentities;
    NovaTerm::RowBlockDamageTracker _rowBlockDamageTracker;
    quint64 _viewportMappingRevision{0};
    /// Mapping actually rebuilt as a full viewport, including pending glyph rows.
    quint64 _contentViewportRevision{0};
    NovaTerm::LineId _contentHistoryAnchor{0}; ///< Anchor of the last full content rebuild.
    NovaTerm::RenderCommandBuffer _commandBuffer;
    // QRhi may consume a frame while queued terminal damage/scroll state is
    // being published. Protect the complete hand-off and never combine a
    // live scroll count from one publication window with damage from another.
    QMutex _pendingFrameMutex;
    QVector<NovaTerm::DirtyRegion> _pendingDirtyRegions;
    NovaTerm::ScrollDamageHandoff _scrollDamageHandoff;
    int _backgroundRowStrideVertices{0};
    int _contentRowStrideVertices{0};
    int _overlayBaseVertex{0};
    int _overlayCapacityVertices{0};
    int _overlayVertexCount{0};
    QSize _requestedGridSize; ///< 最近一次提交给异步解析器的网格尺寸。
    bool _fullFramePending{true};
    bool _explicitFullPending{true};
    bool _overlayPending{true};
    quint64 _pendingContentRevision{0};
    RenderStatistics _renderStatistics;
    QVector<quint64> _cpuFrameSamples;
    qsizetype _cpuFrameSampleCursor{0};
    int _vertexBufferSize{0};
    // 镜像 _vertexBuffer 已上传字节的影子副本，大小等于 _vertexBufferSize。
    // 仅背景/内容区使用；缓冲重建、布局变化或释放 RHI 资源时重置。
    QByteArray _instanceShadow;
    std::unique_ptr<QRhiTexture> _atlasTexture;
    std::unique_ptr<QRhiSampler> _sampler;
    std::unique_ptr<QRhiBuffer> _vertexBuffer;
    std::unique_ptr<QRhiBuffer> _placementBuffer;
    std::unique_ptr<QRhiShaderResourceBindings> _srb;
    std::unique_ptr<QRhiGraphicsPipeline> _pipeline;
};
