/**
 * @file   ResourcePrefetch.cpp
 * @brief  绑定 SSH 连接的详情分批预取与增量缓存实现。
 */
#include "ResourcePrefetch.h"

#include "LinuxResourceData.h"
#include "transport/SshTransport.h"

#include <QPointer>
#include <atomic>

namespace NovaTerm::LinuxResource {

ResourcePrefetch* ResourcePrefetch::forTransport(SshTransport* transport)
{
    if (!transport)
        return nullptr;
    if (auto* existing = transport->findChild<ResourcePrefetch*>(
            QString{}, Qt::FindDirectChildrenOnly)) {
        existing->synchronize();
        return existing;
    }
    return new ResourcePrefetch(transport);
}

void ResourcePrefetch::start()
{
    if (_started || !_clock.isValid())
        return;
    _started = true;
    armTimer();
}

ResourcePrefetch::ResourcePrefetch(SshTransport* transport)
    : QObject(transport)
    , _transport(transport)
{
    _timer.setSingleShot(true);
    _timer.setTimerType(Qt::PreciseTimer);
    connect(&_timer, &QTimer::timeout, this, [this] { requestNext(); });
    connect(transport, &ITransport::connected, this, [this] { synchronize(); });
    connect(transport, &ITransport::disconnected, this, [this] { synchronize(); });
    connect(transport, &SshTransport::commandFinished, this,
            [this](quint64 id, const QByteArray& output, const QByteArray&,
                   const QString& error) {
        if (id == 0 || id != _requestId)
            return;
        if (!_transport->isConnected()
            || _generation != _transport->connectionGeneration()) {
            synchronize();
            return;
        }
        _requestId = 0;
        // 每批至多查询一次；缺命令、超时等只影响该批，不覆盖已取得的字段。
        const bool success = error.isEmpty() && output.contains("@@done");
        if (success)
            _data += output + '\n';
        _schedule.finished(_clock.elapsed(), success);
        const QPointer<ResourcePrefetch> self(this);
        emit updated(success);
        if (self)
            armTimer();
    });
    synchronize();
}

void ResourcePrefetch::synchronize()
{
    const auto generation = _transport->connectionGeneration();
    if (!_transport->isConnected() || generation != _generation || !_clock.isValid()) {
        _timer.stop();
        _generation = generation;
        _requestId = 0;
        _schedule = {};
        _started = false;
        _data.clear();
        _clock.invalidate();
        if (_transport->isConnected())
            _clock.start();
    }
}

void ResourcePrefetch::armTimer()
{
    if (_started && !_schedule.complete() && !_schedule.inFlight() && _clock.isValid())
        _timer.start(static_cast<int>(_schedule.delay(_clock.elapsed())));
}

void ResourcePrefetch::requestNext()
{
    if (!_transport->isConnected() || _generation != _transport->connectionGeneration()) {
        synchronize();
        return;
    }
    if (!_schedule.ready(_clock.elapsed())) {
        armTimer();
        return;
    }
    static std::atomic<quint64> nextId{quint64{1} << 61};
    const quint64 id = nextId.fetch_add(1, std::memory_order_relaxed);
    if (_transport->executeCommand(id, staticCommand(_schedule.batch()))) {
        _requestId = id;
        _schedule.started(_clock.elapsed());
    } else {
        // 通道繁忙时只重试提交，不排队、不并发创建额外远端命令。
        _timer.start(100);
    }
}

} // namespace NovaTerm::LinuxResource
