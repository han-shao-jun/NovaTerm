/**
 * @file TerminalRenderNode.h
 * @brief 直接参与 Qt Quick Scene Graph 的终端 QSGRenderNode（M1/M2）。
 *
 * 复用既有 FontManager / GlyphCache / GlyphAtlas / GlyphRasterizer 与
 * Texture2DArray 实例化批处理：
 * - 当 GUI 传入不可变 SgFramePacket 时，经 SgRowStateTracker 校验增量基准并
 *   渲染真实 TerminalCore 单元格快照，完成准备后回传 SgFrameReceipt。
 * - 行实例按行缓存：增量包只重建脏行，仅光标/选区变化时只上传尾部 overlay 段。
 * - 未绑定 TerminalCore 时只绘制背景；M1 固定字符集 fixture 仅在定义
 *   NOVATERM_SG_TEST_FIXTURE 的测试目标中编译。
 *
 * 线程约束：sync() 在 GUI 线程阻塞期间调用；prepare()/render()/releaseResources()
 * 在渲染线程调用。回调均由 GUI 侧构造为“只向长寿命对象投递”的闭包，
 * 渲染线程绝不解引用 QQuickItem。
 */
#pragma once

#include "renderer/TerminalColorScheme.h"
#include "renderer/TerminalHighlighting.h"
#include "renderer/engine/FrameHandoffCoordinator.h"
#include "renderer/font/FontManager.h"
#include "renderer/glyph/GlyphCache.h"
#include "renderer/glyph/GlyphRasterizer.h"

#include <QColor>
#include <QFont>
#include <QRectF>
#include <QSizeF>
#include <QSGRenderNode>
#include <QVector>
#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

class QRhi;
class QRhiBuffer;
class QRhiGraphicsPipeline;
class QRhiRenderPassDescriptor;
class QRhiResourceUpdateBatch;
class QRhiSampler;
class QRhiShaderResourceBindings;
class QRhiTexture;

namespace NovaTerm {

struct TerminalSgSharedCounters
{
    std::atomic<quint64> framesRendered{0};
    std::atomic<quint64> resourceGeneration{0};
    std::atomic<quint64> releaseCount{0};
    std::atomic<quint64> lastInstanceCount{0};
    std::atomic<quint64> lastAtlasUploadBytes{0};
};

/**
 * @brief 不可变帧同步参数（由 GUI 线程在 updatePaintNode sync 阶段传入）。
 */
struct TerminalSgSyncState
{
    QSizeF itemSize;
    qreal devicePixelRatio{1.0};
    QFont font;
    TerminalColorScheme scheme{TerminalColorScheme::defaultDark()};
    quint64 frameSequence{0};
    bool cursorVisibleOverride{true};
    /// false 表示视图已解绑 TerminalCore：节点丢弃已应用行，只画背景。
    bool contentBound{false};
    /// 仅引用进程生命周期内不可变的规则表。
    const QVector<TerminalHighlightRule>* highlightRules{nullptr};
    std::shared_ptr<const SgFramePacket> framePacket;
    /**
     * @brief 帧回执接收器（渲染线程调用）。
     *
     * 由视图一次性构造并在每次 sync 时传入；节点只在包被消费后调用一次，
     * 与包一起保存，不会因后续无包的 sync 被清空。实现必须只向生命周期覆盖
     * 渲染线程的对象投递事件，不得在渲染线程解引用视图。
     */
    std::function<void(const SgFrameReceipt&)> receiptCallback;
    /// 渲染线程请求 GUI 再调度一帧（如字形图集上传超出每帧预算）；约束同上。
    std::function<void()> frameRequestCallback;
    std::shared_ptr<TerminalSgSharedCounters> counters;
};

struct TerminalSgFrameStats
{
    quint64 drawCalls{0};
    quint64 instanceCount{0};
    quint64 instanceUploadBytes{0};
    quint64 atlasUploadBytes{0};
    quint64 glyphCacheHits{0};
    quint64 glyphCacheMisses{0};
    quint64 glyphRasters{0};
};

class TerminalRenderNode final : public QSGRenderNode
{
public:
    /// 与既有 TerminalRenderer::GpuInstance 对齐的 64 字节实例布局。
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

    static_assert(sizeof(GpuInstance) == 64, "GpuInstance must be 64 bytes");

    TerminalRenderNode();
    ~TerminalRenderNode() override;

    /** @brief 在 SG sync 阶段接收不可变视口与帧包（不触碰 GPU 资源）。 */
    void sync(const TerminalSgSyncState& state);

    StateFlags changedStates() const override;
    RenderingFlags flags() const override;
    QRectF rect() const override;
    void prepare() override;
    void render(const RenderState* state) override;
    void releaseResources() override;

    [[nodiscard]] quint64 resourceGeneration() const noexcept { return _resourceGeneration; }
    [[nodiscard]] TerminalSgFrameStats statistics() const noexcept { return _stats; }

private:
    /// 单行已构建实例缓存（背景块与字形/装饰线分开，保证跨行绘制顺序）。
    struct RowInstanceCache
    {
        QVector<GpuInstance> background;
        QVector<GpuInstance> glyphs;
        bool valid{false};
    };

    bool ensureAtlasTexture(QRhi* rhi);
    bool ensurePipeline(QRhi* rhi, QRhiRenderPassDescriptor* rpDesc, int sampleCount);
    /** @param recreated 输出：缓冲被重建时为 true，调用方必须整块上传。@return 创建失败时 false。 */
    bool ensureBuffers(QRhi* rhi, int instanceCount, bool* recreated);
    void uploadAtlasChanges(QRhiResourceUpdateBatch* updates);
    void updateFontMetrics();
    std::optional<GlyphLocation> resolveGlyph(const QString& cluster, bool bold, bool italic, int cellSpan);
    QColor resolveTerminalColor(const TerminalColor& color, bool isForeground) const;
    void invalidateAllRows();
    void resetLiveContent();
    void rebuildRow(int row, RowInstanceCache& cache);
    /** @return true 表示内容段（背景 + 各行）被重新拼装。 */
    bool buildLiveContentInstances();
    void buildLiveOverlayInstances();
    void buildBackgroundOnlyInstances();
#ifdef NOVATERM_SG_TEST_FIXTURE
    void buildFixtureInstances();
#endif

    QString _highlightText;
    QVector<qsizetype> _highlightOffsets;
    TerminalSgSyncState _syncState;
    std::shared_ptr<const SgFramePacket> _pendingPacket;
    /// 与 _pendingPacket 绑定保存的回执接收器，只随新包替换。
    std::function<void(const SgFrameReceipt&)> _pendingReceiptCallback;
    SgRowStateTracker _rowTracker;
    CursorState _appliedCursor;
    int _appliedScrollOffset{0};
    SgSelectionRange _appliedSelection;
    bool _hasLiveContent{false};

    std::vector<RowInstanceCache> _rowCache;
    QVector<GpuInstance> _overlayScratch;
    QVector<GpuInstance> _overlayInkScratch;
    int _contentInstanceCount{0};
    quint64 _cachedAtlasGeneration{0};
    bool _contentDirty{true};
    bool _overlayDirty{true};
    bool _gpuBufferStale{true};

    FontManager _fontManager;
    GlyphCache _glyphCache;
    GlyphRasterizer _rasterizer;
    qreal _cellWidth{9.0};
    qreal _cellHeight{18.0};
    int _cellBaseline1024{0};
    qreal _atlasDpr{0.0};
    quint64 _frameNumber{1};
    bool _fontDirty{true};
    bool _loggedFirstStats{false};

    QVector<GpuInstance> _instances;
    TerminalSgFrameStats _stats;

    QRhi* _rhi{nullptr};
    /// 自持的兼容描述符：渲染目标切换后 Qt 可能销毁原描述符，不能缓存其裸指针。
    std::unique_ptr<QRhiRenderPassDescriptor> _renderPassDesc;
    QVector<quint32> _renderPassFormat;
    int _lastSampleCount{0};
    quint64 _resourceGeneration{0};
    int _instanceCapacity{0};

    std::unique_ptr<QRhiTexture> _atlasTexture;
    std::unique_ptr<QRhiSampler> _sampler;
    std::unique_ptr<QRhiBuffer> _uniformBuffer;
    std::unique_ptr<QRhiBuffer> _instanceBuffer;
    std::unique_ptr<QRhiShaderResourceBindings> _srb;
    std::unique_ptr<QRhiGraphicsPipeline> _pipeline;
};

} // namespace NovaTerm
