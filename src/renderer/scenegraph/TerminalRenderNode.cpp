#include "TerminalRenderNode.h"

#include <QFile>
#include <QLoggingCategory>
#include <QFontMetricsF>
#include <QMatrix4x4>
#include <QRect>
#include <rhi/qrhi.h>
#include <rhi/qshader.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace NovaTerm {

namespace {

struct alignas(16) FrameUniformData
{
    float mvp[16];
    float opacity;
    float padding[3];
};

static_assert(sizeof(FrameUniformData) == 80, "FrameUniformData must match std140 layout");

QShader loadQsbShader(const QString& resourcePath)
{
    QFile f(resourcePath);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    return QShader::fromSerialized(f.readAll());
}

TerminalRenderNode::GpuInstance makeSolidQuad(const QRectF& rect, const QColor& color)
{
    return {
        static_cast<float>(rect.left()),
        static_cast<float>(rect.top()),
        static_cast<float>(rect.right()),
        static_cast<float>(rect.bottom()),
        0.0f, 0.0f, 0.0f, 0.0f,
        static_cast<float>(color.redF()),
        static_cast<float>(color.greenF()),
        static_cast<float>(color.blueF()),
        static_cast<float>(color.alphaF()),
        -1.0f, 0.0f, 0.0f, 0.0f,
    };
}

TerminalRenderNode::GpuInstance makeGlyphQuad(const QRectF& rect,
                                              const GlyphLocation& loc,
                                              const QSize& atlasPageSize,
                                              const QColor& color)
{
    const float invW = atlasPageSize.width() > 0 ? 1.0f / float(atlasPageSize.width()) : 0.0f;
    const float invH = atlasPageSize.height() > 0 ? 1.0f / float(atlasPageSize.height()) : 0.0f;
    return {
        static_cast<float>(rect.left()),
        static_cast<float>(rect.top()),
        static_cast<float>(rect.right()),
        static_cast<float>(rect.bottom()),
        static_cast<float>(loc.pixelRect.left()) * invW,
        static_cast<float>(loc.pixelRect.top()) * invH,
        static_cast<float>(loc.pixelRect.left() + loc.pixelRect.width()) * invW,
        static_cast<float>(loc.pixelRect.top() + loc.pixelRect.height()) * invH,
        static_cast<float>(color.redF()),
        static_cast<float>(color.greenF()),
        static_cast<float>(color.blueF()),
        static_cast<float>(color.alphaF()),
        static_cast<float>(loc.pageId),
        0.0f,
        loc.format == GlyphPixelFormat::Rgba8 ? 1.0f : 0.0f,
        0.0f,
    };
}

QString cellClusterToQString(const Cell& cell)
{
    QString out;
    for (int i = 0; i < MaxCharsPerCell; ++i) {
        const uint32_t cp = cell.chars[static_cast<std::size_t>(i)];
        if (cp == 0)
            break;
        if (cp <= 0xFFFF) {
            out.append(QChar(static_cast<ushort>(cp)));
        } else {
            const uint32_t u = cp - 0x10000;
            out.append(QChar(static_cast<ushort>(0xD800 + (u >> 10))));
            out.append(QChar(static_cast<ushort>(0xDC00 + (u & 0x3FF))));
        }
    }
    return out;
}

bool cellInSelection(const SgSelectionRange& sel, int row, int col)
{
    if (!sel.active)
        return false;
    int r0 = sel.startRow;
    int c0 = sel.startCol;
    int r1 = sel.endRow;
    int c1 = sel.endCol;
    if (r0 > r1 || (r0 == r1 && c0 > c1)) {
        std::swap(r0, r1);
        std::swap(c0, c1);
    }
    if (row < r0 || row > r1)
        return false;
    if (row == r0 && col < c0)
        return false;
    if (row == r1 && col > c1)
        return false;
    return true;
}

#ifdef NOVATERM_SG_TEST_FIXTURE
struct FixtureCell
{
    QString cluster;
    int cellSpan{1};
};

QVector<FixtureCell> splitFixtureCells(const QString& text)
{
    QVector<FixtureCell> cells;
    for (qsizetype i = 0; i < text.size();) {
        char32_t cp = text.at(i).unicode();
        qsizetype len = 1;
        if (QChar::isHighSurrogate(text.at(i).unicode()) && i + 1 < text.size()
            && QChar::isLowSurrogate(text.at(i + 1).unicode())) {
            cp = QChar::surrogateToUcs4(text.at(i), text.at(i + 1));
            len = 2;
        }
        QString cluster = text.mid(i, len);
        i += len;
        while (i < text.size() && text.at(i).category() == QChar::Mark_NonSpacing) {
            cluster.append(text.at(i));
            ++i;
        }
        const bool isWide =
            (cp >= 0x1100 && cp <= 0x115F)
            || (cp >= 0x2E80 && cp <= 0xA4CF && cp != 0x303F)
            || (cp >= 0xAC00 && cp <= 0xD7A3)
            || (cp >= 0xF900 && cp <= 0xFAFF)
            || (cp >= 0xFE10 && cp <= 0xFE6F)
            || (cp >= 0xFF00 && cp <= 0xFF60)
            || (cp >= 0xFFE0 && cp <= 0xFFE6)
            || (cp >= 0x20000 && cp <= 0x2FFFD);
        cells.push_back({cluster, isWide ? 2 : 1});
    }
    return cells;
}
#endif // NOVATERM_SG_TEST_FIXTURE

/// 实例缓冲最小容量，避免小窗口反复重建。
constexpr int MinimumInstanceCapacity = 256;

} // namespace

Q_LOGGING_CATEGORY(lcTerminalRenderNode, "novaterm.renderer.sg")

TerminalRenderNode::TerminalRenderNode()
{
    QFont defaultFont(QStringLiteral("DejaVu Sans Mono"));
    defaultFont.setStyleHint(QFont::Monospace);
    defaultFont.setPixelSize(15);
    _syncState.font = defaultFont;
    _fontManager.setPrimaryFont(defaultFont);
    _fontManager.setFallbackFamilies({
        QStringLiteral("Noto Sans Mono CJK SC"),
        QStringLiteral("Noto Sans CJK SC"),
        QStringLiteral("WenQuanYi Micro Hei Mono"),
        QStringLiteral("DejaVu Sans"),
    });
}

TerminalRenderNode::~TerminalRenderNode()
{
    releaseResources();
}

void TerminalRenderNode::sync(const TerminalSgSyncState& state)
{
    const bool fontChanged = (_syncState.font != state.font)
        || !qFuzzyCompare(_syncState.devicePixelRatio, state.devicePixelRatio);
    if (fontChanged) {
        _fontDirty = true;
        invalidateAllRows();
    }
    // 尺寸、配色或帧序变化会改变每行裁剪与颜色，所有行实例都要重建。
    if (_syncState.itemSize != state.itemSize
        || _syncState.highlightRules != state.highlightRules
        || _syncState.scheme.background != state.scheme.background
        || _syncState.scheme.foreground != state.scheme.foreground
        || _syncState.frameSequence != state.frameSequence) {
        invalidateAllRows();
    }
    if (_syncState.cursorVisibleOverride != state.cursorVisibleOverride)
        _overlayDirty = true;
    if (!state.contentBound && (_hasLiveContent || _pendingPacket))
        resetLiveContent();
    if (state.framePacket) {
        // 回执接收器随包保存：后续无包的 sync 不会把它清空（否则在途帧永远收不到回执）。
        _pendingPacket = state.framePacket;
        _pendingReceiptCallback = state.receiptCallback;
        _hasLiveContent = true;
    }
    _syncState = state;
}

void TerminalRenderNode::invalidateAllRows()
{
    for (RowInstanceCache& cache : _rowCache)
        cache.valid = false;
    _contentDirty = true;
    _overlayDirty = true;
}

void TerminalRenderNode::resetLiveContent()
{
    // 视图解绑 TerminalCore：GUI 已作废在途帧，旧包无需回执。
    _pendingPacket.reset();
    _pendingReceiptCallback = nullptr;
    _rowTracker.reset(_resourceGeneration);
    _rowCache.clear();
    _appliedCursor = {};
    _appliedScrollOffset = 0;
    _appliedSelection = {};
    _hasLiveContent = false;
    invalidateAllRows();
}

QSGRenderNode::StateFlags TerminalRenderNode::changedStates() const
{
    return BlendState | ScissorState | ViewportState;
}

QSGRenderNode::RenderingFlags TerminalRenderNode::flags() const
{
    return BoundedRectRendering | NoExternalRendering;
}

QRectF TerminalRenderNode::rect() const
{
    return QRectF(QPointF(0.0, 0.0), _syncState.itemSize);
}

void TerminalRenderNode::releaseResources()
{
    const bool hadResources = (_pipeline != nullptr) || (_atlasTexture != nullptr)
        || (_uniformBuffer != nullptr) || (_instanceBuffer != nullptr);
    // 只释放 GPU 资源：CPU 侧已应用行快照与行实例缓存保持有效，资源重建后
    // 整块重传即可，不需要 GUI 重新发送全量帧（GUI 也无从得知这次释放）。
    _pipeline.reset();
    _renderPassDesc.reset();
    _renderPassFormat.clear();
    _srb.reset();
    _sampler.reset();
    _atlasTexture.reset();
    _instanceBuffer.reset();
    _uniformBuffer.reset();
    _rhi = nullptr;
    _lastSampleCount = 0;
    _instanceCapacity = 0;
    _gpuBufferStale = true;
    if (hadResources) {
        ++_resourceGeneration;
        if (_syncState.counters) {
            _syncState.counters->resourceGeneration.store(_resourceGeneration, std::memory_order_relaxed);
            _syncState.counters->releaseCount.fetch_add(1, std::memory_order_relaxed);
        }
    }
}

void TerminalRenderNode::updateFontMetrics()
{
    const qreal dpr = std::max<qreal>(1.0, _syncState.devicePixelRatio);
    _fontManager.setPrimaryFont(_syncState.font);
    const QFontMetricsF fm(_syncState.font);
    _cellWidth = std::max<qreal>(4.0, fm.horizontalAdvance(QChar(u'M')));
    _cellHeight = std::max<qreal>(8.0, std::ceil(fm.height()));
    _cellBaseline1024 = qRound(fm.ascent() * 1024.0);
    if (!qFuzzyCompare(_atlasDpr, dpr)) {
        _glyphCache.clear();
        _atlasDpr = dpr;
    } else {
        _glyphCache.invalidateFontGeneration(_fontManager.generation());
    }
    _fontDirty = false;
}

bool TerminalRenderNode::ensureAtlasTexture(QRhi* rhi)
{
    if (_atlasTexture)
        return true;

    const auto& config = _glyphCache.atlas().config();
    const quint64 bytesPerPage = quint64(config.pageSize.width())
        * quint64(config.pageSize.height()) * 4ull;
    const int layers = std::max(1, int(config.byteBudget / bytesPerPage));
    _atlasTexture.reset(rhi->newTextureArray(QRhiTexture::RGBA8, layers, config.pageSize));
    if (!_atlasTexture->create()) {
        qWarning("TerminalRenderNode: failed to create glyph atlas texture array");
        _atlasTexture.reset();
        return false;
    }
    _glyphCache.atlas().markAllDirty();
    return true;
}

bool TerminalRenderNode::ensurePipeline(QRhi* rhi, QRhiRenderPassDescriptor* rpDesc, int sampleCount)
{
    // 只比较序列化格式：rpDesc 属于当前渲染目标，切换 layer/交换链后旧对象可能已被销毁。
    const QVector<quint32> format = rpDesc->serializedFormat();
    const bool compatible = _pipeline
        && _rhi == rhi
        && _atlasTexture
        && _lastSampleCount == sampleCount
        && _renderPassDesc
        && _renderPassFormat == format;
    if (compatible)
        return true;

    if (_rhi != rhi)
        releaseResources();
    // 先销毁旧管线，再替换它引用的描述符。
    _pipeline.reset();
    _renderPassDesc.reset(rpDesc->newCompatibleRenderPassDescriptor());
    _renderPassFormat = format;

    _rhi = rhi;
    if (!ensureAtlasTexture(rhi))
        return false;

    if (!_uniformBuffer) {
        _uniformBuffer.reset(rhi->newBuffer(
            QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer, sizeof(FrameUniformData)));
        if (!_uniformBuffer->create()) {
            releaseResources();
            return false;
        }
    }

    if (!_sampler) {
        _sampler.reset(rhi->newSampler(
            QRhiSampler::Nearest,
            QRhiSampler::Nearest,
            QRhiSampler::None,
            QRhiSampler::ClampToEdge,
            QRhiSampler::ClampToEdge));
        if (!_sampler->create()) {
            releaseResources();
            return false;
        }
    }

    if (!_srb) {
        _srb.reset(rhi->newShaderResourceBindings());
        _srb->setBindings({
            QRhiShaderResourceBinding::sampledTexture(
                0,
                QRhiShaderResourceBinding::FragmentStage,
                _atlasTexture.get(),
                _sampler.get()),
            QRhiShaderResourceBinding::uniformBuffer(
                1,
                QRhiShaderResourceBinding::VertexStage,
                _uniformBuffer.get()),
        });
        if (!_srb->create()) {
            releaseResources();
            return false;
        }
    }

    const QShader vert = loadQsbShader(
        QStringLiteral(":/shaders/src/renderer/shaders/terminal_sg.vert.qsb"));
    const QShader frag = loadQsbShader(
        QStringLiteral(":/shaders/src/renderer/shaders/terminal_sg.frag.qsb"));
    if (!vert.isValid() || !frag.isValid()) {
        qWarning("TerminalRenderNode: failed to load terminal_sg shaders");
        releaseResources();
        return false;
    }

    _pipeline.reset(rhi->newGraphicsPipeline());
    _pipeline->setTopology(QRhiGraphicsPipeline::TriangleStrip);
    _pipeline->setShaderStages({
        {QRhiShaderStage::Vertex, vert},
        {QRhiShaderStage::Fragment, frag},
    });

    QRhiVertexInputLayout inputLayout;
    inputLayout.setBindings({
        {sizeof(GpuInstance), QRhiVertexInputBinding::PerInstance},
    });
    inputLayout.setAttributes({
        {0, 0, QRhiVertexInputAttribute::Float4, 0},
        {0, 1, QRhiVertexInputAttribute::Float4, 4 * sizeof(float)},
        {0, 2, QRhiVertexInputAttribute::Float4, 8 * sizeof(float)},
        {0, 3, QRhiVertexInputAttribute::Float4, 12 * sizeof(float)},
    });
    _pipeline->setVertexInputLayout(inputLayout);

    QRhiGraphicsPipeline::TargetBlend blend;
    blend.enable = true;
    blend.srcColor = QRhiGraphicsPipeline::One;
    blend.dstColor = QRhiGraphicsPipeline::OneMinusSrcAlpha;
    blend.srcAlpha = QRhiGraphicsPipeline::One;
    blend.dstAlpha = QRhiGraphicsPipeline::OneMinusSrcAlpha;
    _pipeline->setTargetBlends({blend});

    _pipeline->setFlags(QRhiGraphicsPipeline::UsesScissor);
    _pipeline->setSampleCount(sampleCount);
    _pipeline->setShaderResourceBindings(_srb.get());
    _pipeline->setRenderPassDescriptor(_renderPassDesc.get());

    if (!_pipeline->create()) {
        qWarning("TerminalRenderNode: failed to create QRhiGraphicsPipeline");
        releaseResources();
        return false;
    }

    _lastSampleCount = sampleCount;
    return true;
}

bool TerminalRenderNode::ensureBuffers(QRhi* rhi, int instanceCount, bool* recreated)
{
    if (recreated)
        *recreated = false;
    if (instanceCount <= 0)
        return true;
    if (_instanceBuffer && _instanceCapacity >= instanceCount)
        return true;

    // 留 50% 余量：填屏期间实例数逐帧创新高时不必每帧重建缓冲。
    const int nextCapacity = std::max(instanceCount + instanceCount / 2, MinimumInstanceCapacity);
    _instanceBuffer.reset(rhi->newBuffer(
        QRhiBuffer::Dynamic,
        QRhiBuffer::VertexBuffer,
        static_cast<quint32>(nextCapacity) * static_cast<quint32>(sizeof(GpuInstance))));
    if (!_instanceBuffer->create()) {
        _instanceBuffer.reset();
        _instanceCapacity = 0;
        return false;
    }
    _instanceCapacity = nextCapacity;
    if (recreated)
        *recreated = true;
    return true;
}

void TerminalRenderNode::uploadAtlasChanges(QRhiResourceUpdateBatch* updates)
{
    if (!_atlasTexture || !updates)
        return;

    GlyphAtlas& atlas = _glyphCache.atlas();
    const quint64 budget = atlas.hasFullPageUploads()
        ? std::numeric_limits<quint64>::max() : 0;
    const auto uploads = atlas.takeUploads(budget);
    for (const GlyphAtlasUpload& upload : uploads) {
        QRhiTextureSubresourceUploadDescription subresource(upload.image);
        subresource.setDestinationTopLeft(upload.rect.topLeft());
        QRhiTextureUploadDescription description(
            QRhiTextureUploadEntry(upload.pageId, 0, subresource));
        updates->uploadTexture(_atlasTexture.get(), description);
        _stats.atlasUploadBytes += upload.bytes();
    }
}

std::optional<GlyphLocation> TerminalRenderNode::resolveGlyph(
    const QString& cluster, bool bold, bool italic, int cellSpan)
{
    const qreal dpr = std::max<qreal>(1.0, _syncState.devicePixelRatio);
    auto ks = _fontManager.makeKeyAndSelection(
        cluster, bold, italic, cellSpan, dpr, GlyphRenderMode::Grayscale);
    ks.key.cellBaseline1024 = _cellBaseline1024;
    if (auto cached = _glyphCache.find(ks.key, _frameNumber))
        return cached;

    const GlyphBitmap bitmap = _rasterizer.rasterize(
        ks.key, ks.selection.font, _cellWidth * cellSpan, _cellHeight);
    if (bitmap.image.isNull())
        return std::nullopt;

    ++_stats.glyphRasters;
    return _glyphCache.insert(bitmap, _frameNumber);
}

QColor TerminalRenderNode::resolveTerminalColor(const TerminalColor& color, bool isForeground) const
{
    const TerminalColorScheme& scheme = _syncState.scheme;
    if (color.type == ColorType::Default)
        return isForeground ? scheme.foreground : scheme.background;
    if (color.type == ColorType::Indexed) {
        const uint8_t idx = color.index;
        if (idx < 16)
            return scheme.palette[idx];
        if (idx < 232) {
            const int v = idx - 16;
            const int r = (v / 36) ? (55 + (v / 36) * 40) : 0;
            const int g = ((v / 6) % 6) ? (55 + ((v / 6) % 6) * 40) : 0;
            const int b = (v % 6) ? (55 + (v % 6) * 40) : 0;
            return QColor(r, g, b);
        }
        const int gray = 8 + (idx - 232) * 10;
        return QColor(gray, gray, gray);
    }
    return QColor(color.red, color.green, color.blue);
}

void TerminalRenderNode::rebuildRow(int row, RowInstanceCache& cache)
{
    cache.background.clear();
    cache.glyphs.clear();
    cache.valid = true;

    const qreal w = _syncState.itemSize.width();
    const qreal h = _syncState.itemSize.height();
    const qreal y = row * _cellHeight;
    if (w <= 0.0 || y >= h)
        return;

    const auto& appliedRows = _rowTracker.appliedRows();
    const auto rowIdx = static_cast<std::size_t>(row);
    if (rowIdx >= appliedRows.size() || !appliedRows[rowIdx])
        return;

    const TerminalColorScheme& scheme = _syncState.scheme;
    const QSize atlasPageSize = _glyphCache.atlas().config().pageSize;
    const auto& cells = *appliedRows[rowIdx];
    const int maxCol = std::min(_rowTracker.columns(), static_cast<int>(cells.size()));

    // 只在失效行重建时匹配。按 UTF-16 偏移映射宽字符和组合字符，顺序消费有序区间。
    QVector<TerminalHighlightSpan> highlights;
    if (_syncState.highlightRules) {
        _highlightText.resize(0);
        _highlightText.reserve(maxCol);
        _highlightOffsets.resize(maxCol + 1);
        for (int c = 0; c < maxCol; ++c) {
            _highlightOffsets[c] = _highlightText.size();
            const auto& cell = cells[std::size_t(c)];
            if (cell.isWideContinuation())
                continue;
            if (!cell.chars[0])
                _highlightText.append(QLatin1Char(' '));
            for (const auto cp : cell.chars) {
                if (!cp)
                    break;
                _highlightText.append(QChar::fromUcs4(cp));
            }
        }
        _highlightOffsets[maxCol] = _highlightText.size();
        highlights = terminalHighlightSpans(*_syncState.highlightRules, _highlightText);
    }
    qsizetype highlight = 0;
    for (int c = 0; c < maxCol; ++c) {
        const Cell& cell = cells[static_cast<std::size_t>(c)];
        if (cell.isWideContinuation())
            continue;
        const int span = std::max(1, static_cast<int>(cell.width));
        const qreal x = c * _cellWidth;
        if (x >= w)
            break;

        QColor fg = resolveTerminalColor(cell.foreground, true);
        QColor bg = resolveTerminalColor(cell.background, false);
        if (cell.attributes.reverse)
            std::swap(fg, bg);
        if (highlight < highlights.size()) {
            while (highlight < highlights.size() && highlights[highlight].end <= _highlightOffsets[c])
                ++highlight;
            if (highlight < highlights.size() && highlights[highlight].start < _highlightOffsets[c + 1])
                fg = terminalHighlightColor(highlights[highlight].role, scheme);
        }
        if (cell.attributes.conceal)
            fg = bg;

        if (bg != scheme.background) {
            cache.background.push_back(makeSolidQuad(
                QRectF(x, y, span * _cellWidth, _cellHeight), bg));
        }

        if (cell.chars[0] != 0 && cell.chars[0] != ' ') {
            const QString cluster = cellClusterToQString(cell);
            if (!cluster.isEmpty()) {
                if (auto loc = resolveGlyph(cluster, cell.attributes.bold, cell.attributes.italic, span)) {
                    const QRectF dstRect(
                        x + loc->logicalRect.x(),
                        y + loc->logicalRect.y(),
                        loc->logicalRect.width(),
                        loc->logicalRect.height());
                    cache.glyphs.push_back(makeGlyphQuad(dstRect, *loc, atlasPageSize, fg));
                }
            }
        }

        if (cell.attributes.underline) {
            cache.glyphs.push_back(makeSolidQuad(
                QRectF(x, y + _cellHeight - 2.0, span * _cellWidth, 1.0), fg));
        }
        if (cell.attributes.strike) {
            cache.glyphs.push_back(makeSolidQuad(
                QRectF(x, y + _cellHeight * 0.5, span * _cellWidth, 1.0), fg));
        }
    }
}

bool TerminalRenderNode::buildLiveContentInstances()
{
    const int rows = std::max(0, _rowTracker.rows());
    if (static_cast<int>(_rowCache.size()) != rows) {
        _rowCache.assign(static_cast<std::size_t>(rows), RowInstanceCache{});
        _contentDirty = true;
        _overlayDirty = true;
    }

    GlyphAtlas& atlas = _glyphCache.atlas();
    if (atlas.generation() != _cachedAtlasGeneration) {
        // 图集页被回收或重置：缓存实例中的纹理坐标可能指向已复用区域。
        _cachedAtlasGeneration = atlas.generation();
        invalidateAllRows();
    }

    bool rebuilt = false;
    for (int r = 0; r < rows; ++r) {
        RowInstanceCache& cache = _rowCache[static_cast<std::size_t>(r)];
        if (!cache.valid) {
            rebuildRow(r, cache);
            rebuilt = true;
        }
    }
    if (atlas.generation() != _cachedAtlasGeneration) {
        // 本轮光栅化新字形触发了页回收：早先构建的行可能失效，下一帧整体重建。
        _cachedAtlasGeneration = atlas.generation();
        invalidateAllRows();
        if (_syncState.frameRequestCallback)
            _syncState.frameRequestCallback();
    }

    if (!rebuilt && !_contentDirty)
        return false;

    _instances.clear();
    const qreal w = _syncState.itemSize.width();
    const qreal h = _syncState.itemSize.height();
    if (w > 0.0 && h > 0.0)
        _instances.push_back(makeSolidQuad(QRectF(0.0, 0.0, w, h), _syncState.scheme.background));
    for (const RowInstanceCache& cache : _rowCache)
        _instances.append(cache.background);
    for (const RowInstanceCache& cache : _rowCache)
        _instances.append(cache.glyphs);
    _contentInstanceCount = static_cast<int>(_instances.size());
    _contentDirty = false;
    return true;
}

void TerminalRenderNode::buildLiveOverlayInstances()
{
    _instances.resize(_contentInstanceCount);
    _overlayScratch.clear();
    _overlayInkScratch.clear();
    _overlayDirty = false;

    const qreal w = _syncState.itemSize.width();
    const qreal h = _syncState.itemSize.height();
    if (w <= 0.0 || h <= 0.0)
        return;

    const TerminalColorScheme& scheme = _syncState.scheme;
    const QSize atlasPageSize = _glyphCache.atlas().config().pageSize;
    const QColor selectionBg = scheme.selectionColor.isValid()
        ? scheme.selectionColor : QColor(0x26, 0x4f, 0x78, 0xb0);
    const auto& appliedRows = _rowTracker.appliedRows();
    const int rows = _rowTracker.rows();
    const int cols = _rowTracker.columns();

    // 选区只遍历被选中的行，不再为整屏逐格判断。
    if (_appliedSelection.active && rows > 0) {
        const int firstRow = std::clamp(std::min(_appliedSelection.startRow, _appliedSelection.endRow), 0, rows - 1);
        const int lastRow = std::clamp(std::max(_appliedSelection.startRow, _appliedSelection.endRow), 0, rows - 1);
        for (int r = firstRow; r <= lastRow; ++r) {
            const qreal y = r * _cellHeight;
            if (y >= h)
                break;
            const auto rowIdx = static_cast<std::size_t>(r);
            if (rowIdx >= appliedRows.size() || !appliedRows[rowIdx])
                continue;
            const auto& cells = *appliedRows[rowIdx];
            const int maxCol = std::min(cols, static_cast<int>(cells.size()));
            for (int c = 0; c < maxCol; ++c) {
                if (!cellInSelection(_appliedSelection, r, c))
                    continue;
                const Cell& cell = cells[static_cast<std::size_t>(c)];
                if (cell.isWideContinuation())
                    continue;
                const int span = std::max(1, static_cast<int>(cell.width));
                const qreal x = c * _cellWidth;
                if (x >= w)
                    break;
                _overlayScratch.push_back(makeSolidQuad(
                    QRectF(x, y, span * _cellWidth, _cellHeight), selectionBg));
                if (cell.chars[0] == 0 || cell.chars[0] == ' ')
                    continue;
                const QString cluster = cellClusterToQString(cell);
                if (cluster.isEmpty())
                    continue;
                if (auto loc = resolveGlyph(cluster, cell.attributes.bold, cell.attributes.italic, span)) {
                    QColor fg = resolveTerminalColor(cell.foreground, true);
                    QColor bg = resolveTerminalColor(cell.background, false);
                    if (cell.attributes.reverse)
                        std::swap(fg, bg);
                    const QRectF dstRect(
                        x + loc->logicalRect.x(),
                        y + loc->logicalRect.y(),
                        loc->logicalRect.width(),
                        loc->logicalRect.height());
                    _overlayInkScratch.push_back(makeGlyphQuad(
                        dstRect, *loc, atlasPageSize,
                        TerminalColorScheme::selectionInkFor(selectionBg, bg)));
                }
            }
        }
    }
    _overlayScratch.append(_overlayInkScratch);

    // 对齐 TerminalRenderer::appendCursorCommand：回看历史时不画光标，稳态光标不随闪烁隐藏。
    const CursorState& cursor = _appliedCursor;
    if (cursor.visible && _appliedScrollOffset == 0
        && (!cursor.blink || _syncState.cursorVisibleOverride)
        && cursor.position.row >= 0 && cursor.position.row < rows
        && cursor.position.col >= 0 && cursor.position.col < cols) {
        const QColor cursorColor = scheme.cursorColor.isValid() ? scheme.cursorColor : scheme.foreground;
        const qreal cy = cursor.position.row * _cellHeight;
        QRectF cursorRect(cursor.position.col * _cellWidth, cy, _cellWidth, _cellHeight);
        if (cursor.shape == CursorShape::BarLeft) {
            cursorRect.setWidth(2.0);
            _overlayScratch.push_back(makeSolidQuad(cursorRect, cursorColor));
        } else if (cursor.shape == CursorShape::Underline) {
            cursorRect.setTop(cy + _cellHeight - 2.0);
            cursorRect.setHeight(2.0);
            _overlayScratch.push_back(makeSolidQuad(cursorRect, cursorColor));
        } else {
            // 块光标：落在宽字后半格时回到首列覆盖整字，并以反差色重绘其下字形。
            const Cell* cell = nullptr;
            int col = cursor.position.col;
            const auto rowIdx = static_cast<std::size_t>(cursor.position.row);
            if (rowIdx < appliedRows.size() && appliedRows[rowIdx]) {
                const auto& cells = *appliedRows[rowIdx];
                if (col > 0 && col < static_cast<int>(cells.size())
                    && cells[static_cast<std::size_t>(col)].isWideContinuation())
                    --col;
                if (col < static_cast<int>(cells.size()))
                    cell = &cells[static_cast<std::size_t>(col)];
            }
            const int span = cell ? std::max(1, static_cast<int>(cell->width)) : 1;
            const qreal cx = col * _cellWidth;
            _overlayScratch.push_back(makeSolidQuad(
                QRectF(cx, cy, span * _cellWidth, _cellHeight), cursorColor));
            if (cell && cell->chars[0] != 0 && cell->chars[0] != ' ') {
                const QString cluster = cellClusterToQString(*cell);
                if (!cluster.isEmpty()) {
                    if (auto loc = resolveGlyph(cluster, cell->attributes.bold, cell->attributes.italic, span)) {
                        const QRectF dstRect(cx + loc->logicalRect.x(), cy + loc->logicalRect.y(),
                                             loc->logicalRect.width(), loc->logicalRect.height());
                        const QColor ink = qGray(cursorColor.rgb()) >= 128 ? QColor(Qt::black) : QColor(Qt::white);
                        _overlayScratch.push_back(makeGlyphQuad(dstRect, *loc, atlasPageSize, ink));
                    }
                }
            }
        }
    }

    _instances.append(_overlayScratch);
}

void TerminalRenderNode::buildBackgroundOnlyInstances()
{
    _instances.clear();
    const qreal w = _syncState.itemSize.width();
    const qreal h = _syncState.itemSize.height();
    if (w > 0.0 && h > 0.0)
        _instances.push_back(makeSolidQuad(QRectF(0.0, 0.0, w, h), _syncState.scheme.background));
    _contentInstanceCount = static_cast<int>(_instances.size());
}

#ifdef NOVATERM_SG_TEST_FIXTURE
void TerminalRenderNode::buildFixtureInstances()
{
    _instances.clear();
    const qreal w = _syncState.itemSize.width();
    const qreal h = _syncState.itemSize.height();
    if (w <= 0.0 || h <= 0.0)
        return;

    const TerminalColorScheme& scheme = _syncState.scheme;
    const QSize atlasPageSize = _glyphCache.atlas().config().pageSize;

    _instances.push_back(makeSolidQuad(QRectF(0.0, 0.0, w, h), scheme.background));

    struct FixtureLine
    {
        QString text;
        QColor fg;
        QColor bg;
        bool bold{false};
        bool italic{false};
        int selStartCol{-1};
        int selEndCol{-1};
    };

    const QVector<FixtureLine> lines = {
        {QStringLiteral("NovaTerm M1 NTQ-102 | QSGRenderNode + GlyphAtlas"),
         scheme.palette[6], QColor(), true, false, -1, -1},
        {QStringLiteral("012345678901234567890123456789012345678901234567890123456789"),
         scheme.palette[8], QColor(), false, false, -1, -1},
        {QStringLiteral("中文宽字符对齐测试：每个汉字严格占用两个等宽网格列！"),
         scheme.foreground, QColor(), false, false, -1, -1},
        {QStringLiteral("ASCII + CJK + Combining: cafe\u0301  日本語  한국어  [PASS]"),
         scheme.palette[2], QColor(), false, false, -1, -1},
        {QStringLiteral("Fallback & Box: ┌────┬────┐  ⌘  ★  ✓  →  (DejaVu/CJK)"),
         scheme.palette[3], QColor(), false, false, -1, -1},
        {QStringLiteral("Selection Check: [selected ASCII + 中文选区高亮验证] normal"),
         scheme.foreground, QColor(), false, false, 17, 51},
        {QStringLiteral("ANSI Colors: "),
         scheme.foreground, QColor(), false, false, -1, -1},
        {QStringLiteral("user@novaterm:~/NovaTerm$ ssh prod-gateway --verify "),
         scheme.palette[14], QColor(), true, false, -1, -1},
    };

    const qreal padX = 12.0;
    const qreal padY = 12.0;
    const QColor selectionBg = scheme.selectionColor.isValid()
        ? scheme.selectionColor : QColor(0x26, 0x4f, 0x78, 0xb0);
    const QColor selectionInk = TerminalColorScheme::selectionInkFor(selectionBg, scheme.background);

    QVector<GpuInstance> bgQuads;
    QVector<GpuInstance> glyphQuads;
    QVector<GpuInstance> overlayQuads;

    for (int row = 0; row < lines.size(); ++row) {
        const auto& line = lines.at(row);
        const qreal y = padY + row * _cellHeight;
        if (y + _cellHeight > h)
            break;

        const auto cells = splitFixtureCells(line.text);
        int col = 0;

        if (line.selStartCol >= 0 && line.selEndCol > line.selStartCol) {
            const QRectF selRect(
                padX + line.selStartCol * _cellWidth,
                y,
                (line.selEndCol - line.selStartCol) * _cellWidth,
                _cellHeight);
            overlayQuads.push_back(makeSolidQuad(selRect, selectionBg));
        }

        for (const auto& cell : cells) {
            const qreal x = padX + col * _cellWidth;
            if (x + cell.cellSpan * _cellWidth > w - padX)
                break;

            if (line.bg.isValid() && line.bg.alpha() > 0) {
                bgQuads.push_back(makeSolidQuad(
                    QRectF(x, y, cell.cellSpan * _cellWidth, _cellHeight), line.bg));
            }

            if (cell.cluster != QStringLiteral(" ")) {
                if (auto loc = resolveGlyph(cell.cluster, line.bold, line.italic, cell.cellSpan)) {
                    const QRectF dstRect(
                        x + loc->logicalRect.x(),
                        y + loc->logicalRect.y(),
                        loc->logicalRect.width(),
                        loc->logicalRect.height());
                    glyphQuads.push_back(makeGlyphQuad(dstRect, *loc, atlasPageSize, line.fg));
                    if (line.selStartCol >= 0 && col >= line.selStartCol && col < line.selEndCol) {
                        overlayQuads.push_back(makeGlyphQuad(dstRect, *loc, atlasPageSize, selectionInk));
                    }
                }
            }
            col += cell.cellSpan;
        }

        if (row == 6) {
            for (int c = 0; c < 16; ++c) {
                const qreal bx = padX + (col + c * 2) * _cellWidth;
                if (bx + _cellWidth * 2 > w - padX)
                    break;
                bgQuads.push_back(makeSolidQuad(
                    QRectF(bx, y + 2.0, _cellWidth * 2.0 - 2.0, _cellHeight - 4.0),
                    scheme.palette[c]));
            }
        }

        if (row == lines.size() - 1) {
            const QRectF cursorRect(
                padX + col * _cellWidth, y, _cellWidth, _cellHeight);
            overlayQuads.push_back(makeSolidQuad(cursorRect, scheme.cursorColor));
        }
    }

    _instances.reserve(1 + bgQuads.size() + glyphQuads.size() + overlayQuads.size());
    for (const auto& q : bgQuads)
        _instances.push_back(q);
    for (const auto& q : glyphQuads)
        _instances.push_back(q);
    for (const auto& q : overlayQuads)
        _instances.push_back(q);

    _contentInstanceCount = static_cast<int>(_instances.size());
}
#endif // NOVATERM_SG_TEST_FIXTURE

void TerminalRenderNode::prepare()
{
    // 先在 CPU 侧消费待处理包：即使本帧拿不到渲染目标或管线暂不可用也要回执，
    // 否则 GUI 侧在途帧会一直挂起、不再产出新帧。
    std::function<void(const SgFrameReceipt&)> receiptCallback;
    std::optional<SgFrameReceipt> receipt;
    if (_pendingPacket) {
        const std::shared_ptr<const SgFramePacket> packet = std::move(_pendingPacket);
        _pendingPacket.reset();
        receiptCallback = std::move(_pendingReceiptCallback);
        _pendingReceiptCallback = nullptr;
        const int oldRows = _rowTracker.rows();
        const int oldColumns = _rowTracker.columns();
        receipt = _rowTracker.applyPacket(*packet);
        if (receipt->applied) {
            if (packet->fullFrame || _rowTracker.rows() != oldRows
                || _rowTracker.columns() != oldColumns) {
                invalidateAllRows();
            } else if (!packet->overlayOnly) {
                const std::size_t limit = std::min(packet->dirtyRows.size(), _rowCache.size());
                for (std::size_t r = 0; r < limit; ++r) {
                    if (packet->dirtyRows[r]) {
                        _rowCache[r].valid = false;
                        _contentDirty = true;
                    }
                }
            }
            _appliedCursor = packet->cursor;
            _appliedScrollOffset = packet->scrollOffset;
            _appliedSelection = packet->selection;
            _overlayDirty = true;
        }
    }

    bool glyphsPending = false;
    const auto finish = [&]() {
        if (receipt) {
            // 回执在字形上传之后发出，hasPendingGlyphs 才能反映延后的图集上传。
            receipt->hasPendingGlyphs = glyphsPending;
            if (receiptCallback)
                receiptCallback(*receipt);
        } else if (glyphsPending && _syncState.frameRequestCallback) {
            _syncState.frameRequestCallback();
        }
    };

    QRhiRenderTarget* rt = renderTarget();
    QRhiCommandBuffer* cb = commandBuffer();
    QRhi* rhi = rt ? rt->rhi() : nullptr;
    QRhiRenderPassDescriptor* rpDesc = rt ? rt->renderPassDescriptor() : nullptr;
    if (!cb || !rhi || !rpDesc || !ensurePipeline(rhi, rpDesc, rt->sampleCount())) {
        finish();
        return;
    }

    if (_fontDirty)
        updateFontMetrics();

    bool contentRebuilt = false;
    bool overlayRebuilt = false;
    if (_hasLiveContent) {
        contentRebuilt = buildLiveContentInstances();
        if (contentRebuilt || _overlayDirty) {
            buildLiveOverlayInstances();
            overlayRebuilt = true;
        }
    } else if (_contentDirty || _overlayDirty) {
#ifdef NOVATERM_SG_TEST_FIXTURE
        buildFixtureInstances();
#else
        buildBackgroundOnlyInstances();
#endif
        _contentDirty = false;
        _overlayDirty = false;
        contentRebuilt = true;
    }

    const int instanceCount = static_cast<int>(_instances.size());
    bool bufferRecreated = false;
    if (!ensureBuffers(rhi, instanceCount, &bufferRecreated)) {
        _gpuBufferStale = true;
        finish();
        return;
    }

    QRhiResourceUpdateBatch* updates = rhi->nextResourceUpdateBatch();

    FrameUniformData ubo{};
    const QMatrix4x4* proj = projectionMatrix();
    const QMatrix4x4* mat = matrix();
    QMatrix4x4 mvp;
    if (proj)
        mvp = *proj;
    if (mat)
        mvp *= *mat;
    std::memcpy(ubo.mvp, mvp.constData(), sizeof(ubo.mvp));
    ubo.opacity = static_cast<float>(inheritedOpacity());
    updates->updateDynamicBuffer(_uniformBuffer.get(), 0, sizeof(ubo), &ubo);

    if (instanceCount > 0 && _instanceBuffer) {
        constexpr quint32 stride = sizeof(GpuInstance);
        if (contentRebuilt || bufferRecreated || _gpuBufferStale) {
            const quint32 bytes = static_cast<quint32>(instanceCount) * stride;
            updates->updateDynamicBuffer(_instanceBuffer.get(), 0, bytes, _instances.constData());
            _stats.instanceUploadBytes += bytes;
            _gpuBufferStale = false;
        } else if (overlayRebuilt && instanceCount > _contentInstanceCount) {
            // 仅光标/选区变化：内容段未动，只上传尾部 overlay 段。
            const quint32 offset = static_cast<quint32>(_contentInstanceCount) * stride;
            const quint32 bytes = static_cast<quint32>(instanceCount - _contentInstanceCount) * stride;
            updates->updateDynamicBuffer(_instanceBuffer.get(), offset, bytes,
                                         _instances.constData() + _contentInstanceCount);
            _stats.instanceUploadBytes += bytes;
        }
    }
    _stats.instanceCount = static_cast<quint64>(instanceCount);
    _stats.glyphCacheHits = _glyphCache.statistics().hits;
    _stats.glyphCacheMisses = _glyphCache.statistics().misses;

    uploadAtlasChanges(updates);
    glyphsPending = _glyphCache.atlas().hasPendingUploads();
    cb->resourceUpdate(updates);
    ++_frameNumber;
    finish();
}

void TerminalRenderNode::render(const RenderState* state)
{
    if (!_pipeline || !_srb || !_instanceBuffer || _instances.isEmpty())
        return;

    QRhiCommandBuffer* cb = commandBuffer();
    QRhiRenderTarget* rt = renderTarget();
    if (!cb || !rt)
        return;

    cb->setGraphicsPipeline(_pipeline.get());

    const QSize rtSize = rt->pixelSize();
    cb->setViewport(QRhiViewport(0.0f, 0.0f,
                                 static_cast<float>(rtSize.width()),
                                 static_cast<float>(rtSize.height())));

    QRect scissor(0, 0, rtSize.width(), rtSize.height());
    if (const QSGClipNode* clip = clipList()) {
        const QMatrix4x4* proj = projectionMatrix();
        // 投影矩阵输出的是后端 NDC：除 Vulkan 外 NDC 均为 Y 向上；QRhiScissor 恒为左下原点。
        const bool yUp = _rhi && _rhi->isYUpInNDC();
        while (clip) {
            if (clip->isRectangular() && proj) {
                QMatrix4x4 clipMvp = *proj;
                if (clip->matrix())
                    clipMvp *= *clip->matrix();
                const QRectF r = clip->clipRect();
                const QVector4D corners[4] = {
                    clipMvp * QVector4D(float(r.left()),  float(r.top()),    0.0f, 1.0f),
                    clipMvp * QVector4D(float(r.right()), float(r.top()),    0.0f, 1.0f),
                    clipMvp * QVector4D(float(r.left()),  float(r.bottom()), 0.0f, 1.0f),
                    clipMvp * QVector4D(float(r.right()), float(r.bottom()), 0.0f, 1.0f),
                };
                float minX = float(rtSize.width());
                float maxX = 0.0f;
                float minY = float(rtSize.height());
                float maxY = 0.0f;
                for (const QVector4D& c : corners) {
                    const float invW = std::abs(c.w()) > 1e-6f ? (1.0f / c.w()) : 1.0f;
                    const float ndcX = c.x() * invW;
                    const float ndcY = c.y() * invW;
                    const float px = (ndcX + 1.0f) * 0.5f * float(rtSize.width());
                    const float pyBl = yUp
                        ? (ndcY + 1.0f) * 0.5f * float(rtSize.height())
                        : (1.0f - ndcY) * 0.5f * float(rtSize.height());
                    minX = std::min(minX, px);
                    maxX = std::max(maxX, px);
                    minY = std::min(minY, pyBl);
                    maxY = std::max(maxY, pyBl);
                }
                const int x0 = std::clamp(int(std::floor(minX)), 0, rtSize.width());
                const int x1 = std::clamp(int(std::ceil(maxX)), 0, rtSize.width());
                const int y0 = std::clamp(int(std::floor(minY)), 0, rtSize.height());
                const int y1 = std::clamp(int(std::ceil(maxY)), 0, rtSize.height());
                scissor = scissor.intersected(QRect(x0, y0, std::max(0, x1 - x0), std::max(0, y1 - y0)));
            }
            clip = clip->clipList();
        }
    } else if (state && state->scissorEnabled()) {
        const QRect sc = state->scissorRect();
        if (sc.isValid() && !sc.isEmpty())
            scissor = scissor.intersected(sc);
    }

    if (scissor.isEmpty())
        return;

    cb->setScissor(QRhiScissor(scissor.x(), scissor.y(), scissor.width(), scissor.height()));

    cb->setShaderResources(_srb.get());
    const QRhiCommandBuffer::VertexInput vbufBinding(_instanceBuffer.get(), 0);
    cb->setVertexInput(0, 1, &vbufBinding);
    cb->draw(4, static_cast<quint32>(_instances.size()));
    ++_stats.drawCalls;

    if (_syncState.counters) {
        _syncState.counters->framesRendered.fetch_add(1, std::memory_order_relaxed);
        _syncState.counters->resourceGeneration.store(_resourceGeneration, std::memory_order_relaxed);
        _syncState.counters->lastInstanceCount.store(_stats.instanceCount, std::memory_order_relaxed);
        _syncState.counters->lastAtlasUploadBytes.store(_stats.atlasUploadBytes, std::memory_order_relaxed);
    }

    if (!_loggedFirstStats) {
        _loggedFirstStats = true;
        qCDebug(lcTerminalRenderNode).nospace()
            << "first frame drawCalls=" << _stats.drawCalls
            << " instances=" << _stats.instanceCount
            << " instanceUploadBytes=" << _stats.instanceUploadBytes
            << " atlasUploadBytes=" << _stats.atlasUploadBytes
            << " glyphHits=" << _stats.glyphCacheHits
            << " glyphMisses=" << _stats.glyphCacheMisses
            << " glyphRasters=" << _stats.glyphRasters;
    }
}

} // namespace NovaTerm
