#include "SftpPanelController.h"

#include "session/SftpSession.h"
#include "transport/SshTransport.h"
#include "ui/controllers/PromptService.h"

#include <QClipboard>
#include <QCoreApplication>
#include <QCollator>
#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QLocale>
#include <QSet>
#include <QUrl>
#include <QUuid>

#include <algorithm>
#include <utility>

namespace NovaTerm::Ui {

namespace {

constexpr int TransferProgressDelayMs = 400;

QString formatSize(quint64 bytes)
{
    static constexpr const char* Units[] = {"B", "KiB", "MiB", "GiB", "TiB"};
    double value = static_cast<double>(bytes);
    size_t unit = 0;
    while (value >= 1024.0 && unit + 1 < std::size(Units)) {
        value /= 1024.0;
        ++unit;
    }
    const int precision = (unit == 0 || value >= 100.0) ? 0 : 1;
    return QStringLiteral("%1 %2")
        .arg(QString::number(value, 'f', precision), QLatin1String(Units[unit]));
}

} // namespace

// ─────────────────────────────────────────────────────────────────────────
// SftpFileListModel
// ─────────────────────────────────────────────────────────────────────────

SftpFileListModel::SftpFileListModel(QObject* parent)
    : QAbstractListModel(parent)
{
}

int SftpFileListModel::rowCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : static_cast<int>(_entries.size());
}

QVariant SftpFileListModel::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= _entries.size())
        return {};
    const SftpFileInfo& entry = _entries.at(index.row());
    switch (role) {
    case NameRole:
        return entry.name;
    case RemotePathRole:
        return entry.path;
    case SizeBytesRole:
        return static_cast<qulonglong>(entry.size);
    case SizeTextRole:
        return entry.directory ? QStringLiteral("—") : formatSize(entry.size);
    case IsDirectoryRole:
        return entry.directory;
    case CanEnterRole:
        return entry.directory || entry.linkTargetDirectory;
    case IsSymbolicLinkRole:
        return entry.symbolicLink;
    case PermissionsRole:
        return entry.permissions & 07777u;
    case ModifiedSecondsRole:
        return entry.modifiedSeconds;
    case PermissionsOctalRole:
        return QStringLiteral("%1").arg(entry.permissions & 07777u, 4, 8, QLatin1Char('0'));
    }
    return {};
}

QHash<int, QByteArray> SftpFileListModel::roleNames() const
{
    return {
        {NameRole, QByteArrayLiteral("name")},
        {RemotePathRole, QByteArrayLiteral("remotePath")},
        {SizeBytesRole, QByteArrayLiteral("sizeBytes")},
        {SizeTextRole, QByteArrayLiteral("sizeText")},
        {IsDirectoryRole, QByteArrayLiteral("isDirectory")},
        {CanEnterRole, QByteArrayLiteral("canEnter")},
        {IsSymbolicLinkRole, QByteArrayLiteral("isSymbolicLink")},
        {PermissionsRole, QByteArrayLiteral("permissions")},
        {PermissionsOctalRole, QByteArrayLiteral("permissionsOctal")},
        {ModifiedSecondsRole, QByteArrayLiteral("modifiedSeconds")},
    };
}

void SftpFileListModel::setEntries(QVector<SftpFileInfo> entries)
{
    beginResetModel();
    _entries = std::move(entries);
    sortEntries();
    endResetModel();
    emit countChanged();
}

void SftpFileListModel::clear()
{
    if (_entries.isEmpty())
        return;
    beginResetModel();
    _entries.clear();
    endResetModel();
    emit countChanged();
}

void SftpFileListModel::toggleSort(int column)
{
    if (_sortColumn == column)
        _sortAscending = !_sortAscending;
    else {
        _sortColumn = column;
        _sortAscending = true;
    }
    beginResetModel();
    sortEntries();
    endResetModel();
    emit sortChanged();
}

QVariantMap SftpFileListModel::entryAt(int row) const
{
    if (row < 0 || row >= _entries.size())
        return {};
    const SftpFileInfo& entry = _entries.at(row);
    return {
        {QStringLiteral("name"), entry.name},
        {QStringLiteral("remotePath"), entry.path},
        {QStringLiteral("isDirectory"), entry.directory},
        {QStringLiteral("canEnter"), entry.directory || entry.linkTargetDirectory},
        {QStringLiteral("permissions"), static_cast<int>(entry.permissions)},
    };
}

int SftpFileListModel::rowForPath(const QString& remotePath) const
{
    if (remotePath.isEmpty())
        return -1;
    for (int i = 0; i < _entries.size(); ++i) {
        if (_entries.at(i).path == remotePath)
            return i;
    }
    return -1;
}

void SftpFileListModel::sortEntries()
{
    QCollator collator;
    collator.setNumericMode(true);
    collator.setCaseSensitivity(Qt::CaseInsensitive);
    std::stable_sort(_entries.begin(), _entries.end(),
                     [this, &collator](const SftpFileInfo& a, const SftpFileInfo& b) {
        const bool aDir = a.directory || a.linkTargetDirectory;
        const bool bDir = b.directory || b.linkTargetDirectory;
        if (aDir != bDir)
            return aDir;
        if (_sortColumn == 1) {
            if (a.size != b.size)
                return _sortAscending ? (a.size < b.size) : (a.size > b.size);
        }
        const int cmp = collator.compare(a.name, b.name);
        return _sortAscending ? (cmp < 0) : (cmp > 0);
    });
}

// ─────────────────────────────────────────────────────────────────────────
// SftpPanelController
// ─────────────────────────────────────────────────────────────────────────

SftpPanelController::SftpPanelController(PromptService* promptService, QObject* parent)
    : QObject(parent)
    , _promptOwner(QUuid::createUuid().toString())
    , _prompts(promptService)
    , _fileModel(new SftpFileListModel(this))
{
    _progressDelayTimer.setSingleShot(true);
    _progressDelayTimer.setInterval(TransferProgressDelayMs);
    connect(&_progressDelayTimer, &QTimer::timeout, this, [this]() {
        if (transferActive()) {
            _showTransferBar = true;
            emit transferChanged();
        }
    });
}

SftpPanelController::~SftpPanelController()
{
    if (_prompts)
        _prompts->cancelForPane(_promptOwner);
    const auto keys = _contexts.keys();
    for (SshTransport* transport : keys) {
        Context* ctx = _contexts.take(transport);
        if (ctx && ctx->session) {
            ctx->session->disconnectFromHost(/*shuttingDown=*/true);
            delete ctx->session;
        }
        delete ctx;
    }
}

SftpPanelController::Context* SftpPanelController::activeContext() const
{
    return _activeTransport ? _contexts.value(_activeTransport.data(), nullptr) : nullptr;
}

bool SftpPanelController::available() const noexcept
{
    return _activeTransport != nullptr;
}

bool SftpPanelController::connected() const noexcept
{
    const Context* ctx = activeContext();
    return ctx && ctx->connected && ctx->transport && ctx->transport->isConnected();
}

bool SftpPanelController::busy() const noexcept
{
    const Context* ctx = activeContext();
    return ctx && ctx->busy;
}

QString SftpPanelController::currentPath() const
{
    const Context* ctx = activeContext();
    return ctx ? ctx->currentPath : QStringLiteral("/");
}

QString SftpPanelController::statusMessage() const
{
    const Context* ctx = activeContext();
    if (!ctx)
        return tr("Select an SSH session to browse files.");
    if (!ctx->statusMessage.isEmpty())
        return ctx->statusMessage;
    if (!ctx->transport || !ctx->transport->isConnected())
        return tr("SSH session disconnected.");
    if (!ctx->connected)
        return tr("Connecting SFTP…");
    return tr("%1 items").arg(ctx->entries.size());
}

QString SftpPanelController::hintText() const
{
    const Context* ctx = activeContext();
    if (!ctx)
        return tr("SFTP is available for connected SSH sessions.");
    if (!ctx->transport || !ctx->transport->isConnected())
        return tr("SSH session is disconnected.");
    if (!ctx->connected)
        return tr("Connecting SFTP…");
    if (ctx->entries.isEmpty())
        return tr("Empty directory");
    return {};
}

bool SftpPanelController::transferActive() const noexcept
{
    const Context* ctx = activeContext();
    return ctx && ctx->transferActive;
}

double SftpPanelController::transferProgress() const noexcept
{
    const Context* ctx = activeContext();
    return ctx ? ctx->transferProgress : 0.0;
}

QString SftpPanelController::transferText() const
{
    const Context* ctx = activeContext();
    return ctx ? ctx->transferText : QString{};
}

void SftpPanelController::invalidateActions()
{
    if (_prompts)
        _prompts->cancelForPane(_promptOwner);
    emit actionTargetChanged();
}

void SftpPanelController::confirmAction(const QString& title, const QString& message,
                                        const QString& accept, std::function<void(Context*)> action)
{
    if (!_prompts)
        return;
    const auto transport = _activeTransport;
    const auto generation = activeContext()->generation;
    _prompts->requestConfirm(title, message, accept, tr("Cancel"), true,
        [self = QPointer<SftpPanelController>(this), transport, generation,
         action = std::move(action)](bool accepted) {
            if (!accepted || !self || !transport || self->_activeTransport != transport
                || transport->connectionGeneration() != generation || !transport->isConnected())
                return;
            Context* current = self->activeContext();
            if (current && current->connected && current->generation == generation && !current->busy)
                action(current);
        }, _promptOwner);
}

void SftpPanelController::setSessionContext(const QString& sessionLabel, SshTransport* transport)
{
    if (transport && transport == _activeTransport) {
        // 同一 transport 仅标题变化：更新标签，不重置文件列表与待确认操作。
        _activeLabel = sessionLabel;
        if (Context* ctx = _contexts.value(transport, nullptr)) {
            ctx->label = sessionLabel;
            if (transport->isConnected() && !ctx->connected && ctx->session->canStartConnection())
                connectSftp(ctx);
        }
        emit stateChanged();
        return;
    }
    if (transport != _activeTransport)
        invalidateActions();
    _activeLabel = sessionLabel;
    _activeTransport = transport;
    if (transport) {
        Context* ctx = ensureContext(transport, sessionLabel);
        ctx->label = sessionLabel;
        if (transport->isConnected() && !ctx->connected && ctx->session->canStartConnection())
            connectSftp(ctx);
    }
    syncActiveModel();
    emit stateChanged();
    emit transferChanged();
}

SftpPanelController::Context* SftpPanelController::ensureContext(SshTransport* transport,
                                                                 const QString& label)
{
    if (Context* existing = _contexts.value(transport, nullptr))
        return existing;

    auto* ctx = new Context;
    ctx->transport = transport;
    ctx->label = label;
    ctx->generation = transport->connectionGeneration();
    ctx->session = new SftpSession(this);
    _contexts.insert(transport, ctx);

    connect(transport, &QObject::destroyed, this, [this, transport]() {
        removeContext(transport);
    });
    connect(transport, &ITransport::connected, this, [this, transport]() {
        Context* c = _contexts.value(transport, nullptr);
        if (!c)
            return;
        if (c->generation != transport->connectionGeneration()) {
            if (_activeTransport == transport)
                invalidateActions();
            c->transfers.clear();
            c->batchError.clear();
            c->generation = transport->connectionGeneration();
            c->entries.clear();
            c->connected = false;
        }
        if (c->session && c->session->canStartConnection())
            connectSftp(c);
        if (_activeTransport == transport) {
            syncActiveModel();
            emit stateChanged();
        }
    });
    connect(transport, &ITransport::disconnected, this, [this, transport]() {
        Context* c = _contexts.value(transport, nullptr);
        if (!c)
            return;
        c->connected = false;
        c->transfers.clear();
        c->batchError.clear();
        c->busy = false;
        c->transferActive = false;
        c->entries.clear();
        c->statusMessage = tr("SSH session disconnected.");
        if (c->session)
            c->session->disconnectFromHost(false);
        if (_activeTransport == transport) {
            invalidateActions();
            _showTransferBar = false;
            _progressDelayTimer.stop();
            syncActiveModel();
            emit stateChanged();
            emit transferChanged();
        }
        emit fileTransferReadinessChanged(transport);
    });

    SftpSession* sftp = ctx->session;
    connect(sftp, &SftpSession::connected, this, [this, transport](const QString& homePath) {
        Context* c = _contexts.value(transport, nullptr);
        if (!c)
            return;
        c->connected = true;
        c->busy = true;
        c->currentPath = homePath.isEmpty() ? QStringLiteral("/") : homePath;
        c->statusMessage = tr("Loading %1…").arg(c->currentPath);
        c->session->listDirectory(c->currentPath);
        if (_activeTransport == transport)
            emit stateChanged();
        emit fileTransferReadinessChanged(transport);
    });
    connect(sftp, &SftpSession::disconnected, this, [this, transport]() {
        Context* c = _contexts.value(transport, nullptr);
        if (!c)
            return;
        c->connected = false;
        c->transfers.clear();
        c->batchError.clear();
        c->busy = false;
        c->transferActive = false;
        if (_activeTransport == transport) {
            invalidateActions();
            _showTransferBar = false;
            _progressDelayTimer.stop();
            emit stateChanged();
            emit transferChanged();
        }
        emit fileTransferReadinessChanged(transport);
    });
    connect(sftp, &SftpSession::directoryListed, this,
            [this, transport](const QString& path, const QVector<SftpFileInfo>& entries) {
        Context* c = _contexts.value(transport, nullptr);
        if (!c)
            return;
        if (_activeTransport == transport && c->currentPath != path)
            invalidateActions();
        c->currentPath = path.isEmpty() ? QStringLiteral("/") : path;
        c->entries = entries;
        c->busy = false;
        c->statusMessage = c->batchError.isEmpty() ? tr("%1 items").arg(entries.size())
                                                     : std::exchange(c->batchError, {});
        if (_activeTransport == transport) {
            syncActiveModel();
            emit stateChanged();
        }
    });
    connect(sftp, &SftpSession::transferProgress, this,
            [this, transport](const QString& remotePath, quint64 transferred, quint64 total) {
        Context* c = _contexts.value(transport, nullptr);
        if (!c)
            return;
        c->transferActive = true;
        c->transferProgress = total > 0 ? std::clamp(static_cast<double>(transferred) / static_cast<double>(total), 0.0, 1.0) : 0.0;
        const QString base = remotePath.section(QLatin1Char('/'), -1);
        c->transferText = total > 0
            ? QStringLiteral("%1 (%2 / %3)").arg(base, formatSize(transferred), formatSize(total))
            : QStringLiteral("%1 (%2)").arg(base, formatSize(transferred));
        if (_activeTransport == transport) {
            if (!_showTransferBar && !_progressDelayTimer.isActive())
                _progressDelayTimer.start();
            emit transferChanged();
        }
    });
    connect(sftp, &SftpSession::operationFinished, this,
            [this, transport](const QString& operation, const QString& remotePath) {
        Context* c = _contexts.value(transport, nullptr);
        if (!c)
            return;
        if (!c->transfers.isEmpty()) {
            const auto& item = c->transfers.at(c->transferIndex);
            if (remotePath != item.remotePath || operation != (item.download ? "download" : "upload"))
                return;
            if (++c->transferIndex < c->transfers.size()) {
                startNextTransfer(c);
                if (_activeTransport == transport && c->transferActive)
                    emit transferChanged();
                return;
            }
        }
        c->transfers.clear();
        c->busy = c->connected;
        c->transferActive = false;
        c->transferProgress = 0.0;
        c->transferText.clear();
        c->statusMessage = tr("%1 completed: %2").arg(operation, remotePath.section(QLatin1Char('/'), -1));
        if (c->connected && c->session)
            c->session->listDirectory(c->currentPath);
        if (_activeTransport == transport) {
            _showTransferBar = false;
            _progressDelayTimer.stop();
            emit stateChanged();
            emit transferChanged();
        }
    });
    connect(sftp, &SftpSession::errorOccurred, this,
            [this, transport](const QString& message) {
        Context* c = _contexts.value(transport, nullptr);
        if (!c)
            return;
        // 批次遇错即停，刷新已完成的条目时保留失败原因。
        c->busy = !c->transfers.isEmpty() && c->connected;
        c->transfers.clear();
        c->batchError = c->busy ? message : QString{};
        if (c->busy)
            c->session->listDirectory(c->currentPath);
        c->transferActive = false;
        c->statusMessage = message;
        if (_activeTransport == transport) {
            _showTransferBar = false;
            _progressDelayTimer.stop();
            emit stateChanged();
            emit transferChanged();
        }
    });
    // 传输被中止或静默失败时既无 operationFinished 也无 errorOccurred；
    // 队列空闲且批次没有前进时结束批次，避免面板和 MCP 文件传输一直被占用。
    connect(sftp, &SftpSession::commandQueueIdle, this, [this, transport]() {
        Context* c = _contexts.value(transport, nullptr);
        if (!c || c->transfers.isEmpty())
            return;
        // 延后一轮：之前已投递的下一项完成通知会先被处理。
        const qsizetype index = c->transferIndex;
        const quint64 generation = c->generation;
        QMetaObject::invokeMethod(this, [this, transport, index, generation]() {
            Context* c = _contexts.value(transport, nullptr);
            if (!c || c->transfers.isEmpty() || c->transferIndex != index || c->generation != generation
                || !c->session || !c->session->isCommandQueueIdle())
                return;
            c->transfers.clear();
            c->busy = c->connected;
            c->transferActive = false;
            c->transferProgress = 0.0;
            c->transferText.clear();
            c->batchError = c->busy ? tr("Transfer stopped before completion.") : QString{};
            c->statusMessage = tr("Transfer stopped before completion.");
            if (c->busy)
                c->session->listDirectory(c->currentPath);
            if (_activeTransport == transport) {
                _showTransferBar = false;
                _progressDelayTimer.stop();
                emit stateChanged();
                emit transferChanged();
            }
        }, Qt::QueuedConnection);
    });

    return ctx;
}

void SftpPanelController::connectSftp(Context* ctx)
{
    if (!ctx || !ctx->transport || !ctx->session)
        return;
    if (!ctx->transport->isConnected())
        return;
    ctx->busy = true;
    ctx->statusMessage = tr("Connecting SFTP…");
    ctx->session->connectToHost(
        ctx->transport->sessionConfig(),
        ctx->transport->serverHostKeyFingerprint(),
        ctx->transport->knownHostsPath());
}

void SftpPanelController::syncActiveModel()
{
    if (Context* ctx = activeContext()) {
        _fileModel->setEntries(ctx->entries);
    } else {
        _fileModel->clear();
    }
}

void SftpPanelController::removeContext(SshTransport* transport)
{
    Context* ctx = _contexts.take(transport);
    if (!ctx)
        return;
    if (ctx->session) {
        ctx->session->disconnectFromHost(true);
        ctx->session->deleteLater();
    }
    delete ctx;
    // destroyed 发出时 QPointer 已清空。
    if (!_activeTransport || _activeTransport == transport) {
        invalidateActions();
        _activeTransport = nullptr;
        _showTransferBar = false;
        _progressDelayTimer.stop();
        syncActiveModel();
        emit stateChanged();
        emit transferChanged();
    }
}

SftpSession* SftpPanelController::prepareFileTransferSession(SshTransport* transport, const QString& title)
{
    if (!transport || !transport->isConnected())
        return nullptr;
    Context* ctx = ensureContext(transport, title);
    if (!ctx->connected && ctx->session && ctx->session->canStartConnection())
        connectSftp(ctx);
    return ctx->session;
}

SftpSession* SftpPanelController::fileTransferSession(SshTransport* transport) const
{
    Context* ctx = _contexts.value(transport, nullptr);
    if (!ctx || !ctx->session || !ctx->connected || !ctx->transfers.isEmpty())
        return nullptr;
    return ctx->session->isConnected() && ctx->session->isCommandQueueIdle() ? ctx->session : nullptr;
}

bool SftpPanelController::uploadAuthorizedFile(SshTransport* transport, const SftpFileUploadRequest& request)
{
    SftpSession* session = fileTransferSession(transport);
    return session && session->uploadAuthorizedFile(request);
}

void SftpPanelController::navigateTo(const QString& remotePath)
{
    Context* ctx = activeContext();
    if (!ctx || !ctx->canOperate())
        return;
    const QString cleaned = remotePath.trimmed().isEmpty() ? QStringLiteral("/") : remotePath.trimmed();
    ctx->busy = true;
    ctx->statusMessage = tr("Loading %1…").arg(cleaned);
    ctx->session->listDirectory(cleaned);
    emit stateChanged();
}

void SftpPanelController::navigateUp()
{
    Context* ctx = activeContext();
    if (!ctx)
        return;
    navigateTo(parentRemotePath(ctx->currentPath));
}

void SftpPanelController::refresh()
{
    Context* ctx = activeContext();
    if (!ctx)
        return;
    if (!ctx->connected && ctx->transport && ctx->transport->isConnected() && ctx->session->canStartConnection()) {
        connectSftp(ctx);
        emit stateChanged();
        return;
    }
    navigateTo(ctx->currentPath);
}

void SftpPanelController::uploadLocalPaths(const QStringList& localPaths)
{
    Context* ctx = activeContext();
    if (!ctx || !ctx->connected || !ctx->session || localPaths.isEmpty())
        return;
    // 已有列表刷新、删除或传输在途时拒绝，避免与进行中的操作交错。
    if (ctx->busy || ctx->transferActive) {
        ctx->statusMessage = tr("Another SFTP operation is in progress.");
        emit stateChanged();
        return;
    }

    QSet<QString> remoteNames;
    for (const SftpFileInfo& entry : std::as_const(ctx->entries))
        remoteNames.insert(entry.name);

    QVector<TransferItem> items;
    QSet<QString> batchNames;
    int overwriteCount = 0;
    int skippedCount = 0;
    for (const QString& rawPath : localPaths) {
        const QFileInfo info(rawPath);
        // 跳过顶层符号链接与非普通文件/目录（设备、管道等），与旧 SftpPanel 一致。
        if (!info.exists() || info.isSymLink() || (!info.isFile() && !info.isDir())) {
            ++skippedCount;
            continue;
        }
        const QString name = info.fileName();
        // 本地文件名会成为远端路径组件，必须是安全的单级名称。
        if (!isSafeSftpEntryName(name) || batchNames.contains(name)) {
            ++skippedCount;
            continue;
        }
        batchNames.insert(name);
        if (remoteNames.contains(name))
            ++overwriteCount;
        items.append({info.absoluteFilePath(), joinRemotePath(ctx->currentPath, name), info.isDir()});
    }

    if (items.isEmpty()) {
        ctx->statusMessage = tr("No local files or folders were available to upload.");
        emit stateChanged();
        return;
    }

    const QString targetDir = ctx->currentPath;
    const auto startUpload = [this, items, targetDir, skippedCount](Context* current) {
        // 确认期间切换了远端目录时，原目标路径与重名统计都已失效。
        if (current->currentPath != targetDir)
            return;
        current->transferText = items.size() == 1
            ? tr("Uploading %1…").arg(items.first().remotePath.section(QLatin1Char('/'), -1))
            : tr("Uploading %1 items…").arg(items.size());
        if (skippedCount > 0)
            current->statusMessage = tr("Skipped %1 item(s) that cannot be uploaded.").arg(skippedCount);
        startBatch(current, items);
    };

    if (overwriteCount > 0) {
        confirmAction(tr("Replace remote files"),
                      tr("%1 remote item(s) already exist. Merge or replace them?").arg(overwriteCount),
                      tr("Replace"), startUpload);
        return;
    }
    startUpload(ctx);
}

void SftpPanelController::startBatch(Context* ctx, const QVector<TransferItem>& items)
{
    ctx->busy = ctx->transferActive = true;
    ctx->transfers = items;
    ctx->transferIndex = 0;
    if (!_progressDelayTimer.isActive())
        _progressDelayTimer.start();
    startNextTransfer(ctx);
    emit stateChanged();
    emit transferChanged();
}

void SftpPanelController::startNextTransfer(Context* ctx)
{
    ctx->transferProgress = 0.0;
    const auto& item = ctx->transfers.at(ctx->transferIndex);
    if (item.download) {
        // 排队期间本地目标可能变化，不覆盖未经确认的新文件。
        const QFileInfo target(item.localPath);
        if (target.isSymLink() || (!item.overwrite && target.exists())) {
            ctx->statusMessage = tr("Download stopped: local target changed: %1").arg(item.localPath);
            ctx->transfers.clear();
            ctx->busy = ctx->transferActive = false;
            if (ctx == activeContext()) {
                _progressDelayTimer.stop();
                _showTransferBar = false;
                emit stateChanged();
                emit transferChanged();
            }
            return;
        }
        ctx->transferText = tr("Downloading %1…").arg(target.fileName());
        if (item.directory)
            ctx->session->downloadDirectory(item.remotePath, item.localPath);
        else
            ctx->session->downloadFile(item.remotePath, item.localPath);
    } else if (item.directory) {
        ctx->session->uploadDirectory(item.localPath, item.remotePath);
    } else {
        ctx->session->uploadFile(item.localPath, item.remotePath);
    }
}

void SftpPanelController::uploadLocalUrls(const QList<QUrl>& urls)
{
    QStringList paths;
    for (const QUrl& url : urls) {
        if (url.isLocalFile())
            paths.append(url.toLocalFile());
    }
    uploadLocalPaths(paths);
}

void SftpPanelController::downloadEntries(const QStringList& paths, const QUrl& localDirUrl)
{
    Context* ctx = activeContext();
    if (!ctx || !ctx->canOperate() || ctx->busy || paths.isEmpty() || !localDirUrl.isLocalFile())
        return;
    QSet<QString> selected(paths.cbegin(), paths.cend());
    QVector<SftpFileInfo> entries;
    for (const auto& entry : std::as_const(ctx->entries)) {
        if (selected.remove(entry.path) && !entry.symbolicLink)
            entries.append(entry);
    }
    if (!selected.isEmpty()) {
        // 选择对话框期间目录可能已刷新，选中项不再存在时提示而非静默放弃。
        ctx->statusMessage = tr("Download cancelled: %1 selected item(s) no longer exist.").arg(selected.size());
        emit stateChanged();
        return;
    }
    queueDownloads(ctx, entries, localDirUrl.toLocalFile());
}

void SftpPanelController::downloadRemoteEntry(const QString& remotePath, bool isDirectory,
                                              const QString& localDirPath)
{
    Context* ctx = activeContext();
    if (!ctx || !ctx->canOperate() || remotePath.isEmpty())
        return;
    SftpFileInfo entry;
    entry.name = remotePath.section(QLatin1Char('/'), -1);
    entry.path = remotePath;
    entry.directory = isDirectory;
    queueDownloads(ctx, {entry}, localDirPath);
}

void SftpPanelController::queueDownloads(Context* ctx, const QVector<SftpFileInfo>& entries,
                                         const QString& directory)
{
    if (directory.isEmpty())
        return;
    if (entries.isEmpty()) {
        ctx->statusMessage = QCoreApplication::translate("SftpPanel", "Symbolic links cannot be downloaded directly. Select other items, or follow the link on the remote host.");
        emit stateChanged();
        return;
    }
    QVector<TransferItem> items;
    int overwrites = 0;
    for (const auto& entry : entries) {
        const auto local = sftpDownloadChildPath(directory, entry.name);
        if (!local || QFileInfo(*local).isSymLink()) {
            ctx->statusMessage = QCoreApplication::translate("SftpPanel", "Error: unsafe remote file name.");
            emit stateChanged();
            return;
        }
        const bool exists = QFileInfo::exists(*local);
        overwrites += exists;
        items.append({*local, entry.path, entry.directory, true, exists});
    }
    const auto start = [this, items, path = ctx->currentPath](Context* current) {
        if (current->currentPath != path)
            return;
        startBatch(current, items);
    };
    if (overwrites) {
        const auto message = items.size() == 1
            ? tr("Local target already exists:\n%1\nOverwrite it?").arg(items.first().localPath)
            : QCoreApplication::translate("SftpPanel", "%1 local item(s) already exist. Overwrite them?").arg(overwrites);
        confirmAction(tr("Overwrite local file"), message, tr("Overwrite"), start);
    } else {
        start(ctx);
    }
}

void SftpPanelController::createDirectory(const QString& folderName)
{
    Context* ctx = activeContext();
    const QString trimmed = folderName.trimmed();
    if (!ctx || !ctx->canOperate() || !isSafeSftpEntryName(trimmed))
        return;
    ctx->busy = true;
    ctx->session->createDirectory(joinRemotePath(ctx->currentPath, trimmed));
    emit stateChanged();
}

void SftpPanelController::createFile(const QString& fileName)
{
    Context* ctx = activeContext();
    const QString trimmed = fileName.trimmed();
    if (!ctx || !ctx->canOperate() || !isSafeSftpEntryName(trimmed))
        return;
    ctx->busy = true;
    ctx->session->createFile(joinRemotePath(ctx->currentPath, trimmed));
    emit stateChanged();
}

void SftpPanelController::renameEntry(const QString& remotePath, const QString& newName)
{
    Context* ctx = activeContext();
    const QString trimmed = newName.trimmed();
    if (!ctx || !ctx->canOperate() || remotePath.isEmpty() || !isSafeSftpEntryName(trimmed))
        return;
    const QString target = joinRemotePath(parentRemotePath(remotePath), trimmed);
    ctx->busy = true;
    ctx->session->renameEntry(remotePath, target);
    emit stateChanged();
}

void SftpPanelController::changePermissions(const QString& remotePath, quint32 permissions)
{
    Context* ctx = activeContext();
    if (!ctx || !ctx->canOperate() || remotePath.isEmpty())
        return;
    ctx->busy = true;
    ctx->session->changePermissions(remotePath, permissions & 07777u);
    emit stateChanged();
}

void SftpPanelController::removeEntry(const QString& remotePath, bool isDirectory)
{
    Context* ctx = activeContext();
    if (!ctx || !ctx->canOperate() || remotePath.isEmpty())
        return;
    confirmAction(tr("Delete remote entry"),
                  tr("Delete %1 on remote host?").arg(remotePath), tr("Delete"),
                  [this, remotePath, isDirectory](Context* current) {
        current->busy = true;
        current->session->removeEntry(remotePath, isDirectory);
        emit stateChanged();
    });
}

void SftpPanelController::copyPathToClipboard(const QString& remotePath) const
{
    if (QClipboard* cb = QGuiApplication::clipboard())
        cb->setText(remotePath);
}

void SftpPanelController::requestPastePathToTerminal()
{
    if (connected())
        emit pastePathToTerminalRequested(currentPath());
}

void SftpPanelController::requestSyncTerminalToSftpPath()
{
    if (connected())
        emit syncTerminalPathRequested(currentPath());
}

void SftpPanelController::requestSyncSftpFromTerminalPath()
{
    if (Context* ctx = activeContext(); ctx && ctx->connected && !ctx->busy) {
        ctx->busy = true;
        ctx->statusMessage = tr("Reading terminal directory…");
        emit stateChanged();
        emit syncSftpFromTerminalRequested();
    }
}

void SftpPanelController::onTerminalPathResolved(SshTransport* transport, const QString& path)
{
    Context* ctx = _contexts.value(transport, nullptr);
    if (!ctx || !ctx->connected || !ctx->session)
        return;
    if (path.trimmed().isEmpty()) {
        onTerminalPathLookupFailed(transport);
        return;
    }
    ctx->session->listDirectory(path);
}

void SftpPanelController::onTerminalPathLookupFailed(SshTransport* transport)
{
    Context* ctx = _contexts.value(transport, nullptr);
    if (!ctx)
        return;
    ctx->busy = false;
    ctx->statusMessage = tr("Failed to read terminal working directory.");
    if (_activeTransport == transport)
        emit stateChanged();
}

QString SftpPanelController::parentRemotePath(const QString& path)
{
    QString normalized = path;
    while (normalized.size() > 1 && normalized.endsWith(QLatin1Char('/')))
        normalized.chop(1);
    const qsizetype slash = normalized.lastIndexOf(QLatin1Char('/'));
    if (slash <= 0)
        return QStringLiteral("/");
    return normalized.left(slash);
}

QString SftpPanelController::joinRemotePath(const QString& dir, const QString& name)
{
    if (dir.isEmpty() || dir == QStringLiteral("/"))
        return QStringLiteral("/") + name;
    return dir.endsWith(QLatin1Char('/')) ? (dir + name) : (dir + QLatin1Char('/') + name);
}

} // namespace NovaTerm::Ui
