/**
 * @file   GlyphRasterizer.cpp
 * @brief  字形栅格化与栅格化任务队列实现。
 *
 * 详见 GlyphRasterizer.h。rasterize() 用 QPainter 把字符簇绘制到
 * 透明背景的 QImage 上，并记录 bearing/advance/baseline 等几何度量。
 * BoundedGlyphRasterQueue 实现双队列优先级调度与按 generation 取消。
 */
#include "GlyphRasterizer.h"

#include "core/ThreadNaming.h"

#include <QFontMetricsF>
#include <QPainter>

#include <algorithm>
#include <cmath>
#include <limits>

namespace NovaTerm {

GlyphBitmap GlyphRasterizer::rasterize(const GlyphKey& key, const QFont& font,
                                       qreal cellWidth, qreal cellHeight) const
{
    GlyphBitmap result;
    result.key = key;
    result.sourceGeneration = key.fontGeneration;
    result.cellSpan = std::max(1, key.cellSpan);
    if (key.cluster.isEmpty()) {
        result.diagnostic = QStringLiteral("empty cluster");
        return result;
    }
    const qreal scale = std::max(1, key.scale1024) / 1024.0;
    QFont rasterFont(font);
    rasterFont.setWeight(QFont::Weight(key.weight));
    rasterFont.setItalic(key.italic);
    const QFontMetricsF metrics(rasterFont);
    const qreal advance = metrics.horizontalAdvance(key.cluster);
    const QRectF ink = metrics.tightBoundingRect(key.cluster);
    const qreal cellBaseline = key.cellBaseline1024 > 0
        ? key.cellBaseline1024 / 1024.0 : metrics.ascent();
    const qreal fontDpi = metrics.fontDpi();
    if (!std::isfinite(cellWidth) || !std::isfinite(cellHeight)
        || !std::isfinite(advance) || !std::isfinite(cellBaseline)
        || !std::isfinite(ink.left()) || !std::isfinite(ink.right())
        || !std::isfinite(ink.top()) || !std::isfinite(ink.bottom())
        || !std::isfinite(fontDpi) || fontDpi <= 0
        || fontDpi / 0.0254 > std::numeric_limits<int>::max()) {
        result.diagnostic = QStringLiteral("invalid glyph geometry");
        return result;
    }
    // Include negative bearings, accents and fallback ink. Round the image
    // origin outwards on the physical pixel grid, then draw every font at the
    // same cell baseline. The terminal's cell advance/line height stay fixed.
    const qreal left = std::floor(std::min<qreal>(0, ink.left()) * scale);
    const qreal top = std::floor(std::min<qreal>(0, cellBaseline + ink.top()) * scale);
    const qreal right = std::ceil(std::max({advance, cellWidth * result.cellSpan, ink.right()}) * scale);
    const qreal bottom = std::ceil(std::max({cellHeight, cellBaseline + metrics.descent(),
                                           cellBaseline + ink.bottom()}) * scale);
    if (!std::isfinite(left) || !std::isfinite(top) || !std::isfinite(right) || !std::isfinite(bottom)) {
        result.diagnostic = QStringLiteral("invalid glyph geometry");
        return result;
    }
    const qreal width = std::max<qreal>(1, right - left);
    const qreal height = std::max<qreal>(1, bottom - top);
    // Check before narrowing to QSize's int dimensions.
    constexpr qreal MaxPixels = MaxBitmapBytes / 4;
    if (!std::isfinite(width) || !std::isfinite(height)
        || width > MaxPixels || height > MaxPixels || width * height > MaxPixels) {
        result.diagnostic = QStringLiteral("glyph bitmap exceeds 256 KiB");
        return result;
    }
    const QSize pixels{int(width), int(height)};
    result.advance = advance;
    result.bearingX = ink.left();
    result.bearingY = metrics.ascent();
    result.logicalRect = QRectF(left / scale, top / scale, width / scale, height / scale);
    result.baseline = cellBaseline - result.logicalRect.top();
    QImage image(pixels, QImage::Format_RGBA8888);
    if (image.isNull()) {
        result.diagnostic = QStringLiteral("glyph image allocation failed");
        return result;
    }
    // Point-sized fonts must use the same logical DPI for metrics and painting.
    const int dotsPerMeter = qRound(fontDpi / 0.0254);
    image.setDotsPerMeterX(dotsPerMeter);
    image.setDotsPerMeterY(dotsPerMeter);
    image.fill(Qt::transparent);
    image.setDevicePixelRatio(scale);
    QPainter painter(&image);
    painter.setRenderHint(QPainter::TextAntialiasing);
    painter.setFont(rasterFont);
    // 白笔绘制的普通字形只需要 alpha；字体自身的非白像素必须保留 RGB，
    // 包括彩色字体中的黑白图案。以像素判断，避免 Unicode 范围误分类。
    painter.setPen(Qt::white);
    painter.drawText(QPointF(-result.logicalRect.left(), result.baseline), key.cluster);
    painter.end();
    result.actualFormat = GlyphPixelFormat::Alpha8;
    for (int y = 0; y < image.height(); ++y) {
        const uchar* pixel = image.constScanLine(y);
        for (int x = 0; x < image.width(); ++x, pixel += 4) {
            // Format_RGBA8888 使用直 alpha，白笔边缘的 RGB 仍为白色。
            if (pixel[3] && (pixel[0] != 255 || pixel[1] != 255 || pixel[2] != 255)) {
                result.actualFormat = GlyphPixelFormat::Rgba8;
                break;
            }
        }
        if (result.actualFormat == GlyphPixelFormat::Rgba8)
            break;
    }
    result.image = std::move(image);
    return result;
}

BoundedGlyphRasterQueue::BoundedGlyphRasterQueue(qsizetype capacity)
    : _capacity(std::max<qsizetype>(1, capacity))
{
}

bool BoundedGlyphRasterQueue::enqueue(Task task)
{
    if (_stopped)
        return false;
    // 同一 GlyphKey 已在队列中：去重，不重复栅格化。
    if (_pending.contains(task.key)) {
        ++_statistics.deduplicated;
        return true;
    }
    if (size() >= _capacity) {
        ++_statistics.rejected;
        return false;
    }
    _pending.insert(task.key, task.visible);
    // visible 任务入 _visible 队列优先出队；deferred 任务入 _deferred。
    (task.visible ? _visible : _deferred).enqueue(std::move(task));
    ++_statistics.enqueued;
    _statistics.peakDepth = std::max(_statistics.peakDepth, size());
    return true;
}

std::optional<BoundedGlyphRasterQueue::Task> BoundedGlyphRasterQueue::take()
{
    if (_visible.isEmpty() && _deferred.isEmpty())
        return std::nullopt;
    // 优先取 visible；为空时才取 deferred，保证视口内字形优先就绪。
    Task task = !_visible.isEmpty() ? _visible.dequeue() : _deferred.dequeue();
    _pending.remove(task.key);
    return task;
}

void BoundedGlyphRasterQueue::cancelBeforeGeneration(quint64 generation)
{
    // 重建队列，丢弃 fontGeneration < generation 的过时任务。
    auto filter = [this, generation](QQueue<Task>& queue) {
        QQueue<Task> kept;
        while (!queue.isEmpty()) {
            Task task = queue.dequeue();
            if (task.key.fontGeneration < generation) {
                _pending.remove(task.key);
                ++_statistics.staleDropped;
            } else {
                kept.enqueue(std::move(task));
            }
        }
        queue.swap(kept);
    };
    filter(_visible);
    filter(_deferred);
}

void BoundedGlyphRasterQueue::stop()
{
    _statistics.cancelled += quint64(size());
    _visible.clear();
    _deferred.clear();
    _pending.clear();
    _stopped = true;
}

void AsyncGlyphRasterizer::setReadyCallback(std::function<void()> callback)
{
    const std::lock_guard<std::mutex> lock(_mutex);
    _ready = std::move(callback);
}

bool AsyncGlyphRasterizer::enqueue(Task task)
{
    const std::lock_guard<std::mutex> lock(_mutex);
    if (_stopped || task.key.fontGeneration < _generation
        || task.key.cluster.size() > MaxClusterUnits)
        return false;
    if (_pending.contains(task.key) || _failed.contains(task.key))
        return true;
    if (_pending.size() >= MaxPendingTasks)
        return false;
    // 线程创建可能抛异常；在修改任务队列之前创建，保留原状态。
    if (!_worker.joinable())
        _worker = std::thread([this] { run(); });
    const auto key = task.key;
    if (!_queue.enqueue(std::move(task)))
        return false;
    _pending.insert(key, true);
    _changed.notify_one();
    return true;
}

void AsyncGlyphRasterizer::run()
{
    setCurrentThreadName("nvterm-glyph");
    std::unique_lock<std::mutex> lock(_mutex);
    while (!_stopped) {
        _changed.wait(lock, [this] {
            return _stopped || (_queue.size() > 0 && _results.size() < MaxReadyBitmaps);
        });
        if (_stopped)
            break;
        auto task = _queue.take();
        lock.unlock();
        auto bitmap = GlyphRasterizer().rasterize(task->key, task->font,
                                                  task->cellWidth, task->cellHeight);
        lock.lock();
        if (_stopped)
            break;
        if (bitmap.sourceGeneration < _generation) {
            _pending.remove(bitmap.key);
            continue;
        }
        _results.push_back(std::move(bitmap));
        auto notify = !_notified ? _ready : std::function<void()>{};
        _notified = true;
        lock.unlock();
        if (notify)
            notify();
        lock.lock();
    }
}

std::deque<GlyphBitmap> AsyncGlyphRasterizer::takeResults()
{
    std::deque<GlyphBitmap> result;
    consumeResults([&result](const GlyphBitmap& bitmap) {
        result.push_back(bitmap);
        return true;
    });
    return result;
}

void AsyncGlyphRasterizer::consumeResults(
    const std::function<bool(const GlyphBitmap&)>& consume)
{
    std::unique_lock<std::mutex> lock(_mutex);
    // 重新允许 worker 为本批之后到达的结果发送通知。
    _notified = false;
    const auto count = _results.size();
    for (std::size_t i = 0; i < count && !_results.empty(); ++i) {
        // QImage 共享位图；处理期间队首仍计入 32 项背压和任务去重。
        const auto bitmap = _results.front();
        lock.unlock();
        const bool accepted = consume(bitmap);
        lock.lock();
        if (!accepted || _results.empty() || !(_results.front().key == bitmap.key))
            break;
        _results.pop_front();
        _pending.remove(bitmap.key);
        if (bitmap.image.isNull()) {
            // 负缓存独立于活动请求。回收最早失败项，避免永久堵塞正常字形。
            if (_failed.size() >= MaxFailedGlyphs)
                _failed.remove(_failedOrder.dequeue());
            _failed.insert(bitmap.key);
            _failedOrder.enqueue(bitmap.key);
        }
    }
    if (count != 0)
        _changed.notify_one();
}

void AsyncGlyphRasterizer::cancelBeforeGeneration(quint64 generation)
{
    const std::lock_guard<std::mutex> lock(_mutex);
    _generation = generation;
    _queue.cancelBeforeGeneration(generation);
    for (auto it = _pending.begin(); it != _pending.end();) {
        if (it.key().fontGeneration < generation)
            it = _pending.erase(it);
        else
            ++it;
    }
    QQueue<GlyphKey> keptFailures;
    while (!_failedOrder.isEmpty()) {
        auto key = _failedOrder.dequeue();
        if (key.fontGeneration < generation)
            _failed.remove(key);
        else
            keptFailures.enqueue(std::move(key));
    }
    _failedOrder.swap(keptFailures);
    _results.erase(std::remove_if(_results.begin(), _results.end(),
        [generation](const GlyphBitmap& bitmap) {
            return bitmap.sourceGeneration < generation;
        }), _results.end());
    _notified = false;
    _changed.notify_one();
}

void AsyncGlyphRasterizer::stop()
{
    {
        const std::lock_guard<std::mutex> lock(_mutex);
        _stopped = true;
        _queue.stop();
        _pending.clear();
        _failed.clear();
        _failedOrder.clear();
        _results.clear();
    }
    _changed.notify_one();
    if (_worker.joinable())
        _worker.join();
}

qsizetype AsyncGlyphRasterizer::size() const
{
    const std::lock_guard<std::mutex> lock(_mutex);
    return _pending.size();
}

AsyncGlyphRasterizer::Statistics AsyncGlyphRasterizer::statistics() const
{
    const std::lock_guard<std::mutex> lock(_mutex);
    return _queue.statistics();
}

} // namespace NovaTerm
