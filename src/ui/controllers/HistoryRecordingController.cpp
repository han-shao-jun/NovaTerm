#include "HistoryRecordingController.h"

#include "PromptService.h"
#include "mcp/McpService.h"
#include "resources/ResourceSharingService.h"
#include "session/TerminalSession.h"
#include "transport/ITransport.h"

#include <utility>

#include <QDir>
#include <QFileInfo>
#include <algorithm>

namespace NovaTerm::Ui {

// ─────────────────────────────────────────────────────────────────────────
// HistoryCaptureListProxy
// ─────────────────────────────────────────────────────────────────────────

HistoryCaptureListProxy::HistoryCaptureListProxy(HistoryCaptureModel* source, QObject* parent)
    : QAbstractListModel(parent)
    , _source(source)
{
    if (_source) {
        connect(_source, &QAbstractItemModel::modelAboutToBeReset, this, [this]() { beginResetModel(); });
        connect(_source, &QAbstractItemModel::modelReset, this, [this]() {
            endResetModel();
            emit countChanged();
        });
        connect(_source, &QAbstractItemModel::dataChanged, this,
                [this](const QModelIndex& topLeft, const QModelIndex& bottomRight) {
            if (!topLeft.isValid() || !bottomRight.isValid())
                return;
            emit dataChanged(index(topLeft.row(), 0), index(bottomRight.row(), 0));
        });
    }
}

int HistoryCaptureListProxy::rowCount(const QModelIndex& parent) const
{
    return (parent.isValid() || !_source) ? 0 : _source->rowCount();
}

QVariant HistoryCaptureListProxy::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || !_source || index.row() < 0 || index.row() >= _source->rowCount())
        return {};
    const int row = index.row();
    const auto cap = _source->capture(row);
    const auto normalizeSingleLine = [](QString text) {
        text.replace(QLatin1Char('\n'), QStringLiteral(" · "));
        return text;
    };
    switch (role) {
    case SessionRole:
        return _source->data(_source->index(row, 1), Qt::DisplayRole);
    case StatusRole:
        return normalizeSingleLine(_source->data(_source->index(row, 2), Qt::DisplayRole).toString());
    case StartedRole:
        return normalizeSingleLine(_source->data(_source->index(row, 0), Qt::DisplayRole).toString());
    case SizeRole:
        return _source->data(_source->index(row, 3), Qt::DisplayRole);
    case KeptRole:
        return _source->data(_source->index(row, 5), Qt::DisplayRole);
    case CaptureIdRole:
        return cap ? cap->id.text() : QString{};
    case IsRecordingRole:
        return cap && cap->active;
    case IsKeptRole:
        return cap && cap->retained;
    }
    return {};
}

QHash<int, QByteArray> HistoryCaptureListProxy::roleNames() const
{
    return {
        {SessionRole, QByteArrayLiteral("sessionName")},
        {StatusRole, QByteArrayLiteral("statusText")},
        {StartedRole, QByteArrayLiteral("startedText")},
        {SizeRole, QByteArrayLiteral("sizeText")},
        {KeptRole, QByteArrayLiteral("keptText")},
        {CaptureIdRole, QByteArrayLiteral("captureId")},
        {IsRecordingRole, QByteArrayLiteral("isRecording")},
        {IsKeptRole, QByteArrayLiteral("isKept")},
    };
}

// ─────────────────────────────────────────────────────────────────────────
// HistoryRecordingController
// ─────────────────────────────────────────────────────────────────────────

HistoryRecordingController::HistoryRecordingController(
    NovaTerm::Recording::HistoryService* historyService,
    NovaTerm::Mcp::Service* mcpService,
    PromptService* promptService,
    QObject* parent)
    : QObject(parent)
    , _historyService(historyService)
    , _promptService(promptService)
    , _mcpService(mcpService)
    , _model(new HistoryCaptureModel(historyService, this))
    , _proxy(new HistoryCaptureListProxy(_model, this))
{
    connect(_model, &HistoryCaptureModel::statusChanged, this, [this](const QString& msg) {
        _statusMessage = msg;
        emit stateChanged();
        emit targetChanged();
    });
    connect(_model, &HistoryCaptureModel::settingsChanged, this, [this]() {
        emit settingsChanged();
        emit targetChanged();
    });
    if (_mcpService) {
        connect(_mcpService, &NovaTerm::Mcp::Service::changed, this, [this]() {
            refreshSharingState();
        });
    }
    refreshSharingState();
}

void HistoryRecordingController::setActiveTarget(TerminalSession* session,
                                                 const QString& title,
                                                 const QString& transportName)
{
    _activeSession = session;
    _activeTitle = title;
    _activeTransport = transportName;
    emit targetChanged();
}

QString HistoryRecordingController::targetLabel() const
{
    if (!_activeSession)
        return tr("Current terminal: none");
    return tr("Current terminal: %1").arg(_activeTitle.isEmpty() ? tr("Terminal") : _activeTitle);
}

bool HistoryRecordingController::canStart() const noexcept
{
    if (!_activeSession || _activeSession->state() != SessionState::Running
        || !_activeSession->transport() || !_activeSession->transport()->isConnected()
        || !_model->settingsReady() || _model->busy())
        return false;
    for (int row = 0; row < _model->rowCount(); ++row) {
        const auto cap = _model->capture(row);
        if (cap && cap->active && cap->sessionId == _activeSession->id())
            return false;
    }
    return true;
}

int HistoryRecordingController::globalLimitMiB() const noexcept
{
    if (!_model)
        return 512;
    return static_cast<int>(std::max<quint64>(1, _model->settings().globalBytes / (1024ULL * 1024ULL)));
}

int HistoryRecordingController::captureLimitMiB() const noexcept
{
    if (!_model)
        return 64;
    return static_cast<int>(std::max<quint64>(1, _model->settings().captureBytes / (1024ULL * 1024ULL)));
}

int HistoryRecordingController::retentionDays() const noexcept
{
    if (!_model)
        return 7;
    constexpr qint64 MsPerDay = 86'400'000LL;
    return static_cast<int>(std::max<qint64>(1, _model->settings().retentionMs / MsPerDay));
}

bool HistoryRecordingController::sharingVisible() const noexcept
{
    return _mcpService != nullptr && _mcpService->access().enabled();
}

void HistoryRecordingController::refreshSharingState()
{
    emit sharingChanged();
}

void HistoryRecordingController::startForCurrentTerminal()
{
    if (!canStart())
        return;
    NovaTerm::Recording::RecordingIntent intent;
    intent.sessionId = _activeSession->id();
    intent.connectionGeneration = _activeSession->statistics().generation;
    _model->start(intent);
    emit stateChanged();
}

int HistoryRecordingController::rowForCapture(const QString& captureId) const
{
    if (!_model || captureId.isEmpty())
        return -1;
    for (int row = 0; row < _model->rowCount(); ++row) {
        const auto cap = _model->capture(row);
        if (cap && cap->id.text() == captureId)
            return row;
    }
    return -1;
}

bool HistoryRecordingController::hasCapture(const QString& captureId) const
{
    return rowForCapture(captureId) >= 0;
}

void HistoryRecordingController::stopCapture(const QString& captureId)
{
    const int row = rowForCapture(captureId);
    if (row >= 0)
        _model->stop(row);
}

void HistoryRecordingController::toggleKeepCapture(const QString& captureId)
{
    const int row = rowForCapture(captureId);
    const auto cap = row >= 0 ? _model->capture(row) : std::nullopt;
    if (cap)
        _model->retain(row, !cap->retained);
}

void HistoryRecordingController::deleteCapture(const QString& captureId)
{
    const int row = rowForCapture(captureId);
    const auto cap = row >= 0 ? _model->capture(row) : std::nullopt;
    if (!cap || cap->active)
        return;
    const auto removeById = [this](const QString& id) {
        // 确认期间目录可能刷新或重排，按不可变 id 重新定位行。
        const int current = rowForCapture(id);
        const auto latest = current >= 0 ? _model->capture(current) : std::nullopt;
        if (latest && !latest->active)
            _model->remove(current);
    };
    if (!_promptService) {
        // 无确认宿主时 fail-closed，不执行删除。
        return;
    }
    const QPointer<HistoryRecordingController> self(this);
    _promptService->requestConfirm(
        tr("Delete recording"),
        tr("Delete this recording and its derived files?\n%1").arg(captureId),
        tr("Delete"), tr("Cancel"), /*danger=*/true,
        [self, captureId, removeById](bool accepted) {
            if (accepted && self)
                removeById(captureId);
        });
}

void HistoryRecordingController::applyRetentionLimits(int globalMiB, int captureMiB, int days)
{
    if (!_model)
        return;
    NovaTerm::Recording::RetentionSettings s;
    s.globalBytes = static_cast<quint64>(std::clamp(globalMiB, 1, 65536)) * 1024ULL * 1024ULL;
    s.captureBytes = static_cast<quint64>(std::clamp(captureMiB, 1, 16384)) * 1024ULL * 1024ULL;
    s.retentionMs = static_cast<qint64>(std::clamp(days, 1, 365)) * 86'400'000LL;
    _model->configure(s);
    emit settingsChanged();
}

bool HistoryRecordingController::beginLogImport()
{
    if (!sharingVisible())
        return false;
    _importPrincipal = _mcpService->access().accessId();
    _importIdentity = _mcpService->access().identityVersion(_importPrincipal);
    return _importIdentity != 0;
}

void HistoryRecordingController::importLocalLogUrl(const QUrl& url)
{
    const auto identity = std::exchange(_importIdentity, 0);
    const auto principal = std::exchange(_importPrincipal, {});
    if (!identity || !url.isLocalFile() || !sharingVisible())
        return;
    if (_mcpService->access().accessId() != principal
        || _mcpService->access().identityVersion(principal) != identity) {
        _shareStatus = tr("MCP access changed. Select the file again.");
        emit sharingChanged();
        return;
    }
    const auto sharing = _mcpService->resources();
    if (!sharing)
        return;
    const QString path = url.toLocalFile();
    QPointer<HistoryRecordingController> self(this);
    sharing->importFile(principal, path, [self, path, principal, identity](NovaTerm::Resources::ImportResult res) {
        if (!self || !self->sharingVisible() || self->_mcpService->access().accessId() != principal
            || self->_mcpService->access().identityVersion(principal) != identity)
            return;
        self->_shareStatus = res.error.isEmpty()
            ? tr("Imported local log: %1").arg(QFileInfo(path).fileName())
            : res.error;
        emit self->sharingChanged();
    });
}

void HistoryRecordingController::clearImportedFiles()
{
    if (!_mcpService || !sharingVisible())
        return;
    const auto sharing = _mcpService->resources();
    if (!sharing)
        return;
    sharing->clearImportedFiles(_mcpService->access().accessId());
    _shareStatus = tr("Imported resources have been cleared.");
    emit sharingChanged();
}

} // namespace NovaTerm::Ui
