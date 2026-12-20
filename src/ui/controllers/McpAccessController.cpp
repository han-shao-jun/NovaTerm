#include "McpAccessController.h"

#include "mcp/McpService.h"
#include "service/ConfigManager.h"
#include "session/SessionTerminalController.h"
#include "session/TerminalSession.h"

#include <QClipboard>
#include <QGuiApplication>
#include <QJsonDocument>

namespace NovaTerm::Ui {

// ─────────────────────────────────────────────────────────────────────────
// McpSessionsListModel
// ─────────────────────────────────────────────────────────────────────────

McpSessionsListModel::McpSessionsListModel(QObject* parent)
    : QAbstractListModel(parent)
{
}

int McpSessionsListModel::rowCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : static_cast<int>(_rows.size());
}

QVariant McpSessionsListModel::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= _rows.size())
        return {};
    const SessionPermissionRow& r = _rows.at(index.row());
    switch (role) {
    case SessionIdRole:
        return r.key.sessionId;
    case TitleRole:
        return r.title;
    case StateRole:
        return r.state;
    case ReadOutputRole:
        return r.selection.read;
    case FileTransferRole:
        return r.selection.fileTransfer;
    case FileTransferEnabledRole:
        return r.fileTransferSelectable;
    case TerminalInputRole:
        return r.selection.fullTerminalInput;
    case ElevationRole:
        return r.selection.elevation;
    case ElevationEnabledRole:
        return r.elevationSelectable;
    case ClearTerminalRole:
        return r.selection.clearTerminal;
    case ClearTerminalEnabledRole:
        return r.clearTerminalSelectable;
    case RelaxedPermissionsRole:
        return r.selection.relaxedPermissions;
    case RelaxedPermissionsEnabledRole:
        return r.relaxedPermissionsSelectable;
    case CredentialsTextRole:
        if (r.sudoSaved && r.suSaved)
            return QStringLiteral("sudo / su");
        if (r.sudoSaved)
            return QStringLiteral("sudo");
        if (r.suSaved)
            return QStringLiteral("su");
        return tr("Not set");
    case OperationTextRole:
        if (!r.commandState.isEmpty())
            return r.commandState;
        if (!r.terminalOwner.isEmpty())
            return tr("Controlled (%1)").arg(r.controlState);
        return tr("Idle");
    case CanTakeOverRole:
        return !r.terminalOwner.isEmpty();
    }
    return {};
}

QHash<int, QByteArray> McpSessionsListModel::roleNames() const
{
    return {
        {SessionIdRole, QByteArrayLiteral("sessionId")},
        {TitleRole, QByteArrayLiteral("title")},
        {StateRole, QByteArrayLiteral("stateText")},
        {ReadOutputRole, QByteArrayLiteral("readOutput")},
        {FileTransferRole, QByteArrayLiteral("fileTransfer")},
        {FileTransferEnabledRole, QByteArrayLiteral("fileTransferEnabled")},
        {TerminalInputRole, QByteArrayLiteral("terminalInput")},
        {ElevationRole, QByteArrayLiteral("elevation")},
        {ElevationEnabledRole, QByteArrayLiteral("elevationEnabled")},
        {ClearTerminalRole, QByteArrayLiteral("clearTerminal")},
        {ClearTerminalEnabledRole, QByteArrayLiteral("clearTerminalEnabled")},
        {RelaxedPermissionsRole, QByteArrayLiteral("relaxedPermissions")},
        {RelaxedPermissionsEnabledRole, QByteArrayLiteral("relaxedPermissionsEnabled")},
        {CredentialsTextRole, QByteArrayLiteral("credentialsText")},
        {OperationTextRole, QByteArrayLiteral("operationText")},
        {CanTakeOverRole, QByteArrayLiteral("canTakeOver")},
    };
}

void McpSessionsListModel::setRows(QVector<SessionPermissionRow> rows)
{
    beginResetModel();
    _rows = std::move(rows);
    endResetModel();
    emit countChanged();
}

const SessionPermissionRow* McpSessionsListModel::rowAt(int index) const
{
    if (index < 0 || index >= _rows.size())
        return nullptr;
    return &_rows.at(index);
}

const SessionPermissionRow* McpSessionsListModel::rowForSession(const QString& sessionId) const
{
    if (sessionId.isEmpty())
        return nullptr;
    for (const SessionPermissionRow& row : _rows) {
        if (row.key.sessionId == sessionId)
            return &row;
    }
    return nullptr;
}

// ─────────────────────────────────────────────────────────────────────────
// McpAccessController
// ─────────────────────────────────────────────────────────────────────────

McpAccessController::McpAccessController(NovaTerm::Mcp::Service* service, QObject* parent)
    : QObject(parent)
    , _service(service)
    , _model(std::make_unique<SessionPermissionModel>())
    , _controller(std::make_unique<SettingsController>(service))
    , _sessionsModel(new McpSessionsListModel(this))
{
    if (_service) {
        connect(_service, &NovaTerm::Mcp::Service::changed,
                this, &McpAccessController::refresh, Qt::QueuedConnection);
    }
    refresh();
}

bool McpAccessController::enabled() const
{
    return _controller && _controller->enabled();
}

bool McpAccessController::lanAccess() const
{
    return _service && _service->listenAddress() != QStringLiteral("127.0.0.1");
}

QString McpAccessController::listenAddress() const
{
    return _service ? _service->listenAddress() : QStringLiteral("127.0.0.1");
}

void McpAccessController::refresh()
{
    _listenOptions.clear();
    _listenOptions.append(QStringLiteral("127.0.0.1"));
    for (const QString& addr : NovaTerm::Mcp::Service::availableLanAddresses()) {
        if (!_listenOptions.contains(addr))
            _listenOptions.append(addr);
    }

    if (!_service || !_controller) {
        _statusText = tr("MCP service unavailable.");
        _sessionsModel->setRows({});
        emit stateChanged();
        return;
    }

    const QString accessId = _service->access().accessId();
    _accessIdentity = _service->access().identityVersion(accessId);
    const QVector<SessionPermissionRow> snapshot = _controller->rows(accessId);
    _model->rebuild(snapshot);
    _sessionsModel->setRows(snapshot);

    const QStringList endpoints = _service->httpEndpoints();
    if (!enabled()) {
        _statusText = tr("Local MCP access is disabled.");
    } else if (!endpoints.isEmpty()) {
        _statusText = tr("Listening on: %1").arg(endpoints.join(QStringLiteral(" , ")));
    } else {
        _statusText = _service->status();
    }
    emit stateChanged();
}

void McpAccessController::setEnabled(bool enable)
{
    if (!_controller)
        return;
    if (!_controller->setEnabled(enable)) {
        reportFailure();
        return;
    }
    refresh();
}

void McpAccessController::setLanAccess(bool enable)
{
    if (!_service)
        return;
    if (!enable) {
        applyListenAddress(QStringLiteral("127.0.0.1"));
        return;
    }
    if (_listenOptions.size() < 2) {
        _statusText = tr("No available LAN IPv4 address found.");
        emit stateChanged();
        return;
    }
    const QString target = lanAccess() ? listenAddress() : _listenOptions.at(1);
    applyListenAddress(target);
}

void McpAccessController::setListenAddress(const QString& address)
{
    if (!_service || address.trimmed().isEmpty())
        return;
    applyListenAddress(address.trimmed());
}

void McpAccessController::applyListenAddress(const QString& address)
{
    if (!_service)
        return;
    if (!_service->setListenAddress(address)) {
        _statusText = tr("Failed to switch MCP listen address to %1.").arg(address);
        emit stateChanged();
        return;
    }
    const bool isLan = (address != QStringLiteral("127.0.0.1"));
    ConfigManager::setValues({
        {QStringLiteral("mcp.lanAccess"), isLan},
        {QStringLiteral("mcp.listenAddress"), address},
    });
    refresh();
}

void McpAccessController::copyMcpConfiguration()
{
    if (!_service)
        return;
    const auto cfg = _service->clientConfiguration();
    if (cfg.isEmpty()) {
        _statusText = tr("Enable local MCP access before copying configuration.");
        emit stateChanged();
        return;
    }
    if (QClipboard* cb = QGuiApplication::clipboard())
        cb->setText(QString::fromUtf8(QJsonDocument(cfg).toJson()));
    _statusText = tr("Configuration copied. It contains an access token; keep it private.");
    emit stateChanged();
}

void McpAccessController::copyForCcSwitch()
{
    if (!_service)
        return;
    const auto cfg = _service->ccSwitchConfiguration();
    if (cfg.isEmpty()) {
        _statusText = tr("Enable local MCP access before copying configuration.");
        emit stateChanged();
        return;
    }
    if (QClipboard* cb = QGuiApplication::clipboard())
        cb->setText(QString::fromUtf8(QJsonDocument(cfg).toJson()));
    _statusText = tr("CC Switch configuration copied. It contains an access token; keep it private.");
    emit stateChanged();
}

void McpAccessController::resetAccessToken()
{
    if (!_controller || !_controller->rotateToken()) {
        reportFailure();
        return;
    }
    refresh();
    _statusText = tr("Access token reset. Copy the updated configuration for all AI connections.");
    emit stateChanged();
}

void McpAccessController::clearUploadMemory()
{
    if (!_service || !_service->clearUploadMemory()) {
        reportFailure();
        return;
    }
    _statusText = tr("Upload confirmation memory cleared.");
    emit stateChanged();
}

void McpAccessController::togglePermission(const QString& sessionId, int columnIndex)
{
    if (!_service || !_controller || !SessionPermissionModel::isPermissionColumn(columnIndex))
        return;
    const SessionPermissionRow* row = _sessionsModel->rowForSession(sessionId);
    if (!row)
        return;
    if (row->client.str() != _service->access().accessId()
        || _accessIdentity != _service->access().identityVersion(row->client.str())) {
        refresh();
        return;
    }
    const auto kind = SessionPermissionModel::permissionForColumn(columnIndex);
    if (!kind)
        return;

    bool current = false;
    switch (*kind) {
    case NovaTerm::Mcp::PermissionKind::ReadOutput:
        current = row->selection.read;
        break;
    case NovaTerm::Mcp::PermissionKind::FileTransfer:
        current = row->selection.fileTransfer;
        break;
    case NovaTerm::Mcp::PermissionKind::FullTerminalInput:
        current = row->selection.fullTerminalInput;
        break;
    case NovaTerm::Mcp::PermissionKind::ManagedElevation:
        current = row->selection.elevation;
        break;
    case NovaTerm::Mcp::PermissionKind::ClearTerminal:
        current = row->selection.clearTerminal;
        break;
    case NovaTerm::Mcp::PermissionKind::RelaxedPermissions:
        current = row->selection.relaxedPermissions;
        break;
    }
    const bool desired = !current;
    const auto outcome = _controller->submit(*row, *kind, desired);
    if (outcome.status == SettingsController::Status::Applied) {
        _model->replaceRow(outcome.row);
        refresh();
    } else {
        // refresh() 会按服务状态重写状态文本，拒绝原因须在其后设置才能显示。
        refresh();
        if (!outcome.reason.isEmpty()) {
            _statusText = outcome.reason;
            emit stateChanged();
        }
    }
}

void McpAccessController::takeOverSession(const QString& sessionId)
{
    if (!_service)
        return;
    // 按会话 ID 定位：列表在排队刷新后可能已重排，行号不再可靠。
    const SessionPermissionRow* row = _sessionsModel->rowForSession(sessionId);
    if (!row || row->terminalOwner.isEmpty())
        return;
    const auto entry = _service->directory().find(row->key.sessionId);
    if (entry && entry->session && entry->session->terminalController())
        entry->session->terminalController()->release({}, QStringLiteral("preempted"));
    refresh();
}

bool McpAccessController::hasSession(const QString& sessionId) const
{
    return _sessionsModel->rowForSession(sessionId) != nullptr;
}

void McpAccessController::setElevationCredential(const QString& sessionId,
                                                 const QString& method,
                                                 const QString& password,
                                                 bool remove)
{
    if (!_service || !_controller)
        return;
    const auto entry = _service->directory().find(sessionId);
    if (!entry || !entry->session)
        return;
    QByteArray secret = remove ? QByteArray{} : password.toUtf8();
    const QPointer<McpAccessController> self(this);
    const auto finish = [self](bool ok) {
        // 密钥环回调可能晚于控制器析构到达。
        if (!self)
            return;
        self->refresh();
        self->_statusText = ok
            ? tr("Elevation credential updated. Managed elevation grant has been revoked.")
            : tr("Failed to update elevation credential.");
        emit self->stateChanged();
    };
    // 请求未能排队（参数无效、会话失效或已有同目标请求在途）时立即走失败分支。
    if (!_controller->configureElevationCredentialAsync(
            *entry, method, std::move(secret), remove, finish))
        finish(false);
}

void McpAccessController::reportFailure()
{
    _statusText = tr("Failed to save MCP access settings.");
    emit stateChanged();
}

} // namespace NovaTerm::Ui
