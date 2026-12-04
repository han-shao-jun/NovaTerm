#include "HistoryReadService.h"
#include <QElapsedTimer>
#include <QPointer>
#include <QMetaObject>
#include <algorithm>
#include <vector>

namespace NovaTerm::Recording {
namespace {
constexpr qsizetype FragmentMetadataOverheadBytes = 512;

qsizetype maxRawBytesForBase64Budget(qsizetype encodedBytesBudget)
{
    if (encodedBytesBudget < FragmentMetadataOverheadBytes + 4) {
        return 0;
    }
    return ((encodedBytesBudget - FragmentMetadataOverheadBytes) / 4) * 3;
}

qsizetype encodedBase64Bytes(qsizetype rawBytes)
{
    return ((rawBytes + 2) / 3) * 4;
}
} // namespace

struct HistoryReadService::Impl {
    struct Position {
        ResourceContext context;
        ResourceGrant grant;
        quint64 highWater{0};
        quint64 recordId{1};
        qsizetype offset{0};
        qint64 created{0};
    };
    struct Stream {
        QString nextCursor;
        QString cachedCursor;
        Position position;
        HistoryReadPage cached;
        qsizetype cachedResponseBytes{0};
        qsizetype cachedPayloadBytes{0};
        bool busy{false};
    };

    HistoryReadPort port;
    HistoryAuthorizationStore& authorization;
    QElapsedTimer clock;
    // 每条流最多保留下一个位置与一页重试缓存；上限 64 条，按游标线性查找即可。
    std::vector<std::shared_ptr<Stream>> streams;
    int active{0};

    Impl(HistoryReadPort p, HistoryAuthorizationStore& a)
        : port(std::move(p)), authorization(a)
    {
        clock.start();
    }

    bool stale(const Stream& stream) const
    {
        return clock.elapsed() - stream.position.created > 300000;
    }

    void expire()
    {
        streams.erase(
            std::remove_if(streams.begin(), streams.end(),
                [this](const std::shared_ptr<Stream>& stream) { return stale(*stream); }),
            streams.end());
    }

    std::shared_ptr<Stream> findByCursor(const QString& cursor) const
    {
        for (const auto& stream : streams) {
            if (stream->nextCursor == cursor || stream->cachedCursor == cursor) {
                return stream;
            }
        }
        return {};
    }

    void removeStream(const std::shared_ptr<Stream>& target)
    {
        streams.erase(std::remove(streams.begin(), streams.end(), target), streams.end());
    }

    void completeRead(const std::shared_ptr<Stream>& stream, const Position& position,
                      const HistoryReadRequest& request, ReadResult result,
                      bool admitted, const ReadCallback& callback)
    {
        --active;
        stream->busy = false;

        HistoryReadPage page;
        page.highWaterRecordId = position.highWater;
        page.sourceCompleteness = result.integrity;

        const auto resourceNow = port.describe(request.captureId);
        const auto grantNow = resourceNow
            ? authorization.authorize(position.context, request.captureId, resourceNow->generation)
            : std::nullopt;
        if (!resourceNow) {
            page.error = QStringLiteral("EVIDENCE_EXPIRED");
        } else if (!grantNow || grantNow->accessVersion != position.grant.accessVersion
                   || resourceNow->generation != position.grant.resourceGeneration) {
            page.error = QStringLiteral("PERMISSION_DENIED");
        } else if (!admitted || (request.cancelled && request.cancelled->load())) {
            page.error = QStringLiteral("CANCELLED");
        } else if (stale(*stream)) {
            page.error = QStringLiteral("CURSOR_EXPIRED");
        } else if (result.missing || resourceNow->capture.highWaterRecordId < position.highWater) {
            page.error = QStringLiteral("HISTORY_RANGE_MISSING");
        } else if (!result.error.isEmpty()) {
            page.error = QStringLiteral("SOURCE_UNAVAILABLE");
        }

        size_t inputBytes = 0;
        for (const auto& record : result.records) {
            inputBytes += size_t(record.payload.size());
        }
        if (page.error.isEmpty() && (result.records.size() > 64 || inputBytes > 256 * 1024)) {
            page.error = QStringLiteral("SOURCE_LIMIT");
        }
        if (!page.error.isEmpty()) {
            removeStream(stream);
            callback(std::move(page));
            return;
        }

        Position next = position;
        qsizetype encodedRemaining = request.maxResponseBytes - 1024;
        for (const auto& record : result.records) {
            const auto last = record.lastRecordId ? record.lastRecordId : record.recordId;
            if (record.recordId > next.recordId || last < next.recordId || last > position.highWater) {
                page.error = QStringLiteral("HISTORY_RANGE_MISSING");
                break;
            }
            if (!HistoryAuthorizationStore::allowsRecord(position.grant, record)) {
                // 合并后的 gap 可能跨越授权下界；被省略的已授权记录必须报告为缺失，
                // 不得泄露未共享部分的元数据或丢失计数。
                if (record.kind == RecordKind::Gap && last >= position.grant.firstRecordId
                    && (!position.grant.lastRecordId || record.recordId <= position.grant.lastRecordId)) {
                    page.error = QStringLiteral("HISTORY_RANGE_MISSING");
                    break;
                }
                next.recordId = last + 1;
                next.offset = 0;
                continue;
            }
            const qsizetype rawBudget = maxRawBytesForBase64Budget(encodedRemaining);
            if (rawBudget <= 0) {
                break;
            }
            const qsizetype available = (std::min)(rawBudget, request.maxPayloadBytes - page.byteCount);
            const qsizetype remaining = record.payload.size() - next.offset;
            if (available == 0 && remaining > 0) {
                break;
            }
            if (remaining < 0) {
                page.error = QStringLiteral("HISTORY_RANGE_MISSING");
                break;
            }
            const qsizetype count = (std::min)(available, remaining);
            HistoryReadFragment fragment{record, next.offset};
            fragment.record.reason = fragment.record.reason.left(128);
            fragment.record.payload = record.payload.mid(next.offset, count);
            page.records.push_back(std::move(fragment));
            page.byteCount += count;
            encodedRemaining -= FragmentMetadataOverheadBytes + encodedBase64Bytes(count);
            next.offset += count;
            if (next.offset < record.payload.size()) {
                break;
            }
            next.recordId = last + 1;
            next.offset = 0;
        }

        if (page.error.isEmpty() && next.recordId <= position.highWater) {
            if (next.recordId == position.recordId && next.offset == position.offset) {
                page.error = QStringLiteral("HISTORY_RANGE_MISSING");
            } else {
                page.truncated = true;
                page.nextCursor = QUuid::createUuid().toString(QUuid::WithoutBraces);
            }
        }
        if (!page.error.isEmpty()) {
            page.records.clear();
            page.byteCount = 0;
            removeStream(stream);
        } else {
            stream->position = next;
            stream->nextCursor = page.nextCursor;
            stream->cachedCursor = request.cursor;
            stream->cachedResponseBytes = request.maxResponseBytes;
            stream->cachedPayloadBytes = request.maxPayloadBytes;
            stream->cached = page;
            if (request.cursor.isEmpty() && page.nextCursor.isEmpty()) {
                removeStream(stream);
            }
        }
        callback(std::move(page));
    }
};

HistoryReadService::HistoryReadService(
    HistoryReadPort port, HistoryAuthorizationStore& authorization, QObject* parent)
    : QObject(parent)
    , _impl(std::make_unique<Impl>(std::move(port), authorization))
{
}

HistoryReadService::~HistoryReadService() = default;

void HistoryReadService::readAsync(
    HistoryReadRequest request, ResourceContext context, ReadCallback callback)
{
    auto& impl = *_impl;
    const auto fail = [&](const QString& error) {
        HistoryReadPage page;
        page.error = error;
        callback(std::move(page));
    };
    if (!request.captureId.valid() || request.maxResponseBytes < 2048
        || request.maxResponseBytes > 64 * 1024
        || request.maxPayloadBytes < 1 || request.maxPayloadBytes > 64 * 1024) {
        fail(QStringLiteral("INVALID_ARGUMENT"));
        return;
    }
    const auto resource = impl.port.describe ? impl.port.describe(request.captureId) : std::nullopt;
    if (!resource) {
        fail(QStringLiteral("EVIDENCE_EXPIRED"));
        return;
    }
    const auto grant = impl.authorization.authorize(context, request.captureId, resource->generation);
    if (!grant) {
        fail(QStringLiteral("PERMISSION_DENIED"));
        return;
    }
    if ((request.cancelled && request.cancelled->load())
        || (request.admitted && !request.admitted())) {
        fail(QStringLiteral("CANCELLED"));
        return;
    }
    impl.expire();
    std::shared_ptr<Impl::Stream> stream;
    bool isNewStream = false;
    if (!request.cursor.isEmpty()) {
        stream = impl.findByCursor(request.cursor);
        if (!stream) {
            fail(QStringLiteral("CURSOR_EXPIRED"));
            return;
        }
        const auto& position = stream->position;
        if (position.context.principalId != context.principalId
            || position.context.tokenEpoch != context.tokenEpoch
            || position.grant.captureId != request.captureId
            || position.grant.resourceGeneration != resource->generation
            || position.grant.accessVersion != grant->accessVersion) {
            fail(QStringLiteral("PERMISSION_DENIED"));
            return;
        }
        if (stream->busy) {
            fail(QStringLiteral("BUSY"));
            return;
        }
        if (stream->cachedCursor == request.cursor) {
            if (request.maxPayloadBytes != stream->cachedPayloadBytes
                || request.maxResponseBytes != stream->cachedResponseBytes) {
                fail(QStringLiteral("CURSOR_MISMATCH"));
                return;
            }
            callback(stream->cached);
            return;
        }
    } else {
        // 同时限制未完成流与终态重试缓存，推进已有流不额外占用容量。
        if (impl.streams.size() >= 64) {
            fail(QStringLiteral("BUSY"));
            return;
        }
        isNewStream = true;
        stream = std::make_shared<Impl::Stream>();
        auto& position = stream->position;
        position.context = context;
        position.grant = *grant;
        position.recordId = grant->firstRecordId;
        position.highWater = resource->capture.highWaterRecordId;
        if (grant->lastRecordId) {
            position.highWater = (std::min)(position.highWater, grant->lastRecordId);
        }
        position.created = impl.clock.elapsed();
    }
    if (impl.active >= 16) {
        fail(QStringLiteral("BUSY"));
        return;
    }
    if (stream->position.recordId > stream->position.highWater) {
        HistoryReadPage page;
        page.highWaterRecordId = stream->position.highWater;
        page.sourceCompleteness = resource->capture.integrity;
        callback(std::move(page));
        return;
    }
    if (!impl.port.readCommitted) {
        fail(QStringLiteral("SOURCE_UNAVAILABLE"));
        return;
    }
    if (isNewStream) {
        impl.streams.push_back(stream);
    }
    stream->busy = true;
    ++impl.active;
    const auto position = stream->position;
    const QPointer<HistoryReadService> self(this);
    HistoryRange range;
    range.firstRecordId = position.recordId;
    range.lastRecordId = position.highWater;
    range.maxBytes = 256 * 1024;
    range.maxRecords = 64;
    // 总是切回所属线程完成交付，即使存储适配器是同步返回。
    const bool accepted = impl.port.readCommitted(request.captureId, range,
        [self, stream, position, request, callback](ReadResult result) mutable {
            if (!self) {
                return;
            }
            QMetaObject::invokeMethod(self,
                [self, stream, position, request, callback, result = std::move(result)]() mutable {
                    if (!self) {
                        return;
                    }
                    const bool admitted = !request.admitted || request.admitted();
                    if (!self) {
                        return;
                    }
                    self->_impl->completeRead(
                        stream, position, request, std::move(result), admitted, callback);
                }, Qt::QueuedConnection);
        });
    if (!accepted) {
        --impl.active;
        stream->busy = false;
        impl.removeStream(stream);
        fail(QStringLiteral("BUSY"));
    }
}
} // namespace NovaTerm::Recording
