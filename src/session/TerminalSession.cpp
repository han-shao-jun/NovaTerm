/**
 * @file   TerminalSession.cpp
 * @brief  终端会话实现：状态机、传输信号路由与输入泵管理。
 *
 * attach() 建立 Transport 信号 → 会话状态迁移的路由；disconnected 处理
 * 需用 generation 区分迟到的旧世代信号。transition() 经 isLegalTransition()
 * 校验，非法迁移告警并拒绝。
 */
#include "TerminalSession.h"
#include "SessionTerminalController.h"
#include "transfer/SerialFileTransferController.h"
#include "transport/SerialTransport.h"

#include "SessionCommandCoordinator.h"
#include "SessionInputArbiter.h"
#include "SessionInputPump.h"
#include "InteractiveStreamFramer.h"
#include "ShellIntegration.h"
#include "core/terminal/TerminalCore.h"

#include <QDebug>

namespace {

/**
 * @brief 把传输层错误分类映射为会话层分类。
 *
 * 两个枚举语义基本一一对应；Resolve 归入 Connection（会话层不区分解析与
 * 建连），Overload 归入 InputOverload，Unknown 保守落到 Io。
 */
SessionErrorCategory toSessionCategory(TransportErrorCategory category)
{
    switch (category) {
    case TransportErrorCategory::Configuration:
        return SessionErrorCategory::Configuration;
    case TransportErrorCategory::Resolve:
    case TransportErrorCategory::Connection:
        return SessionErrorCategory::Connection;
    case TransportErrorCategory::Authentication:
        return SessionErrorCategory::Authentication;
    case TransportErrorCategory::HostKey:
        return SessionErrorCategory::HostKey;
    case TransportErrorCategory::Permission:
        return SessionErrorCategory::Permission;
    case TransportErrorCategory::Protocol:
        return SessionErrorCategory::Protocol;
    case TransportErrorCategory::Overload:
        return SessionErrorCategory::InputOverload;
    case TransportErrorCategory::Io:
    case TransportErrorCategory::Unknown:
        break;
    }
    return SessionErrorCategory::Io;
}

bool isReconnectInput(const QByteArray& data)
{
    // Enter 在普通模式下通常编码为 CR；兼容 LF/CRLF，避免不同键盘映射
    // 或粘贴单个换行时无法触发重连。
    return data == QByteArrayLiteral("\r") || data == QByteArrayLiteral("\n")
        || data == QByteArrayLiteral("\r\n");
}

bool isLegalTransition(SessionState from, SessionState to)
{
    switch (from) {
    case SessionState::Created:
        return to == SessionState::Connecting || to == SessionState::Closing;
    case SessionState::Connecting:
        return to == SessionState::Running || to == SessionState::Failed
            || to == SessionState::Closing;
    case SessionState::Running:
        return to == SessionState::Reconnecting || to == SessionState::Failed
            || to == SessionState::Closing;
    case SessionState::Reconnecting:
        return to == SessionState::Running || to == SessionState::Failed
            || to == SessionState::Closing;
    case SessionState::Failed:
        return to == SessionState::Reconnecting || to == SessionState::Closing;
    case SessionState::Closing:
        return to == SessionState::Closed;
    case SessionState::Closed:
        return false;
    }
    return false;
}

} // namespace

TerminalSession::TerminalSession(TerminalCore* core, QObject* parent)
    : QObject(parent)
    , _inputArbiter(std::make_unique<SessionInputArbiter>(this))
    , _streamFramer(std::make_unique<InteractiveStreamFramer>())
    , _commandCoordinator(std::make_unique<SessionCommandCoordinator>(
          _inputArbiter.get(), this))
    , _interactiveProfile(ShellIntegration::profileFor(_config))
    , _core(core)
{
    if (_core) {
        connect(_core, &TerminalCore::clearCompleted, this, &TerminalSession::terminalClearCompleted);
        connect(_core, &TerminalCore::cacheInvalidated, this, &TerminalSession::terminalCacheInvalidated);
        connect(_core, &TerminalCore::titleChanged,
                this, &TerminalSession::titleChanged);
        connect(_core, &TerminalCore::damage,
                this, [this] { emit activityChanged(); });
    }
}

TerminalSession::TerminalSession(RuntimeConfig config, QObject* parent)
    : QObject(parent)
    , _inputArbiter(std::make_unique<SessionInputArbiter>(this))
    , _streamFramer(std::make_unique<InteractiveStreamFramer>())
    , _commandCoordinator(std::make_unique<SessionCommandCoordinator>(
          _inputArbiter.get(), this))
    , _config(std::move(config))
    , _interactiveProfile(ShellIntegration::profileFor(_config))
    , _ownedCore(std::make_unique<TerminalCore>(80, 24))
    , _core(_ownedCore.get())
{
    connect(_core, &TerminalCore::clearCompleted, this, &TerminalSession::terminalClearCompleted);
    connect(_core, &TerminalCore::cacheInvalidated, this, &TerminalSession::terminalCacheInvalidated);
    connect(_core, &TerminalCore::titleChanged,
            this, &TerminalSession::titleChanged);
    connect(_core, &TerminalCore::damage,
            this, [this] { emit activityChanged(); });
}

TerminalSession::~TerminalSession()
{
    if (_terminalController) _terminalController->onChanged = {};
    _terminalController.reset();
    if (_state != SessionState::Closed)
        close(CloseMode::Abort);
    clearAttachment(false);
}

bool TerminalSession::requestTerminalClear(quint64 operation, bool all, quint64 expectedGeneration,
    std::shared_ptr<std::atomic_bool> cancelled)
{
    return _core && _state == SessionState::Running && !_inputArbiter->hasTransferLease()
        && _core->requestClear(operation, all, expectedGeneration, std::move(cancelled));
}

void TerminalSession::attach(ITransport* transport, Ownership ownership)
{
    attach(transport, ownership, _config.transportKind);
}

void TerminalSession::attach(ITransport* transport, Ownership ownership,
                             TransportKind transportKind)
{
    auto config = _config;
    // 类型简写入口没有提供新端点的环境/提示符配置；跨类型换绑不能继承
    // 旧端点规则。显式 RuntimeConfig 入口仍完整使用调用方的新快照。
    if (config.transportKind != transportKind) config.transport.clear();
    config.transportKind = transportKind;
    attach(transport, ownership, std::move(config));
}

void TerminalSession::attach(ITransport* transport, Ownership ownership,
                             RuntimeConfig config)
{
    if (_transport == transport)
        return;
    clearAttachment(true);
    if (!transport || !_core)
        return;

    _transport = transport;
    _ownership = ownership;
    if (_config.transportKind != config.transportKind || _config.transport != config.transport)
        _interactiveProfile = ShellIntegration::profileFor(config);
    _config = std::move(config);
    const auto profile = _interactiveProfile.value_or(InteractiveCommandProfile{});
    _streamFramer->configure(profile);
    _commandCoordinator->configure(profile);
    _inputArbiter->bind(transport, _statistics.generation);
    _streamFramer->reset();
    _commandCoordinator->reset();
    _manualDisconnect = false;
    _reconnectTimer.setSingleShot(true);
    QObject::disconnect(&_reconnectTimer, nullptr, this, nullptr);
    connect(&_reconnectTimer, &QChronoTimer::timeout, this, [this] {
        if (_state == SessionState::Failed && !_manualDisconnect && canReconnect())
            static_cast<void>(beginReconnect(true));
    });
    if (ownership == Ownership::Adopt)
        transport->setParent(this);

    startPump();

    _coreOutputConnection = connect(
        _core, &TerminalCore::routedOutputData, this,
        [this, transport](const QByteArray& data, bool userInput) {
            if (!_acceptsUserInput || _transport != transport)
                return;

            // 断连期间普通按键不应泄漏到旧链路；仅拦截 Enter，并按当前
            // 会话类型执行本地 Shell 重启或远端传输重连。
            if (_state == SessionState::Failed) {
                if (isReconnectInput(data) && canReconnect())
                    static_cast<void>(reconnect());
                return;
            }
            if (!transport->isConnected())
                return;
            if (_inputArbiter->submitTerminalOutput(data, userInput))
                _statistics.bytesSent += static_cast<quint64>(data.size());
        });

    connectTransportSignals(transport, _statistics.generation);
}

SessionTerminalController* TerminalSession::terminalController()
{
    if (!_terminalController) {
        const auto& profile = _interactiveProfile;
        const bool integrated = profile && profile->shellIntegration && !profile->allowUnverifiedPrompt;
        QByteArray ending = "\r";
        const auto configured = _config.transport.value(QStringLiteral("interactiveLineEnding")).toString();
        if (configured == "lf") ending = "\n";
        if (configured == "crlf") ending = "\r\n";
        _terminalController = std::make_unique<SessionTerminalController>(_core, _inputArbiter.get(),
            _commandCoordinator.get(), _streamFramer.get(), _statistics.generation, integrated, ending, this);
        _terminalController->onChanged = [this] { emit terminalControlChanged(); emit activityChanged(); };
    }
    return _terminalController.get();
}

void TerminalSession::rewireTransportSignals()
{
    _terminalController.reset();
    if (!_transport)
        return;
    _inputArbiter->bind(_transport.data(), _statistics.generation);
    _streamFramer->reset();
    _commandCoordinator->reset();
    for (const auto& connection : std::as_const(_transportConnections))
        QObject::disconnect(connection);
    _transportConnections.clear();
    _transportConnections.reserve(6);
    connectTransportSignals(_transport.data(), _statistics.generation);
}

void TerminalSession::connectTransportSignals(ITransport* transport,
                                              quint64 generation)
{
    // 每个处理器同时校验 transport 指针与 generation：前者拦截 attach 换绑，
    // 后者拦截同一 transport 上一世代排队投递的迟到信号——SSH/Serial/Telnet
    // 重连复用同一 transport 对象，仅靠指针比较无法区分世代。
    const auto stale = [this, transport, generation]() {
        return _transport != transport || generation != _statistics.generation;
    };

    _transportConnections.append(connect(
        transport, &ITransport::readyRead, this,
        [this, stale](const QByteArray& bytes) {
            if (stale())
                return;
            _statistics.bytesReceived += static_cast<quint64>(bytes.size());
        }));
    _transportConnections.append(connect(
        transport, &ITransport::connected, this, [this, transport, stale] {
            if (stale())
                return;
            _statistics.connectedAt = QDateTime::currentDateTimeUtc();
            transition(SessionState::Running);
            emit connected(transport);
            if (_automaticReconnectAttempt) {
                _automaticReconnectAttempt = false;
                emit automaticReconnectSucceeded();
            }
        }));
    _transportConnections.append(connect(
        transport, &ITransport::warningOccurred, this,
        [this, transport, stale](const QString& warning) {
            if (!stale())
                emit warningOccurred(transport, warning);
        }));
    // 结构化错误只做分类补充，不自行上报，避免与随后的 errorOccurred 重复
    // 产生两条 sessionError。约定见 ITransport.h。
    _transportConnections.append(connect(
        transport, &ITransport::transportError, this,
        [this, stale](const TransportError& error) {
            if (stale())
                return;
            _pendingTransportError = error;
        }));
    _transportConnections.append(connect(
        transport, &ITransport::errorOccurred, this,
        [this, transport, stale](const QString& message) {
            if (stale())
                return;
            // 有匹配的结构化错误时用其分类与可重试标志，否则回落到 Io。
            SessionErrorCategory category = SessionErrorCategory::Io;
            bool retryable = true;
            int code = 0;
            if (_pendingTransportError
                && _pendingTransportError->message == message) {
                category = toSessionCategory(_pendingTransportError->category);
                retryable = _pendingTransportError->retryable;
                code = _pendingTransportError->code;
            }
            _pendingTransportError.reset();
            reportError(category, message, retryable, code);
            // 建连阶段没有已建立链路可继续使用。部分后端只上报 errorOccurred
            // 而不会再发 disconnected，因此必须在这里结束 Connecting 状态。
            if ((_state == SessionState::Connecting
                 || _state == SessionState::Reconnecting)
                && !transport->isConnected()) {
                stopPump();
                transition(SessionState::Failed);
            }
            emit errorOccurred(transport, message);
        }));
    _transportConnections.append(connect(
        transport, &ITransport::exited, this,
        [this, transport, stale](quint32 exitCode, TransportExitReason reason) {
            if (!stale())
                emit exited(transport, exitCode, reason);
        }));
    _transportConnections.append(connect(
        transport, &ITransport::disconnected, this, [this, transport, stale] {
            if (stale())
                return;
            // 两道守卫覆盖不同的迟到场景，缺一不可：
            //  · stale() 拦截"发出时属于旧世代、投递时接线已重建"的信号；
            //  · 下面这条拦截跨线程投递——SshTransport/LocalShellTransport 用
            //    invokeMethod(QueuedConnection) 把 emit 本身推迟到 GUI 线程，
            //    emit 发生在重接线之后，generation 已是新值，仅靠 stale()
            //    无法识别；此时"transport 已连上"即证明这是上一世代的残留。
            // 彻底的解法需要把 generation 写进 ITransport 的信号契约，属于
            // 步骤 5 的接口变更，不在本次范围内。
            if (_state != SessionState::Closing && transport->isConnected())
                return;
            stopPump();
            if (_state == SessionState::Closing) {
                QObject::disconnect(_coreOutputConnection);
                _coreOutputConnection = {};
                _transport = nullptr;
                transition(SessionState::Closed);
                if (_ownership == Ownership::Adopt)
                    transport->deleteLater();
            } else if (_state != SessionState::Closed) {
                // 主动断开期间暂禁输入；完成后恢复 Failed 状态的 Enter
                // 重连入口，普通输入仍由状态与 isConnected() 检查拦截。
                _acceptsUserInput = true;
                transition(SessionState::Failed);
                // 排队执行，让其他接收者先处理完本次断开；执行前请求可能已被取消。
                if (_restartAfterClose) {
                    const quint64 failedGeneration = _statistics.generation;
                    QMetaObject::invokeMethod(this, [this, failedGeneration] {
                        if (_restartAfterClose && _state == SessionState::Failed
                            && _statistics.generation == failedGeneration) {
                            static_cast<void>(restartLocalShell());
                        }
                    }, Qt::QueuedConnection);
                }
            }
            emit disconnected(transport);
        }));
    // 对象销毁与世代无关（同一 transport 只会销毁一次），只校验指针。
    _transportConnections.append(connect(
        transport, &QObject::destroyed, this, [this, transport] {
            if (_transport != transport)
                return;
            _restartAfterClose = false;
            stopPump();
            _transport = nullptr;
            if (_state == SessionState::Closing)
                transition(SessionState::Closed);
            else if (_state != SessionState::Closed)
                transition(SessionState::Failed);
            emit disconnected(nullptr);
        }));
}

bool TerminalSession::resetForReuse()
{
    if (_state != SessionState::Closed || _transport)
        return false;
    if (_core && !_core->resetForConnection())
        return false;
    _sessionId = QUuid::createUuid();
    _contextProvider.reset();
    _state = SessionState::Created;
    _statistics = {};
    _acceptsUserInput = true;
    _restartAfterClose = false;
    emit stateChanged(_state);
    return true;
}

void TerminalSession::detach()
{
    close(CloseMode::Graceful);
}

bool TerminalSession::start()
{
    if (!_transport || (_state != SessionState::Created
                        && _state != SessionState::Failed)) {
        return false;
    }
    _restartAfterClose = false;
    if (_statistics.generation > 0 && _core && !_core->resetForConnection())
        return false;
    _acceptsUserInput = true;
    startPump();
    if (_state == SessionState::Created)
        transition(SessionState::Connecting);
    else
        transition(SessionState::Reconnecting);
    ++_statistics.generation;
    rewireTransportSignals();
    if (_transport->connectAsync())
        return true;
    stopPump();
    reportError(SessionErrorCategory::Connection, _transport->errorString(), true);
    transition(SessionState::Failed);
    return false;
}

void TerminalSession::close(CloseMode mode)
{
    Q_UNUSED(mode);
    if (_state == SessionState::Closed || _state == SessionState::Closing)
        return;
    _restartAfterClose = false;
    _acceptsUserInput = false;
    transition(SessionState::Closing);
    stopPump();
    if (!_transport) {
        transition(SessionState::Closed);
        return;
    }
    ITransport* current = _transport.data();
    current->setReadPaused(true);
    current->disconnect();
    if (!current->hasPendingDisconnect() && _transport == current) {
        clearAttachment(false);
        transition(SessionState::Closed);
        emit disconnected(current);
        if (_ownership == Ownership::Adopt)
            current->deleteLater();
    }
}

bool TerminalSession::hasPendingAutomaticReconnect() const
{
    return _reconnectTimer.isActive();
}

bool TerminalSession::disconnectForReconnect()
{
    if (!_transport || _state != SessionState::Running
        || !_transport->isConnected() || !canReconnect()) {
        return false;
    }

    // disconnected 信号会停止输入泵并把状态推进到 Failed；保留 Transport，
    // 使按钮或 Enter 能继续走既有 reconnect() 路径。
    _manualDisconnect = true;
    ++_manualConnectionGeneration;
    _reconnectTimer.stop();
    _acceptsUserInput = false;
    _transport->disconnect();
    return true;
}

bool TerminalSession::reconnect()
{
    _manualDisconnect = false;
    if (!canReconnect())
        return false;

    ++_manualConnectionGeneration;

    if (_transport->isConnected())
        _transport->disconnect();
    if (!_transport)
        return false;

    // 本地 Shell 必须走 start() 重新创建 PTY/子进程；SSH、串口和
    // Telnet 则复用当前 transport 重新打开远端链路。Custom 仅在声明
    // Reconnect 能力时走通用入口，避免对未知后端作不安全假设。
    switch (_config.transportKind) {
    case TransportKind::LocalShell:
        // 本地进程的关闭是异步的；旧进程退出后才能安全复用原配置启动
        // 下一代进程，此前先记下请求，由 disconnected 处理器完成重启。
        if (_transport->hasPendingDisconnect()) {
            _restartAfterClose = true;
            return true;
        }
        return _state == SessionState::Failed && restartLocalShell();
    case TransportKind::Ssh:
    case TransportKind::Serial:
    case TransportKind::Telnet:
    case TransportKind::Custom:
        return beginReconnect();
    }
    return false;
}

bool TerminalSession::restartLocalShell()
{
    _restartAfterClose = false;
    ++_statistics.reconnectCount;
    return start();
}

bool TerminalSession::canReconnect() const noexcept
{
    if (!_transport || (_state != SessionState::Running
                        && _state != SessionState::Failed)) {
        return false;
    }
    if (!_transport->capabilities().testFlag(TransportCapability::Reconnect))
        return false;

    switch (_config.transportKind) {
    case TransportKind::LocalShell:
    case TransportKind::Ssh:
    case TransportKind::Serial:
    case TransportKind::Telnet:
    case TransportKind::Custom:
        return true;
    }
    return false;
}

bool TerminalSession::beginReconnect(bool automatic)
{
    if (!_transport)
        return false;
    stopPump();
    // 命令的 byte barrier 保证旧字节先解析、新字节在重置后解析。
    if (_core && !_core->resetForConnection())
        return false;
    if (!transition(SessionState::Reconnecting))
        return false;

    ++_statistics.reconnectCount;
    _automaticReconnectAttempt = automatic;
    ++_statistics.generation;
    rewireTransportSignals();
    _acceptsUserInput = true;
    startPump();
    if (automatic)
        emit automaticReconnectAttemptStarted();
    if (_transport->connectAsync())
        return true;

    const QString message = _transport->errorString();
    stopPump();
    reportError(SessionErrorCategory::Connection, message, true);
    transition(SessionState::Failed);
    return false;
}

void TerminalSession::write(const QByteArray& data)
{
    if (_acceptsUserInput && _transport && _transport->isConnected()) {
        _statistics.bytesSent += static_cast<quint64>(data.size());
        _inputArbiter->submitUserInput(data);
    }
}

void TerminalSession::resize(int columns, int rows)
{
    if (_transport)
        _transport->resizeTerminal(columns, rows);
}

bool TerminalSession::transition(SessionState next)
{
    if (_state == next)
        return true;
    if (!isLegalTransition(_state, next)) {
        qWarning() << "Illegal session state transition" << static_cast<int>(_state)
                   << "->" << static_cast<int>(next) << _sessionId;
        return false;
    }
    _state = next;
    _reconnectTimer.stop();
    const int seconds = _config.transport.value(
        QStringLiteral("reconnectSeconds"), 0).toInt();
    if (next == SessionState::Failed && !_manualDisconnect
        && _config.transportKind == TransportKind::Serial
        && seconds > 0 && canReconnect()) {
        _reconnectTimer.setInterval(std::chrono::seconds(seconds));
        _reconnectTimer.start();
    }
    emit stateChanged(_state);
    return true;
}

void TerminalSession::stopPump()
{
    // 先暂停唯一入口，abort 的 inactive/恢复通知不能重新 drain 旧串口二进制。
    if (_inputPump) {
        emit receiveStreamClosed(_statistics.generation);
        _inputPump->stop();
    }
    if (_fileTransfer) _fileTransfer->abort(tr("Serial connection changed."));
    if (!_inputPump)
        return;
    delete _inputPump;
    _inputPump = nullptr;
}

void TerminalSession::startPump()
{
    if (_inputPump || !_transport || !_core)
        return;
    _inputPump = new SessionInputPump(_transport, _core,
                                      _streamFramer.get(), this);
    connect(_inputPump, &SessionInputPump::receiveObserved, this,
        [this](const QByteArray& bytes) { emit receiveObserved(_statistics.generation, bytes); });
    connect(_inputPump, &SessionInputPump::fileTransferOmitted, this,
        [this](quint64 bytes) { emit receiveOmitted(_statistics.generation, bytes); });
    connect(_inputPump, &SessionInputPump::fileTransferBoundary, this,
        [this](bool active) { emit receiveBoundary(_statistics.generation,
            active ? QStringLiteral("file_transfer_begin") : QStringLiteral("file_transfer_end")); });
    _inputPump->setFileTransferConsumer([this](const QByteArray& bytes) {
        if (!_fileTransfer || !_fileTransfer->isActive()) return false;
        _fileTransfer->acceptBytes(bytes);
        return true;
    });
    connect(_inputPump, &SessionInputPump::overload, this,
            [this](const QString& reason) {
        reportError(SessionErrorCategory::InputOverload, reason);
        if (_state == SessionState::Running)
            transition(SessionState::Failed);
    });
    connect(_inputPump, &SessionInputPump::interactiveEvent,
            _commandCoordinator.get(),
            &SessionCommandCoordinator::handleInteractiveEvent);
    connect(_inputPump, &SessionInputPump::interactiveEvent, this,
            [this](const InteractiveStreamEvent& event) {
        if (event.kind == InteractiveStreamEventKind::ShellReset
            || event.kind == InteractiveStreamEventKind::FramingError)
        {
            emit receiveBoundary(_statistics.generation, QStringLiteral("environment_invalidated"));
        }
        if (_terminalController) _terminalController->handleEvent(event);
    });
    connect(_inputPump, &SessionInputPump::interactiveBytes, this,
            [this](const QByteArray& bytes) {
        if (_terminalController) _terminalController->bytes(bytes);
    });
    connect(_inputPump, &SessionInputPump::interactiveBytes,
            _commandCoordinator.get(),
            &SessionCommandCoordinator::handleInteractiveBytes);
    _inputPump->start();
}

void TerminalSession::clearAttachment(bool requestDisconnect)
{
    _terminalController.reset();
    _automaticReconnectAttempt = false;
    _restartAfterClose = false;
    _reconnectTimer.stop();
    ITransport* current = _transport.data();
    stopPump();
    QObject::disconnect(_coreOutputConnection);
    _coreOutputConnection = {};
    for (const auto& connection : std::as_const(_transportConnections))
        QObject::disconnect(connection);
    _transportConnections.clear();
    _pendingTransportError.reset();
    _inputArbiter->bind(nullptr, _statistics.generation);
    _streamFramer->reset();
    _commandCoordinator->reset();
    _fileTransfer.reset();
    _fileTransferLeaseId = 0;
    _fileTransferSessionGeneration = _fileTransferIoGeneration = 0;
    _transport = nullptr;
    if (!current)
        return;
    if (requestDisconnect)
        current->disconnect();
    if (_ownership == Ownership::Adopt)
        current->deleteLater();
}

void TerminalSession::reportError(SessionErrorCategory category,
                                  const QString& message, bool retryable,
                                  int code)
{
    emit sessionError(SessionError{category, code, message, retryable});
}

bool TerminalSession::canTransferFiles() const
{
    const auto* serial = qobject_cast<SerialTransport*>(_transport.data());
    return serial && serial->config().dataBits == QSerialPort::Data8
        && _state == SessionState::Running && serial->isConnected();
}
SerialFileTransferController* TerminalSession::serialFileTransfer()
{
    const QPointer<SerialTransport> serial = qobject_cast<SerialTransport*>(_transport.data());
    if (!serial) return nullptr;
    if (_fileTransfer) return _fileTransfer.get();
    const auto originalConnection = [this, serial] {
        return serial && _transport == serial && _fileTransferLeaseId
            && _statistics.generation == _fileTransferSessionGeneration
            && serial->ioStatistics().generation == _fileTransferIoGeneration;
    };
    SerialFileTransferController::Channel channel;
    channel.connected = [this, serial, originalConnection] {
        return serial && _transport == serial && _state == SessionState::Running
            && serial->isConnected() && (!_fileTransferLeaseId || originalConnection());
    };
    channel.reserve = [this, serial](quint64 transferId) {
        if (!canTransferFiles() || _transport != serial) return false;
        const auto sessionGeneration = _statistics.generation;
        const auto ioGeneration = serial->ioStatistics().generation;
        const auto writer = [this, serial, sessionGeneration, ioGeneration](QByteArrayView bytes) -> qint64 {
            return serial && _transport == serial && _statistics.generation == sessionGeneration
                ? serial->tryWriteBounded(bytes, 16 * 1024, ioGeneration) : -1;
        };
        if (!_inputArbiter->acquireTransferLease(transferId, sessionGeneration, writer))
            return false;
        _fileTransferSessionGeneration = sessionGeneration;
        _fileTransferIoGeneration = ioGeneration;
        _fileTransferLeaseId = transferId;
        return true;
    };
    channel.activate = [this, originalConnection] {
        if ((!originalConnection() || !_inputArbiter->activateTransferLease(_fileTransferLeaseId)) && _fileTransfer)
            _fileTransfer->abort(tr("Serial connection changed."));
    };
    channel.release = [this] {
        _inputArbiter->releaseTransferLease(_fileTransferLeaseId);
        _fileTransferLeaseId = 0;
        _fileTransferSessionGeneration = _fileTransferIoGeneration = 0;
    };
    channel.write = [this, originalConnection](QByteArrayView bytes) -> qint64 {
        if (!originalConnection()) return -1;
        const auto accepted = _inputArbiter->submitTransferInput(_fileTransferLeaseId, bytes);
        if (accepted > 0) _statistics.bytesSent += static_cast<quint64>(accepted);
        return accepted;
    };
    channel.pendingWriteBytes = [this, serial, originalConnection] {
        return originalConnection() ? serial->pendingWriteBytes(_fileTransferIoGeneration) : -1;
    };
    channel.clearWrites = [this, serial, originalConnection] {
        return originalConnection() && serial->clearPendingOutput(_fileTransferIoGeneration);
    };
    channel.coreIdle = [this] {
        return _core && _inputPump && _inputPump->statistics().pendingBytes == 0
            && _core->waitForIdle(0);
    };
    channel.baudRate = serial->config().baudRate;
    channel.eightDataBits = serial->config().dataBits == QSerialPort::Data8;
    channel.softwareFlowControl = serial->config().flowControl == QSerialPort::SoftwareControl;
    _fileTransfer = std::make_unique<SerialFileTransferController>(std::move(channel), this);
    auto* controller = _fileTransfer.get();
    connect(controller, &SerialFileTransferController::activeChanged, this, [this](bool active) {
        if (_inputPump) _inputPump->setFileTransferMode(active);
    });
    connect(controller, &SerialFileTransferController::readPauseChanged, this, [this](bool paused) {
        if (_inputPump) _inputPump->setFileTransferReadPaused(paused);
    });
    connect(controller, &SerialFileTransferController::visibleRemainder, this,
            [this](const QByteArray& bytes) {
        if (_inputPump) _inputPump->forwardFramerRemainder(bytes);
    });
    connect(controller, &SerialFileTransferController::disconnectRequired, this, [this, originalConnection] {
        if (originalConnection() && _state == SessionState::Running && _transport->isConnected())
            static_cast<void>(disconnectForReconnect());
    });
    connect(serial, &ITransport::bytesWritten, controller,
            [controller](qint64) { controller->notifyWritable(); });
    connect(serial, &ITransport::errorOccurred, controller,
            [this, controller, serial, originalConnection](const QString& message) {
        if (!controller->isActive()) return;
        if (!originalConnection()) { controller->abort(message); return; }
        // 已开始的协议 I/O 错误必须先停读/断开，不能把残留数据交回 VT。
        if (_state == SessionState::Running && _transport == serial && serial
            && serial->isConnected())
            static_cast<void>(disconnectForReconnect());
        else {
            if (_inputPump) _inputPump->stop();
            controller->abort(message);
        }
    });
    return controller;
}
