#include "HistorySearchService.h"
#include "HistoryProjectionDecoder.h"
#include <QElapsedTimer>
#include <QPointer>
#include <QMetaObject>
#include <QThreadPool>
#include <QTimer>
#include <algorithm>
#include <deque>
#include <set>
#include <vector>

namespace NovaTerm::Recording {
namespace {
QString opaqueHandle()
{
    return QUuid::createUuid().toString(QUuid::WithoutBraces);
}

void appendRange(std::vector<HistoryRawRange>& ranges, const HistoryRawRange& next)
{
    if (!ranges.empty() && ranges.back().recordId == next.recordId
        && ranges.back().byteOffset + ranges.back().byteCount == next.byteOffset) {
        ranges.back().byteCount += next.byteCount;
    } else {
        ranges.push_back(next);
    }
}

size_t unitBytes(const std::deque<HistoryProjectedUnit>& units)
{
    size_t result = units.size() * sizeof(HistoryProjectedUnit);
    for (const auto& unit : units) {
        result += unit.ranges.capacity() * sizeof(HistoryRawRange);
    }
    return result;
}
} // namespace

struct HistorySearchService::Impl {
    struct State {
        // 创建后只读配置：GUI 与 worker 均可安全读取。
        struct Config {
            ResourceContext context;
            ResourceGrant grant;
            HistorySearchMode mode{HistorySearchMode::Text};
            QByteArray queryBytes;
            std::u32string query;
            std::vector<size_t> prefix;
            quint64 highWater{0};
        };
        // 扫描游标与匹配器状态：retry.busy == true 期间仅由 worker 访问。
        struct ScanState {
            quint64 recordId{1};
            qsizetype offset{0};
            Integrity integrity{Integrity::UnknownTail};
            HistoryProjectionDecoder decoder;
            std::deque<HistoryProjectedUnit> ready;
            std::deque<HistoryProjectedUnit> matched;
            std::optional<HistorySearchHit> pendingHit;
            bool pendingReset{false};
            bool eofFlushed{false};
        };
        // 重试缓存与租约状态：仅由 GUI 线程读写。
        struct RetryCache {
            QString nextCursor;
            QString cachedCursor;
            HistorySearchPage cached;
            int cachedMaxMatches{0};
            qsizetype cachedMaxResponseBytes{0};
            qint64 created{0};
            qint64 touched{0};
            bool busy{false};
            bool terminal{false};
        };

        Config config;
        ScanState scan;
        RetryCache retry;
        std::atomic<bool> cancelled{false};
        std::atomic<bool> expired{false};
    };

    struct Job {
        std::shared_ptr<State> state;
        HistorySearchRequest request;
        SearchCallback callback;
        HistorySearchPage page;
        QElapsedTimer timer;
        qsizetype scanned{0};
        qsizetype encoded{1024};
        bool stop{false};
        bool terminal{false};
    };

    HistorySearchService* owner;
    HistoryReadPort port;
    HistoryAuthorizationStore& authorization;
    HistorySearchLimits limits;
    QThreadPool workers;
    QTimer sweep;
    QElapsedTimer clock;
    // 上限最多 16 条搜索状态，直接按游标线性查找即可。
    std::vector<std::shared_ptr<State>> states;
    std::set<QString> activePrincipals;
    int active{0};

    Impl(HistorySearchService* ownerService, HistoryReadPort readPort,
         HistoryAuthorizationStore& authStore, HistorySearchLimits searchLimits)
        : owner(ownerService)
        , port(std::move(readPort))
        , authorization(authStore)
        , limits(searchLimits)
    {
        limits.idleMilliseconds = std::clamp(limits.idleMilliseconds, 1, 60000);
        limits.lifetimeMilliseconds = std::clamp(limits.lifetimeMilliseconds, 1, 300000);
        limits.maxStates = std::clamp<size_t>(limits.maxStates, 1, 16);
        limits.maxStatesPerPrincipal = std::clamp<size_t>(limits.maxStatesPerPrincipal, 1, 2);
        workers.setMaxThreadCount(2);
        clock.start();
        sweep.setSingleShot(true);
        QObject::connect(&sweep, &QTimer::timeout, owner, [this] { expire(); });
    }

    qint64 deadline(const State& state) const
    {
        return std::min(state.retry.created + limits.lifetimeMilliseconds,
                        state.retry.touched + limits.idleMilliseconds);
    }

    bool stale(const State& state) const
    {
        return clock.elapsed() >= deadline(state);
    }

    void scheduleExpiry()
    {
        if (states.empty()) {
            sweep.stop();
            return;
        }
        auto next = deadline(*states.front());
        for (const auto& state : states)
            next = std::min(next, deadline(*state));
        sweep.start(int(std::max<qint64>(0, next - clock.elapsed())));
    }

    void expire()
    {
        for (auto it = states.begin(); it != states.end();) {
            if (stale(**it)) {
                (*it)->expired = true;
                (*it)->cancelled = true;
                it = states.erase(it);
            } else {
                ++it;
            }
        }
        scheduleExpiry();
    }

    std::shared_ptr<State> findByCursor(const QString& cursor, bool& isCachedRetry) const
    {
        for (const auto& candidate : states) {
            if (candidate->retry.nextCursor == cursor || candidate->retry.cachedCursor == cursor) {
                isCachedRetry = candidate->retry.cachedCursor == cursor;
                return candidate;
            }
        }
        return {};
    }

    void removeState(const std::shared_ptr<State>& target)
    {
        states.erase(std::remove(states.begin(), states.end(), target), states.end());
    }

    QString validate(const State& state) const
    {
        const auto& cfg = state.config;
        const auto resource = port.describe ? port.describe(cfg.grant.captureId) : std::nullopt;
        if (!resource) {
            return QStringLiteral("EVIDENCE_EXPIRED");
        }
        const auto grant = authorization.authorize(cfg.context, cfg.grant.captureId, resource->generation);
        if (!grant || grant->accessVersion != cfg.grant.accessVersion
            || resource->generation != cfg.grant.resourceGeneration) {
            return QStringLiteral("PERMISSION_DENIED");
        }
        if (resource->capture.highWaterRecordId < cfg.highWater) {
            return QStringLiteral("HISTORY_RANGE_MISSING");
        }
        return {};
    }

    static bool cancelled(const Job& job)
    {
        return job.state->cancelled.load()
            || (job.request.cancelled && job.request.cancelled->load());
    }

    static bool budgetReached(const Job& job)
    {
        return job.scanned >= job.request.scanBytes
            || job.timer.elapsed() >= job.request.scanMilliseconds;
    }

    static void failProjectionLimit(Job& job)
    {
        job.page.reason = QStringLiteral("PROJECTION_LIMIT");
        job.page.complete = false;
        job.stop = true;
        job.terminal = true;
        job.page.projectionGaps.push_back({job.state->scan.recordId, job.state->scan.offset, 0});
    }

    static bool appendHit(Job& job, HistorySearchHit hit)
    {
        size_t totalRanges = hit.ranges.size();
        for (const auto& existing : job.page.hits) {
            totalRanges += existing.ranges.size();
        }
        if (hit.ranges.size() > 128) {
            job.page.reason = QStringLiteral("MATCH_RANGE_LIMIT");
            job.stop = true;
            job.terminal = true;
            return false;
        }
        const auto cost = qsizetype(128 + 96 * hit.ranges.size());
        if (cost + 1024 > job.request.maxResponseBytes) {
            job.page.reason = QStringLiteral("MATCH_RANGE_LIMIT");
            job.stop = true;
            job.terminal = true;
            return false;
        }
        if (totalRanges > 128 || job.encoded + cost > job.request.maxResponseBytes
            || int(job.page.hits.size()) >= job.request.maxMatches) {
            job.state->scan.pendingHit = std::move(hit);
            job.stop = true;
            return false;
        }
        job.encoded += cost;
        job.page.hits.push_back(std::move(hit));
        if (int(job.page.hits.size()) >= job.request.maxMatches) {
            job.stop = true;
        }
        return true;
    }

    static void matchUnit(Job& job, HistoryProjectedUnit unit)
    {
        const auto& cfg = job.state->config;
        auto& scan = job.state->scan;
        auto matched = scan.matched.size();
        while (matched && unit.value != cfg.query[matched]) {
            matched = cfg.prefix[matched - 1];
            while (scan.matched.size() > matched) {
                scan.matched.pop_front();
            }
        }
        if (unit.value != cfg.query[matched]) {
            return;
        }
        scan.matched.push_back(std::move(unit));
        if (scan.matched.size() == cfg.query.size()) {
            HistorySearchHit hit;
            for (const auto& item : scan.matched) {
                for (const auto& range : item.ranges) {
                    appendRange(hit.ranges, range);
                }
            }
            const auto keep = cfg.prefix.back();
            while (scan.matched.size() > keep) {
                scan.matched.pop_front();
            }
            appendHit(job, std::move(hit));
        }
    }

    static void drain(Job& job)
    {
        auto& scan = job.state->scan;
        while (!scan.ready.empty() && !job.stop) {
            if (cancelled(job)) {
                job.page.error = QStringLiteral("CANCELLED");
                job.stop = true;
                job.terminal = true;
                return;
            }
            if (job.timer.elapsed() >= job.request.scanMilliseconds) {
                job.stop = true;
                return;
            }
            auto unit = std::move(scan.ready.front());
            scan.ready.pop_front();
            matchUnit(job, std::move(unit));
        }
        if (scan.ready.empty() && scan.pendingReset) {
            scan.decoder.reset();
            scan.matched.clear();
            scan.pendingReset = false;
        }
    }

    static void process(const std::shared_ptr<Job>& jobPtr, ReadResult result, bool bufferedOnly)
    {
        auto& job = *jobPtr;
        const auto& cfg = job.state->config;
        auto& scan = job.state->scan;

        if (cancelled(job)) {
            job.page.error = QStringLiteral("CANCELLED");
            job.stop = true;
            job.terminal = true;
            return;
        }
        if (scan.pendingHit) {
            auto hit = std::move(*scan.pendingHit);
            scan.pendingHit.reset();
            appendHit(job, std::move(hit));
            if (job.stop) {
                return;
            }
        }
        drain(job);
        if (job.stop) {
            return;
        }
        if (scan.recordId > cfg.highWater) {
            if (!scan.eofFlushed) {
                scan.decoder.finishLine();
                scan.ready = scan.decoder.takeReady();
                scan.eofFlushed = true;
                if (scan.decoder.limited()) {
                    failProjectionLimit(job);
                    return;
                }
            }
            drain(job);
            if (!job.stop && scan.ready.empty()) {
                job.page.complete = true;
                job.stop = true;
                job.terminal = true;
            }
            return;
        }
        if (budgetReached(job)) {
            job.stop = true;
            return;
        }
        if (bufferedOnly) {
            return;
        }
        if (result.missing) {
            job.page.error = QStringLiteral("HISTORY_RANGE_MISSING");
            job.stop = true;
            job.terminal = true;
            return;
        }
        if (!result.error.isEmpty()) {
            job.page.error = QStringLiteral("SOURCE_UNAVAILABLE");
            job.stop = true;
            job.terminal = true;
            return;
        }
        if (result.records.empty()) {
            job.page.error = QStringLiteral("HISTORY_RANGE_MISSING");
            job.stop = true;
            job.terminal = true;
            return;
        }
        size_t inputBytes = 0;
        for (const auto& record : result.records) {
            inputBytes += size_t(record.payload.size());
        }
        if (result.records.size() > 64 || inputBytes > 256 * 1024) {
            job.page.error = QStringLiteral("SOURCE_LIMIT");
            job.stop = true;
            job.terminal = true;
            return;
        }
        scan.integrity = result.integrity;
        for (const auto& record : result.records) {
            const auto last = record.lastRecordId ? record.lastRecordId : record.recordId;
            if (record.recordId > scan.recordId || last < scan.recordId
                || last > cfg.highWater || scan.offset > record.payload.size()) {
                job.page.error = QStringLiteral("HISTORY_RANGE_MISSING");
                job.stop = true;
                job.terminal = true;
                return;
            }
            if (record.kind != RecordKind::Payload
                || !HistoryAuthorizationStore::allowsRecord(cfg.grant, record)) {
                scan.decoder.finishLine();
                scan.ready = scan.decoder.takeReady();
                scan.pendingReset = true;
                if (scan.decoder.limited()) {
                    failProjectionLimit(job);
                    return;
                }
                scan.recordId = last + 1;
                scan.offset = 0;
                ++job.scanned;
                drain(job);
                if (job.stop) {
                    return;
                }
            } else {
                while (scan.offset < record.payload.size()) {
                    if (cancelled(job)) {
                        job.page.error = QStringLiteral("CANCELLED");
                        job.stop = true;
                        job.terminal = true;
                        return;
                    }
                    if (budgetReached(job)) {
                        job.stop = true;
                        return;
                    }
                    const auto offset = scan.offset++;
                    const auto byte = static_cast<unsigned char>(record.payload[offset]);
                    ++job.scanned;
                    if (cfg.mode == HistorySearchMode::RawBytes) {
                        matchUnit(job, {byte, {{record.recordId, offset, 1}}});
                    } else {
                        scan.decoder.feed(byte, record.recordId, offset);
                        if (scan.decoder.limited()) {
                            failProjectionLimit(job);
                            return;
                        }
                        scan.ready = scan.decoder.takeReady();
                        drain(job);
                    }
                    if (job.stop) {
                        return;
                    }
                }
                scan.recordId = last + 1;
                scan.offset = 0;
            }
            // Projection, matcher tail, one fetched block and cached page together remain bounded.
            if (scan.decoder.memoryBytes() + unitBytes(scan.ready) + unitBytes(scan.matched)
                + inputBytes + size_t(job.request.maxResponseBytes) * 2 > 1024 * 1024) {
                failProjectionLimit(job);
                return;
            }
        }
        if (scan.recordId > cfg.highWater) {
            scan.decoder.finishLine();
            scan.ready = scan.decoder.takeReady();
            scan.eofFlushed = true;
            drain(job);
            if (!job.stop && scan.ready.empty()) {
                job.page.complete = true;
                job.stop = true;
                job.terminal = true;
            }
        } else if (budgetReached(job)) {
            job.stop = true;
        }
    }

    void finish(const std::shared_ptr<Job>& job)
    {
        const QPointer<HistorySearchService> self(owner);
        const bool admitted = !job->request.admitted || job->request.admitted();
        if (!self) {
            return;
        }
        auto& state = *job->state;
        --active;
        activePrincipals.erase(state.config.context.principalId);
        state.retry.busy = false;

        auto page = std::move(job->page);
        page.highWaterRecordId = state.config.highWater;
        page.sourceCompleteness = state.scan.integrity;
        const auto error = validate(state);
        if (!error.isEmpty()) {
            page.error = error;
        } else if (state.expired || stale(state)) {
            page.error = QStringLiteral("SEARCH_CURSOR_EXPIRED");
        } else if (!admitted || cancelled(*job)) {
            page.error = QStringLiteral("CANCELLED");
        }
        if (!page.error.isEmpty()) {
            page.hits.clear();
            page.nextCursor.clear();
            page.complete = false;
            job->terminal = true;
        }
        if (job->terminal) {
            state.scan.decoder.reset();
            state.scan.ready.clear();
            state.scan.matched.clear();
            state.scan.pendingHit.reset();
            state.retry.terminal = true;
        } else {
            state.retry.touched = clock.elapsed();
            page.nextCursor = opaqueHandle();
            state.retry.nextCursor = page.nextCursor;
        }
        state.retry.cachedCursor = job->request.cursor;
        state.retry.cached = page;
        state.retry.cachedMaxMatches = job->request.maxMatches;
        state.retry.cachedMaxResponseBytes = job->request.maxResponseBytes;
        // 首次即结束的分页没有重试游标，不保留状态租约。
        if (!page.error.isEmpty() || (job->terminal && state.retry.cachedCursor.isEmpty())) {
            removeState(job->state);
        }
        scheduleExpiry();
        job->callback(std::move(page));
    }

    void dispatch(const std::shared_ptr<Job>& job, ReadResult result, bool bufferedOnly = false)
    {
        const QPointer<HistorySearchService> self(owner);
        workers.start([self, job, result = std::move(result), bufferedOnly]() mutable {
            process(job, std::move(result), bufferedOnly);
            if (!self) {
                return;
            }
            QMetaObject::invokeMethod(self, [self, job] {
                if (!self) {
                    return;
                }
                if (job->stop) {
                    self->_impl->finish(job);
                } else {
                    self->_impl->next(job);
                }
            }, Qt::QueuedConnection);
        });
    }

    void next(const std::shared_ptr<Job>& job)
    {
        const auto& state = *job->state;
        const auto error = validate(state);
        if (!error.isEmpty()) {
            job->page.error = error;
            job->terminal = true;
            finish(job);
            return;
        }
        if (cancelled(*job) || stale(state)) {
            job->page.error = stale(state)
                ? QStringLiteral("SEARCH_CURSOR_EXPIRED")
                : QStringLiteral("CANCELLED");
            job->terminal = true;
            finish(job);
            return;
        }
        if (state.scan.recordId > state.config.highWater
            || !state.scan.ready.empty() || state.scan.pendingHit) {
            dispatch(job, {}, true);
            return;
        }
        if (!port.readCommitted) {
            job->page.error = QStringLiteral("SOURCE_UNAVAILABLE");
            job->terminal = true;
            finish(job);
            return;
        }
        HistoryRange range;
        range.firstRecordId = state.scan.recordId;
        range.lastRecordId = state.config.highWater;
        range.maxBytes = 256 * 1024;
        range.maxRecords = 64;
        const QPointer<HistorySearchService> self(owner);
        const bool accepted = port.readCommitted(state.config.grant.captureId, range,
            [self, job](ReadResult result) mutable {
                if (!self) {
                    return;
                }
                QMetaObject::invokeMethod(self,
                    [self, job, result = std::move(result)]() mutable {
                        if (self) {
                            self->_impl->dispatch(job, std::move(result));
                        }
                    }, Qt::QueuedConnection);
            });
        if (!accepted) {
            job->page.error = QStringLiteral("BUSY");
            job->terminal = true;
            finish(job);
        }
    }
};

HistorySearchService::HistorySearchService(
    HistoryReadPort port, HistoryAuthorizationStore& authorization,
    QObject* parent, HistorySearchLimits limits)
    : QObject(parent)
    , _impl(std::make_unique<Impl>(this, std::move(port), authorization, limits))
{
}

HistorySearchService::~HistorySearchService()
{
    _impl->sweep.stop();
    for (const auto& state : _impl->states) {
        state->cancelled = true;
    }
    _impl->workers.waitForDone();
}

void HistorySearchService::searchAsync(
    HistorySearchRequest request, ResourceContext context, SearchCallback callback)
{
    auto& impl = *_impl;
    const auto fail = [&](const QString& error) {
        HistorySearchPage page;
        page.error = error;
        callback(std::move(page));
    };
    if (!request.captureId.valid() || request.query.isEmpty() || request.query.size() > 4096
        || request.maxMatches < 1 || request.maxMatches > 128
        || request.maxResponseBytes < 2048 || request.maxResponseBytes > 65536
        || request.scanBytes < 1 || request.scanBytes > 16 * 1024 * 1024
        || request.scanMilliseconds < 1 || request.scanMilliseconds > 2000) {
        fail(QStringLiteral("INVALID_ARGUMENT"));
        return;
    }
    const QString text = request.mode == HistorySearchMode::Text
        ? QString::fromUtf8(request.query)
        : QString{};
    if (request.mode == HistorySearchMode::Text
        && (text.isEmpty() || text.toUtf8() != request.query)) {
        fail(QStringLiteral("INVALID_ARGUMENT"));
        return;
    }
    impl.expire();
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

    std::shared_ptr<Impl::State> state;
    bool isNewState = false;
    if (!request.cursor.isEmpty()) {
        bool isCachedRetry = false;
        state = impl.findByCursor(request.cursor, isCachedRetry);
        if (!state) {
            fail(QStringLiteral("SEARCH_CURSOR_EXPIRED"));
            return;
        }
        const auto& cfg = state->config;
        if (cfg.context.principalId != context.principalId
            || cfg.context.tokenEpoch != context.tokenEpoch
            || cfg.grant.accessVersion != grant->accessVersion) {
            fail(QStringLiteral("PERMISSION_DENIED"));
            return;
        }
        if (cfg.grant.captureId != request.captureId
            || cfg.queryBytes != request.query || cfg.mode != request.mode) {
            fail(QStringLiteral("CURSOR_MISMATCH"));
            return;
        }
        if (const auto error = impl.validate(*state); !error.isEmpty()) {
            fail(error);
            return;
        }
        if (state->retry.busy) {
            fail(QStringLiteral("BUSY"));
            return;
        }
        if ((request.cancelled && request.cancelled->load())
            || (request.admitted && !request.admitted())) {
            fail(QStringLiteral("CANCELLED"));
            return;
        }
        if (isCachedRetry) {
            if (request.maxMatches != state->retry.cachedMaxMatches
                || request.maxResponseBytes != state->retry.cachedMaxResponseBytes) {
                fail(QStringLiteral("CURSOR_MISMATCH"));
                return;
            }
            callback(state->retry.cached);
            return;
        }
        if (state->retry.terminal) {
            fail(QStringLiteral("SEARCH_CURSOR_EXPIRED"));
            return;
        }
    } else {
        size_t principalStates = 0;
        for (const auto& candidate : impl.states) {
            if (candidate->config.context.principalId == context.principalId) {
                ++principalStates;
            }
        }
        if (impl.states.size() >= impl.limits.maxStates
            || principalStates >= impl.limits.maxStatesPerPrincipal) {
            fail(QStringLiteral("BUSY"));
            return;
        }
        isNewState = true;
        state = std::make_shared<Impl::State>();
        auto& cfg = state->config;
        cfg.context = context;
        cfg.grant = *grant;
        cfg.mode = request.mode;
        cfg.queryBytes = request.query;
        cfg.highWater = resource->capture.highWaterRecordId;
        if (grant->lastRecordId) {
            cfg.highWater = (std::min)(cfg.highWater, grant->lastRecordId);
        }
        state->scan.recordId = grant->firstRecordId;
        state->scan.integrity = resource->capture.integrity;
        state->retry.created = impl.clock.elapsed();
        state->retry.touched = state->retry.created;
        if (request.mode == HistorySearchMode::RawBytes) {
            for (const auto c : request.query) {
                cfg.query.push_back(static_cast<unsigned char>(c));
            }
        } else {
            // 流式解码器对未完结后缀不报错；搜索查询必须是完整 UTF-8 字符串。
            const auto unicode = text.toUcs4();
            cfg.query.assign(unicode.begin(), unicode.end());
        }
        cfg.prefix.resize(cfg.query.size());
        for (size_t i = 1, count = 0; i < cfg.query.size(); ++i) {
            while (count && cfg.query[i] != cfg.query[count]) {
                count = cfg.prefix[count - 1];
            }
            if (cfg.query[i] == cfg.query[count]) {
                ++count;
            }
            cfg.prefix[i] = count;
        }
    }

    if (impl.active >= 2 || impl.activePrincipals.count(context.principalId)) {
        fail(QStringLiteral("BUSY"));
        return;
    }
    if (isNewState) {
        impl.states.push_back(state);
        impl.scheduleExpiry();
    }
    state->retry.busy = true;
    ++impl.active;
    impl.activePrincipals.insert(context.principalId);
    auto job = std::make_shared<Impl::Job>();
    job->state = state;
    job->request = std::move(request);
    job->callback = std::move(callback);
    job->timer.start();
    impl.next(job);
}

bool HistorySearchService::cancel(const QString& cursor, const ResourceContext& context)
{
    if (cursor.isEmpty()) {
        return false;
    }
    for (auto it = _impl->states.begin(); it != _impl->states.end(); ++it) {
        auto& state = **it;
        if ((state.retry.nextCursor == cursor || state.retry.cachedCursor == cursor)
            && state.config.context.principalId == context.principalId
            && state.config.context.tokenEpoch == context.tokenEpoch) {
            state.cancelled = true;
            _impl->states.erase(it);
            _impl->scheduleExpiry();
            return true;
        }
    }
    return false;
}
} // namespace NovaTerm::Recording
