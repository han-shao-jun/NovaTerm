/** @file AuthorizationService.cpp @brief 单项授权事务与级联规则的唯一实现。 */
#include "AuthorizationService.h"

#include <optional>
#include <utility>

namespace NovaTerm::Mcp {

AuthorizationService::AuthorizationService(AuthorizationPorts ports)
    : _ports(std::move(ports))
{
}

bool AuthorizationService::sameBinding(const SessionBinding& left,
                                       const SessionBinding& right)
{
    return left.session == right.session
        && left.attachment == right.attachment
        && left.epoch == right.epoch
        && left.generation == right.generation
        && left.targetFingerprint == right.targetFingerprint;
}

bool AuthorizationService::executionBindingMatches(const SessionBinding& row,
                                                   const SessionBinding& current)
{
    // 读取按 attachment 作用域保留；执行类权限只对同一连接世代有效。
    return row.epoch == current.epoch
        && row.generation == current.generation
        && row.targetFingerprint == current.targetFingerprint;
}

bool AuthorizationService::readyForInput(const GrantFacts& facts)
{
    return facts.sessionRunning
        && facts.transportConnected
        && facts.transportMatchesSession
        && facts.generationMatches
        && !facts.binding.epoch.isEmpty()
        && !facts.binding.attachment.isEmpty();
}

GrantSnapshot AuthorizationService::snapshot(const ClientId& client,
                                             const GrantFacts& facts) const
{
    GrantSnapshot view;
    view.client = client;
    view.binding = facts.binding;
    if (_ports.clientVersion)
        view.accessVersion = _ports.clientVersion(client);
    const auto row = this->row(client, facts.binding.session);
    if (!row || facts.binding.session.isEmpty()
        || row->binding.attachment != facts.binding.attachment)
        return view;
    view.revision = row->revision;
    view.selection = row->selection;
    if (!executionBindingMatches(row->binding, facts.binding)) {
        view.selection.fileTransfer = false;
        view.selection.fullTerminalInput = false;
        view.selection.elevation = false;
        view.selection.clearTerminal = false;
        view.selection.relaxedPermissions = false;
    }
    return view;
}

Result<GrantSnapshot, AuthorizationError> AuthorizationService::change(
    const PermissionChange& change, const GrantFacts& facts)
{
    const auto current = snapshot(change.client, facts);
    const auto reject = [&current](AuthorizationRejection reason) {
        return Result<GrantSnapshot, AuthorizationError>{
            AuthorizationError{reason, current}};
    };

    if (!_ports.enabled || !_ports.enabled())
        return reject(AuthorizationRejection::Disabled);
    if (!_ports.knownClient || !_ports.knownClient(change.client))
        return reject(AuthorizationRejection::UnknownClient);
    if (!sameBinding(change.binding, facts.binding))
        return reject(AuthorizationRejection::StaleBinding);

    const auto row = this->row(change.client, facts.binding.session);
    const bool rowApplies = row.has_value() && !facts.binding.session.isEmpty()
        && row->binding.attachment == facts.binding.attachment;
    const quint64 expected = rowApplies ? row->revision.value() : 0;
    if (change.expectedRevision.value() != expected)
        return reject(AuthorizationRejection::StaleRevision);

    PermissionSelection selection = rowApplies ? row->selection : PermissionSelection{};
    if (rowApplies && !executionBindingMatches(row->binding, facts.binding)) {
        // 同一目标重连后，界面再次提交的修改以新连接为准：读取保留，
        // 文件传输、完整输入、提权、清空与宽松权限必须重新授权。
        selection.fileTransfer = false;
        selection.fullTerminalInput = false;
        selection.elevation = false;
        selection.clearTerminal = false;
        selection.relaxedPermissions = false;
    }

    AuthorizationRejection invalid = AuthorizationRejection::None;
    switch (change.kind) {
    case PermissionKind::ReadOutput:
        selection.read = change.selected;
        if (!change.selected) {
            selection.fullTerminalInput = false;
            selection.elevation = false;
            selection.clearTerminal = false;
            selection.relaxedPermissions = false;
            // 文件传输是独立的执行类权限，不随读取撤销；需要停止传输请在传输列单独取消。
        }
        break;
    case PermissionKind::FileTransfer:
        if (change.selected && !readyForInput(facts)) {
            invalid = AuthorizationRejection::SessionNotReady;
            break;
        }
        selection.fileTransfer = change.selected;
        break;
    case PermissionKind::FullTerminalInput:
        if (change.selected) {
            if (!readyForInput(facts)) {
                invalid = AuthorizationRejection::SessionNotReady;
                break;
            }
            // 现有界面语义：开启完整输入同时选择读取共享。
            selection.read = true;
            selection.fullTerminalInput = true;
        } else {
            selection.fullTerminalInput = false;
            selection.elevation = false;
            selection.relaxedPermissions = false;
        }
        break;
    case PermissionKind::RelaxedPermissions:
        if (change.selected) {
            if (!selection.fullTerminalInput) {
                invalid = AuthorizationRejection::InvalidSelection;
                break;
            }
            if (!readyForInput(facts)) {
                invalid = AuthorizationRejection::SessionNotReady;
                break;
            }
        }
        selection.relaxedPermissions = change.selected;
        break;
    case PermissionKind::ManagedElevation:
        if (change.selected) {
            if (!selection.fullTerminalInput) {
                invalid = AuthorizationRejection::InvalidSelection;
                break;
            }
            if (!readyForInput(facts)) {
                invalid = AuthorizationRejection::SessionNotReady;
                break;
            }
            if (_ports.credentialUpdatePending && _ports.credentialUpdatePending()) {
                invalid = AuthorizationRejection::CredentialsPending;
                break;
            }
            selection.elevation = true;
        } else {
            selection.elevation = false;
        }
        break;
    case PermissionKind::ClearTerminal:
        if (change.selected) {
            if (!selection.read) {
                invalid = AuthorizationRejection::InvalidSelection;
                break;
            }
            if (!readyForInput(facts)) {
                invalid = AuthorizationRejection::SessionNotReady;
                break;
            }
        }
        selection.clearTerminal = change.selected;
        break;
    }
    if (invalid != AuthorizationRejection::None)
        return reject(invalid);

    GrantRow next;
    next.binding = facts.binding;
    next.selection = selection;
    next.revision = GrantRevision{(rowApplies ? row->revision.value() : 0) + 1};
    saveRow(change.client, facts.binding.session, next);

    GrantSnapshot applied;
    applied.client = change.client;
    applied.binding = facts.binding;
    applied.revision = next.revision;
    applied.accessVersion = _ports.advanceClientVersion
        ? _ports.advanceClientVersion(change.client) : current.accessVersion;
    applied.selection = selection;
    return applied;
}

void AuthorizationService::saveRow(const ClientId& client, const SessionId& session, GrantRow row)
{
    if (session.isEmpty()) {
        return;
    }
    _rows[client].insert(session, std::move(row));
}

std::optional<GrantRow> AuthorizationService::row(const ClientId& client,
                                                  const SessionId& session) const
{
    const auto rows = _rows.constFind(client);
    if (rows == _rows.cend()) {
        return std::nullopt;
    }
    const auto found = rows->constFind(session);
    if (found == rows->cend()) {
        return std::nullopt;
    }
    return *found;
}

void AuthorizationService::removeSession(const SessionId& session)
{
    for (auto rows = _rows.begin(); rows != _rows.end();) {
        rows->remove(session);
        if (rows->isEmpty()) {
            rows = _rows.erase(rows);
        } else {
            ++rows;
        }
    }
}

bool AuthorizationService::initializeDefaults(const ClientId& client, const GrantFacts& facts,
    const std::function<bool()>& relaxedPreference)
{
    if (!_ports.enabled || !_ports.enabled() || !_ports.knownClient || !_ports.knownClient(client)
        || facts.binding.session.isEmpty() || !readyForInput(facts)
        || (_ports.credentialUpdatePending && _ports.credentialUpdatePending())) {
        return false;
    }
    const auto previous = row(client, facts.binding.session);
    // 同一连接的授权行包含人工撤销；刷新不能将其恢复成默认值。
    if (previous && sameBinding(previous->binding, facts.binding)) {
        return false;
    }
    PermissionSelection selection;
    selection.read = true;
    selection.fileTransfer = true;
    selection.fullTerminalInput = true;
    selection.elevation = true;
    selection.clearTerminal = true;
    selection.relaxedPermissions = relaxedPreference && relaxedPreference();
    saveRow(client, facts.binding.session,
        {facts.binding, selection, GrantRevision{previous ? previous->revision.value() + 1 : 1}});
    // 新连接仅改变自身的绑定/行修订；不能使其他会话的任务和等待失效。
    // 旧连接请求仍由绑定变化及会话级撤权回收，显式撤权/令牌重置仍推进全局版本。
    return true;
}

void AuthorizationService::removeClient(const ClientId& client)
{
    _rows.remove(client);
}

void AuthorizationService::clear()
{
    _rows.clear();
}

std::size_t AuthorizationService::size() const
{
    std::size_t count = 0;
    for (const auto& rows : _rows) {
        count += std::size_t(rows.size());
    }
    return count;
}

std::vector<std::pair<ClientId, SessionId>> AuthorizationService::revokeElevation(
    const QString& targetFingerprint)
{
    std::vector<std::pair<ClientId, SessionId>> revoked;
    for (auto clients = _rows.begin(); clients != _rows.end(); ++clients) {
        for (auto it = clients->begin(); it != clients->end(); ++it) {
            const auto fingerprint = it->binding.targetFingerprint.value_or(QString{});
            if (fingerprint != targetFingerprint || !it->selection.elevation) {
                continue;
            }
            it->selection.elevation = false;
            it->revision = GrantRevision{it->revision.value() + 1};
            revoked.emplace_back(clients.key(), it.key());
        }
    }
    return revoked;
}

std::vector<std::pair<ClientId, SessionId>> AuthorizationService::revokeAllElevation()
{
    std::vector<std::pair<ClientId, SessionId>> revoked;
    for (auto clients = _rows.begin(); clients != _rows.end(); ++clients) {
        for (auto it = clients->begin(); it != clients->end(); ++it) {
            if (!it->selection.elevation) {
                continue;
            }
            it->selection.elevation = false;
            it->revision = GrantRevision{it->revision.value() + 1};
            revoked.emplace_back(clients.key(), it.key());
        }
    }
    return revoked;
}

} // namespace NovaTerm::Mcp
