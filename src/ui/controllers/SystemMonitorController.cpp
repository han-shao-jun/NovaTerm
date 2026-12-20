#include "SystemMonitorController.h"

#include "service/ConfigManager.h"
#include "service/ResourcePrefetch.h"
#include "transport/SshTransport.h"

#include <algorithm>
#include <cmath>

namespace NovaTerm::Ui {

namespace {

constexpr int DefaultPollIntervalMs = 2000;
constexpr int TrafficHistoryCapacity = 64;

int configuredPollIntervalMs()
{
    const int ms = ConfigManager::get<int>(QStringLiteral("monitor.fastIntervalMs"), DefaultPollIntervalMs);
    return (ms == 1000 || ms == 2000) ? ms : DefaultPollIntervalMs;
}

QString formatRate(double bytesPerSec)
{
    static constexpr const char* Units[] = {"B/s", "KiB/s", "MiB/s", "GiB/s"};
    double v = std::max(0.0, bytesPerSec);
    size_t unit = 0;
    while (v >= 1024.0 && unit + 1 < std::size(Units)) {
        v /= 1024.0;
        ++unit;
    }
    const int prec = (unit == 0 || v >= 100.0) ? 0 : 1;
    return QStringLiteral("%1 %2").arg(QString::number(v, 'f', prec), QLatin1String(Units[unit]));
}

QString formatCapacityUnits(const QString& rawValue, quint64 unitsPerMiB)
{
    bool ok = false;
    const quint64 amount = rawValue.toULongLong(&ok);
    if (!ok)
        return rawValue.trimmed().isEmpty() ? QStringLiteral("—") : rawValue.trimmed();
    const quint64 unitsPerGiB = unitsPerMiB * 1024ULL;
    if (amount >= unitsPerGiB)
        return QStringLiteral("%1G").arg(static_cast<double>(amount) / static_cast<double>(unitsPerGiB), 0, 'f', 2);
    return QStringLiteral("%1M").arg(amount / unitsPerMiB);
}

QString dashIfEmpty(const QString& value)
{
    return value.trimmed().isEmpty() ? QStringLiteral("—") : value.trimmed();
}

QString formatDurationSeconds(const QString& text)
{
    bool ok = false;
    qint64 seconds = text.toLongLong(&ok);
    if (!ok || seconds < 0)
        return dashIfEmpty(text);
    const qint64 days = seconds / 86400;
    seconds %= 86400;
    const qint64 hours = seconds / 3600;
    const qint64 minutes = (seconds % 3600) / 60;
    return QStringLiteral("%1 d %2 h %3 min").arg(days).arg(hours).arg(minutes);
}

} // namespace

SystemMonitorController::SystemMonitorController(QObject* parent)
    : QObject(parent)
{
    _pollTimer.setInterval(configuredPollIntervalMs());
    _pollTimer.setTimerType(Qt::CoarseTimer);
    connect(&_pollTimer, &QTimer::timeout, this, &SystemMonitorController::requestNextSample);
    connect(&ConfigManager::instance(), &ConfigManager::configChanged, this,
            [this](const QString& path) {
        if (path == QStringLiteral("monitor.fastIntervalMs"))
            _pollTimer.setInterval(configuredPollIntervalMs());
    });
}

SystemMonitorController::~SystemMonitorController()
{
    _pollTimer.stop();
    const auto keys = _contexts.keys();
    for (SshTransport* transport : keys) {
        MonitorContext* ctx = _contexts.take(transport);
        if (ctx && ctx->transport)
            ctx->transport->stopResourceMonitoring();
        delete ctx;
    }
}

QString SystemMonitorController::formatMemoryDetail(quint64 usedKiB, quint64 totalKiB)
{
    if (totalKiB == 0)
        return QStringLiteral("0/0M");
    static constexpr quint64 KiBPerMiB = 1024;
    static constexpr quint64 KiBPerGiB = KiBPerMiB * 1024;
    if (totalKiB >= KiBPerGiB) {
        const QString usedText = usedKiB < KiBPerGiB
            ? QStringLiteral("%1M").arg(usedKiB / KiBPerMiB)
            : QString::number(static_cast<double>(usedKiB) / static_cast<double>(KiBPerGiB), 'f', 2);
        return QStringLiteral("%1/%2G")
            .arg(usedText)
            .arg(static_cast<double>(totalKiB) / static_cast<double>(KiBPerGiB), 0, 'f', 2);
    }
    return QStringLiteral("%1/%2M").arg(usedKiB / KiBPerMiB).arg(totalKiB / KiBPerMiB);
}

QVariantMap SystemMonitorController::parseSystemInformation(const QByteArray& output)
{
    QVariantList overviewRows;
    QVariantList cpuRows;
    QVariantList gpuRows;
    QVariantList cpuUsageRows;
    QVariantList memoryRows;
    QVariantList swapRows;
    QVariantList networkRows;
    QVariantList fsRows;

    for (const QByteArray& rawLine : output.split('\n')) {
        const QList<QByteArray> fields = rawLine.split('\t');
        if (fields.isEmpty())
            continue;
        QStringList values;
        for (qsizetype i = 1; i < fields.size(); ++i)
            values.append(QString::fromUtf8(fields[i]).trimmed());

        if (fields[0] == "OV" && values.size() >= 8) {
            overviewRows.append(QVariantMap{
                {QStringLiteral("os"), dashIfEmpty(values[0])},
                {QStringLiteral("kernel"), dashIfEmpty(values[1])},
                {QStringLiteral("host"), dashIfEmpty(values[2])},
                {QStringLiteral("ip"), dashIfEmpty(values[3])},
                {QStringLiteral("load"), dashIfEmpty(values[4])},
                {QStringLiteral("arch"), dashIfEmpty(values[5])},
                {QStringLiteral("uptime"), formatDurationSeconds(values[6])},
                {QStringLiteral("connection"), dashIfEmpty(values[7])},
            });
        } else if (fields[0] == "CPU" && values.size() >= 6) {
            QString freq = values[2];
            if (!freq.isEmpty())
                freq.append(QStringLiteral(" MHz"));
            QString cache = values[3];
            const QStringList cf = cache.simplified().split(QLatin1Char(' '));
            if (cf.size() == 2 && cf[1].compare(QLatin1String("KB"), Qt::CaseInsensitive) == 0)
                cache = formatCapacityUnits(cf[0], 1024);
            cpuRows.append(QVariantMap{
                {QStringLiteral("model"), dashIfEmpty(values[0])},
                {QStringLiteral("cores"), dashIfEmpty(values[1])},
                {QStringLiteral("frequency"), dashIfEmpty(freq)},
                {QStringLiteral("cache"), dashIfEmpty(cache)},
                {QStringLiteral("vendor"), QStringLiteral("%1 / %2").arg(dashIfEmpty(values[4]), dashIfEmpty(values[5]))},
            });
        } else if (fields[0] == "GPU" && values.size() >= 4) {
            gpuRows.append(QVariantMap{
                {QStringLiteral("name"), dashIfEmpty(values[0])},
            });
        } else if (fields[0] == "CPUUSE" && values.size() >= 6) {
            cpuUsageRows.append(QVariantMap{
                {QStringLiteral("user"), values[0] + QLatin1Char('%')},
                {QStringLiteral("system"), values[1] + QLatin1Char('%')},
                {QStringLiteral("nice"), values[2] + QLatin1Char('%')},
                {QStringLiteral("idle"), values[3] + QLatin1Char('%')},
                {QStringLiteral("iowait"), values[4] + QLatin1Char('%')},
                {QStringLiteral("irq"), values[5] + QLatin1Char('%')},
            });
        } else if (fields[0] == "MEM" && values.size() >= 5) {
            memoryRows.append(QVariantMap{
                {QStringLiteral("total"), formatCapacityUnits(values[0], 1024)},
                {QStringLiteral("used"), formatCapacityUnits(values[1], 1024)},
                {QStringLiteral("available"), formatCapacityUnits(values[2], 1024)},
                {QStringLiteral("percent"), values[3] + QLatin1Char('%')},
                {QStringLiteral("cache"), formatCapacityUnits(values[4], 1024)},
            });
        } else if (fields[0] == "SWAP" && values.size() >= 4) {
            swapRows.append(QVariantMap{
                {QStringLiteral("total"), formatCapacityUnits(values[0], 1024)},
                {QStringLiteral("used"), formatCapacityUnits(values[1], 1024)},
                {QStringLiteral("free"), formatCapacityUnits(values[2], 1024)},
                {QStringLiteral("percent"), values[3] + QLatin1Char('%')},
            });
        } else if (fields[0] == "NET" && values.size() >= 5) {
            networkRows.append(QVariantMap{
                {QStringLiteral("name"), dashIfEmpty(values[0])},
                {QStringLiteral("tx"), formatCapacityUnits(values[1], 1024ULL * 1024ULL)},
                {QStringLiteral("rx"), formatCapacityUnits(values[2], 1024ULL * 1024ULL)},
            });
        } else if (fields[0] == "FS" && values.size() >= 5) {
            fsRows.append(QVariantMap{
                {QStringLiteral("device"), dashIfEmpty(values[0])},
                {QStringLiteral("size"), formatCapacityUnits(values[1], 1024)},
                {QStringLiteral("usedPercent"), dashIfEmpty(values[2])},
                {QStringLiteral("available"), formatCapacityUnits(values[3], 1024)},
                {QStringLiteral("mount"), dashIfEmpty(values[4])},
            });
        }
    }

    return {
        {QStringLiteral("overview"), overviewRows.isEmpty() ? QVariantMap{} : overviewRows.first().toMap()},
        {QStringLiteral("cpu"), cpuRows},
        {QStringLiteral("gpu"), gpuRows},
        {QStringLiteral("cpuUsage"), cpuUsageRows},
        {QStringLiteral("memory"), memoryRows},
        {QStringLiteral("swap"), swapRows},
        {QStringLiteral("networks"), networkRows},
        {QStringLiteral("fileSystems"), fsRows},
    };
}

SystemMonitorController::MonitorContext* SystemMonitorController::activeContext() const
{
    return _activeTransport ? _contexts.value(_activeTransport.data(), nullptr) : nullptr;
}

bool SystemMonitorController::available() const noexcept { return _activeTransport != nullptr; }

bool SystemMonitorController::connected() const noexcept
{
    const MonitorContext* ctx = activeContext();
    return ctx && ctx->transport && ctx->transport->isConnected();
}

QString SystemMonitorController::statusMessage() const
{
    const MonitorContext* ctx = activeContext();
    if (!ctx)
        return tr("Select an SSH session to monitor system resources.");
    if (!ctx->transport || !ctx->transport->isConnected())
        return tr("SSH session disconnected.");
    if (!ctx->statusMessage.isEmpty())
        return ctx->statusMessage;
    return ctx->hasBaseline ? tr("Live Linux metrics") : tr("Collecting metrics…");
}

int SystemMonitorController::cpuPercent() const noexcept
{
    const MonitorContext* ctx = activeContext();
    return ctx ? ctx->cpuPercent : 0;
}

QString SystemMonitorController::cpuText() const
{
    const MonitorContext* ctx = activeContext();
    return ctx ? ctx->cpuText : QStringLiteral("—");
}

int SystemMonitorController::memoryPercent() const noexcept
{
    const MonitorContext* ctx = activeContext();
    return ctx ? ctx->memoryPercent : 0;
}

QString SystemMonitorController::memoryText() const
{
    const MonitorContext* ctx = activeContext();
    return ctx ? ctx->memoryText : QStringLiteral("—");
}

QString SystemMonitorController::memoryDetail() const
{
    const MonitorContext* ctx = activeContext();
    return ctx ? ctx->memoryDetail : QStringLiteral("—");
}

int SystemMonitorController::swapPercent() const noexcept
{
    const MonitorContext* ctx = activeContext();
    return ctx ? ctx->swapPercent : 0;
}

QString SystemMonitorController::swapText() const
{
    const MonitorContext* ctx = activeContext();
    return ctx ? ctx->swapText : QStringLiteral("—");
}

QString SystemMonitorController::swapDetail() const
{
    const MonitorContext* ctx = activeContext();
    return ctx ? ctx->swapDetail : QStringLiteral("—");
}

QStringList SystemMonitorController::interfaces() const
{
    const MonitorContext* ctx = activeContext();
    return ctx ? ctx->interfaces : QStringList{};
}

QString SystemMonitorController::selectedInterface() const
{
    const MonitorContext* ctx = activeContext();
    return ctx ? ctx->selectedInterface : QString{};
}

void SystemMonitorController::setSelectedInterface(const QString& iface)
{
    MonitorContext* ctx = activeContext();
    if (!ctx || ctx->selectedInterface == iface)
        return;
    ctx->selectedInterface = iface;
    emit metricsChanged();
}

QString SystemMonitorController::rxRateText() const
{
    const MonitorContext* ctx = activeContext();
    if (!ctx || ctx->selectedInterface.isEmpty())
        return QStringLiteral("—");
    const auto rates = ctx->latestRates.value(ctx->selectedInterface, {0.0, 0.0});
    return formatRate(rates.first);
}

QString SystemMonitorController::txRateText() const
{
    const MonitorContext* ctx = activeContext();
    if (!ctx || ctx->selectedInterface.isEmpty())
        return QStringLiteral("—");
    const auto rates = ctx->latestRates.value(ctx->selectedInterface, {0.0, 0.0});
    return formatRate(rates.second);
}

QVariantList SystemMonitorController::trafficSamples() const
{
    QVariantList out;
    const MonitorContext* ctx = activeContext();
    if (!ctx || ctx->selectedInterface.isEmpty())
        return out;
    const auto series = ctx->trafficByInterface.value(ctx->selectedInterface);
    out.reserve(series.size());
    for (const auto& pt : series) {
        out.append(QVariantMap{
            {QStringLiteral("rx"), pt.first},
            {QStringLiteral("tx"), pt.second},
        });
    }
    return out;
}

void SystemMonitorController::setSessionContext(const QString& sessionLabel, SshTransport* transport)
{
    if (transport && transport == _activeTransport) {
        // 同一 transport 仅标题变化：只更新标签，不重建系统信息。
        _activeLabel = sessionLabel;
        if (MonitorContext* ctx = _contexts.value(transport, nullptr))
            ctx->label = sessionLabel;
        emit metricsChanged();
        return;
    }
    // 切走的会话不再显示，停掉其远端采样脚本，切回时重新建立基线。
    pauseSampling(activeContext());
    _activeLabel = sessionLabel;
    _activeTransport = transport;
    if (transport) {
        MonitorContext* ctx = ensureContext(transport, sessionLabel);
        ctx->label = sessionLabel;
    }
    updateSamplingTimer();
    rebuildSystemInfo();
    emit metricsChanged();
}

void SystemMonitorController::setPanelVisible(bool visible)
{
    if (_panelVisible == visible)
        return;
    _panelVisible = visible;
    updateSamplingTimer();
}

void SystemMonitorController::setWindowMinimized(bool minimized)
{
    if (_windowMinimized == minimized)
        return;
    _windowMinimized = minimized;
    updateSamplingTimer();
}

void SystemMonitorController::setSystemInfoVisible(bool visible)
{
    if (_systemInfoVisible == visible)
        return;
    _systemInfoVisible = visible;
    updateSamplingTimer();
    if (_systemInfoVisible) {
        rebuildSystemInfo();
        requestNextSample();
    }
}

SystemMonitorController::MonitorContext* SystemMonitorController::ensureContext(
    SshTransport* transport, const QString& label)
{
    if (MonitorContext* existing = _contexts.value(transport, nullptr))
        return existing;

    auto* ctx = new MonitorContext;
    ctx->transport = transport;
    ctx->label = label;
    ctx->sampleClock.start();
    ctx->prefetch = NovaTerm::LinuxResource::ResourcePrefetch::forTransport(transport);
    _contexts.insert(transport, ctx);

    if (ctx->prefetch) {
        connect(ctx->prefetch, &NovaTerm::LinuxResource::ResourcePrefetch::updated,
                this, [this, transport](bool) {
            if (_activeTransport == transport)
                rebuildSystemInfo();
        });
    }

    connect(transport, &QObject::destroyed, this, [this, transport]() {
        removeContext(transport);
    });
    connect(transport, &ITransport::connected, this, [this, transport]() {
        MonitorContext* c = _contexts.value(transport, nullptr);
        if (!c)
            return;
        c->pendingRequestId = 0;
        c->hasBaseline = false;
        c->samplingStarted = false;
        c->statusMessage.clear();
        if (_activeTransport == transport) {
            updateSamplingTimer();
            emit metricsChanged();
        }
    });
    connect(transport, &ITransport::disconnected, this, [this, transport]() {
        MonitorContext* c = _contexts.value(transport, nullptr);
        if (!c)
            return;
        c->samplingStarted = false;
        c->hasBaseline = false;
        c->pendingRequestId = 0;
        c->cpuPercent = 0;
        c->cpuText = QStringLiteral("—");
        c->memoryPercent = 0;
        c->memoryText = QStringLiteral("—");
        c->memoryDetail = QStringLiteral("—");
        c->swapPercent = 0;
        c->swapText = QStringLiteral("—");
        c->swapDetail = QStringLiteral("—");
        c->statusMessage = tr("SSH session disconnected.");
        if (_activeTransport == transport) {
            updateSamplingTimer();
            emit metricsChanged();
        }
    });
    connect(transport, &SshTransport::resourceSampleFinished, this,
            [this, transport](quint64 requestId, const QByteArray& payload, const QString& errorMessage) {
        const MonitorContext* c = _contexts.value(transport, nullptr);
        if (!c || requestId != c->pendingRequestId)
            return;
        handleSample(transport, payload, errorMessage);
    });

    return ctx;
}

void SystemMonitorController::removeContext(SshTransport* transport)
{
    MonitorContext* ctx = _contexts.take(transport);
    if (!ctx)
        return;
    delete ctx;
    if (_activeTransport == transport) {
        _activeTransport = nullptr;
        updateSamplingTimer();
        _systemInfo.clear();
        emit metricsChanged();
        emit systemInfoChanged();
    }
}

void SystemMonitorController::updateSamplingTimer()
{
    MonitorContext* ctx = activeContext();
    const bool shouldPoll = (_panelVisible || _systemInfoVisible) && !_windowMinimized
        && ctx && ctx->transport && ctx->transport->isConnected();
    if (shouldPoll) {
        if (!ctx->samplingStarted) {
            ctx->transport->startResourceMonitoring();
            ctx->samplingStarted = true;
        }
        if (!_pollTimer.isActive()) {
            _pollTimer.start();
            requestNextSample();
        }
    } else {
        _pollTimer.stop();
        pauseSampling(ctx);
    }
}

void SystemMonitorController::pauseSampling(MonitorContext* ctx)
{
    if (!ctx || !ctx->samplingStarted)
        return;
    if (ctx->transport)
        ctx->transport->stopResourceMonitoring();
    ctx->samplingStarted = false;
    ctx->hasBaseline = false;
    ctx->pendingRequestId = 0;
}

void SystemMonitorController::requestNextSample()
{
    MonitorContext* ctx = activeContext();
    if (!ctx || !ctx->transport || !ctx->transport->isConnected())
        return;
    if (!ctx->samplingStarted) {
        ctx->transport->startResourceMonitoring();
        ctx->samplingStarted = true;
    }
    const quint64 requestId = ctx->nextRequestId++;
    if (ctx->transport->requestResourceSample(requestId, _systemInfoVisible))
        ctx->pendingRequestId = requestId;
}

void SystemMonitorController::handleSample(SshTransport* transport,
                                           const QByteArray& payload,
                                           const QString& errorMessage)
{
    MonitorContext* ctx = _contexts.value(transport, nullptr);
    if (!ctx || !ctx->transport || !ctx->transport->isConnected())
        return;

    NovaTerm::LinuxResource::Sample sample;
    if (!errorMessage.isEmpty() || !NovaTerm::LinuxResource::parseMetrics(payload, sample)) {
        ctx->statusMessage = errorMessage.isEmpty()
            ? tr("Remote Linux metrics unavailable.")
            : errorMessage;
        if (_activeTransport == transport)
            emit metricsChanged();
        return;
    }

    ctx->statusMessage.clear();
    ctx->latestPayload = payload;
    const qint64 nowMs = ctx->sampleClock.elapsed();
    const double dtSec = ctx->hasBaseline && nowMs > ctx->lastSampleMs
        ? static_cast<double>(nowMs - ctx->lastSampleMs) / 1000.0
        : 0.0;

    if (ctx->hasBaseline) {
        const quint64 totalDelta = sample.cpuTotal >= ctx->previousSample.cpuTotal
            ? (sample.cpuTotal - ctx->previousSample.cpuTotal) : 0;
        const quint64 idleDelta = sample.cpuIdle >= ctx->previousSample.cpuIdle
            ? (sample.cpuIdle - ctx->previousSample.cpuIdle) : 0;
        if (totalDelta > 0) {
            const quint64 busyDelta = totalDelta >= idleDelta ? (totalDelta - idleDelta) : 0;
            ctx->cpuPercent = std::clamp(
                static_cast<int>((static_cast<long double>(busyDelta) * 100.0L) / totalDelta), 0, 100);
            ctx->cpuText = QStringLiteral("%1%").arg(ctx->cpuPercent);
        }
        ctx->latestCpuUsageLine = NovaTerm::LinuxResource::cpuUsage(sample.ticks, ctx->previousSample.ticks);
    } else {
        ctx->cpuPercent = 0;
        ctx->cpuText = QStringLiteral("0%");
    }

    // Memory & Swap
    const quint64 memUsed = sample.memoryTotalKiB >= sample.memoryAvailableKiB
        ? (sample.memoryTotalKiB - sample.memoryAvailableKiB) : 0;
    ctx->memoryPercent = sample.memoryTotalKiB > 0
        ? std::clamp(static_cast<int>((static_cast<long double>(memUsed) * 100.0L) / sample.memoryTotalKiB), 0, 100)
        : 0;
    ctx->memoryText = QStringLiteral("%1%").arg(ctx->memoryPercent);
    ctx->memoryDetail = formatMemoryDetail(memUsed, sample.memoryTotalKiB);

    if (sample.swapTotalKiB == 0) {
        ctx->swapPercent = 0;
        ctx->swapText = QStringLiteral("0%");
        ctx->swapDetail = QStringLiteral("0/0M");
    } else {
        const quint64 swapUsed = sample.swapTotalKiB >= sample.swapFreeKiB
            ? (sample.swapTotalKiB - sample.swapFreeKiB) : 0;
        ctx->swapPercent = std::clamp(
            static_cast<int>((static_cast<long double>(swapUsed) * 100.0L) / sample.swapTotalKiB), 0, 100);
        ctx->swapText = QStringLiteral("%1%").arg(ctx->swapPercent);
        ctx->swapDetail = formatMemoryDetail(swapUsed, sample.swapTotalKiB);
    }

    // Network interfaces + traffic rates
    QHash<QString, NovaTerm::LinuxResource::NetworkMetric> prevNet;
    for (const auto& m : ctx->previousSample.networks)
        prevNet.insert(m.name, m);

    QStringList ifaceNames;
    for (const auto& cur : sample.networks) {
        ifaceNames.append(cur.name);
        if (dtSec > 0.05 && prevNet.contains(cur.name)) {
            const auto& prev = prevNet.value(cur.name);
            const double rxRate = cur.receivedBytes >= prev.receivedBytes
                ? static_cast<double>(cur.receivedBytes - prev.receivedBytes) / dtSec : 0.0;
            const double txRate = cur.sentBytes >= prev.sentBytes
                ? static_cast<double>(cur.sentBytes - prev.sentBytes) / dtSec : 0.0;
            ctx->latestRates.insert(cur.name, {rxRate, txRate});
            auto& series = ctx->trafficByInterface[cur.name];
            series.append({rxRate, txRate});
            if (series.size() > TrafficHistoryCapacity)
                series.remove(0, series.size() - TrafficHistoryCapacity);
        }
    }
    ctx->interfaces = ifaceNames;
    if (ctx->selectedInterface.isEmpty() || !ifaceNames.contains(ctx->selectedInterface))
        ctx->selectedInterface = ifaceNames.isEmpty() ? QString{} : ifaceNames.first();

    ctx->previousSample = sample;
    ctx->latestSample = sample;
    ctx->lastSampleMs = nowMs;
    ctx->hasBaseline = true;

    if (ctx->prefetch && !ctx->prefetch->started())
        ctx->prefetch->start();

    if (_activeTransport == transport) {
        if (_systemInfoVisible)
            rebuildSystemInfo();
        emit metricsChanged();
    }
}

void SystemMonitorController::rebuildSystemInfo()
{
    MonitorContext* ctx = activeContext();
    if (!ctx || !ctx->hasBaseline) {
        if (!_systemInfo.isEmpty()) {
            _systemInfo.clear();
            emit systemInfoChanged();
        }
        return;
    }
    const QByteArray staticRaw = ctx->prefetch ? ctx->prefetch->data() : QByteArray{};
    const QByteArray formatted = NovaTerm::LinuxResource::information(
        staticRaw, ctx->latestPayload, ctx->latestSample, ctx->latestCpuUsageLine);
    _systemInfo = parseSystemInformation(formatted);
    emit systemInfoChanged();
}

} // namespace NovaTerm::Ui
