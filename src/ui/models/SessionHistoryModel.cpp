#include "SessionHistoryModel.h"

#include "session/RuntimeConfigCodec.h"
#include "credential/CredentialStore.h"

#include <QDateTime>
#include <QDir>
#include <QStandardPaths>
#include <QUuid>

namespace NovaTerm::Ui {

QString SessionHistoryModel::defaultStorePath()
{
    // 与旧 Widgets 版 SessionPanel 保持完全一致的持久化路径（AppDataLocation/session-history.json），
    // 确保历史会话记录与凭据引用在两套 UI 间无缝共享。
    QString base = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (base.isEmpty())
        base = QDir::homePath() + QStringLiteral("/.local/share/NovaTerm/NovaTerm");
    QDir dir(base);
    dir.mkpath(QStringLiteral("."));
    return dir.filePath(QStringLiteral("session-history.json"));
}

SessionHistoryModel::SessionHistoryModel(const QString& storeFilePath, QObject* parent)
    : QAbstractListModel(parent)
    , _store(storeFilePath.isEmpty() ? defaultStorePath() : storeFilePath)
{
    reload();
}

namespace {

// 侧栏分组顺序（与旧 SessionPanel 一致）。
constexpr TransportKind GroupOrder[] = {
    TransportKind::LocalShell,
    TransportKind::Ssh,
    TransportKind::Serial,
    TransportKind::Telnet,
    TransportKind::Custom,
};

} // namespace

int SessionHistoryModel::rowCount(const QModelIndex& parent) const
{
    if (parent.isValid())
        return 0;
    return static_cast<int>(_rows.size());
}

QVariant SessionHistoryModel::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= _rows.size())
        return {};
    const Row& row = _rows.at(index.row());
    const auto kind = static_cast<TransportKind>(row.kind);
    if (row.header) {
        switch (role) {
        case SessionIdRole:          return QString{};
        case TitleRole:              return groupTitleFor(kind);
        case SubtitleRole:           return QString{};
        case ProtocolNameRole:       return protocolNameFor(kind);
        case TransportKindRole:      return row.kind;
        case CredentialRefRole:      return QString{};
        case RelaxedPermissionsRole: return false;
        case IsGroupRole:            return true;
        case ExpandedRole:           return row.expanded;
        case GroupCountRole:         return row.memberCount;
        }
        return {};
    }

    if (row.srcIndex < 0 || row.srcIndex >= _allSessions.size())
        return {};
    const SessionRestoreMetadata& meta = _allSessions.at(row.srcIndex);
    const DisplayCache& cache = _display.at(row.srcIndex);
    switch (role) {
    case SessionIdRole:          return cache.sessionId;
    case TitleRole:              return cache.title;
    case SubtitleRole:           return cache.subtitle;
    case ProtocolNameRole:       return protocolNameFor(kind);
    case TransportKindRole:      return row.kind;
    case CredentialRefRole:      return meta.runtimeSnapshot.credentialRef;
    case RelaxedPermissionsRole: return meta.mcpRelaxedPermissions;
    case IsGroupRole:            return false;
    case ExpandedRole:           return false;
    case GroupCountRole:         return 0;
    }
    return {};
}

QHash<int, QByteArray> SessionHistoryModel::roleNames() const
{
    return {
        {SessionIdRole,          "sessionId"},
        {TitleRole,              "title"},
        {SubtitleRole,           "subtitle"},
        {ProtocolNameRole,       "protocol"},
        {TransportKindRole,      "transportKind"},
        {CredentialRefRole,      "credentialRef"},
        {RelaxedPermissionsRole, "relaxedPermissions"},
        {IsGroupRole,            "isGroup"},
        {ExpandedRole,           "expanded"},
        {GroupCountRole,         "groupCount"},
    };
}

void SessionHistoryModel::setFilterText(const QString& text)
{
    if (_filterText == text)
        return;
    _filterText = text;
    emit filterTextChanged();
    rebuildRows();
}

void SessionHistoryModel::reload()
{
    _allSessions = _store.load();
    rebuildCaches();
    rebuildRows();
}

void SessionHistoryModel::retranslate()
{
    rebuildRows();
}

SessionHistoryModel::DisplayCache SessionHistoryModel::makeDisplayCache(const SessionRestoreMetadata& meta)
{
    DisplayCache cache;
    cache.sessionId = meta.sessionId.toString(QUuid::WithoutBraces);
    cache.title = displayTitleFor(meta);
    cache.subtitle = displaySubtitleFor(meta);
    cache.searchKey = (cache.title + QLatin1Char('\n') + cache.subtitle + QLatin1Char('\n')
                       + protocolNameFor(meta.runtimeSnapshot.transportKind)).toLower();
    return cache;
}

void SessionHistoryModel::rebuildCaches()
{
    _display.clear();
    _display.reserve(_allSessions.size());
    for (const auto& meta : _allSessions)
        _display.append(makeDisplayCache(meta));
}

void SessionHistoryModel::rebuildRows()
{
    Q_ASSERT(_display.size() == _allSessions.size());
    const QString needle = _filterText.trimmed().toLower();
    const bool searching = !needle.isEmpty();

    beginResetModel();
    _rows.clear();
    for (TransportKind kind : GroupOrder) {
        const int kindInt = static_cast<int>(kind);
        const bool expanded = searching || !_collapsedGroups.contains(kindInt);
        const int headerPos = static_cast<int>(_rows.size());
        int members = 0;
        for (int i = 0; i < _allSessions.size(); ++i) {
            if (_allSessions.at(i).runtimeSnapshot.transportKind != kind
                || (searching && !_display.at(i).searchKey.contains(needle)))
                continue;
            if (members++ == 0)
                _rows.append(Row{true, kindInt, -1, 0, expanded});
            if (expanded)
                _rows.append(Row{false, kindInt, i, 0, false});
        }
        if (members > 0)
            _rows[headerPos].memberCount = members;
    }
    endResetModel();
    emit countChanged();
}

void SessionHistoryModel::toggleGroup(int transportKind)
{
    if (_collapsedGroups.contains(transportKind))
        _collapsedGroups.remove(transportKind);
    else
        _collapsedGroups.insert(transportKind);
    rebuildRows();
}

QVariantMap SessionHistoryModel::sessionDataForEdit(const QString& sessionId) const
{
    const auto found = findById(sessionId);
    if (!found)
        return {};
    const auto& rt = found->runtimeSnapshot;
    QVariantMap out = rt.transport;
    out.insert(QStringLiteral("sessionId"), sessionId);
    out.insert(QStringLiteral("transportKind"), static_cast<int>(rt.transportKind));
    out.insert(QStringLiteral("title"), rt.title);
    return out;
}

QString SessionHistoryModel::sshSecret(const RuntimeConfig& runtime) const
{
    if (!_credentials || runtime.credentialRef.isEmpty())
        return {};
    const auto secret = _credentials->get(runtime.credentialRef);
    return secret ? QString::fromUtf8(*secret) : QString{};
}

bool SessionHistoryModel::updateSession(const QString& sessionId, const RuntimeConfig& runtime,
                                        const QString& secret)
{
    const auto previous = findById(sessionId);
    if (!previous || previous->runtimeSnapshot.transportKind != runtime.transportKind)
        return false;
    const auto& old = previous->runtimeSnapshot;
    RuntimeConfig updated = runtime;
    if (runtime.transportKind == TransportKind::Ssh) {
        const auto before = NovaTerm::RuntimeConfigCodec::toSsh(old);
        const auto after = NovaTerm::RuntimeConfigCodec::toSsh(runtime);
        if (!secret.isEmpty()) {
            // 先写独立引用，历史文件提交成功后再释放旧凭据。
            const QString ref = QStringLiteral("history-") + QUuid::createUuid().toString(QUuid::WithoutBraces);
            if (!_credentials || !_credentials->put(ref, secret.toUtf8()))
                return false;
            updated.credentialRef = ref;
        } else if (before.host == after.host && before.port == after.port
                   && before.username == after.username && before.authMethod == after.authMethod
                   && before.privateKeyPath == after.privateKeyPath) {
            updated.credentialRef = old.credentialRef;
        }
    }
    // 密钥环可能进入嵌套事件循环，操作后再核对原记录。
    for (qsizetype srcIndex = 0; srcIndex < _allSessions.size(); ++srcIndex) {
        auto& meta = _allSessions[srcIndex];
        if (meta.sessionId != previous->sessionId)
            continue;
        if (meta.runtimeSnapshot.transport != old.transport || meta.runtimeSnapshot.credentialRef != old.credentialRef)
            break;
        const bool relaxed = meta.mcpRelaxedPermissions;
        if (old.transport != updated.transport)
            meta.mcpRelaxedPermissions = false;
        meta.runtimeSnapshot = updated;
        if (!saveAll()) {
            meta.runtimeSnapshot = old;
            meta.mcpRelaxedPermissions = relaxed;
            break;
        }
        _display[srcIndex] = makeDisplayCache(meta);
        rebuildRows();
        if (_credentials && !old.credentialRef.isEmpty() && old.credentialRef != updated.credentialRef)
            _credentials->remove(old.credentialRef);
        return true;
    }
    if (_credentials && !secret.isEmpty() && !updated.credentialRef.isEmpty())
        _credentials->remove(updated.credentialRef);
    return false;
}

QString SessionHistoryModel::groupTitleFor(TransportKind kind)
{
    switch (kind) {
    case TransportKind::LocalShell: return tr("Local terminals");
    case TransportKind::Ssh:        return tr("SSH hosts");
    case TransportKind::Serial:     return tr("Serial ports");
    case TransportKind::Telnet:     return tr("Telnet hosts");
    default:                        return tr("Other sessions");
    }
}

bool SessionHistoryModel::saveAll()
{
    return _store.save(_allSessions);
}

QString SessionHistoryModel::runtimeKey(const RuntimeConfig& runtime)
{
    const auto& values = runtime.transport;
    switch (runtime.transportKind) {
    case TransportKind::LocalShell:
        return QStringLiteral("local:%1:%2")
            .arg(values.value(QStringLiteral("shellType")).toInt())
            .arg(values.value(QStringLiteral("wslDistribution")).toString());
    case TransportKind::Ssh:
        return QStringLiteral("ssh:%1@%2:%3:%4")
            .arg(values.value(QStringLiteral("username")).toString(),
                 values.value(QStringLiteral("host")).toString())
            .arg(values.value(QStringLiteral("port")).toUInt())
            .arg(values.value(QStringLiteral("authMethod")).toString());
    case TransportKind::Serial:
        return QStringLiteral("serial:%1:%2")
            .arg(values.value(QStringLiteral("portName")).toString())
            .arg(values.value(QStringLiteral("baudRate")).toInt());
    case TransportKind::Telnet:
        return QStringLiteral("telnet:%1:%2")
            .arg(values.value(QStringLiteral("host")).toString())
            .arg(values.value(QStringLiteral("port")).toUInt());
    case TransportKind::Custom:
        return QStringLiteral("custom:%1").arg(runtime.profileId);
    }
    return {};
}

QString SessionHistoryModel::recordSession(const RuntimeConfig& runtime,
                                           const QString& credentialRef, const QString& secret)
{
    const QString key = runtimeKey(runtime);
    int existingIndex = -1;
    if (!key.isEmpty()) {
        for (int i = 0; i < _allSessions.size(); ++i) {
            if (runtimeKey(_allSessions.at(i).runtimeSnapshot) == key) {
                existingIndex = i;
                break;
            }
        }
    }

    if (existingIndex >= 0) {
        // 与旧 Widgets 版 SessionPanel::upsert 保持一致：同一连接目标原位更新并复用 sessionId。
        const SessionId existingId = _allSessions.at(existingIndex).sessionId;
        const RuntimeConfig old = _allSessions.at(existingIndex).runtimeSnapshot;
        RuntimeConfig updated = runtime;
        QString newCredentialRef;
        if (runtime.transportKind == TransportKind::Ssh && !secret.isEmpty()) {
            if (_credentials) {
                const QString ref = QStringLiteral("history-") + QUuid::createUuid().toString(QUuid::WithoutBraces);
                if (_credentials->put(ref, secret.toUtf8())) {
                    newCredentialRef = ref;
                    updated.credentialRef = ref;
                }
            }
        } else {
            updated.credentialRef = credentialRef;
        }

        // 密钥环操作可能进入嵌套事件循环，写盘前重新按 sessionId 核对原记录。
        int targetIdx = -1;
        for (int i = 0; i < _allSessions.size(); ++i) {
            if (_allSessions.at(i).sessionId == existingId
                && _allSessions.at(i).runtimeSnapshot.transport == old.transport
                && _allSessions.at(i).runtimeSnapshot.credentialRef == old.credentialRef) {
                targetIdx = i;
                break;
            }
        }
        if (targetIdx >= 0) {
            auto& meta = _allSessions[targetIdx];
            const bool oldRelaxed = meta.mcpRelaxedPermissions;
            if (old.transport != updated.transport)
                meta.mcpRelaxedPermissions = false;
            meta.runtimeSnapshot = updated;
            if (!saveAll()) {
                meta.runtimeSnapshot = old;
                meta.mcpRelaxedPermissions = oldRelaxed;
                if (_credentials && !newCredentialRef.isEmpty())
                    _credentials->remove(newCredentialRef);
                return {};
            }
            _display[targetIdx] = makeDisplayCache(meta);
            rebuildRows();
            if (_credentials && !old.credentialRef.isEmpty() && old.credentialRef != updated.credentialRef)
                _credentials->remove(old.credentialRef);
            return existingId.toString(QUuid::WithoutBraces);
        }
        if (_credentials && !newCredentialRef.isEmpty())
            _credentials->remove(newCredentialRef);
    }

    SessionRestoreMetadata meta;
    meta.sessionId = QUuid::createUuid();
    meta.runtimeSnapshot = runtime;
    meta.runtimeSnapshot.credentialRef = credentialRef;
    if (_credentials && !secret.isEmpty() && runtime.transportKind == TransportKind::Ssh) {
        const QString ref = QStringLiteral("history-") + meta.sessionId.toString(QUuid::WithoutBraces);
        if (_credentials->put(ref, secret.toUtf8()))
            meta.runtimeSnapshot.credentialRef = ref;
    }
    meta.mcpRelaxedPermissions = false;

    _allSessions.prepend(meta);
    _display.prepend(makeDisplayCache(meta));
    if (!saveAll()) {
        _allSessions.removeFirst();
        _display.removeFirst();
        if (_credentials && !secret.isEmpty() && !meta.runtimeSnapshot.credentialRef.isEmpty())
            _credentials->remove(meta.runtimeSnapshot.credentialRef);
        return {};
    }
    rebuildRows();
    return meta.sessionId.toString(QUuid::WithoutBraces);
}

bool SessionHistoryModel::removeSession(const QString& sessionId)
{
    for (int i = 0; i < _allSessions.size(); ++i) {
        if (_allSessions.at(i).sessionId.toString(QUuid::WithoutBraces) == sessionId) {
            const auto removed = _allSessions.takeAt(i);
            if (!saveAll()) {
                _allSessions.insert(i, removed);
                return false;
            }
            _display.removeAt(i);
            rebuildRows();
            if (_credentials && !removed.runtimeSnapshot.credentialRef.isEmpty())
                _credentials->remove(removed.runtimeSnapshot.credentialRef);
            return true;
        }
    }
    return false;
}

bool SessionHistoryModel::setRelaxedPermissions(const QString& sessionId, bool enabled)
{
    for (auto& meta : _allSessions) {
        if (meta.sessionId.toString(QUuid::WithoutBraces) == sessionId) {
            if (meta.mcpRelaxedPermissions == enabled)
                return true;
            meta.mcpRelaxedPermissions = enabled;
            if (!saveAll()) {
                // 持久化失败时回滚内存值，避免界面与磁盘不一致。
                meta.mcpRelaxedPermissions = !enabled;
                return false;
            }
            rebuildRows();
            return true;
        }
    }
    return false;
}

std::optional<SessionRestoreMetadata> SessionHistoryModel::findById(const QString& sessionId) const
{
    for (const auto& meta : _allSessions) {
        if (meta.sessionId.toString(QUuid::WithoutBraces) == sessionId)
            return meta;
    }
    return std::nullopt;
}

bool SessionHistoryModel::containsVisibleSession(const QString& sessionId) const
{
    return rowForSessionId(sessionId) >= 0;
}

QStringList SessionHistoryModel::visibleSessionIds() const
{
    QStringList ids;
    for (const auto& row : _rows) {
        if (!row.header && row.srcIndex >= 0 && row.srcIndex < _display.size())
            ids.append(_display.at(row.srcIndex).sessionId);
    }
    return ids;
}

int SessionHistoryModel::rowForSessionId(const QString& sessionId) const
{
    if (sessionId.isEmpty())
        return -1;
    for (int i = 0; i < _rows.size(); ++i) {
        const auto& row = _rows.at(i);
        if (!row.header && row.srcIndex >= 0 && row.srcIndex < _display.size()
            && _display.at(row.srcIndex).sessionId == sessionId) {
            return i;
        }
    }
    return -1;
}

QVariantMap SessionHistoryModel::rowAt(int row) const
{
    if (row < 0 || row >= _rows.size())
        return {};
    const auto& entry = _rows.at(row);
    const QString sessionId = (!entry.header && entry.srcIndex >= 0 && entry.srcIndex < _display.size())
        ? _display.at(entry.srcIndex).sessionId
        : QString{};
    return {
        {QStringLiteral("isGroup"), entry.header},
        {QStringLiteral("expanded"), entry.expanded},
        {QStringLiteral("transportKind"), entry.kind},
        {QStringLiteral("sessionId"), sessionId},
    };
}

QString SessionHistoryModel::protocolNameFor(TransportKind kind)
{
    switch (kind) {
    case TransportKind::LocalShell: return QStringLiteral("Local");
    case TransportKind::Ssh:        return QStringLiteral("SSH");
    case TransportKind::Serial:     return QStringLiteral("Serial");
    case TransportKind::Telnet:     return QStringLiteral("Telnet");
    default:                        return QStringLiteral("Custom");
    }
}

QString SessionHistoryModel::displayTitleFor(const SessionRestoreMetadata& meta)
{
    if (!meta.runtimeSnapshot.title.trimmed().isEmpty())
        return meta.runtimeSnapshot.title.trimmed();
    switch (meta.runtimeSnapshot.transportKind) {
    case TransportKind::Ssh: {
        const auto ssh = NovaTerm::RuntimeConfigCodec::toSsh(
            meta.runtimeSnapshot, NovaTerm::RuntimeConfigCodec::DecodeMode::WithDefaults);
        return ssh.host.isEmpty() ? QStringLiteral("SSH") : ssh.host;
    }
    case TransportKind::Telnet: {
        const auto telnet = NovaTerm::RuntimeConfigCodec::toTelnet(
            meta.runtimeSnapshot, NovaTerm::RuntimeConfigCodec::DecodeMode::WithDefaults);
        return telnet.host.isEmpty() ? QStringLiteral("Telnet") : telnet.host;
    }
    case TransportKind::Serial: {
        const auto serial = NovaTerm::RuntimeConfigCodec::toSerial(
            meta.runtimeSnapshot, NovaTerm::RuntimeConfigCodec::DecodeMode::WithDefaults);
        return serial.portName.isEmpty() ? QStringLiteral("Serial") : serial.portName;
    }
    case TransportKind::LocalShell:
    default:
        return QStringLiteral("Local Shell");
    }
}

QString SessionHistoryModel::displaySubtitleFor(const SessionRestoreMetadata& meta)
{
    switch (meta.runtimeSnapshot.transportKind) {
    case TransportKind::Ssh: {
        const auto ssh = NovaTerm::RuntimeConfigCodec::toSsh(
            meta.runtimeSnapshot, NovaTerm::RuntimeConfigCodec::DecodeMode::WithDefaults);
        const QString userPrefix = ssh.username.isEmpty() ? QString() : (ssh.username + QLatin1Char('@'));
        return QStringLiteral("%1%2:%3").arg(userPrefix, ssh.host).arg(ssh.port);
    }
    case TransportKind::Telnet: {
        const auto telnet = NovaTerm::RuntimeConfigCodec::toTelnet(
            meta.runtimeSnapshot, NovaTerm::RuntimeConfigCodec::DecodeMode::WithDefaults);
        return QStringLiteral("%1:%2").arg(telnet.host).arg(telnet.port);
    }
    case TransportKind::Serial: {
        const auto serial = NovaTerm::RuntimeConfigCodec::toSerial(
            meta.runtimeSnapshot, NovaTerm::RuntimeConfigCodec::DecodeMode::WithDefaults);
        return QStringLiteral("%1 @ %2").arg(serial.portName).arg(serial.baudRate);
    }
    case TransportKind::LocalShell:
    default: {
        const QString wd = meta.runtimeSnapshot.transport.value(QStringLiteral("workingDirectory")).toString();
        return wd.isEmpty() ? QStringLiteral("Platform Default Shell") : wd;
    }
    }
}

} // namespace NovaTerm::Ui
