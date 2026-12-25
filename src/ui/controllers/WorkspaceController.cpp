#include "WorkspaceController.h"

#include "PromptService.h"
#include "TerminalPaneController.h"
#include "core/terminal/TerminalCore.h"
#include "service/ConfigManager.h"
#include "session/LocalShellProfile.h"
#include "session/RuntimeConfigCodec.h"
#include "session/SessionDirectory.h"
#include "session/ShellIntegration.h"
#include "session/TerminalSession.h"
#include "transport/SerialTransport.h"
#include "transport/SshTransport.h"
#include "transport/TelnetTransport.h"
#include "ui/models/SessionHistoryModel.h"
#include "ui/terminal/TerminalItem.h"

#include <QCoreApplication>
#include <QSet>
#include <algorithm>
#include <utility>

namespace NovaTerm::Ui {

namespace {

quint16 checkedPort(int port)
{
    return port > 0 && port <= 65535 ? static_cast<quint16>(port) : 0;
}

/** @brief 将传输层实例映射为与 SessionHistoryModel 一致的 TransportKind 整数值。 */
int transportKindFor(const TerminalPaneController* pane)
{
    ITransport* transport = pane ? pane->transport() : nullptr;
    if (qobject_cast<SshTransport*>(transport))
        return static_cast<int>(TransportKind::Ssh);
    if (qobject_cast<SerialTransport*>(transport))
        return static_cast<int>(TransportKind::Serial);
    if (qobject_cast<TelnetTransport*>(transport))
        return static_cast<int>(TransportKind::Telnet);
    return static_cast<int>(TransportKind::LocalShell);
}

/** @brief 串口配置的输入边界校验；返回空串表示有效（文案与旧 SessionPage 一致）。 */
QString serialConfigError(const SerialConfig& cfg)
{
    if (!cfg.hasValidPromptPattern()) {
        return WorkspaceController::tr(
            "Provide a valid MCP prompt regular expression, or leave it empty to disable commands.");
    }
    if (!cfg.hasValidPortSettings() || !cfg.hasValidSessionSettings())
        return WorkspaceController::tr("Select a serial port and provide a valid baud rate.");
    return {};
}

/** @brief 按旧版 LocalShellType 枚举（Cmd=0, PowerShell=1, Wsl=2）装配本地 Shell Profile。 */
LocalShellProfile resolveLocalShellProfile(int shellType, const QString& wslDistribution)
{
#ifdef Q_OS_WIN
    switch (shellType) {
    case 1:
        return LocalShellProfiles::windowsPowerShell();
    case 2:
        return wslDistribution.trimmed().isEmpty()
            ? LocalShellProfiles::wsl()
            : LocalShellProfiles::wslDistribution(wslDistribution.trimmed());
    case 0:
    default:
        return LocalShellProfiles::commandPrompt(QCoreApplication::applicationDirPath());
    }
#else
    Q_UNUSED(shellType);
    Q_UNUSED(wslDistribution);
    return LocalShellProfiles::platformDefault();
#endif
}

} // namespace

WorkspaceController::WorkspaceController(
    PromptService* promptService,
    SessionDirectory* directory,
    std::shared_ptr<NovaTerm::HistoryCompressionService> history,
    SessionHistoryModel* historyModel,
    QObject* parent)
    : QAbstractListModel(parent)
    , _promptService(promptService)
    , _directory(directory)
    , _historyRuntime(std::move(history))
    , _historyModel(historyModel)
    , _historyCompressionEnabled(ConfigManager::get<bool>(
          QStringLiteral("terminal.historyCompression.enabled"), false))
{
}

WorkspaceController::~WorkspaceController()
{
    closeAllPanes();
}

int WorkspaceController::rowCount(const QModelIndex& parent) const
{
    if (parent.isValid())
        return 0;
    return static_cast<int>(_panes.size());
}

QVariant WorkspaceController::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= _panes.size())
        return {};
    TerminalPaneController* pane = _panes.at(index.row());
    if (!pane)
        return {};

    switch (role) {
    case PaneIdRole:       return pane->paneId();
    case TitleRole:        return pane->title();
    case ConnectedRole:    return pane->isConnected();
    case ConnectingRole:   return pane->isConnecting();
    case CanReconnectRole: return pane->canReconnect();
    case SessionStateRole: return pane->sessionStateInt();
    case LastErrorRole:     return pane->lastError();
    case PaneObjectRole:    return QVariant::fromValue<QObject*>(pane);
    case TransportKindRole: return transportKindFor(pane);
    case HasActivityRole:   return _activityPanes.contains(pane);
    }
    return {};
}

QHash<int, QByteArray> WorkspaceController::roleNames() const
{
    return {
        {PaneIdRole,       "paneId"},
        {TitleRole,        "title"},
        {ConnectedRole,    "connected"},
        {ConnectingRole,   "connecting"},
        {CanReconnectRole, "canReconnect"},
        {SessionStateRole, "sessionState"},
        {LastErrorRole,     "lastError"},
        {PaneObjectRole,    "paneObject"},
        {TransportKindRole, "transportKind"},
        {HasActivityRole,   "hasActivity"},
    };
}

QString WorkspaceController::activePaneId() const
{
    TerminalPaneController* pane = activePane();
    return pane ? pane->paneId() : QString();
}

TerminalPaneController* WorkspaceController::activePane() const
{
    if (_activeIndex < 0 || _activeIndex >= _panes.size())
        return nullptr;
    return _panes.at(_activeIndex);
}

void WorkspaceController::applyAppearance(const TerminalColorScheme& scheme, const QFont& font)
{
    _scheme = scheme;
    _font = font;
    _hasAppearance = true;
    for (TerminalPaneController* pane : _panes) {
        if (pane)
            pane->applyAppearance(_scheme, _font);
    }
}

void WorkspaceController::applyHistoryCompression(bool enabled)
{
    _historyCompressionEnabled = enabled;
    for (TerminalPaneController* pane : _panes)
        pane->applyHistoryPolicy(enabled);
}

void WorkspaceController::pastePathToActiveSsh(const QString& path)
{
    TerminalPaneController* pane = activePane();
    if (!pane || path.isEmpty())
        return;
    auto* ssh = qobject_cast<SshTransport*>(pane->transport());
    if (!ssh || !ssh->isConnected())
        return;
    if (TerminalItem* view = pane->boundView())
        view->pasteText(path);
}

void WorkspaceController::syncActiveSshPath(const QString& path)
{
    TerminalPaneController* pane = activePane();
    if (!pane || path.isEmpty())
        return;
    auto* ssh = qobject_cast<SshTransport*>(pane->transport());
    if (!ssh || !ssh->isConnected())
        return;
    if (TerminalItem* view = pane->boundView()) {
        QString quoted = path;
        quoted.replace(QLatin1Char('\''), QStringLiteral("'\\''"));
        view->submitText(QStringLiteral("cd '%1'").arg(quoted));
    }
}

void WorkspaceController::requestActiveSshWorkingDirectory()
{
    TerminalPaneController* pane = activePane();
    auto* ssh = pane ? qobject_cast<SshTransport*>(pane->transport()) : nullptr;
    if (!ssh || !pane->requestWorkingDirectory())
        emit sshWorkingDirectoryFailed(ssh);
}

QVariantMap WorkspaceController::paneDataForEdit(const QString& paneId) const
{
    const int row = indexOfPaneId(paneId);
    if (row < 0)
        return {};
    const auto& config = _panes.at(row)->session()->runtimeConfig();
    QVariantMap data = config.transport;
    data.insert(QStringLiteral("paneId"), paneId);
    data.insert(QStringLiteral("transportKind"), static_cast<int>(config.transportKind));
    // 只告知界面是否有凭据可沿用，不暴露内容。
    if (const auto* ssh = qobject_cast<SshTransport*>(_panes.at(row)->transport()))
        data.insert(QStringLiteral("hasSecret"), !NovaTerm::RuntimeConfigCodec::sshSecretBytes(ssh->sessionConfig()).isEmpty());
    return data;
}

QString WorkspaceController::deduplicateDisplayTitle(const QString& baseTitle,
                                                     const TerminalPaneController* excluded) const
{
    QString trimmed = baseTitle.trimmed();
    if (trimmed.isEmpty())
        trimmed = QStringLiteral("Terminal");

    QSet<QString> existing;
    for (const TerminalPaneController* pane : _panes) {
        if (pane != excluded)
            existing.insert(pane->sessionLabel());
    }
    if (!existing.contains(trimmed))
        return trimmed;

    for (int suffix = 2; suffix < 10000; ++suffix) {
        const QString candidate = QStringLiteral("%1:%2").arg(trimmed).arg(suffix);
        if (!existing.contains(candidate))
            return candidate;
    }
    return trimmed;
}

int WorkspaceController::indexOfPaneId(const QString& paneId) const
{
    for (int i = 0; i < _panes.size(); ++i) {
        if (_panes.at(i) && _panes.at(i)->paneId() == paneId)
            return i;
    }
    return -1;
}

void WorkspaceController::notifyRowChanged(TerminalPaneController* pane)
{
    const int row = static_cast<int>(_panes.indexOf(pane));
    if (row < 0)
        return;
    const QModelIndex idx = index(row, 0);
    emit dataChanged(idx, idx);
    if (row == _activeIndex)
        emitActivePanelContexts();
}

void WorkspaceController::emitActivePanelContexts()
{
    TerminalPaneController* pane = activePane();
    if (!pane) {
        emit activeSshContextChanged(QString{}, nullptr);
        emit activeSerialContextChanged(false, QString{}, nullptr);
        emit activeRecordingTargetChanged(nullptr, QString{}, QString{});
        return;
    }

    const QString label = pane->sessionLabel();
    ITransport* transport = pane->transport();
    auto* ssh = qobject_cast<SshTransport*>(transport);
    auto* serial = qobject_cast<SerialTransport*>(transport);
    emit activeSshContextChanged(ssh ? label : QString{}, ssh);

    SerialFileTransferController* transferCtrl =
        (serial && pane->session()) ? pane->session()->serialFileTransfer() : nullptr;
    emit activeSerialContextChanged(serial != nullptr,
                                    serial ? label : QString{},
                                    transferCtrl);

    QString transportName = QStringLiteral("local");
    if (ssh)
        transportName = QStringLiteral("ssh");
    else if (serial)
        transportName = QStringLiteral("serial");
    else if (qobject_cast<TelnetTransport*>(transport))
        transportName = QStringLiteral("telnet");
    emit activeRecordingTargetChanged(pane->session(), label, transportName);
}

TerminalPaneController* WorkspaceController::allocatePane(const QString& label,
                                                            const QString& defaultTitle,
                                                            const QString& replacePaneId,
                                                            const RuntimeConfig& runtime,
                                                            const QString& secret,
                                                            bool keepCredential)
{
    QString editedHistoryId;
    QPointer<TerminalPaneController> previous;
    if (!replacePaneId.isEmpty()) {
        const int replaceRow = indexOfPaneId(replacePaneId);
        if (replaceRow < 0 || _panes.at(replaceRow)->session()->runtimeConfig().transportKind != runtime.transportKind) {
            _lastCreateError = tr("This session type cannot be opened here.");
            return nullptr;
        }
        previous = _panes.at(replaceRow);
        const auto binding = _historyBindings.value(previous);
        if (!binding.sessionId.isEmpty()) {
            if (!reloadHistoryForConnection(/*notify=*/false) || !previous || !_historyBindings.contains(previous))
                return nullptr;
            const auto saved = _historyModel->findById(binding.sessionId);
            // 记录可能已被同类会话改写或删除，此时只替换标签，不改动也不再关联该记录。
            if (saved && saved->runtimeSnapshot.transport == binding.transport) {
                // 默认本地终端的记录由多个标签共用，改出或改回默认参数都按新会话登记。
                if (SessionHistoryModel::isDefaultLocalShell(binding.transport)
                    || SessionHistoryModel::isDefaultLocalShell(runtime.transport)) {
                    editedHistoryId = _historyModel->recordSession(runtime);
                } else if (_historyModel->updateSession(binding.sessionId, runtime, secret, keepCredential)) {
                    editedHistoryId = binding.sessionId;
                }
                if (editedHistoryId.isEmpty()) {
                    _lastCreateError = tr("Could not save the session or credential.");
                    return nullptr;
                }
                if (!previous || !_historyBindings.contains(previous))
                    return nullptr;
            }
        }
    }
    const bool custom = !label.isEmpty();
    const QString uniqueTitle = deduplicateDisplayTitle(custom ? label : defaultTitle, previous);
    auto* pane = new TerminalPaneController(this, _promptService, _directory, _historyRuntime);
    pane->applyHistoryPolicy(_historyCompressionEnabled);
    if (_hasAppearance)
        pane->applyAppearance(_scheme, _font);
    pane->setDisplayTitle(uniqueTitle, custom);

    if (pane->session())
        emit sessionCreated(pane->session());

    connect(pane, &TerminalPaneController::titleChanged, this, [this, pane]() {
        // OSC 标题可逐帧变化，不重放连接、传输和录制上下文。
        const int row = pane == activePane() ? _activeIndex : static_cast<int>(_panes.indexOf(pane));
        if (row < 0)
            return;
        const QModelIndex idx = index(row, 0);
        emit dataChanged(idx, idx, {TitleRole});
    });
    connect(pane, &TerminalPaneController::sessionStateChanged, this, [this, pane]() {
        notifyRowChanged(pane);
    });
    connect(pane, &TerminalPaneController::lastErrorChanged, this, [this, pane]() {
        notifyRowChanged(pane);
    });
    connect(pane, &TerminalPaneController::workingDirectoryReported, this,
            [this, pane](const QString& path) {
        auto* ssh = qobject_cast<SshTransport*>(pane->transport());
        if (!ssh)
            return;
        if (path.isEmpty())
            emit sshWorkingDirectoryFailed(ssh);
        else
            emit sshWorkingDirectoryResolved(ssh, path);
    });
    if (pane->core()) {
        connect(pane->core(), &TerminalCore::damage, this, [this, pane]() {
            markPaneActivity(pane);
        });
    }
    connect(pane, &TerminalPaneController::transportAttached, this, [this, pane](ITransport*) {
        // 同步刷新模型中的 transportKind 与活跃面板上下文。
        notifyRowChanged(pane);
    });

    if (previous) {
        // 原位替换控制器；编辑已关联历史时重新绑定更新后的记录，且不抢占后台标签焦点。
        const int replaceRow = indexOfPaneId(replacePaneId);
        if (replaceRow < 0 || _panes.at(replaceRow) != previous) {
            pane->closeSession();
            pane->deleteLater();
            return nullptr;
        }
        _panes[replaceRow] = pane;
        _activityPanes.remove(previous);
        _historyBindings.remove(previous);
        if (!editedHistoryId.isEmpty())
            _historyBindings.insert(pane, HistoryBinding{editedHistoryId, runtime.transport});
        previous->closeSession();
        previous->deleteLater();
        const QModelIndex idx = index(replaceRow, 0);
        emit dataChanged(idx, idx);
        if (replaceRow == _activeIndex)
            emit activePaneChanged();
        return pane;
    }

    const int row = static_cast<int>(_panes.size());
    beginInsertRows(QModelIndex(), row, row);
    _panes.push_back(pane);
    endInsertRows();
    emit countChanged();
    activateIndex(row);
    return pane;
}

QString WorkspaceController::createLocalShellTab(const QString& label,
                                                 const QString& workingDir,
                                                 bool saveHistory,
                                                 int shellType,
                                                 const QString& wslDistribution,
                                                 const QString& replacePaneId)
{
    const RuntimeConfig runtime = NovaTerm::RuntimeConfigCodec::fromLocalShell(
        shellType, wslDistribution, label, workingDir);
    QString historyId;
    if (saveHistory && replacePaneId.isEmpty() && _historyModel)
        historyId = _historyModel->recordSession(runtime);
    return startLocalShell(runtime, historyId, replacePaneId);
}

QString WorkspaceController::startLocalShell(const RuntimeConfig& runtime, const QString& historyId,
                                             const QString& replacePaneId)
{
    _lastCreateError.clear();
    const auto& values = runtime.transport;
    LocalShellConfig cfg;
    cfg.profile = resolveLocalShellProfile(values.value(QStringLiteral("shellType")).toInt(),
                                           values.value(QStringLiteral("wslDistribution")).toString());
    cfg.workingDirectory = values.value(QStringLiteral("workingDirectory")).toString().trimmed();
    const QString label = values.value(QStringLiteral("label"), runtime.title).toString().trimmed();
    TerminalPaneController* pane = allocatePane(label,
        cfg.profile.name.isEmpty() ? QStringLiteral("Local Shell") : cfg.profile.name,
        replacePaneId, runtime);
    if (!pane)
        return {};
    // 本地 Shell 可能同步就绪，MCP 首次读取权限前必须已绑定原始历史快照。
    if (!historyId.isEmpty())
        _historyBindings.insert(pane, HistoryBinding{historyId, runtime.transport});
    pane->startLocalShell(cfg, runtime);
    emitActivePanelContexts();
    return pane->paneId();
}

QString WorkspaceController::createSshTab(const QString& host,
                                          int port,
                                          const QString& username,
                                          const QString& password,
                                          const QString& privateKeyPath,
                                          int keepAliveSeconds,
                                          const QString& label,
                                          bool saveHistory,
                                          const QString& authMethod,
                                          const QString& keyPassphrase,
                                          const QString& terminalType,
                                          const QString& replacePaneId,
                                          bool clearSecret)
{
    SshConfig cfg;
    cfg.host = host.trimmed();
    cfg.port = checkedPort(port);
    cfg.username = username.trimmed();
    cfg.password = password;
    cfg.privateKeyPath = privateKeyPath.trimmed();
    cfg.keyPassphrase = keyPassphrase;
    if (!authMethod.trimmed().isEmpty()) {
        cfg.authMethod = authMethod.trimmed();
    } else {
        cfg.authMethod = cfg.privateKeyPath.isEmpty()
            ? QStringLiteral("password")
            : QStringLiteral("publickey");
    }
    if (!terminalType.trimmed().isEmpty())
        cfg.terminalType = terminalType.trimmed();
    cfg.keepAliveSeconds = std::max(0, keepAliveSeconds);
    cfg.label = label.trimmed();

    return startSsh(std::move(cfg), saveHistory, {}, replacePaneId, clearSecret);
}

QString WorkspaceController::startSsh(SshConfig cfg, bool saveHistory, const QString& savedId,
                                      const QString& replacePaneId, bool clearSecret)
{
    if (clearSecret) {
        cfg.password.clear();
        cfg.keyPassphrase.clear();
    }
    // 只有本次输入的凭据才写入密钥环，沿用的凭据不重写已保存的条目。
    const QString secret = cfg.authMethod == QStringLiteral("password") ? cfg.password : cfg.keyPassphrase;
    if (!replacePaneId.isEmpty()) {
        const int row = indexOfPaneId(replacePaneId);
        if (row >= 0 && _panes.at(row)->session()) {
            // 编辑已有 SSH 标签时保留原会话的 interactiveShellKind（表单不编辑该字段）。
            cfg.interactiveShellKind = NovaTerm::RuntimeConfigCodec::toSsh(
                _panes.at(row)->session()->runtimeConfig()).interactiveShellKind;
            // 凭据不回填表单，留空表示沿用原标签的凭据。
            const auto* ssh = qobject_cast<SshTransport*>(_panes.at(row)->transport());
            if (ssh && secret.isEmpty() && !clearSecret) {
                const SshConfig previous = ssh->sessionConfig();
                if (SessionHistoryModel::sameSshCredentialTarget(previous, cfg)) {
                    cfg.password = previous.password;
                    cfg.keyPassphrase = previous.keyPassphrase;
                }
            }
        }
    }
    if (!cfg.isValid()) {
        _lastCreateError = tr("Provide a host, user name and the credentials for the "
                              "selected authentication method.");
        return {};
    }
    _lastCreateError.clear();

    const RuntimeConfig runtime = NovaTerm::RuntimeConfigCodec::fromSsh(cfg);
    cfg.environment = ShellIntegration::startupEnvironmentFor(runtime);
    QString historyId = savedId;
    if (saveHistory && replacePaneId.isEmpty() && _historyModel) {
        historyId = _historyModel->recordSession(runtime, {}, secret);
        if (historyId.isEmpty() && _promptService)
            _promptService->notify(tr("Open Session"), tr("Could not save the SSH session or credential."));
    }

    TerminalPaneController* pane = allocatePane(cfg.label,
        cfg.username.isEmpty() ? cfg.host : QStringLiteral("%1@%2").arg(cfg.username, cfg.host),
        replacePaneId, runtime, secret, /*keepCredential=*/!clearSecret);
    if (!pane)
        return {};
    bindHistory(pane, historyId);
    auto* ssh = new SshTransport(cfg);
    pane->attachTransport(ssh, /*lfImpliesCr=*/false, &runtime);
    emitActivePanelContexts();
    return pane->paneId();
}

QString WorkspaceController::createTelnetTab(const QString& host,
                                             int port,
                                             int keepAliveSeconds,
                                             const QString& label,
                                             bool saveHistory,
                                             const QString& terminalType,
                                             bool naws,
                                             bool binaryMode,
                                             const QString& replacePaneId)
{
    TelnetConfig cfg;
    cfg.host = host.trimmed();
    cfg.port = checkedPort(port);
    cfg.keepAliveSeconds = std::max(0, keepAliveSeconds);
    cfg.label = label.trimmed();
    if (!terminalType.trimmed().isEmpty())
        cfg.terminalType = terminalType.trimmed();
    cfg.naws = naws;
    cfg.binaryMode = binaryMode;

    return startTelnet(cfg, saveHistory, {}, replacePaneId);
}

QString WorkspaceController::startTelnet(const TelnetConfig& cfg, bool saveHistory, const QString& savedId,
                                         const QString& replacePaneId)
{
    if (!cfg.isValid()) {
        _lastCreateError = tr("Provide a host address and a valid port.");
        return {};
    }
    _lastCreateError.clear();

    const RuntimeConfig runtime = NovaTerm::RuntimeConfigCodec::fromTelnet(cfg);
    QString historyId = savedId;
    if (saveHistory && replacePaneId.isEmpty() && _historyModel)
        historyId = _historyModel->recordSession(runtime);

    TerminalPaneController* pane = allocatePane(cfg.label, cfg.host, replacePaneId, runtime);
    if (!pane)
        return {};
    bindHistory(pane, historyId);
    auto* telnet = new TelnetTransport(cfg);
    pane->attachTransport(telnet, /*lfImpliesCr=*/false, &runtime);
    emitActivePanelContexts();
    return pane->paneId();
}

QString WorkspaceController::createSerialTab(const QString& portName,
                                             int baudRate,
                                             int dataBits,
                                             int parity,
                                             int stopBits,
                                             int flowControl,
                                             bool lfImpliesCr,
                                             int reconnectSeconds,
                                             const QString& label,
                                             bool saveHistory,
                                             const QString& interactivePromptPattern,
                                             const QString& interactiveLineEnding,
                                             bool interactiveRemoteEcho,
                                             const QString& replacePaneId)
{
    SerialConfig cfg;
    cfg.portName = portName.trimmed();
    cfg.baudRate = baudRate > 0 ? baudRate : 115200;
    cfg.dataBits = static_cast<QSerialPort::DataBits>(dataBits);
    cfg.parity = static_cast<QSerialPort::Parity>(parity);
    cfg.stopBits = static_cast<QSerialPort::StopBits>(stopBits);
    cfg.flowControl = static_cast<QSerialPort::FlowControl>(flowControl);
    cfg.lfImpliesCr = lfImpliesCr;
    cfg.reconnectSeconds = std::max(0, reconnectSeconds);
    cfg.label = label.trimmed();
    cfg.interactivePromptPattern = interactivePromptPattern;
    if (!interactiveLineEnding.trimmed().isEmpty())
        cfg.interactiveLineEnding = interactiveLineEnding.trimmed();
    cfg.interactiveRemoteEcho = interactiveRemoteEcho;

    return startSerial(cfg, saveHistory, {}, replacePaneId);
}

QString WorkspaceController::startSerial(const SerialConfig& cfg, bool saveHistory, const QString& savedId,
                                         const QString& replacePaneId)
{
    const QString error = serialConfigError(cfg);
    _lastCreateError = error;
    if (!error.isEmpty())
        return {};

    const RuntimeConfig runtime = NovaTerm::RuntimeConfigCodec::fromSerial(cfg);
    QString historyId = savedId;
    if (saveHistory && replacePaneId.isEmpty() && _historyModel)
        historyId = _historyModel->recordSession(runtime);

    TerminalPaneController* pane = allocatePane(cfg.label, cfg.portName, replacePaneId, runtime);
    if (!pane)
        return {};
    bindHistory(pane, historyId);
    auto* serial = new SerialTransport(cfg);
    pane->attachTransport(serial, cfg.lfImpliesCr, &runtime);
    emitActivePanelContexts();
    return pane->paneId();
}

bool WorkspaceController::updateSavedLocalShell(const QString& sessionId,
                                                const QString& label,
                                                const QString& workingDir,
                                                int shellType,
                                                const QString& wslDistribution)
{
    if (!_historyModel)
        return false;
    _lastCreateError.clear();
    const RuntimeConfig rt = NovaTerm::RuntimeConfigCodec::fromLocalShell(
        shellType, wslDistribution.trimmed(), label.trimmed(), workingDir.trimmed());
    return _historyModel->updateSession(sessionId, rt);
}

bool WorkspaceController::updateSavedSsh(const QString& sessionId,
                                         const QString& host,
                                         int port,
                                         const QString& username,
                                         const QString& privateKeyPath,
                                         int keepAliveSeconds,
                                         const QString& label,
                                         const QString& authMethod,
                                         const QString& terminalType,
                                         const QString& secret,
                                         bool clearSecret)
{
    if (!_historyModel)
        return false;
    SshConfig cfg;
    cfg.host = host.trimmed();
    cfg.port = checkedPort(port);
    cfg.username = username.trimmed();
    cfg.privateKeyPath = privateKeyPath.trimmed();
    cfg.authMethod = authMethod.trimmed().isEmpty()
        ? (cfg.privateKeyPath.isEmpty() ? QStringLiteral("password") : QStringLiteral("publickey"))
        : authMethod.trimmed();
    if (!terminalType.trimmed().isEmpty())
        cfg.terminalType = terminalType.trimmed();
    cfg.keepAliveSeconds = std::max(0, keepAliveSeconds);
    cfg.label = label.trimmed();
    // 已保存凭据由密钥环单独管理，这里只校验结构字段：密码认证以占位值代替缺失密码。
    SshConfig probe = cfg;
    if (probe.authMethod == QStringLiteral("password"))
        probe.password = QStringLiteral("-");
    if (!probe.isValid()) {
        _lastCreateError = tr("Provide a host, user name and the credentials for the "
                              "selected authentication method.");
        return false;
    }
    _lastCreateError.clear();
    if (const auto previous = _historyModel->findById(sessionId))
        cfg.interactiveShellKind = NovaTerm::RuntimeConfigCodec::toSsh(previous->runtimeSnapshot).interactiveShellKind;
    return _historyModel->updateSession(sessionId, NovaTerm::RuntimeConfigCodec::fromSsh(cfg),
                                        clearSecret ? QString{} : secret,
                                        /*keepCredential=*/!clearSecret);
}

bool WorkspaceController::updateSavedTelnet(const QString& sessionId,
                                            const QString& host,
                                            int port,
                                            int keepAliveSeconds,
                                            const QString& label,
                                            const QString& terminalType,
                                            bool naws,
                                            bool binaryMode)
{
    if (!_historyModel)
        return false;
    TelnetConfig cfg;
    cfg.host = host.trimmed();
    cfg.port = checkedPort(port);
    cfg.keepAliveSeconds = std::max(0, keepAliveSeconds);
    cfg.label = label.trimmed();
    if (!terminalType.trimmed().isEmpty())
        cfg.terminalType = terminalType.trimmed();
    cfg.naws = naws;
    cfg.binaryMode = binaryMode;
    if (!cfg.isValid()) {
        _lastCreateError = tr("Provide a host address and a valid port.");
        return false;
    }
    _lastCreateError.clear();
    return _historyModel->updateSession(sessionId, NovaTerm::RuntimeConfigCodec::fromTelnet(cfg));
}

bool WorkspaceController::updateSavedSerial(const QString& sessionId,
                                            const QString& portName,
                                            int baudRate,
                                            int dataBits,
                                            int parity,
                                            int stopBits,
                                            int flowControl,
                                            bool lfImpliesCr,
                                            int reconnectSeconds,
                                            const QString& label,
                                            const QString& interactivePromptPattern,
                                            const QString& interactiveLineEnding,
                                            bool interactiveRemoteEcho)
{
    if (!_historyModel)
        return false;
    SerialConfig cfg;
    cfg.portName = portName.trimmed();
    cfg.baudRate = baudRate > 0 ? baudRate : 115200;
    cfg.dataBits = static_cast<QSerialPort::DataBits>(dataBits);
    cfg.parity = static_cast<QSerialPort::Parity>(parity);
    cfg.stopBits = static_cast<QSerialPort::StopBits>(stopBits);
    cfg.flowControl = static_cast<QSerialPort::FlowControl>(flowControl);
    cfg.lfImpliesCr = lfImpliesCr;
    cfg.reconnectSeconds = std::max(0, reconnectSeconds);
    cfg.label = label.trimmed();
    cfg.interactivePromptPattern = interactivePromptPattern;
    if (!interactiveLineEnding.trimmed().isEmpty())
        cfg.interactiveLineEnding = interactiveLineEnding.trimmed();
    cfg.interactiveRemoteEcho = interactiveRemoteEcho;
    const QString error = serialConfigError(cfg);
    _lastCreateError = error;
    if (!error.isEmpty())
        return false;
    return _historyModel->updateSession(sessionId, NovaTerm::RuntimeConfigCodec::fromSerial(cfg));
}

bool WorkspaceController::reloadHistoryForConnection(bool notify)
{
    if (_historyModel && _historyModel->reload())
        return true;
    _lastCreateError = tr("Could not reload the saved sessions. Check the session history file and try again.");
    if (notify && _promptService)
        _promptService->notify(tr("Open Session"), _lastCreateError);
    return false;
}

QString WorkspaceController::openSavedSession(const QString& sessionId)
{
    if (!reloadHistoryForConnection())
        return {};
    auto found = _historyModel->findById(sessionId);
    if (!found) {
        if (_promptService)
            _promptService->notify(tr("Open Session"), tr("The saved session no longer exists."));
        return {};
    }

    const RuntimeConfig& rt = found->runtimeSnapshot;
    QString paneId;
    switch (rt.transportKind) {
    case TransportKind::LocalShell:
        paneId = startLocalShell(rt, sessionId);
        break;
    case TransportKind::Ssh: {
        auto cfg = NovaTerm::RuntimeConfigCodec::toSsh(
            rt, NovaTerm::RuntimeConfigCodec::DecodeMode::WithDefaults);
        if (!cfg.port) {
            _lastCreateError = tr("Provide a host address and a valid port.");
            break;
        }
        const QString secret = _historyModel->sshSecret(rt);
        const auto current = _historyModel->findById(sessionId);
        if (!current || current->runtimeSnapshot.transport != rt.transport
            || current->runtimeSnapshot.credentialRef != rt.credentialRef) {
            _lastCreateError = tr("The saved session changed. Open it again.");
            break;
        }
        const bool password = cfg.authMethod == QStringLiteral("password");
        if (secret.isEmpty() && (password || !rt.credentialRef.isEmpty())) {
            // 由连接对话框接收该信号并打开 SSH 表单补输凭据。
            _pendingSsh = {sessionId, rt.transport};
            emit sshAuthenticationRequired(sessionId);
            return {};
        }
        (password ? cfg.password : cfg.keyPassphrase) = secret;
        paneId = startSsh(std::move(cfg), false, sessionId);
        break;
    }
    case TransportKind::Telnet: {
        const auto cfg = NovaTerm::RuntimeConfigCodec::toTelnet(
            rt, NovaTerm::RuntimeConfigCodec::DecodeMode::WithDefaults);
        paneId = startTelnet(cfg, /*saveHistory=*/false, sessionId);
        break;
    }
    case TransportKind::Serial: {
        const auto cfg = NovaTerm::RuntimeConfigCodec::toSerial(
            rt, NovaTerm::RuntimeConfigCodec::DecodeMode::WithDefaults);
        paneId = startSerial(cfg, /*saveHistory=*/false, sessionId);
        break;
    }
    case TransportKind::Custom:
        _lastCreateError = tr("This session type cannot be opened here.");
        break;
    }

    if (paneId.isEmpty()) {
        if (_promptService) {
            const QString reason = _lastCreateError.isEmpty()
                ? tr("The saved session could not be opened.") : _lastCreateError;
            _promptService->notify(tr("Open Session"), reason);
        }
        return {};
    }
    return paneId;
}

void WorkspaceController::requestRemoveSavedSession(const QString& sessionId)
{
    requestRemoveSavedSessions({sessionId});
}

void WorkspaceController::requestRemoveSavedSessions(const QStringList& sessionIds)
{
    if (!_historyModel || !_promptService)
        return;
    QStringList validIds;
    QStringList titles;
    for (const QString& sessionId : sessionIds) {
        if (sessionId.isEmpty() || validIds.contains(sessionId))
            continue;
        const auto found = _historyModel->findById(sessionId);
        if (!found)
            continue;
        validIds.append(sessionId);
        titles.append(SessionHistoryModel::displayTitleFor(*found));
    }
    if (validIds.isEmpty())
        return;
    const QString message = titles.size() == 1
        ? tr("Delete the saved session '%1'?").arg(titles.first())
        : tr("Delete these %1 saved sessions?\n%2")
              .arg(titles.size()).arg(titles.join(QLatin1Char('\n')));
    _promptService->requestConfirm(
        tr("Delete session"),
        message,
        tr("Delete"), tr("Cancel"), /*danger=*/true,
        [self = QPointer<WorkspaceController>(this), validIds](bool accepted) {
            if (!accepted || !self || !self->_historyModel)
                return;
            int failedCount = 0;
            for (const QString& sessionId : validIds) {
                // 确认期间记录可能已被删除或重排，逐条按 ID 重新查找。
                if (!self->_historyModel->findById(sessionId))
                    continue;
                if (!self->_historyModel->removeSession(sessionId)) {
                    ++failedCount;
                    continue;
                }
                self->_historyBindings.removeIf([&sessionId](auto it) {
                    return it.value().sessionId == sessionId;
                });
            }
            if (failedCount > 0 && self->_promptService) {
                self->_promptService->notify(
                    tr("Delete session"),
                    failedCount == 1
                        ? tr("Could not delete the saved session.")
                        : tr("Could not delete %1 saved sessions.").arg(failedCount));
            }
        });
}

void WorkspaceController::markPaneActivity(TerminalPaneController* pane)
{
    if (pane == activePane() || _activityPanes.contains(pane))
        return;
    const int row = static_cast<int>(_panes.indexOf(pane));
    if (row < 0)
        return;
    _activityPanes.insert(pane);
    const QModelIndex idx = index(row, 0);
    emit dataChanged(idx, idx, {HasActivityRole});
}

void WorkspaceController::clearPaneActivity(TerminalPaneController* pane)
{
    if (!pane || !_activityPanes.remove(pane))
        return;
    const int row = static_cast<int>(_panes.indexOf(pane));
    if (row >= 0) {
        const QModelIndex idx = index(row, 0);
        emit dataChanged(idx, idx, {HasActivityRole});
    }
}

void WorkspaceController::movePane(int from, int to)
{
    if (from == to || from < 0 || to < 0 || from >= _panes.size() || to >= _panes.size())
        return;
    auto* active = activePane();
    const int oldIndex = _activeIndex;
    beginMoveRows({}, from, from, {}, to > from ? to + 1 : to);
    _panes.move(from, to);
    _activeIndex = static_cast<int>(_panes.indexOf(active));
    endMoveRows();
    if (_activeIndex != oldIndex)
        emit activePaneChanged();
}

void WorkspaceController::activateIndex(int index)
{
    if (index < 0 || index >= _panes.size())
        return;
    if (_activeIndex == index)
        return;
    _activeIndex = index;
    clearPaneActivity(_panes.at(_activeIndex));
    emit activePaneChanged();
    emitActivePanelContexts();
}

void WorkspaceController::activatePane(const QString& paneId)
{
    const int idx = indexOfPaneId(paneId);
    if (idx >= 0)
        activateIndex(idx);
}

void WorkspaceController::disconnectPane(const QString& paneId)
{
    const int idx = indexOfPaneId(paneId);
    if (idx >= 0 && _panes.at(idx))
        _panes.at(idx)->disconnectForReconnect();
}

void WorkspaceController::reconnectPane(const QString& paneId)
{
    const int idx = indexOfPaneId(paneId);
    if (idx < 0)
        return;
    QPointer<TerminalPaneController> pane = _panes.at(idx);
    if (_historyBindings.contains(pane)) {
        // 重连使用标签自身参数；记录已改写或删除时 relaxedPreference() 不再沿用其授权。
        // 重置模型会同步通知界面，重读后须确认标签仍在。
        if (!reloadHistoryForConnection() || !_historyBindings.contains(pane))
            return;
    }
    pane->reconnect();
}

void WorkspaceController::closePane(const QString& paneId)
{
    const int idx = indexOfPaneId(paneId);
    if (idx >= 0)
        closeIndex(idx);
}

void WorkspaceController::closeOtherPanes(const QString& paneId)
{
    const int keep = indexOfPaneId(paneId);
    if (keep < 0)
        return;
    // 倒序关闭，删除较高行时尚未处理的行号不变。
    for (int i = static_cast<int>(_panes.size()) - 1; i >= 0; --i) {
        if (i != keep)
            closeIndex(i);
    }
}

void WorkspaceController::closeIndex(int index)
{
    if (index < 0 || index >= _panes.size())
        return;

    beginRemoveRows(QModelIndex(), index, index);
    TerminalPaneController* pane = _panes.takeAt(index);
    // 在 endRemoveRows 之前修正活动索引：视图在移除通知中读取 activeIndex 时必须指向有效行。
    if (_panes.isEmpty()) {
        _activeIndex = -1;
    } else if (_activeIndex >= _panes.size()) {
        _activeIndex = static_cast<int>(_panes.size()) - 1;
    } else if (_activeIndex > index) {
        --_activeIndex;
    }
    endRemoveRows();

    if (pane) {
        _activityPanes.remove(pane);
        _historyBindings.remove(pane);
        pane->closeSession();
        pane->deleteLater();
    }
    if (_activeIndex >= 0 && _activeIndex < _panes.size())
        clearPaneActivity(_panes.at(_activeIndex));
    emit countChanged();
    emit activePaneChanged();
    emitActivePanelContexts();
}

void WorkspaceController::closeAllPanes()
{
    if (_panes.isEmpty())
        return;
    beginResetModel();
    const auto panes = std::exchange(_panes, {});
    _activeIndex = -1;
    _activityPanes.clear();
    _historyBindings.clear();
    endResetModel();
    for (TerminalPaneController* pane : panes) {
        if (pane) {
            pane->closeSession();
            delete pane;
        }
    }
    emit countChanged();
    emit activePaneChanged();
    emitActivePanelContexts();
}

QString WorkspaceController::reconnectSavedSsh(const QString& sessionId, const QString& secret)
{
    // 补输凭据期间，其他实例可能已经修改了原记录。
    if (!reloadHistoryForConnection())
        return {};
    const auto saved = _historyModel->findById(sessionId);
    if (!saved || _pendingSsh.sessionId != sessionId || saved->runtimeSnapshot.transportKind != TransportKind::Ssh
        || _pendingSsh.transport != saved->runtimeSnapshot.transport) {
        _lastCreateError = tr("The saved session changed. Open it again.");
        return {};
    }
    auto cfg = NovaTerm::RuntimeConfigCodec::toSsh(saved->runtimeSnapshot,
                                                  NovaTerm::RuntimeConfigCodec::DecodeMode::WithDefaults);
    (cfg.authMethod == QStringLiteral("password") ? cfg.password : cfg.keyPassphrase) = secret;
    const auto paneId = startSsh(std::move(cfg), false, sessionId);
    if (!paneId.isEmpty())
        _pendingSsh = {};
    return paneId;
}

void WorkspaceController::bindHistory(TerminalPaneController* pane, const QString& historySessionId)
{
    if (!pane || historySessionId.isEmpty() || !_historyModel)
        return;
    if (const auto found = _historyModel->findById(historySessionId))
        _historyBindings.insert(pane, HistoryBinding{historySessionId, found->runtimeSnapshot.transport});
}

const WorkspaceController::HistoryBinding* WorkspaceController::historyBindingFor(ITransport* transport) const
{
    if (!transport)
        return nullptr;
    for (const TerminalPaneController* pane : _panes) {
        if (!pane || pane->transport() != transport)
            continue;
        const auto it = _historyBindings.constFind(pane);
        return it == _historyBindings.cend() ? nullptr : &it.value();
    }
    return nullptr;
}

bool WorkspaceController::relaxedPreference(ITransport* transport) const
{
    const HistoryBinding* binding = historyBindingFor(transport);
    if (!binding || !_historyModel)
        return false;
    const auto meta = _historyModel->findById(binding->sessionId);
    // 记录已删除或已被编辑为其他连接目标时，不再沿用其授权偏好。
    if (!meta || meta->runtimeSnapshot.transport != binding->transport)
        return false;
    return meta->mcpRelaxedPermissions;
}

void WorkspaceController::setRelaxedPreference(ITransport* transport, bool enabled)
{
    const HistoryBinding* binding = historyBindingFor(transport);
    if (!binding || !_historyModel)
        return;
    const auto meta = _historyModel->findById(binding->sessionId);
    if (!meta || meta->runtimeSnapshot.transport != binding->transport
        || meta->mcpRelaxedPermissions == enabled)
        return;
    if (_historyModel->setRelaxedPermissions(binding->sessionId, enabled))
        return;
    // 模型已回滚内存值；信号可能来自 MCP 授权路径，提示延后到事件循环，避免在授权调用栈内弹窗。
    QMetaObject::invokeMethod(this, [self = QPointer<WorkspaceController>(this)]() {
        if (self && self->_promptService)
            self->_promptService->notify(
                tr("Relaxed permissions"),
                tr("Could not save relaxed permissions for the saved session. "
                   "The previous setting may still be used after restart."));
    }, Qt::QueuedConnection);
}

} // namespace NovaTerm::Ui
