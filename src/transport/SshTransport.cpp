/**
 * @file   SshTransport.cpp
 * @brief  SSH 传输实现：连接认证阻塞、channel 非阻塞的工作线程封装。
 *
 * 工作线程按阶段推进：连接 → 主机密钥验证（需 GUI 决策）→ 认证
 * → 打开 channel 并请求 PTY+shell → 进入事件循环（IO/resize/keepalive）
 * → 关闭。GUI 线程仅通过原子量与互斥队列与工作线程交互。
 */
#include "SshWorkerWakeup.h"
#include "SshTransport.h"
#include "SshCommandCompletion.h"
#include "SshMonitorProtocol.h"

#include "core/ThreadNaming.h"

#include <libssh/callbacks.h>
#include <libssh/libssh.h>
#include <libssh/options.h>

#include <QDir>
#include <QFileInfo>
#include <QElapsedTimer>
#include <QMetaObject>
#include <QPointer>
#include <QScopeGuard>
#include <climits>

#include <utility>
#include <algorithm>

namespace {

// SSH 会话工作线程名。QThread::objectName 与 OS 级线程名共用同一字符串，
// 避免两处名字漂移：Qt 只在 Linux/Unix 上把 objectName 写进内核线程名，
// Windows release 构建下仍需 worker 入口显式设置。
constexpr char SshWorkerThreadName[] = "nvterm-ssh";

QByteArray resourceMonitorCommand()
{
    // 常驻 shell 阻塞等待请求；只传原始文本，计算留在 NovaTerm。
    return QByteArrayLiteral(R"NOVATERM(LC_ALL=C; export LC_ALL
while IFS=' ' read -r nt_request nt_filesystems; do
case "$nt_request" in *[!0-9]*|'') continue;; esac
case "$nt_filesystems" in 0|1) ;; *) continue;; esac
printf '__NOVATERM_METRICS_BEGIN__\t%s\n' "$nt_request"
printf '@@stat\n'
IFS= read -r nt_cpu < /proc/stat; printf '%s\n' "$nt_cpu"
printf '@@meminfo\n'
cat /proc/meminfo /proc/net/dev 2>/dev/null
printf '\n'
for nt_file in loadavg uptime; do
  printf '@@%s\n' "$nt_file"
  IFS= read -r nt_value < "/proc/$nt_file"
  printf '%s\n' "$nt_value"
done
if [ "$nt_filesystems" = 1 ]; then
  printf '\n@@filesystems\n'
  df -Pk 2>/dev/null || df -k 2>/dev/null
fi
printf '__NOVATERM_METRICS_END__\t%s\n' "$nt_request"
done
)NOVATERM");
}

QString defaultKnownHostsPath()
{
    // 使用用户目录下的 OpenSSH known_hosts，与系统 ssh 客户端共享信任。
    return QDir::homePath() + QStringLiteral("/.ssh/known_hosts");
}

void commandExitStatusCallback(ssh_session, ssh_channel, int exitStatus,
                               void* userData)
{
    auto* const completion = static_cast<SshCommandCompletion*>(userData);
    completion->observeExitStatus(exitStatus);
}

} // namespace

SshTransport::WorkerState::WorkerState(SshTransport* transport,
                                       SshConfig configValue,
                                       QString knownHostsValue)
    : owner(transport)
    , config(std::move(configValue))
    , knownHostsPath(std::move(knownHostsValue))
    , keepAliveMs(config.keepAliveSeconds > 0 ? config.keepAliveSeconds * 1000 : 0)
    , wakeup(std::make_shared<SshWorkerWakeup>())
{
    // 静态链接 libssh 必须显式初始化（共享库由 DllMain 自动做）。
    // 将 ssh_init()/ssh_finalize() 绑定到 WorkerState 生命周期：即使断开等待超时
    // 放弃工作线程，ssh_finalize() 也会延后到最后一个工作线程释放 state 时再调用。
    ssh_init();
}

SshTransport::WorkerState::~WorkerState()
{
    ssh_finalize();
}

qsizetype SshTransport::WorkerState::inboundCapacity() const
{
    QMutexLocker lock(&inboundMutex);
    return MaxInboundBytes - (inbound.size() - inboundHead);
}

void SshTransport::WorkerState::scheduleInboundLocked()
{
    if (inboundScheduled || readPaused.load(std::memory_order_acquire)
        || (inbound.size() == inboundHead && !inboundClosed))
        return;
    inboundScheduled = true;
    const quint64 generation = inboundGeneration;
    QMutexLocker ownerLock(&ownerMutex);
    if (!owner)
        return;
    QMetaObject::invokeMethod(owner, [transport = owner, generation]() {
        transport->deliverInbound(generation);
    }, Qt::QueuedConnection);
}

template <typename Fn>
void SshTransport::WorkerState::postToOwner(quint64 generation, Fn&& fn)
{
    if (activeGeneration.load(std::memory_order_acquire) != generation)
        return;
    QMutexLocker ownerLock(&ownerMutex);
    if (!owner)
        return;
    QMetaObject::invokeMethod(
        owner,
        [transport = owner, generation, fn = std::forward<Fn>(fn)]() mutable {
            if (transport->connectionGeneration() != generation)
                return;
            fn(transport);
        },
        Qt::QueuedConnection);
}

void SshTransport::WorkerState::emitReadyReadForGeneration(
    const QByteArray& data, quint64 generation)
{
    QMutexLocker lock(&inboundMutex);
    if (activeGeneration.load(std::memory_order_acquire) != generation)
        return;
    // worker 读取前按剩余容量限长，唯一消费者只会增加可用容量。
    Q_ASSERT(data.size() <= MaxInboundBytes - (inbound.size() - inboundHead));
    if (inboundHead > 0 && inbound.size() + data.size() > MaxInboundBytes) {
        inbound.remove(0, inboundHead);
        inboundHead = 0;
    }
    inbound.append(data);
    inboundReceivedBytes += static_cast<quint64>(data.size());
    inboundPeakBytes = std::max(inboundPeakBytes, inbound.size() - inboundHead);
    scheduleInboundLocked();
}

void SshTransport::WorkerState::closeInboundForGeneration(quint64 generation)
{
    QMutexLocker lock(&inboundMutex);
    // GUI 已断开并开启下一代时，旧 worker 的收尾 EOF 不得关闭新连接的入站流。
    if (activeGeneration.load(std::memory_order_acquire) != generation)
        return;
    inboundClosed = true;
    scheduleInboundLocked();
}

void SshTransport::WorkerState::releaseWrittenBytesForGeneration(
    qint64 bytes, quint64 generation)
{
    QMutexLocker lock(&writeMutex);
    // 下一代连接已把计数清零重计，旧 worker 的写完成不得扣减新连接的额度。
    if (activeGeneration.load(std::memory_order_acquire) != generation)
        return;
    const qint64 current = pendingWriteBytes.load(std::memory_order_relaxed);
    pendingWriteBytes.store(std::max<qint64>(0, current - bytes),
                            std::memory_order_release);
}

void SshTransport::WorkerState::reportError(const QString& message,
                                            TransportErrorCategory category,
                                            bool retryable,
                                            quint64 generation)
{
    if (activeGeneration.load(std::memory_order_acquire) != generation)
        return;
    {
        QMutexLocker lock(&errorMutex);
        if (activeGeneration.load(std::memory_order_acquire) != generation)
            return;
        errorString = message;
    }
    // 两条信号在同一次 invokeMethod 内按约定顺序发出，保证 TerminalSession
    // 看到 errorOccurred 时 transportError 已经到达；若首个槽同步销毁 transport，
    // QPointer 守卫避免第二条信号触发 UAF。
    postToOwner(generation, [message, category, retryable](SshTransport* transport) {
        QPointer<SshTransport> guard(transport);
        emit transport->transportError(TransportError{category, 0, message, retryable});
        if (guard)
            emit transport->errorOccurred(message);
    });
}

void SshTransport::WorkerState::emitSignal(void (SshTransport::*signal)(),
                                           quint64 generation)
{
    postToOwner(generation, [signal](SshTransport* transport) {
        emit (transport->*signal)();
    });
}

void SshTransport::WorkerState::emitWarning(const QString& warning,
                                            quint64 generation)
{
    // 与错误不同：告警不写入 errorString，也不触发会话失败。
    postToOwner(generation, [warning](SshTransport* transport) {
        emit transport->warningOccurred(warning);
    });
}

void SshTransport::WorkerState::emitHostKeyRequired(const SshHostKeyInfo& info,
                                                    quint64 generation)
{
    postToOwner(generation, [info](SshTransport* transport) {
        emit transport->hostKeyRequired(info);
    });
}

void SshTransport::WorkerState::emitBytesWritten(qint64 bytes, quint64 generation)
{
    postToOwner(generation, [bytes](SshTransport* transport) {
        emit transport->bytesWritten(bytes);
    });
}

void SshTransport::WorkerState::emitCommandFinished(quint64 requestId,
                                                    QByteArray standardOutput,
                                                    QByteArray standardError,
                                                    QString errorMessage,
                                                    quint64 generation)
{
    // 移动捕获可避免复制较大的输出，同时保证信号最终在对象所属的 GUI 线程发出。
    postToOwner(
        generation,
        [requestId, standardOutput = std::move(standardOutput),
         standardError = std::move(standardError),
         errorMessage = std::move(errorMessage)](SshTransport* transport) {
            emit transport->commandFinished(requestId, standardOutput, standardError,
                                            errorMessage);
        });
}

void SshTransport::WorkerState::emitResourceSampleFinished(quint64 requestId,
                                                           QByteArray payload,
                                                           QString errorMessage,
                                                           quint64 generation)
{
    postToOwner(
        generation,
        [requestId, payload = std::move(payload),
         errorMessage = std::move(errorMessage)](SshTransport* transport) {
            emit transport->resourceSampleFinished(requestId, payload, errorMessage);
        });
}

SshTransport::SshTransport(SshConfig config, QObject* parent)
    : ITransport(parent)
    , _state(std::make_shared<WorkerState>(
          this, std::move(config), defaultKnownHostsPath()))
{
}

SshTransport::~SshTransport()
{
    // 先置空共享状态中的 owner，使仍在运行或被放弃的工作线程不再投递任何 GUI 事件；
    // 随后尽量等待线程正常退出，即使超时放弃也不会访问已析构的 SshTransport。
    {
        QMutexLocker lock(&_state->ownerMutex);
        _state->owner = nullptr;
    }
    disconnectInternal(TeardownDestructorWaitMs);
}

const SshConfig& SshTransport::sessionConfig() const noexcept
{
    return _state->config;
}

const QString& SshTransport::knownHostsPath() const noexcept
{
    return _state->knownHostsPath;
}

bool SshTransport::connectToHost()
{
    disconnect();

    const quint64 generation = _connectionGeneration.load(std::memory_order_acquire);

    if (_workerAbandoned) {
        _state->reportError(tr("The previous SSH session is still shutting down; "
                               "please try again shortly."),
                            TransportErrorCategory::Unknown, false, generation);
        return false;
    }

    if (!_state->wakeup->valid()) {
        _state->reportError(QStringLiteral("Cannot create SSH worker wakeup socket."),
                            TransportErrorCategory::Io, false, generation);
        return false;
    }

    if (!_state->config.isValid()) {
        _state->reportError(tr("Invalid SSH configuration."),
                            TransportErrorCategory::Configuration, false, generation);
        return false;
    }

    // 确保 known_hosts 所在目录存在，否则首次信任写入会失败。
    const QString kh = _state->knownHostsPath;
    QDir().mkpath(QFileInfo(kh).absolutePath());

    {
        QMutexLocker lock(&_state->lifecycleMutex);
        _state->activeGeneration.store(generation, std::memory_order_release);
        _state->running.store(true, std::memory_order_release);
        _state->connected.store(false, std::memory_order_release);
    }
    _state->readPaused.store(false, std::memory_order_release);
    {
        // 新连接不得继承上一代会话尚未执行的辅助命令，避免命令被发往错误主机。
        QMutexLocker lock(&_state->commandMutex);
        _state->commandQueue.clear();
        _state->commandActive.store(false, std::memory_order_release);
    }
    {
        QMutexLocker lock(&_state->monitorMutex);
        _state->monitorEnabled = false;
        ++_state->monitorGeneration;
        _state->monitorRequestId = 0;
    }
    // 注意：不重置 pendingSize —— attachTransport 在 connectToHost()
    // 之前已通过 resizeTerminal() 写入当前终端尺寸，worker 打开 channel
    // 时以它作为初始 PTY 尺寸。

    // 工作线程仅按值捕获共享状态和连接代际，不持有裸 SshTransport*。
    std::shared_ptr<WorkerState> state = _state;
    _thread = QThread::create([state, generation]() { workerMain(state, generation); });
    _thread->setObjectName(QString::fromLatin1(SshWorkerThreadName));
    _thread->start();
    return true;
}

void SshTransport::disconnect()
{
    disconnectInternal(TeardownWaitMs);
}

void SshTransport::disconnectInternal(int waitMs)
{
    bool wasConnected = false;
    {
        QMutexLocker lock(&_state->lifecycleMutex);
        const quint64 nextGeneration =
            _connectionGeneration.fetch_add(1, std::memory_order_acq_rel) + 1;
        _state->activeGeneration.store(nextGeneration, std::memory_order_release);
        _state->running.store(false, std::memory_order_release);
        wasConnected = _state->connected.exchange(false, std::memory_order_acq_rel);
    }
    _state->wakeup->notify();
    _state->readPaused.store(false, std::memory_order_release);

    // 唤醒可能阻塞在主机密钥决策上的工作线程。
    {
        QMutexLocker lock(&_state->keyMutex);
        _state->keyDecision = 0;
        _state->keyWait.wakeAll();
    }
    {
        // 整体赋值而非 clear()：clear 保留容量，经历过一次 1 MiB 峰值后
        // 这块堆内存会驻留到对象析构。disconnect 是冷路径，realloc 无关
        // 性能；热路径（deliverInbound 全消费处）保持 clear 不动。
        QMutexLocker lock(&_state->inboundMutex);
        ++_state->inboundGeneration;
        _state->inbound = QByteArray{};
        _state->inboundHead = 0;
        _state->inboundScheduled = false;
        _state->inboundClosed = false;
    }

    {
        // 丢弃尚未开始的请求；正在执行的 channel 由工作线程退出路径统一回收。
        QMutexLocker lock(&_state->commandMutex);
        _state->commandQueue.clear();
    }
    {
        QMutexLocker lock(&_state->monitorMutex);
        _state->monitorEnabled = false;
        ++_state->monitorGeneration;
        _state->monitorRequestId = 0;
    }

    if (_thread) {
        // 唤醒事件循环立即检查 running；waitMs 需覆盖连接+认证等
        // 阻塞调用串行的最坏场景（每步以 ConnectTimeoutSec 为上限）。
        if (_thread->wait(waitMs)) {
            delete _thread;
        } else {
            // 工作线程仍卡在不可中止的阻塞调用里。绝不能 delete 仍在
            // 运行的 QThread（UB）：让它结束后自毁，并标记本对象不再复用。
            // 工作线程仅持有 shared_ptr<WorkerState>，析构本对象不会触发 UAF。
            qWarning("SshTransport: worker did not stop within %d ms; "
                     "deferring thread teardown", waitMs);
            _thread->disconnect();
            QObject::connect(_thread, &QThread::finished,
                             _thread, &QObject::deleteLater);
            _workerAbandoned = true;
        }
        _thread = nullptr;
    }
    {
        QMutexLocker lock(&_state->inboundMutex);
        ++_state->inboundGeneration;
        // 归还峰值容量；若线程已放弃，锁保护并发写者。
        _state->inbound = QByteArray{};
        _state->inboundHead = 0;
        _state->inboundClosed = false;
        _state->inboundScheduled = false;
    }
    {
        QMutexLocker lock(&_state->writeMutex);
        _state->writeQueue = QByteArray{};  // 同上：归还 1 MiB 峰值容量
        _state->pendingWriteBytes.store(0, std::memory_order_release);
    }

    // 主动断开使旧的输入/EOF 投递失效，必须在清理完成后自行通知一次。
    // 同步发布可让 Session 及时进入 Failed，且不会迟到下一代连接。
    if (wasConnected)
        emit disconnected();
}

void SshTransport::write(const QByteArray& data)
{
    if (data.isEmpty() || !_state->running.load(std::memory_order_acquire))
        return;

    {
        QMutexLocker lock(&_state->writeMutex);
        if (_state->pendingWriteBytes.load(std::memory_order_relaxed) + data.size()
            > MaxPendingWriteBytes) {
            lock.unlock();
            _state->reportError(tr("SSH write queue exceeded its 1 MiB limit."),
                                TransportErrorCategory::Overload, false,
                                _connectionGeneration.load(std::memory_order_acquire));
            return;
        }
        _state->writeQueue.append(data);
        _state->pendingWriteBytes.fetch_add(data.size(), std::memory_order_release);
    }
    _state->wakeup->notify();
}

void SshTransport::resizeTerminal(int cols, int rows)
{
    if (cols <= 0 || rows <= 0)
        return;
    // 单字发布：worker 侧一次 load 即得到一致的 (列, 行)，不会被撕成
    // 「列来自本次、行来自下次」。
    _state->pendingSize.store(packPendingSize(cols, rows));
    _state->wakeup->notify();
}

bool SshTransport::isConnected() const
{
    return _state->connected.load(std::memory_order_acquire);
}

QString SshTransport::errorString() const
{
    QMutexLocker lock(&_state->errorMutex);
    return _state->errorString;
}

bool SshTransport::setReadPaused(bool paused)
{
    _state->readPaused.store(paused, std::memory_order_release);
    if (!paused) {
        QMutexLocker lock(&_state->inboundMutex);
        _state->scheduleInboundLocked();
    }
    _state->wakeup->notify();
    return true;
}

void SshTransport::acceptHostKey()
{
    QMutexLocker lock(&_state->keyMutex);
    _state->keyDecision = 1;
    _state->keyWait.wakeAll();
}

void SshTransport::rejectHostKey()
{
    QMutexLocker lock(&_state->keyMutex);
    _state->keyDecision = 0;
    _state->keyWait.wakeAll();
}

bool SshTransport::executeCommand(quint64 requestId, QByteArray command)
{
    if (!_state->connected.load(std::memory_order_acquire) || requestId == 0
        || command.isEmpty() || command.size() > MaxCommandBytes) {
        return false;
    }

    // 此方法由 GUI 线程提交，工作线程在事件循环中取走；只保留一个待执行请求。
    QMutexLocker lock(&_state->commandMutex);
    if (_state->commandActive.load(std::memory_order_acquire)
        || !_state->commandQueue.isEmpty())
        return false;
    _state->commandQueue.enqueue(CommandRequest{requestId, std::move(command)});
    _state->wakeup->notify();
    return true;
}

QString SshTransport::serverHostKeyFingerprint() const
{
    QMutexLocker lock(&_state->keyMutex);
    return _state->serverHostKeyFingerprint;
}

void SshTransport::startResourceMonitoring()
{
    if (!_state->connected.load(std::memory_order_acquire))
        return;
    QMutexLocker lock(&_state->monitorMutex);
    if (_state->monitorEnabled)
        return;
    _state->monitorEnabled = true;
    _state->wakeup->notify();
    ++_state->monitorGeneration;
    _state->monitorRequestId = 0;
}

void SshTransport::stopResourceMonitoring()
{
    QMutexLocker lock(&_state->monitorMutex);
    if (!_state->monitorEnabled && _state->monitorRequestId == 0)
        return;
    _state->monitorEnabled = false;
    ++_state->monitorGeneration;
    _state->monitorRequestId = 0;
    _state->wakeup->notify();
}

bool SshTransport::requestResourceSample(quint64 requestId, bool includeFileSystems)
{
    if (!_state->connected.load(std::memory_order_acquire) || requestId == 0)
        return false;
    QMutexLocker lock(&_state->monitorMutex);
    if (!_state->monitorEnabled || _state->monitorRequestId != 0)
        return false;
    _state->monitorRequestId = requestId;
    _state->monitorIncludeFileSystems = includeFileSystems;
    _state->wakeup->notify();
    return true;
}

SshTransport::InboundStatistics SshTransport::inboundStatistics() const
{
    QMutexLocker lock(&_state->inboundMutex);
    return {_state->inboundReceivedBytes, _state->inboundDeliveredBytes,
            _state->inbound.size() - _state->inboundHead, _state->inboundPeakBytes};
}

void SshTransport::deliverInbound(quint64 generation)
{
    QByteArray bytes;
    {
        QMutexLocker lock(&_state->inboundMutex);
        if (generation != _state->inboundGeneration)
            return;
        if (_state->readPaused.load(std::memory_order_acquire)) {
            _state->inboundScheduled = false;
            return;
        }
        const qsizetype count = std::min(InboundDeliveryBytes,
                                         _state->inbound.size() - _state->inboundHead);
        bytes = _state->inbound.mid(_state->inboundHead, count);
        _state->inboundHead += count;
        _state->inboundDeliveredBytes += static_cast<quint64>(count);
        if (_state->inboundHead == _state->inbound.size()) {
            _state->inbound.clear();
            _state->inboundHead = 0;
        }
    }
    // 不持锁发信号：输入泵可同步暂停，甚至关闭/重连当前 transport。
    QPointer<SshTransport> guard(this);
    if (!bytes.isEmpty())
        emit readyRead(bytes);
    if (!guard)
        return;
    _state->wakeup->notify();
    bool closed = false;
    {
        QMutexLocker lock(&_state->inboundMutex);
        if (generation != _state->inboundGeneration)
            return;
        _state->inboundScheduled = false;
        closed = _state->inboundClosed && _state->inbound.isEmpty();
        if (closed)
            _state->inboundClosed = false;
        else
            _state->scheduleInboundLocked();
    }
    if (closed && _state->connected.exchange(false))
        emit disconnected();
}

class SshTransport::WorkerLoop final
{
public:
    WorkerLoop(std::shared_ptr<WorkerState> state, quint64 generation)
        : _state(std::move(state))
        , _s(*_state)
        , _generation(generation)
    {
        _commandCallbacks.userdata = &_commandCompletion;
        _commandCallbacks.channel_exit_status_function = commandExitStatusCallback;
        ssh_callbacks_init(&_commandCallbacks);
    }

    ~WorkerLoop()
    {
        teardown();
    }

    void run()
    {
        NovaTerm::setCurrentThreadName(SshWorkerThreadName);
        if (!openSession() || !verifyServerHostKey() || !authenticate()
            || !openShellAndEventLoop()) {
            return;
        }

        _enteredEventLoop = true;
        _keepaliveTimer.start();
        _workerTimer.start();

        int pollTimeoutMs = 0;
        while (_s.running.load(std::memory_order_acquire)
               && _channel
               && ssh_is_connected(_session)) {
            if (ssh_event_dopoll(_event, pollTimeoutMs) == SSH_ERROR) {
                reportError(QStringLiteral("SSH event loop failed."),
                            TransportErrorCategory::Io, true);
                _s.running.store(false);
            }
            if (!_s.running.load(std::memory_order_acquire))
                break;

            pollTimeoutMs = -1;
            drainShellInput();
            flushShellOutput(pollTimeoutMs);
            stepCommandChannel();
            stepMonitorChannel();
            syncPtySizeAndKeepalive();

            if ((ssh_channel_is_eof(_channel) && ssh_channel_poll(_channel, 0) <= 0)
                || !ssh_is_connected(_session)) {
                _s.running.store(false);
            }
            computeNextPollTimeout(pollTimeoutMs);
        }
    }

private:
    enum class ExecState { Closed, Opening, Starting, Running };

    static void clampDeadline(int& pollTimeoutMs, qint64 remaining)
    {
        const int bounded = static_cast<int>(std::clamp<qint64>(remaining, 0, INT_MAX));
        pollTimeoutMs = pollTimeoutMs < 0 ? bounded : std::min(pollTimeoutMs, bounded);
    }

    static QString monitorProtocolError(SshMonitorFrameParser::Error error)
    {
        using Error = SshMonitorFrameParser::Error;
        switch (error) {
        case Error::BufferLimit:
            return SshTransport::tr("Resource monitor receive buffer exceeded 256 KiB.");
        case Error::LineLimit:
            return SshTransport::tr("Resource monitor line exceeded 16 KiB.");
        case Error::InvalidBegin:
            return SshTransport::tr("Resource monitor returned an invalid frame header.");
        case Error::MissingBegin:
            return SshTransport::tr("Resource monitor frame header was missing.");
        case Error::NestedBegin:
            return SshTransport::tr("Resource monitor returned overlapping frames.");
        case Error::MismatchedEnd:
            return SshTransport::tr("Resource monitor frame identifiers did not match.");
        case Error::EntryLimit:
            return SshTransport::tr("Resource monitor frame exceeded 256 entries.");
        case Error::FrameLimit:
            return SshTransport::tr("Resource monitor frame exceeded 128 KiB.");
        case Error::None:
        default:
            return {};
        }
    }

    void reportError(const QString& message,
                     TransportErrorCategory category = TransportErrorCategory::Io,
                     bool retryable = false)
    {
        _s.reportError(message, category, retryable, _generation);
    }

    bool openSession()
    {
        _session = ssh_new();
        if (!_session) {
            reportError(SshTransport::tr("Failed to create SSH session."),
                        TransportErrorCategory::Unknown);
            return false;
        }

        const QByteArray host = _s.config.host.trimmed().toUtf8();
        _user = _s.config.username.trimmed().toUtf8();
        _term = _s.config.terminalType.trimmed().isEmpty()
            ? QByteArrayLiteral("xterm-256color")
            : _s.config.terminalType.trimmed().toUtf8();

        int port = static_cast<int>(_s.config.port);
        long timeoutSec = ConnectTimeoutSec;
        _knownHosts = QDir::toNativeSeparators(_s.knownHostsPath).toUtf8();
        const char* hostKeyAlgorithms =
            "ssh-ed25519,ecdsa-sha2-nistp256,rsa-sha2-512,rsa-sha2-256,ssh-rsa";

        ssh_options_set(_session, SSH_OPTIONS_HOST, host.constData());
        ssh_options_set(_session, SSH_OPTIONS_PORT, &port);
        ssh_options_set(_session, SSH_OPTIONS_USER, _user.constData());
        ssh_options_set(_session, SSH_OPTIONS_KNOWNHOSTS, _knownHosts.constData());
        if (!_s.processUserConfiguration) {
            const auto directory =
                QDir::toNativeSeparators(QFileInfo(_s.knownHostsPath).absolutePath()).toUtf8();
            if (ssh_options_set(_session, SSH_OPTIONS_PROCESS_CONFIG, &_s.processUserConfiguration) != SSH_OK
                || ssh_options_set(_session, SSH_OPTIONS_SSH_DIR, directory.constData()) != SSH_OK
                || ssh_options_set(_session, SSH_OPTIONS_GLOBAL_KNOWNHOSTS, _knownHosts.constData()) != SSH_OK) {
                reportError(QStringLiteral("Cannot isolate SSH configuration."),
                            TransportErrorCategory::Configuration);
                return false;
            }
        }
        ssh_options_set(_session, SSH_OPTIONS_TIMEOUT, &timeoutSec);
        ssh_options_set(_session, SSH_OPTIONS_HOSTKEYS, hostKeyAlgorithms);

        // 显式应用选项以保留底层具体错误，避免 ssh_connect() 折叠配置失败原因。
        if (ssh_options_apply(_session) != SSH_OK) {
            reportError(SshTransport::tr("Cannot apply SSH options: %1")
                            .arg(QString::fromUtf8(ssh_get_error(_session))),
                        TransportErrorCategory::Configuration);
            return false;
        }

        if (ssh_connect(_session) != SSH_OK) {
            reportError(SshTransport::tr("SSH connection to %1:%2 failed: %3")
                            .arg(_s.config.host)
                            .arg(_s.config.port)
                            .arg(QString::fromUtf8(ssh_get_error(_session))),
                        TransportErrorCategory::Connection, true);
            return false;
        }
        _sessionConnected = true;
        return _s.running.load(std::memory_order_acquire);
    }

    bool verifyServerHostKey()
    {
        // 主机密钥验证必须经过 UI 决策，绝不静默接受。
        ssh_key serverKey = nullptr;
        if (ssh_get_server_publickey(_session, &serverKey) != SSH_OK) {
            reportError(SshTransport::tr("Failed to retrieve the server host key: %1")
                            .arg(QString::fromUtf8(ssh_get_error(_session))),
                        TransportErrorCategory::HostKey);
            return false;
        }
        const auto freeKey = qScopeGuard([serverKey]() { ssh_key_free(serverKey); });

        const enum ssh_known_hosts_e knownState = ssh_session_is_known_server(_session);
        if (knownState == SSH_KNOWN_HOSTS_ERROR) {
            reportError(SshTransport::tr("Cannot read known_hosts file %1: %2")
                            .arg(QString::fromUtf8(_knownHosts),
                                 QString::fromUtf8(ssh_get_error(_session))),
                        TransportErrorCategory::HostKey);
            return false;
        }

        if (knownState != SSH_KNOWN_HOSTS_OK) {
            SshHostKeyInfo info;
            info.host = _s.config.host;
            info.port = _s.config.port;
            info.status = (knownState == SSH_KNOWN_HOSTS_CHANGED
                           || knownState == SSH_KNOWN_HOSTS_OTHER)
                ? SshHostKeyStatus::Changed
                : SshHostKeyStatus::New;

            const char* type = ssh_key_type_to_char(ssh_key_type(serverKey));
            info.keyType = QString::fromUtf8(type ? type : "");

            unsigned char* hash = nullptr;
            size_t hashLen = 0;
            if (ssh_get_publickey_hash(serverKey, SSH_PUBLICKEY_HASH_SHA256,
                                       &hash, &hashLen) == SSH_OK
                && hash) {
                char* hex = ssh_get_hexa(hash, hashLen);
                info.fingerprint = QString::fromLatin1(hex ? hex : "");
                if (hex)
                    ssh_string_free_char(hex);
                ssh_clean_pubkey_hash(&hash);
            }

            if (!_s.running.load(std::memory_order_acquire))
                return false;
            // keyDecision 复位必须在 keyMutex 内，防止覆盖竞态到达的 accept/reject。
            {
                QMutexLocker lock(&_s.keyMutex);
                _s.keyDecision = -1;
            }
            _s.emitHostKeyRequired(info, _generation);

            int decision = -1;
            {
                QMutexLocker lock(&_s.keyMutex);
                while (_s.running.load(std::memory_order_acquire) && _s.keyDecision < 0)
                    _s.keyWait.wait(&_s.keyMutex, 100);
                decision = _s.keyDecision;
            }

            if (!_s.running.load(std::memory_order_acquire))
                return false;
            if (decision != 1) {
                reportError(SshTransport::tr("Host key verification failed; connection aborted."),
                            TransportErrorCategory::HostKey);
                return false;
            }

            // 用户已显式确认指纹；known_hosts 写盘失败时降级为“仅本次会话信任”并告警。
            if (ssh_session_update_known_hosts(_session) != SSH_OK) {
                _s.emitWarning(
                    SshTransport::tr("Host key for %1:%2 is trusted for this session only: "
                                     "cannot update %3 (%4). The next connection will ask "
                                     "again; check the file permissions or set a writable "
                                     "known_hosts path.")
                        .arg(_s.config.host)
                        .arg(_s.config.port)
                        .arg(_s.knownHostsPath,
                             QString::fromUtf8(ssh_get_error(_session))),
                    _generation);
            }
        }

        unsigned char* hash = nullptr;
        size_t length = 0;
        QString fingerprint;
        if (ssh_get_publickey_hash(serverKey, SSH_PUBLICKEY_HASH_SHA256,
                                   &hash, &length) == SSH_OK
            && hash) {
            fingerprint = QString::fromLatin1(QByteArray(
                reinterpret_cast<const char*>(hash), qsizetype(length)).toHex());
            ssh_clean_pubkey_hash(&hash);
        }
        {
            QMutexLocker lock(&_s.keyMutex);
            if (_s.activeGeneration.load(std::memory_order_acquire) == _generation)
                _s.serverHostKeyFingerprint = fingerprint;
        }
        return _s.running.load(std::memory_order_acquire);
    }

    bool authenticate()
    {
        if (_s.config.authMethod == QStringLiteral("publickey")) {
            ssh_key privkey = nullptr;
            const QByteArray keyPath =
                QDir::toNativeSeparators(_s.config.privateKeyPath.trimmed()).toUtf8();
            const QByteArray passphrase = _s.config.keyPassphrase.toUtf8();
            if (ssh_pki_import_privkey_file(
                    keyPath.constData(),
                    passphrase.isEmpty() ? nullptr : passphrase.constData(),
                    nullptr, nullptr, &privkey) != SSH_OK
                || !privkey) {
                reportError(SshTransport::tr("Failed to load private key %1: %2")
                                .arg(_s.config.privateKeyPath,
                                     QString::fromUtf8(ssh_get_error(_session))),
                            TransportErrorCategory::Configuration);
                return false;
            }
            const int authResult = ssh_userauth_publickey(_session, _user.constData(), privkey);
            ssh_key_free(privkey);
            if (authResult != SSH_AUTH_SUCCESS) {
                reportError(SshTransport::tr("Public key authentication failed for %1@%2: %3")
                                .arg(_s.config.username, _s.config.host,
                                     QString::fromUtf8(ssh_get_error(_session))),
                            TransportErrorCategory::Authentication);
                return false;
            }
        } else {
            const QByteArray pass = _s.config.password.toUtf8();
            const int authResult =
                ssh_userauth_password(_session, _user.constData(), pass.constData());
            if (authResult != SSH_AUTH_SUCCESS) {
                reportError(SshTransport::tr("Password authentication failed for %1@%2: %3")
                                .arg(_s.config.username, _s.config.host,
                                     QString::fromUtf8(ssh_get_error(_session))),
                            TransportErrorCategory::Authentication);
                return false;
            }
        }
        return _s.running.load(std::memory_order_acquire);
    }

    bool openShellAndEventLoop()
    {
        _channel = ssh_channel_new(_session);
        if (!_channel || ssh_channel_open_session(_channel) != SSH_OK) {
            reportError(SshTransport::tr("Failed to open SSH channel: %1")
                            .arg(QString::fromUtf8(ssh_get_error(_session))),
                        TransportErrorCategory::Protocol);
            return false;
        }
        _channelOpened = true;

        // 仅请求创建快照中明确携带的环境变量。
        for (auto it = _s.config.environment.cbegin();
             it != _s.config.environment.cend(); ++it) {
            const QByteArray name = it.key().toUtf8();
            const QByteArray value = it.value().toUtf8();
            (void)ssh_channel_request_env(_channel, name.constData(), value.constData());
        }

        const auto [pendingCols, pendingRows] = unpackPendingSize(_s.pendingSize.load());
        _appliedCols = pendingCols > 0 ? pendingCols : 80;
        _appliedRows = pendingRows > 0 ? pendingRows : 24;

        if (ssh_channel_request_pty_size(_channel, _term.constData(),
                                         _appliedCols, _appliedRows) != SSH_OK
            || ssh_channel_request_shell(_channel) != SSH_OK) {
            reportError(SshTransport::tr("Failed to start remote shell: %1")
                            .arg(QString::fromUtf8(ssh_get_error(_session))),
                        TransportErrorCategory::Protocol);
            return false;
        }

        _event = ssh_event_new();
        if (!_event) {
            reportError(SshTransport::tr("Failed to create SSH event loop."),
                        TransportErrorCategory::Unknown);
            return false;
        }
        ssh_event_add_session(_event, _session);
        if (ssh_event_add_fd(
                _event, _s.wakeup->descriptor(), POLLIN,
                [](socket_t, int, void* context) {
                    static_cast<SshWorkerWakeup*>(context)->consume();
                    return 0;
                },
                _s.wakeup.get()) != SSH_OK) {
            reportError(QStringLiteral("Cannot register SSH worker wakeup socket."),
                        TransportErrorCategory::Io);
            return false;
        }
        _wakeupRegistered = true;

        {
            QMutexLocker lock(&_s.lifecycleMutex);
            if (!_s.running.load(std::memory_order_acquire)
                || _s.activeGeneration.load(std::memory_order_acquire) != _generation) {
                return false;
            }
            _s.connected.store(true, std::memory_order_release);
        }
        _s.emitSignal(&SshTransport::connected, _generation);

        // 认证和主 Shell 建立完成后切换为非阻塞模式，避免辅助 channel 阻塞交互终端。
        ssh_set_blocking(_session, 0);
        return true;
    }

    void drainShellInput()
    {
        // 暂停时仍轮询协议，避免 SSH 窗口/流控死锁。
        if (_s.readPaused.load(std::memory_order_acquire))
            return;

        QElapsedTimer readTimer;
        readTimer.start();
        qsizetype readBytes = 0;
        while (readBytes < ShellReadBudgetBytes && readTimer.elapsed() < ReadBudgetMs
               && _s.running.load(std::memory_order_acquire)) {
            char buf[65536];
            const qsizetype available = _s.inboundCapacity();
            if (available == 0 || _s.readPaused.load(std::memory_order_acquire))
                break;
            const int n = ssh_channel_read_nonblocking(
                _channel, buf,
                static_cast<uint32_t>(std::min<qsizetype>(sizeof(buf), available)), 0);
            if (n > 0) {
                readBytes += n;
                _s.emitReadyReadForGeneration(QByteArray(buf, n), _generation);
            } else if (n == 0 || n == SSH_AGAIN) {
                break;
            } else if (ssh_channel_is_eof(_channel)) {
                _s.running.store(false);
                break;
            } else {
                reportError(SshTransport::tr("SSH channel read error: %1")
                                .arg(QString::fromUtf8(ssh_get_error(_session))),
                            TransportErrorCategory::Io, true);
                _s.running.store(false);
                break;
            }
        }
    }

    void flushShellOutput(int& pollTimeoutMs)
    {
        QByteArray toWrite;
        {
            QMutexLocker lock(&_s.writeMutex);
            toWrite.swap(_s.writeQueue);
        }
        if (_shellWriteHead > 0
            && _shellPendingWrite.size() + toWrite.size() > MaxPendingWriteBytes) {
            _shellPendingWrite.remove(0, _shellWriteHead);
            _shellWriteHead = 0;
        }
        _shellPendingWrite.append(toWrite);
        if (_shellPendingWrite.isEmpty())
            return;

        const int writeSize = static_cast<int>((std::min)(
            _shellPendingWrite.size() - _shellWriteHead, qsizetype{64 * 1024}));
        const int n = ssh_channel_write(
            _channel, _shellPendingWrite.constData() + _shellWriteHead,
            static_cast<uint32_t>(writeSize));
        if (n > 0) {
            _shellWriteHead += n;
            if (_shellWriteHead == _shellPendingWrite.size()) {
                _shellPendingWrite.clear();
                _shellWriteHead = 0;
            }
            _s.releaseWrittenBytesForGeneration(n, _generation);
            if (!_shellPendingWrite.isEmpty())
                clampDeadline(pollTimeoutMs, 0);
            _s.emitBytesWritten(n, _generation);
        } else if (n != SSH_AGAIN) {
            reportError(SshTransport::tr("SSH channel write failed: %1")
                            .arg(QString::fromUtf8(ssh_get_error(_session))),
                        TransportErrorCategory::Io, true);
            _s.running.store(false);
        }
    }

    void finishCommand(QString errorMessage)
    {
        if (!_commandChannel)
            return;
        if (!errorMessage.isEmpty())
            (void)ssh_channel_request_send_signal(_commandChannel, "TERM");
        (void)ssh_channel_send_eof(_commandChannel);
        ssh_channel_close(_commandChannel);
        ssh_channel_free(_commandChannel);
        _commandChannel = nullptr;
        _s.commandActive.store(false, std::memory_order_release);
        _commandState = ExecState::Closed;
        _commandText.clear();
        _commandCompletion.reset();
        _s.emitCommandFinished(_commandRequestId, std::move(_commandOutput),
                               std::move(_commandErrorOutput),
                               std::move(errorMessage), _generation);
        _commandRequestId = 0;
        _commandOutput.clear();
        _commandErrorOutput.clear();
    }

    void stepCommandChannel()
    {
        if (!_commandChannel) {
            CommandRequest request;
            bool hasRequest = false;
            {
                QMutexLocker lock(&_s.commandMutex);
                if (!_s.commandQueue.isEmpty()) {
                    request = _s.commandQueue.dequeue();
                    _s.commandActive.store(true, std::memory_order_release);
                    hasRequest = true;
                }
            }
            if (hasRequest) {
                _commandChannel = ssh_channel_new(_session);
                _s.commandActive.store(true, std::memory_order_release);
                _commandRequestId = request.requestId;
                _commandText = std::move(request.command);
                _commandCompletion.reset();
                if (!_commandChannel) {
                    const QString error = SshTransport::tr("Failed to execute remote command: %1")
                        .arg(QString::fromUtf8(ssh_get_error(_session)));
                    _s.emitCommandFinished(_commandRequestId, {}, {}, error, _generation);
                    _commandRequestId = 0;
                    _s.commandActive.store(false, std::memory_order_release);
                } else if (ssh_set_channel_callbacks(_commandChannel, &_commandCallbacks) != SSH_OK) {
                    finishCommand(SshTransport::tr("Failed to monitor remote command completion: %1")
                        .arg(QString::fromUtf8(ssh_get_error(_session))));
                } else {
                    _commandState = ExecState::Opening;
                    _commandTimer.restart();
                }
            }
        }

        if (!_commandChannel)
            return;

        if (_commandState == ExecState::Opening) {
            const int rc = ssh_channel_open_session(_commandChannel);
            if (rc == SSH_OK) {
                _commandState = ExecState::Starting;
            } else if (rc != SSH_AGAIN) {
                finishCommand(SshTransport::tr("Failed to open remote command channel: %1")
                    .arg(QString::fromUtf8(ssh_get_error(_session))));
            }
        }
        if (_commandChannel && _commandState == ExecState::Starting) {
            const int rc = ssh_channel_request_exec(_commandChannel, _commandText.constData());
            if (rc == SSH_OK) {
                _commandState = ExecState::Running;
            } else if (rc != SSH_AGAIN) {
                finishCommand(SshTransport::tr("Failed to execute remote command: %1")
                    .arg(QString::fromUtf8(ssh_get_error(_session))));
            }
        }

        bool outputLimitExceeded = false;
        bool commandReadFailed = false;
        const auto drainCommandStream = [&](int stream, QByteArray& destination) {
            qsizetype readBytes = 0;
            QElapsedTimer readTimer;
            readTimer.start();
            while (readBytes < AuxiliaryReadBudgetBytes && readTimer.elapsed() < ReadBudgetMs
                   && _s.running.load(std::memory_order_acquire)) {
                char buffer[16 * 1024];
                const qsizetype remaining = MaxCommandOutputBytes - destination.size();
                const int count = ssh_channel_read_nonblocking(
                    _commandChannel, buffer, sizeof(buffer), stream);
                if (count == 0 || count == SSH_AGAIN || count == SSH_EOF)
                    break;
                if (count == SSH_ERROR) {
                    commandReadFailed = true;
                    break;
                }
                if (count > remaining) {
                    outputLimitExceeded = true;
                    break;
                }
                destination.append(buffer, count);
                readBytes += count;
            }
        };

        if (_commandChannel && _commandState == ExecState::Running) {
            drainCommandStream(0, _commandOutput);
            if (!outputLimitExceeded && !commandReadFailed)
                drainCommandStream(1, _commandErrorOutput);
            if ((ssh_channel_is_eof(_commandChannel)
                 || ssh_channel_is_closed(_commandChannel))
                && ssh_channel_poll(_commandChannel, 0) <= 0
                && ssh_channel_poll(_commandChannel, 1) <= 0) {
                _commandCompletion.observeOutputEnd();
            }
            if (ssh_channel_is_closed(_commandChannel)
                && ssh_channel_poll(_commandChannel, 0) <= 0
                && ssh_channel_poll(_commandChannel, 1) <= 0) {
                _commandCompletion.observeRemoteClose();
            }
        }

        const auto completionResult = _commandCompletion.result();
        if (!_commandChannel) {
            return;
        }
        if (commandReadFailed) {
            finishCommand(SshTransport::tr("Remote command read failed: %1")
                .arg(QString::fromUtf8(ssh_get_error(_session))));
        } else if (outputLimitExceeded) {
            finishCommand(SshTransport::tr("Remote command output exceeded its limit."));
        } else if (completionResult == SshCommandCompletion::Result::Exited) {
            const int exitStatus = *_commandCompletion.exitStatus();
            finishCommand(exitStatus == 0
                ? QString{}
                : SshTransport::tr("Remote command exited with status %1.").arg(exitStatus));
        } else if (completionResult == SshCommandCompletion::Result::MissingExitStatus) {
            finishCommand(SshTransport::tr("Remote command closed without an exit status."));
        } else if (_commandTimer.elapsed() >= CommandTimeoutMs) {
            finishCommand(SshTransport::tr("Remote command timed out."));
        }
    }

    void closeMonitor()
    {
        if (_monitorChannel) {
            (void)ssh_channel_send_eof(_monitorChannel);
            (void)ssh_channel_close(_monitorChannel);
            ssh_channel_free(_monitorChannel);
        }
        _monitorChannel = nullptr;
        _monitorState = ExecState::Closed;
        _monitorRequestId = 0;
        _monitorWrite.clear();
        _monitorStderr.clear();
        _monitorParser.reset();
    }

    void finishMonitorRequest(QByteArray payload, QString error)
    {
        const quint64 completedId = _monitorRequestId;
        bool deliver = false;
        {
            QMutexLocker lock(&_s.monitorMutex);
            if (_s.monitorEnabled
                && _s.monitorGeneration == _monitorGeneration
                && _s.monitorRequestId == completedId) {
                _s.monitorRequestId = 0;
                deliver = true;
            }
        }
        _monitorRequestId = 0;
        if (deliver && completedId != 0) {
            _s.emitResourceSampleFinished(completedId, std::move(payload),
                                          std::move(error), _generation);
        }
    }

    void failMonitor(const QString& error)
    {
        if (_monitorChannel)
            (void)ssh_channel_request_send_signal(_monitorChannel, "TERM");
        finishMonitorRequest({}, error);
        closeMonitor();
        _monitorFailureCount = (std::min)(_monitorFailureCount + 1, 6);
        const int shift = (std::min)(_monitorFailureCount - 1, 5);
        const int backoff = (std::min)(1000 * (1 << shift), MonitorMaxBackoffMs);
        _monitorNextRetryMs = _workerTimer.elapsed() + backoff;
    }

    void stepMonitorChannel()
    {
        bool monitorEnabled = false;
        quint64 requestedMonitorId = 0;
        bool requestedFileSystems = false;
        quint64 requestedGeneration = 0;
        {
            QMutexLocker lock(&_s.monitorMutex);
            monitorEnabled = _s.monitorEnabled;
            requestedMonitorId = _s.monitorRequestId;
            requestedFileSystems = _s.monitorIncludeFileSystems;
            requestedGeneration = _s.monitorGeneration;
        }
        _lastMonitorEnabled = monitorEnabled;

        if (!monitorEnabled || (_monitorChannel && requestedGeneration != _monitorGeneration))
            closeMonitor();

        if (monitorEnabled && !_monitorChannel
            && _workerTimer.elapsed() >= _monitorNextRetryMs) {
            _monitorChannel = ssh_channel_new(_session);
            if (!_monitorChannel) {
                _monitorGeneration = requestedGeneration;
                _monitorRequestId = requestedMonitorId;
                failMonitor(SshTransport::tr("Failed to create the resource monitor channel: %1")
                    .arg(QString::fromUtf8(ssh_get_error(_session))));
            } else {
                _monitorGeneration = requestedGeneration;
                _monitorState = ExecState::Opening;
                _monitorTimer.restart();
            }
        }

        if (_monitorChannel && _monitorState == ExecState::Opening) {
            const int rc = ssh_channel_open_session(_monitorChannel);
            if (rc == SSH_OK) {
                _monitorState = ExecState::Starting;
            } else if (rc != SSH_AGAIN) {
                _monitorRequestId = requestedMonitorId;
                failMonitor(SshTransport::tr("Failed to open the resource monitor channel: %1")
                    .arg(QString::fromUtf8(ssh_get_error(_session))));
            }
        }
        if (_monitorChannel && _monitorState == ExecState::Starting) {
            const QByteArray command = resourceMonitorCommand();
            const int rc = ssh_channel_request_exec(_monitorChannel, command.constData());
            if (rc == SSH_OK) {
                _monitorState = ExecState::Running;
                _monitorFailureCount = 0;
                _monitorNextRetryMs = 0;
            } else if (rc != SSH_AGAIN) {
                _monitorRequestId = requestedMonitorId;
                failMonitor(SshTransport::tr("Failed to start the resource monitor: %1")
                    .arg(QString::fromUtf8(ssh_get_error(_session))));
            }
        }
        if (_monitorChannel
            && (_monitorState == ExecState::Opening || _monitorState == ExecState::Starting)
            && _monitorTimer.elapsed() >= MonitorEstablishTimeoutMs) {
            _monitorRequestId = requestedMonitorId;
            failMonitor(SshTransport::tr("Resource monitor channel setup timed out."));
        }

        if (!_monitorChannel || _monitorState != ExecState::Running)
            return;

        if (_monitorRequestId == 0 && requestedMonitorId != 0
            && requestedGeneration == _monitorGeneration) {
            _monitorRequestId = requestedMonitorId;
            _monitorWrite = QByteArray::number(_monitorRequestId)
                + (requestedFileSystems ? " 1\n" : " 0\n");
            _monitorTimer.restart();
        }
        if (!_monitorWrite.isEmpty()) {
            const int n = ssh_channel_write(
                _monitorChannel, _monitorWrite.constData(),
                static_cast<uint32_t>(_monitorWrite.size()));
            if (n > 0) {
                _monitorWrite.remove(0, n);
                if (_monitorWrite.isEmpty())
                    _monitorTimer.restart();
            } else if (n != SSH_AGAIN) {
                failMonitor(SshTransport::tr("Failed to write a resource sample request: %1")
                    .arg(QString::fromUtf8(ssh_get_error(_session))));
                return;
            }
        }

        bool monitorReadFailed = false;
        for (int stream : {0, 1}) {
            qsizetype readBytes = 0;
            QElapsedTimer readTimer;
            readTimer.start();
            while (readBytes < AuxiliaryReadBudgetBytes && readTimer.elapsed() < ReadBudgetMs
                   && _s.running.load(std::memory_order_acquire)) {
                char buffer[16 * 1024];
                const int count = ssh_channel_read_nonblocking(
                    _monitorChannel, buffer, sizeof(buffer), stream);
                if (count == 0 || count == SSH_AGAIN || count == SSH_EOF)
                    break;
                if (count < 0) {
                    monitorReadFailed = true;
                    break;
                }
                readBytes += count;
                if (stream == 1) {
                    if (_monitorStderr.size() + count > MaxMonitorStderrBytes) {
                        monitorReadFailed = true;
                        break;
                    }
                    _monitorStderr.append(buffer, count);
                    continue;
                }

                auto parsed = _monitorParser.append(QByteArray(buffer, count));
                if (parsed.error != SshMonitorFrameParser::Error::None) {
                    failMonitor(monitorProtocolError(parsed.error));
                    break;
                }
                for (SshMonitorFrame& frame : parsed.frames) {
                    if (_monitorRequestId == 0 || frame.requestId != _monitorRequestId) {
                        failMonitor(SshTransport::tr("Resource monitor returned an unexpected frame."));
                        break;
                    }
                    finishMonitorRequest(std::move(frame.payload), {});
                    _monitorStderr.clear();
                }
                if (!_monitorChannel)
                    break;
            }
            if (!_monitorChannel || monitorReadFailed)
                break;
        }

        if (_monitorChannel && monitorReadFailed) {
            failMonitor(SshTransport::tr("Resource monitor output was invalid or exceeded its limit."));
        } else if (_monitorChannel && ssh_channel_is_eof(_monitorChannel)) {
            const QString details = QString::fromUtf8(_monitorStderr).trimmed();
            failMonitor(details.isEmpty()
                ? SshTransport::tr("Resource monitor channel closed unexpectedly.")
                : SshTransport::tr("Resource monitor failed: %1").arg(details));
        } else if (_monitorChannel && _monitorRequestId != 0
                   && _monitorWrite.isEmpty()
                   && _monitorTimer.elapsed() >= MonitorResponseTimeoutMs) {
            failMonitor(SshTransport::tr("Resource sample timed out."));
        }
    }

    void syncPtySizeAndKeepalive()
    {
        const auto [latestCols, latestRows] = unpackPendingSize(_s.pendingSize.load());
        if (latestCols > 0 && latestRows > 0
            && (latestCols != _appliedCols || latestRows != _appliedRows)) {
            // resize 必须发 window-change（RFC 4254 §6.7），不能重复 pty-req。
            const int resizeResult =
                ssh_channel_change_pty_size(_channel, latestCols, latestRows);
            if (resizeResult != SSH_OK && resizeResult != SSH_AGAIN) {
                reportError(SshTransport::tr("Failed to resize the remote PTY: %1")
                                .arg(QString::fromUtf8(ssh_get_error(_session))),
                            TransportErrorCategory::Protocol);
            }
            if (resizeResult == SSH_OK) {
                _appliedCols = latestCols;
                _appliedRows = latestRows;
            }
        }

        if (_s.keepAliveMs > 0 && _keepaliveTimer.elapsed() >= _s.keepAliveMs) {
            ssh_send_ignore(_session, "");
            _keepaliveTimer.restart();
        }
    }

    void computeNextPollTimeout(int& pollTimeoutMs)
    {
        if (_s.keepAliveMs > 0)
            clampDeadline(pollTimeoutMs, _s.keepAliveMs - _keepaliveTimer.elapsed());
        if (_commandChannel)
            clampDeadline(pollTimeoutMs, CommandTimeoutMs - _commandTimer.elapsed());
        if (_lastMonitorEnabled && !_monitorChannel)
            clampDeadline(pollTimeoutMs, _monitorNextRetryMs - _workerTimer.elapsed());
        if (_monitorChannel && _monitorState != ExecState::Running)
            clampDeadline(pollTimeoutMs, MonitorEstablishTimeoutMs - _monitorTimer.elapsed());
        if (_monitorChannel && _monitorRequestId != 0)
            clampDeadline(pollTimeoutMs, MonitorResponseTimeoutMs - _monitorTimer.elapsed());
        // libssh 中可能已有未消费字节，不能只等待下一次 socket 可读。
        if (!_s.readPaused.load(std::memory_order_acquire) && _s.inboundCapacity() > 0
            && ssh_channel_poll(_channel, 0) > 0) {
            clampDeadline(pollTimeoutMs, 0);
        }
        if (_commandChannel && (ssh_channel_poll(_commandChannel, 0) > 0
                                || ssh_channel_poll(_commandChannel, 1) > 0)) {
            clampDeadline(pollTimeoutMs, 0);
        }
        if (_monitorChannel && (ssh_channel_poll(_monitorChannel, 0) > 0
                                || ssh_channel_poll(_monitorChannel, 1) > 0)) {
            clampDeadline(pollTimeoutMs, 0);
        }
    }

    void teardown()
    {
        bool wasConnected = false;
        if (_enteredEventLoop) {
            QMutexLocker lock(&_s.lifecycleMutex);
            wasConnected = _s.activeGeneration.load(std::memory_order_acquire) == _generation
                && _s.connected.load(std::memory_order_acquire);
        }

        if (_commandChannel)
            finishCommand(SshTransport::tr("SSH connection closed before the command completed."));
        closeMonitor();

        if (_channel) {
            if (_enteredEventLoop)
                ssh_channel_send_eof(_channel);
            if (_channelOpened)
                ssh_channel_close(_channel);
            ssh_channel_free(_channel);
            _channel = nullptr;
        }
        if (_event) {
            if (_wakeupRegistered)
                ssh_event_remove_fd(_event, _s.wakeup->descriptor());
            ssh_event_free(_event);
            _event = nullptr;
        }
        if (_session) {
            if (_sessionConnected || ssh_is_connected(_session))
                ssh_disconnect(_session);
            ssh_free(_session);
            _session = nullptr;
        }

        if (wasConnected)
            _s.closeInboundForGeneration(_generation);
    }

    std::shared_ptr<WorkerState> _state;
    WorkerState& _s;
    quint64 _generation{0};

    ssh_session _session{nullptr};
    ssh_channel _channel{nullptr};
    ssh_event _event{nullptr};
    bool _sessionConnected{false};
    bool _channelOpened{false};
    bool _wakeupRegistered{false};
    bool _enteredEventLoop{false};

    QByteArray _user;
    QByteArray _term;
    QByteArray _knownHosts;
    int _appliedCols{80};
    int _appliedRows{24};
    QElapsedTimer _keepaliveTimer;
    QElapsedTimer _workerTimer;

    QByteArray _shellPendingWrite;
    qsizetype _shellWriteHead{0};

    ssh_channel _commandChannel{nullptr};
    ExecState _commandState{ExecState::Closed};
    QByteArray _commandText;
    quint64 _commandRequestId{0};
    QByteArray _commandOutput;
    QByteArray _commandErrorOutput;
    QElapsedTimer _commandTimer;
    SshCommandCompletion _commandCompletion;
    ssh_channel_callbacks_struct _commandCallbacks{};

    ssh_channel _monitorChannel{nullptr};
    ExecState _monitorState{ExecState::Closed};
    quint64 _monitorGeneration{0};
    quint64 _monitorRequestId{0};
    QByteArray _monitorWrite;
    QByteArray _monitorStderr;
    SshMonitorFrameParser _monitorParser;
    QElapsedTimer _monitorTimer;
    qint64 _monitorNextRetryMs{0};
    int _monitorFailureCount{0};
    bool _lastMonitorEnabled{false};
};

void SshTransport::workerMain(std::shared_ptr<WorkerState> state, quint64 generation)
{
    WorkerLoop loop(std::move(state), generation);
    loop.run();
}
