#include "HistoryService.h"
#include "HistoryRecorder.h"
#include "HistoryChunkStore.h"
#include "HistoryStorageIo.h"

#include <QDateTime>
#include <QDir>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QLockFile>
#include <QMetaObject>
#include <QPointer>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

namespace NovaTerm::Recording {
namespace {
qint64 nowMs()
{
    return QDateTime::currentMSecsSinceEpoch();
}

qint64 leaseTime()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

quint64 directoryBytes(const QString& path, const IoProbe& probe = {})
{
    if (probe && !probe(IoPoint::DirectoryScan)) {
        return 0;
    }
    if (!StorageIo::safePath(path)) {
        return 0;
    }
    quint64 result = 0;
    const auto entries = QDir(path).entryInfoList(
        QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden);
    for (const auto& entry : entries) {
        result += entry.isDir()
            ? directoryBytes(entry.absoluteFilePath(), probe)
            : quint64(entry.size());
    }
    return result;
}
} // namespace

struct HistoryService::Worker
{
    enum class Kind { Start, Remove, Retain, Configure, Read };

    struct Job
    {
        Kind kind;
        quint64 request{0};
        RecordingIntent intent{};
        HistoryCaptureId id{};
        bool keep{false};
        RetentionSettings settings{};
        HistoryRange range{};
    };

    struct Completion
    {
        quint64 request;
        Job job;
        RecordingResult result;
        ReadResult read;
        std::shared_ptr<HistoryRecorder> recorder;
    };

    struct Active
    {
        std::unique_ptr<HistoryChunkStore> store;
        std::shared_ptr<HistoryRecorder> recorder;
    };

    const QString root;
    const QUuid boot{QUuid::createUuid()};
    StorageIo::DirectoryGuard rootGuard;
    std::unique_ptr<QLockFile> ownerLock;
    std::mutex mutex;
    std::condition_variable wake;
    std::condition_variable exited;
    HistoryService* owner{nullptr};
    bool pollScheduled{false};
    std::deque<Job> jobs;
    std::deque<Completion> completions;
    std::vector<CaptureDescriptor> snapshot;
    std::map<QString, CaptureDescriptor> catalog;
    std::map<QString, Active> active;
    std::map<QString, std::unique_ptr<HistoryChunkStore>> readable;
    std::shared_ptr<QueueBudget> budget{std::make_shared<QueueBudget>()};
    HistoryRetentionPolicy retention;
    IoProbe probe;
    bool stopping{false};
    bool finished{false};
    bool dirty{false};
    std::atomic<bool> cancelled{false};
    bool loadComplete{false};
    bool publishedReady{false};
    bool settingsValid{true};
    bool available{false};
    bool catalogOverflow{false};
    QString error;
    RetentionSettings publishedSettings;

    Worker(HistoryService* service, QString path, IoProbe ioProbe)
        : root(std::move(path))
        , owner(service)
        , probe([this, external = std::move(ioProbe)](IoPoint point) {
            return !cancelled.load() && (!external || external(point)) && !cancelled.load();
        })
    {
    }

    // 必须在持有 mutex 时调用：通过事件队列合并唤醒 GUI 线程，避免常驻定时轮询。
    void schedulePollLocked()
    {
        if (!owner || pollScheduled) {
            return;
        }
        pollScheduled = true;
        QMetaObject::invokeMethod(owner, &HistoryService::poll, Qt::QueuedConnection);
    }

    bool enqueue(Job job)
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (stopping || jobs.size() + completions.size() >= 64) {
            return false;
        }
        jobs.push_back(std::move(job));
        wake.notify_one();
        return true;
    }

    void publish(std::optional<Completion> completion = std::nullopt)
    {
        std::vector<CaptureDescriptor> values;
        values.reserve(catalog.size());
        for (const auto& entry : catalog) {
            values.push_back(entry.second);
        }
        std::lock_guard<std::mutex> lock(mutex);
        snapshot = std::move(values);
        publishedSettings = retention.settings();
        publishedReady = loadComplete;
        dirty = true;
        if (completion) {
            completions.push_back(std::move(*completion));
        }
        schedulePollLocked();
    }

    void reportError(const QString& text)
    {
        std::lock_guard<std::mutex> lock(mutex);
        error = text;
        dirty = true;
        schedulePollLocked();
    }

    void load()
    {
        if (!StorageIo::privateDirectory(root) || !StorageIo::safeTree(root)
            || !rootGuard.lock(root)) {
            reportError(QStringLiteral("Unsafe history storage directory"));
            return;
        }
        ownerLock = std::make_unique<QLockFile>(root + QStringLiteral("/history.lock"));
        ownerLock->setStaleLockTime(0);
        if (!ownerLock->tryLock(0)) {
            reportError(QStringLiteral("History storage is already owned by another process"));
            return;
        }
        available = true;
        QFile settings(root + QStringLiteral("/retention.json"));
        if (settings.exists()) {
            QJsonParseError parseError;
            QJsonDocument document;
            if (settings.open(QIODevice::ReadOnly) && settings.size() <= 16384) {
                document = QJsonDocument::fromJson(settings.readAll(), &parseError);
            }
            const auto object = document.object();
            RetentionSettings parsed;
            parsed.globalBytes = object[QStringLiteral("global")].toString().toULongLong();
            parsed.captureBytes = object[QStringLiteral("capture")].toString().toULongLong();
            parsed.retentionMs = object[QStringLiteral("ttl")].toString().toLongLong();
            settingsValid = !document.isNull() && document.isObject()
                && parseError.error == QJsonParseError::NoError && retention.configure(parsed);
            if (!settingsValid) {
                reportError(QStringLiteral(
                    "Invalid history retention settings; apply valid settings before recording"));
            }
        }
        const auto directories = QDir(root).entryList(
            QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
        for (const auto& directory : directories) {
            if (cancelled.load()) {
                break;
            }
            if (catalog.size() >= 256) {
                catalogOverflow = true;
                reportError(QStringLiteral("History capture catalog limit reached (256)"));
                break;
            }
            CaptureDescriptor descriptor;
            descriptor.id = {QUuid(directory)};
            if (!descriptor.id.valid() || descriptor.id.text() != directory) {
                continue;
            }
            const bool kept = QFileInfo::exists(root + '/' + directory + QStringLiteral("/retained"));
            auto store = std::make_unique<HistoryChunkStore>(
                root, descriptor, StorageOptions{}, probe);
            if (store->recover()) {
                descriptor = store->descriptor();
                descriptor.bytes = directoryBytes(store->directory(), probe);
                readable.emplace(descriptor.id.text(), std::move(store));
            } else {
                descriptor.stopReason = store->error();
                descriptor.bytes = directoryBytes(root + '/' + directory, probe);
            }
            descriptor.retained = kept;
            catalog[descriptor.id.text()] = descriptor;
        }
        if (settingsValid && !cancelled.load()) {
            cleanup(0);
        }
    }

    bool cleanup(quint64 reserve)
    {
        quint64 total = 0;
        std::vector<CaptureDescriptor> oldest;
        for (const auto& entry : catalog) {
            total += entry.second.bytes;
            if (!entry.second.active && !entry.second.retained) {
                oldest.push_back(entry.second);
            }
        }
        std::sort(oldest.begin(), oldest.end(),
            [](const CaptureDescriptor& a, const CaptureDescriptor& b) {
                return a.createdMs < b.createdMs;
            });
        const auto settings = retention.settings();
        for (const auto& descriptor : oldest) {
            const bool expired = descriptor.createdMs > 0
                && nowMs() - descriptor.createdMs >= settings.retentionMs;
            if (!expired && total + reserve <= settings.globalBytes) {
                continue;
            }
            if (retention.leased(descriptor.id, leaseTime())) {
                continue;
            }
            // 删除前先关闭所有只读句柄，防止缓存锁住存储目录。
            readable.erase(descriptor.id.text());
            if (retention.removeCapture(root, descriptor.id, leaseTime(), false)) {
                total -= descriptor.bytes;
                catalog.erase(descriptor.id.text());
            }
        }
        return total + reserve <= settings.globalBytes;
    }

    void runJob(const Job& job)
    {
        Completion done{job.request, job, {false, job.id, {}}, {}, {}};
        if (!available) {
            done.result.error = QStringLiteral("history storage unavailable");
            done.read.missing = true;
            done.read.error = done.result.error;
            std::lock_guard<std::mutex> lock(mutex);
            completions.push_back(std::move(done));
            schedulePollLocked();
            return;
        }
        if (job.kind == Kind::Start) {
            bool duplicate = false;
            for (const auto& entry : active) {
                if (entry.second.store->descriptor().sessionId == job.intent.sessionId) {
                    duplicate = true;
                    break;
                }
            }
            if (!settingsValid) {
                done.result.error = QStringLiteral("Invalid history retention settings");
            } else if (duplicate || active.size() >= 16 || catalogOverflow
                       || catalog.size() >= 256 || !cleanup(1024 * 1024)) {
                done.result.error = QStringLiteral("recording active or storage/queue limit reached");
            } else {
                CaptureDescriptor descriptor;
                descriptor.id = job.id;
                descriptor.sessionId = job.intent.sessionId;
                descriptor.connectionGeneration = job.intent.connectionGeneration;
                descriptor.bootId = boot;
                descriptor.createdMs = nowMs();
                auto store = std::make_unique<HistoryChunkStore>(
                    root, descriptor,
                    StorageOptions{4 * 1024 * 1024, retention.settings().captureBytes}, probe);
                if (store->open()) {
                    done.recorder = std::make_shared<HistoryRecorder>(
                        descriptor.id, descriptor.sessionId,
                        descriptor.connectionGeneration, budget);
                    auto snapshotValue = store->descriptor();
                    snapshotValue.bytes = directoryBytes(store->directory(), probe);
                    catalog[descriptor.id.text()] = snapshotValue;
                    active.emplace(descriptor.id.text(), Active{std::move(store), done.recorder});
                    done.result.success = true;
                } else {
                    done.result.error = store->error();
                }
            }
        } else if (job.kind == Kind::Configure) {
            const QJsonObject object{
                {QStringLiteral("global"), QString::number(job.settings.globalBytes)},
                {QStringLiteral("capture"), QString::number(job.settings.captureBytes)},
                {QStringLiteral("ttl"), QString::number(job.settings.retentionMs)}
            };
            if (job.settings.valid()
                && StorageIo::replaceDurable(
                    root + QStringLiteral("/retention.json"), QJsonDocument(object).toJson())
                && retention.configure(job.settings)) {
                for (auto& entry : active) {
                    entry.second.store->setCaptureLimit(job.settings.captureBytes);
                }
                settingsValid = true;
                reportError({});
                done.result.success = true;
                cleanup(0);
            } else {
                done.result.error = QStringLiteral("invalid retention settings or storage unavailable");
            }
        } else {
            const auto it = catalog.find(job.id.text());
            if (it == catalog.end()) {
                done.result.error = QStringLiteral("capture missing or expired");
                done.read.missing = true;
                done.read.error = done.result.error;
            } else if (job.kind == Kind::Remove) {
                if (!it->second.active && !retention.leased(job.id, leaseTime())) {
                    readable.erase(job.id.text());
                }
                done.result.success = retention.removeCapture(
                    root, job.id, leaseTime(), it->second.active);
                if (done.result.success) {
                    catalog.erase(it);
                } else {
                    done.result.error = QStringLiteral("capture active, leased, or unsafe");
                }
            } else if (job.kind == Kind::Retain) {
                const auto path = root + '/' + job.id.text() + QStringLiteral("/retained");
                if (StorageIo::safeTree(root + '/' + job.id.text())) {
                    done.result.success = job.keep
                        ? StorageIo::replaceDurable(path, "retained\n")
                        : StorageIo::removePrivateFile(path);
                    if (done.result.success) {
                        it->second.retained = job.keep;
                    }
                }
            } else if (job.kind == Kind::Read) {
                const auto lease = retention.acquire(job.id, leaseTime());
                if (!lease) {
                    done.read.error = QStringLiteral("read lease limit reached");
                } else {
                    const auto live = active.find(job.id.text());
                    if (live != active.end()) {
                        done.read = live->second.store->readCommitted(job.range);
                    } else {
                        const auto ready = readable.find(job.id.text());
                        if (ready != readable.end()) {
                            done.read = ready->second->readCommitted(job.range);
                        } else {
                            done.read.missing = true;
                            done.read.error = QStringLiteral(
                                "capture unavailable; restart recovery required");
                        }
                    }
                    if (leaseTime() >= lease->expiresMs) {
                        done.read = {};
                        done.read.missing = true;
                        done.read.error = QStringLiteral("read lease expired");
                    }
                    retention.release(*lease);
                }
            }
        }
        publish(std::move(done));
    }

    void run()
    {
        load();
        loadComplete = true;
        publish();
        qint64 lastCleanup = leaseTime();
        for (;;) {
            std::optional<Job> job;
            bool stop = false;
            {
                std::unique_lock<std::mutex> lock(mutex);
                bool hasData = false;
                for (const auto& entry : active) {
                    if (!entry.second.recorder->drained() || !entry.second.recorder->accepting()) {
                        hasData = true;
                        break;
                    }
                }
                if (jobs.empty() && !stopping && !hasData) {
                    wake.wait_for(lock, std::chrono::milliseconds(active.empty() ? 500 : 20));
                }
                stop = stopping;
                if (!jobs.empty() && !stop) {
                    job = std::move(jobs.front());
                    jobs.pop_front();
                }
            }
            if (cancelled.load()) {
                break;
            }
            if (job) {
                runJob(*job);
            }
            if (settingsValid && leaseTime() - lastCleanup >= 60000) {
                cleanup(0);
                publish();
                lastCleanup = leaseTime();
            }
            for (auto it = active.begin(); it != active.end();) {
                auto& item = it->second;
                if (stop) {
                    item.recorder->stop(QStringLiteral("application_shutdown"));
                }
                auto batch = item.recorder->takeBatch();
                bool ok = true;
                QString quotaFailure;
                if (!batch.empty()) {
                    quint64 reserve = 0;
                    for (const auto& record : batch) {
                        reserve += quint64(record.payload.size()) + 4096;
                    }
                    if (catalog[it->first].bytes + reserve > retention.settings().captureBytes) {
                        quotaFailure = QStringLiteral("capture_quota");
                    } else if (!cleanup(reserve)) {
                        quotaFailure = QStringLiteral("global_quota");
                    }
                    if (!quotaFailure.isEmpty()) {
                        item.recorder->stop(quotaFailure);
                        ok = false;
                    } else {
                        ok = item.store->append(batch) && item.store->commit();
                    }
                }
                const bool done = !ok || (!item.recorder->accepting() && item.recorder->drained());
                auto descriptor = item.store->descriptor();
                descriptor.retained = catalog[it->first].retained;
                if (done) {
                    if (ok) {
                        ok = item.store->seal(item.recorder->stopReason());
                    }
                    if (!ok) {
                        item.recorder->stop(QStringLiteral("storage_failure"));
                        descriptor.stopReason = item.store->error().isEmpty()
                            ? quotaFailure
                            : item.store->error();
                        descriptor.integrity = Integrity::UnknownTail;
                    } else {
                        const bool keep = descriptor.retained;
                        descriptor = item.store->descriptor();
                        descriptor.retained = keep;
                    }
                    descriptor.active = false;
                }
                if (!batch.empty() || done) {
                    descriptor.bytes = directoryBytes(item.store->directory(), probe);
                    catalog[it->first] = descriptor;
                }
                if (done) {
                    readable[it->first] = std::move(item.store);
                    it = active.erase(it);
                } else {
                    ++it;
                }
                if (!batch.empty() || done) {
                    publish();
                }
            }
            if (stop && active.empty()) {
                break;
            }
        }
        // SQL 连接必须在创建它的线程关闭，即便共享信箱最终在 GUI 线程释放。
        readable.clear();
        active.clear();
        ownerLock.reset();
        std::lock_guard<std::mutex> lock(mutex);
        finished = true;
        exited.notify_all();
    }
};

HistoryService::HistoryService(QString root, QObject* parent, IoProbe probe)
    : QObject(parent)
    , _worker(std::make_unique<Worker>(this, std::move(root), std::move(probe)))
{
    _thread = std::thread([worker = _worker.get()] { worker->run(); });
}

HistoryService::~HistoryService()
{
    for (auto& entry : _producers) {
        entry.second.recorder->stop(QStringLiteral("application_shutdown"));
    }
    std::unique_lock<std::mutex> lock(_worker->mutex);
    _worker->owner = nullptr;
    _worker->stopping = true;
    _worker->wake.notify_one();
    // 给已受理的数据短暂排空窗口，随后在 I/O 边界取消；绝不让 Qt SQL 资源活过 QApplication。
    _worker->exited.wait_for(
        lock, std::chrono::milliseconds(500), [this] { return _worker->finished; });
    _worker->cancelled = true;
    _worker->wake.notify_one();
    lock.unlock();
    if (_thread.joinable()) {
        _thread.join();
    }
}

bool HistoryService::start(RecordingIntent intent, Done callback)
{
    if (intent.sessionId.isNull() || _pendingRequests.size() >= 64) {
        return false;
    }
    Worker::Job job{Worker::Kind::Start};
    job.request = ++_request;
    job.intent = intent;
    job.id = {QUuid::createUuid()};
    if (!_worker->enqueue(job)) {
        return false;
    }
    _pendingRequests.emplace(
        job.request, PendingRequest{std::move(callback), PendingStart{intent, false}});
    return true;
}

void HistoryService::stop(RecordingIntent intent, QString reason)
{
    const auto it = _producers.find(intent.sessionId.toString());
    if (it != _producers.end() && it->second.generation == intent.connectionGeneration) {
        it->second.recorder->stop(reason);
        _producers.erase(it);
        _worker->wake.notify_one();
    }
    // 同时取消尚未回到 GUI 线程的持久打开启动请求。
    for (auto& entry : _pendingRequests) {
        if (entry.second.start
            && entry.second.start->intent.sessionId == intent.sessionId
            && entry.second.start->intent.connectionGeneration == intent.connectionGeneration) {
            entry.second.start->cancelled = true;
        }
    }
}

SubmitResult HistoryService::submit(QUuid session, quint64 generation, const QByteArray& bytes)
{
    const auto it = _producers.find(session.toString());
    if (it == _producers.end() || it->second.generation != generation) {
        return SubmitResult::Disabled;
    }
    const auto result = it->second.recorder->submit(bytes);
    _worker->wake.notify_one();
    return result;
}

void HistoryService::omit(QUuid session, quint64 generation, quint64 bytes, const QString& reason)
{
    const auto it = _producers.find(session.toString());
    if (it != _producers.end() && it->second.generation == generation) {
        it->second.recorder->omit(bytes, reason);
    }
}

void HistoryService::boundary(QUuid session, quint64 generation, const QString& reason)
{
    const auto it = _producers.find(session.toString());
    if (it != _producers.end() && it->second.generation == generation) {
        it->second.recorder->boundary(reason);
    }
}

bool HistoryService::remove(HistoryCaptureId id, Done callback)
{
    if (_pendingRequests.size() >= 64) {
        return false;
    }
    Worker::Job job{Worker::Kind::Remove};
    job.id = id;
    job.request = ++_request;
    if (!_worker->enqueue(job)) {
        return false;
    }
    _pendingRequests.emplace(job.request, PendingRequest{std::move(callback), std::nullopt});
    return true;
}

bool HistoryService::retain(HistoryCaptureId id, bool keep, Done callback)
{
    if (_pendingRequests.size() >= 64) {
        return false;
    }
    Worker::Job job{Worker::Kind::Retain};
    job.id = id;
    job.keep = keep;
    job.request = ++_request;
    if (!_worker->enqueue(job)) {
        return false;
    }
    _pendingRequests.emplace(job.request, PendingRequest{std::move(callback), std::nullopt});
    return true;
}

bool HistoryService::configure(RetentionSettings settings, Done callback)
{
    if (!settings.valid() || _pendingRequests.size() >= 64) {
        return false;
    }
    Worker::Job job{Worker::Kind::Configure};
    job.settings = settings;
    job.request = ++_request;
    if (!_worker->enqueue(job)) {
        return false;
    }
    _pendingRequests.emplace(job.request, PendingRequest{std::move(callback), std::nullopt});
    return true;
}

bool HistoryService::readCommitted(HistoryCaptureId id, HistoryRange range, ReadDone callback)
{
    if (!callback || _pendingRequests.size() >= 64) {
        return false;
    }
    Worker::Job job{Worker::Kind::Read};
    job.id = id;
    job.range = range;
    job.request = ++_request;
    if (!_worker->enqueue(job)) {
        return false;
    }
    _pendingRequests.emplace(job.request, PendingRequest{std::move(callback), std::nullopt});
    return true;
}

void HistoryService::poll()
{
    std::deque<Worker::Completion> completions;
    bool dirty = false;
    {
        std::lock_guard<std::mutex> lock(_worker->mutex);
        _worker->pollScheduled = false;
        completions.swap(_worker->completions);
        dirty = _worker->dirty;
        _worker->dirty = false;
        if (dirty) {
            _captures = _worker->snapshot;
            _settings = _worker->publishedSettings;
            _error = _worker->error;
            _ready = _worker->publishedReady;
        }
    }
    for (auto& completion : completions) {
        QPointer<HistoryService> guard(this);
        std::optional<PendingRequest> pending;
        if (const auto it = _pendingRequests.find(completion.request); it != _pendingRequests.end()) {
            pending = std::move(it->second);
            _pendingRequests.erase(it);
        }
        if (pending && pending->start && pending->start->cancelled && completion.recorder) {
            completion.recorder->stop(QStringLiteral("connection_changed"));
            completion.result.success = false;
            completion.result.error = QStringLiteral("recording start cancelled");
        }
        if (completion.recorder && completion.recorder->accepting()) {
            _producers[completion.job.intent.sessionId.toString()] = {
                completion.job.intent.connectionGeneration, completion.recorder
            };
        }
        if (pending) {
            if (auto* done = std::get_if<Done>(&pending->callback)) {
                if (*done) {
                    (*done)(std::move(completion.result));
                }
            } else if (auto* readDone = std::get_if<ReadDone>(&pending->callback)) {
                if (*readDone) {
                    (*readDone)(std::move(completion.read));
                }
            }
        }
        if (!guard) {
            return;
        }
    }
    for (auto it = _producers.begin(); it != _producers.end();) {
        if (!it->second.recorder->accepting()) {
            it = _producers.erase(it);
        } else {
            ++it;
        }
    }
    if (dirty) {
        emit changed();
    }
}

} // namespace NovaTerm::Recording
