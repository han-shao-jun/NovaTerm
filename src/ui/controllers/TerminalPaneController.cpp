#include "TerminalPaneController.h"

#include "PromptService.h"
#include "core/terminal/TerminalCore.h"
#include "service/ConfigManager.h"
#include "session/SessionDirectory.h"
#include "session/SerialHighlightRules.h"
#include "session/TerminalSession.h"
#include "session/transfer/SerialFileTransferController.h"
#include "transport/LocalShellTransport.h"
#include "transport/SshTransport.h"
#include "ui/terminal/TerminalItem.h"

#include <utility>

namespace NovaTerm::Ui {

TerminalPaneController::TerminalPaneController(
    QObject* parent,
    PromptService* promptService,
    SessionDirectory* directory,
    std::shared_ptr<NovaTerm::HistoryCompressionService> history)
    : QObject(parent)
    , _promptService(promptService)
    , _directory(directory)
    , _historyRuntime(std::move(history))
    , _ownsSession(true)
{
    RuntimeConfig config;
    _session = new TerminalSession(std::move(config), this);
    applyHistoryPolicy(ConfigManager::get<bool>(
        QStringLiteral("terminal.historyCompression.enabled"), false));
    initCommon();
}

TerminalPaneController::TerminalPaneController(
    TerminalSession* borrowedSession,
    QObject* parent,
    PromptService* promptService,
    SessionDirectory* directory)
    : QObject(parent)
    , _promptService(promptService)
    , _directory(directory)
    , _session(borrowedSession)
    , _ownsSession(false)
{
    initCommon();
}

TerminalPaneController::~TerminalPaneController()
{
    unbindView();
    if (_promptService)
        _promptService->cancelForPane(_paneId);
    if (_hostKeyConn)
        disconnect(_hostKeyConn);

    if (_ownsSession && _session) {
        if (_directory)
            _directory->remove(_session.data());
        if (!_closed) {
            _closed = true;
            _session->close(CloseMode::Graceful);
        }
    }
}

void TerminalPaneController::initCommon()
{
    _resizeDebounce = new QTimer(this);
    _resizeDebounce->setSingleShot(true);
    _resizeDebounce->setInterval(40);
    connect(_resizeDebounce, &QTimer::timeout, this, &TerminalPaneController::flushPendingResize);

    connectSessionSignals();
    if (_session && _session->core()) {
        _session->core()->setClipboardQueryAnswerEnabled(
            ConfigManager::get<bool>(QStringLiteral("terminal.osc52ClipboardRead"), false));
        connect(&ConfigManager::instance(), &ConfigManager::configChanged, this,
                [this](const QString& path) {
            if (path == QStringLiteral("terminal.osc52ClipboardRead") && _session && _session->core()) {
                _session->core()->setClipboardQueryAnswerEnabled(
                    ConfigManager::get<bool>(QStringLiteral("terminal.osc52ClipboardRead"), false));
            }
        });
    }
    if (_ownsSession && _directory && _session)
        _directory->add(_session.data());
}

void TerminalPaneController::applyHistoryPolicy(bool enabled)
{
    if (!_historyRuntime || !_session || !_session->core())
        return;
    NovaTerm::HistoryCompressionPolicy policy;
    policy.enabled = enabled;
    static_cast<void>(_session->core()->configureHistory(_historyRuntime, policy));
}

void TerminalPaneController::connectSessionSignals()
{
    if (!_session)
        return;

    connect(_session, &TerminalSession::stateChanged, this, [this](SessionState /*state*/) {
        emit sessionStateChanged();
    });
    connect(_session, &TerminalSession::titleChanged, this, [this](const QString& title) {
        if (title.startsWith(QStringLiteral("NOVATERM_CWD_"))) {
            if (!_cwdMarker.isEmpty() && title.startsWith(_cwdMarker))
                finishDirectoryRequest(title.mid(_cwdMarker.size()));
            return;
        }
        if (!_customTitleLocked && !title.isEmpty() && _title != title) {
            _title = title;
            emit titleChanged();
        }
    });
    connect(_session, &TerminalSession::errorOccurred, this,
            [this](ITransport* /*transport*/, const QString& error) {
                if (_lastError != error) {
                    _lastError = error;
                    emit lastErrorChanged();
                }
            });
    connect(_session, &TerminalSession::connected, this, [this](ITransport* /*transport*/) {
        if (!_lastError.isEmpty()) {
            _lastError.clear();
            emit lastErrorChanged();
        }
        emit sessionStateChanged();
    });
    connect(_session, &TerminalSession::disconnected, this, [this](ITransport* transport) {
        if (_cwdTransport == transport)
            _cwdMarker.clear();
        emit sessionStateChanged();
    });
    connect(_session, &TerminalSession::exited, this,
            [this](ITransport* /*transport*/, quint32 /*exitCode*/, TransportExitReason /*reason*/) {
                emit shellFinished();
            });
}

TerminalSession* TerminalPaneController::session() const
{
    return _session.data();
}

TerminalCore* TerminalPaneController::core() const
{
    return _session ? _session->core() : nullptr;
}

ITransport* TerminalPaneController::transport() const
{
    return _session ? _session->transport() : nullptr;
}

TerminalItem* TerminalPaneController::boundView() const
{
    return _boundView.data();
}

SessionState TerminalPaneController::sessionState() const
{
    return _session ? _session->state() : SessionState::Closed;
}

bool TerminalPaneController::canReconnect() const
{
    return _session && _session->canReconnect();
}

bool TerminalPaneController::canTransferFiles() const
{
    return _session && _session->canTransferFiles();
}

bool TerminalPaneController::isConnected() const
{
    return _session && _session->transport() && _session->transport()->isConnected();
}

bool TerminalPaneController::isConnecting() const
{
    if (isConnected())
        return false;
    const SessionState state = sessionState();
    return state == SessionState::Connecting || state == SessionState::Reconnecting;
}

bool TerminalPaneController::isFileTransferInputBlocked() const
{
    if (!_session)
        return false;
    auto* ft = _session->serialFileTransfer();
    return ft && ft->isActive();
}

void TerminalPaneController::setDisplayTitle(const QString& title, bool lockCustomTitle)
{
    _customTitleLocked = lockCustomTitle;
    if (_sessionLabel != title) {
        _sessionLabel = title;
        if (_directory && _session)
            _directory->setDisplayTitle(_session.data(), title);
    }
    if (_title == title)
        return;
    _title = title;
    emit titleChanged();
}

void TerminalPaneController::applyAppearance(const TerminalColorScheme& scheme, const QFont& font)
{
    _scheme = scheme;
    _font = font;
    _hasCustomFont = true;
    if (_boundView) {
        _boundView->setColorScheme(_scheme);
        _boundView->setFont(_font);
    }
}

void TerminalPaneController::syncHighlightRules()
{
    if (!_boundView)
        return;
    if (_session && _session->runtimeConfig().transportKind == TransportKind::Serial) {
        static const auto rules = NovaTerm::serialLogHighlightRules();
        _boundView->_highlightRules = &rules;
    } else {
        _boundView->_highlightRules = nullptr;
    }
    _boundView->update();
}

void TerminalPaneController::bindView(TerminalItem* item)
{
    if (_boundView == item)
        return;
    unbindView();
    if (item && item->_paneOwner)
        item->_paneOwner->unbindView();
    _boundView = item;
    if (!_boundView)
        return;

    _boundView->_paneOwner = this;
    _boundView->setColorScheme(_scheme);
    _boundView->_zoomSteps = _zoomSteps;
    if (_hasCustomFont)
        _boundView->setFont(_font);
    else
        _boundView->applyEffectiveFont();
    _boundView->setInputGate([this]() { return isFileTransferInputBlocked(); });
    syncHighlightRules();
    _boundView->setCore(core());
    if (_savedOffset && _session && _session->statistics().generation == _savedGeneration) {
        _boundView->scrollToLine(_savedOffset);
        if (_savedLine && _boundView->_reflowPending) {
            _boundView->_scrollAnchorLine = _savedLine;
            _boundView->_anchorCell = _savedCell;
        }
    }

    _viewSizeConn = connect(_boundView, &TerminalItem::terminalSizeChanged,
                            this, [this]() { _resizeDebounce->start(); });
    // 切换标签时视口尺寸可能不变，新会话启动前也要拿到当前网格。
    flushPendingResize();
}

void TerminalPaneController::unbindView()
{
    if (_resizeDebounce)
        _resizeDebounce->stop();
    if (_viewSizeConn)
        disconnect(_viewSizeConn);
    if (_boundView) {
        _zoomSteps = _boundView->_zoomSteps;
        _savedOffset = _boundView->_scrollOffset;
        _savedLine = _boundView->_scrollAnchorLine;
        _savedCell = _boundView->_anchorCell;
        _savedGeneration = _session ? _session->statistics().generation : 0;
        _boundView->_highlightRules = nullptr;
        _boundView->_paneOwner.clear();
        _boundView->setInputGate({});
        _boundView->setCore(nullptr);
        _boundView.clear();
    }
}

void TerminalPaneController::flushPendingResize()
{
    TerminalCore* terminal = core();
    if (!terminal || !_boundView || _boundView->size().isEmpty())
        return;

    const int columns = _boundView->gridColumns();
    const int rows = _boundView->gridRows();
    // 解析器异步处理尺寸命令，快速恢复原尺寸时上一次请求可能仍在排队。
    if (columns == _latestColumns && rows == _latestRows
        && terminal->screenSize() == std::make_pair(columns, rows))
        return;
    _latestColumns = columns;
    _latestRows = rows;
    // TerminalSession::resize 只通知传输层，先让解析器按相同网格处理后续输出。
    terminal->resize(columns, rows);
    _session->resize(columns, rows);
}

void TerminalPaneController::wireHostKeyPrompt(ITransport* transport)
{
    if (_hostKeyConn)
        disconnect(_hostKeyConn);

    auto* ssh = qobject_cast<SshTransport*>(transport);
    if (!ssh || !_promptService)
        return;

    QPointer<SshTransport> sshGuard(ssh);
    _hostKeyConn = connect(
        ssh,
        &SshTransport::hostKeyRequired,
        this,
        [this, sshGuard](const SshHostKeyInfo& info) {
            if (!sshGuard || !_promptService)
                return;
            _promptService->requestHostKeyDecision(
                _paneId, _session.data(), sshGuard.data(), info);
        });
}

bool TerminalPaneController::startLocalShell()
{
    LocalShellConfig config;
    return startLocalShell(config);
}

bool TerminalPaneController::startLocalShell(const LocalShellConfig& config, RuntimeConfig runtime)
{
    if (!_session)
        return false;

    if (_session->state() == SessionState::Closed)
        _session->resetForReuse();

    LocalShellConfig resolved = config;
    // 跨平台补齐默认 Shell Profile：Unix 避免继承 TERM=dumb，Windows 避免空 profile。
    if (resolved.profile.executable.isEmpty())
        resolved.profile = LocalShellProfiles::platformDefault();

    auto* localTransport = new LocalShellTransport();
    localTransport->setSessionConfig(resolved);

    // 填充与旧版 TerminalView 一致的传输元数据，供 MCP 命令识别与 Clink 检测读取。
    runtime.transportKind = TransportKind::LocalShell;
    runtime.title = resolved.profile.name;
    runtime.transport.insert(QVariantMap{
        {QStringLiteral("executable"), resolved.profile.executable},
        {QStringLiteral("arguments"), resolved.profile.arguments},
        {QStringLiteral("workingDirectory"), resolved.effectiveWorkingDirectory()},
        {QStringLiteral("interactiveShellKind"), resolved.profile.interactiveShellKind},
    });
    if (resolved.profile.interactiveShellKind == QStringLiteral("cmd")) {
        runtime.transport.insert(
            QStringLiteral("interactiveHookReady"),
            resolved.profile.environment.contains(QStringLiteral("CLINK_PATH")));
    }

    // 独立使用时没有工作区分配标题，已有标签（含重名后缀）保持不变。
    if (_title.isEmpty())
        setDisplayTitle(QStringLiteral("Local Shell"), false);

    return attachTransport(localTransport, /*lfImpliesCr=*/false, &runtime);
}

bool TerminalPaneController::attachTransport(ITransport* transport,
                                             bool lfImpliesCr,
                                             const RuntimeConfig* runtime)
{
    if (!_session || !transport)
        return false;

    if (TerminalCore* c = core()) {
        if (!c->setLfImpliesCr(lfImpliesCr))
            return false;
    }

    if (_promptService)
        _promptService->cancelForPane(_paneId);

    // 在启动连接前接入 hostKeyRequired，防止首次 SSH 握手信号丢失。
    wireHostKeyPrompt(transport);

    if (_session->state() == SessionState::Closed)
        _session->resetForReuse();

    if (runtime) {
        RuntimeConfig copy = *runtime;
        _session->attach(transport, TerminalSession::Ownership::Adopt, std::move(copy));
    } else {
        _session->attach(transport, TerminalSession::Ownership::Adopt);
    }
    transport->resizeTerminal(_latestColumns, _latestRows);

    syncHighlightRules();
    emit transportAttached(transport);

    if (!_lastError.isEmpty()) {
        _lastError.clear();
        emit lastErrorChanged();
    }
    const bool started = _session->start();
    emit sessionStateChanged();
    return started;
}

void TerminalPaneController::detachTransport()
{
    if (_promptService)
        _promptService->cancelForPane(_paneId);
    if (_hostKeyConn)
        disconnect(_hostKeyConn);
    if (_session)
        _session->detach();
    emit sessionStateChanged();
}

bool TerminalPaneController::reconnect()
{
    if (!_session)
        return false;
    if (_promptService)
        _promptService->cancelForPane(_paneId);
    if (!_lastError.isEmpty()) {
        _lastError.clear();
        emit lastErrorChanged();
    }
    const bool ok = _session->reconnect();
    emit sessionStateChanged();
    return ok;
}

bool TerminalPaneController::disconnectForReconnect()
{
    if (!_session)
        return false;
    if (_promptService)
        _promptService->cancelForPane(_paneId);
    const bool ok = _session->disconnectForReconnect();
    if (ok && !_lastError.isEmpty()) {
        _lastError.clear();
        emit lastErrorChanged();
    }
    emit sessionStateChanged();
    return ok;
}

void TerminalPaneController::closeSession()
{
    if (_promptService)
        _promptService->cancelForPane(_paneId);
    if (_ownsSession && _session && !_closed) {
        _closed = true;
        if (_directory)
            _directory->remove(_session.data());
        _session->close(CloseMode::Graceful);
        emit sessionStateChanged();
    }
}

bool TerminalPaneController::requestWorkingDirectory()
{
    if (!_boundView || !isConnected() || isFileTransferInputBlocked() || !_cwdMarker.isEmpty())
        return false;
    _cwdTransport = transport();
    if (auto* ssh = qobject_cast<SshTransport*>(transport()))
        _cwdGeneration = ssh->connectionGeneration();
    _cwdMarker = QStringLiteral("NOVATERM_CWD_%1:").arg(QUuid::createUuid().toString(QUuid::Id128));
    // 使用当前交互通道的 OSC 2 响应，独立 exec 通道无法读到该 Shell 的目录。
    _boundView->submitText(QStringLiteral("printf '\\033]2;%1%s\\007' \"$PWD\"").arg(_cwdMarker));
    QTimer::singleShot(3000, this, [this, marker = _cwdMarker]() {
        if (marker == _cwdMarker)
            finishDirectoryRequest({});
    });
    return true;
}

void TerminalPaneController::finishDirectoryRequest(const QString& path)
{
    _cwdMarker.clear();
    if (!_cwdTransport || transport() != _cwdTransport || !isConnected())
        return;
    if (auto* ssh = qobject_cast<SshTransport*>(transport());
        ssh && ssh->connectionGeneration() != _cwdGeneration)
        return;
    emit workingDirectoryReported(path.startsWith(QLatin1Char('/')) ? path : QString{});
}

void TerminalPaneController::sendText(const QString& text)
{
    if (!core() || text.isEmpty() || isFileTransferInputBlocked())
        return;
    core()->pasteText(text);
}

} // namespace NovaTerm::Ui
