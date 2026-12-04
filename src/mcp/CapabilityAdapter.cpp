/** @file CapabilityAdapter.cpp @brief Session 事实到能力模型的唯一转换实现。 */
#include "CapabilityAdapter.h"
#include "CapabilityAdmission.h"
#include "McpAccess.h"
#include "McpProtocol.h"
#include "ObservationService.h"

#include "session/SessionInputArbiter.h"
#include "session/SessionTerminalController.h"

#include "transport/SshTransport.h"
#include "transport/SerialTransport.h"
#include <QHostAddress>
#include <QJsonArray>

namespace NovaTerm::Mcp {

bool connectedSession(const SessionDirectory::Entry& entry)
{
    return entry.state == SessionState::Running && entry.session && entry.transport
        && entry.session->state() == SessionState::Running && entry.transport->isConnected()
        && entry.session->transport() == entry.transport
        && entry.session->statistics().generation == entry.generation;
}

bool retainedLogSession(const SessionDirectory::Entry& entry)
{
    return entry.session && entry.session->core()
        && (entry.state == SessionState::Running || entry.state == SessionState::Failed
            || entry.state == SessionState::Reconnecting);
}

CapabilityFacts capabilityFacts(const SessionDirectory::Entry& entry,
                                const AccessStore& access)
{
    CapabilityFacts facts;
    facts.sessionRunning = entry.state == SessionState::Running
        && entry.session && entry.session->state() == SessionState::Running;
    facts.transportConnected = entry.transport && entry.transport->isConnected();
    facts.transportMatchesSession = entry.session
        && entry.session->transport() == entry.transport;
    facts.generationMatches = entry.session
        && entry.session->statistics().generation == entry.generation;
    facts.transferLease = entry.session
        && entry.session->inputArbiter()->hasTransferLease();
    facts.terminalOwner = entry.session
        ? entry.session->terminalController()->owner() : QString{};
    facts.shellIntegrationAvailable = entry.session
        && entry.session->terminalController()->integrated();
    facts.elevationTargetVerified = access.elevationTargetIdentityVerified(entry);
    return facts;
}

CapabilitySnapshot sessionCapabilities(const SessionDirectory::Entry& entry,
    const QString& clientId, const AccessStore& access)
{
    CapabilityContext context;
    context.client = ClientId{clientId};
    context.credentialUpdatePending = access.credentialUpdatePending();
    return CapabilityResolver::resolve(
        access.grantSnapshot(context.client, entry),
        capabilityFacts(entry, access), context);
}

QJsonObject capabilityMetadata(const CapabilitySnapshot& capability)
{
    QJsonArray names;
    for (const auto& name : capability.capabilities)
        names.append(name);
    return {{"capabilities", names},
        {"permissions", QJsonObject{{"readOutput", capability.permissions.read},
            {"fileTransfer", capability.permissions.fileTransfer},
            {"clearTerminal", capability.permissions.clearTerminal},
            {"terminalInput", capability.terminalInputAvailable},
            {"relaxedPermissions", capability.permissions.relaxedPermissions
                && capability.terminalInputAvailable},
            {"useElevation", capability.terminalInputAvailable && capability.permissions.elevation}}},
        {"availability", QJsonObject{{"inputAvailable", capability.terminalInputAvailable},
            {"disabledReason", capability.terminalInputDisabledReason},
            {"elevationAvailable", capability.elevationAvailable},
            {"elevationDisabledReason", capability.elevationDisabledReason},
            {"ownedByThisClient", capability.ownedByThisClient},
            {"controlState", capability.terminalOwner.isEmpty() ? "idle" : "controlled"}}},
        {"shellIntegration", QJsonObject{{"available", capability.shellIntegrationAvailable}}},
        {"elevationMethods", QJsonArray{}}};
}

namespace {
ReadSession readSession(const SessionDirectory::Entry& entry)
{
    ReadSession row;
    row.reference = {SessionId{entry.id}, Epoch{entry.epoch}};
    row.state = SessionDirectory::stateName(entry.state);
    row.transport = SessionDirectory::transportName(entry.kind);
    row.displayName = boundedText(entry.title, 256, &row.displayNameTruncated);
    if (entry.kind == TransportKind::Ssh) {
        const auto* ssh = qobject_cast<SshTransport*>(entry.transport.data());
        // Never pass a nickname or a DNS name off as a concrete IP address.
        const QHostAddress address(ssh ? ssh->sessionConfig().host.trimmed() : QString{});
        row.targetLabel = address.isNull() ? QStringLiteral("ssh · IP unavailable")
            : QStringLiteral("ssh · ") + address.toString();
    } else if (entry.kind == TransportKind::Serial) {
        const auto* serial = qobject_cast<SerialTransport*>(entry.transport.data());
        row.targetLabel = serial ? boundedText(serial->config().portName.trimmed(), 256)
                                 : QStringLiteral("serial · port unavailable");
    } else if (entry.kind == TransportKind::LocalShell) {
        row.targetLabel = QStringLiteral("local");
    } else {
        row.targetLabel = row.transport + QStringLiteral(" · endpoint unavailable");
    }

    row.running = connectedSession(entry);
    row.visible = row.running || retainedLogSession(entry);
    return row;
}

Result<DirectoryCursor> directoryCursor(const QString& encoded, const QByteArray& key)
{
    const auto token = verifyToken(encoded, key);
    bool revisionValid = false, grantValid = false;
    const auto revision = token ? token->value("version").toString().toULongLong(&revisionValid) : 0;
    const auto grant = token ? token->value("grant").toString().toULongLong(&grantValid) : 0;
    if (!token || token->value("kind") != "directory" || !revisionValid || !grantValid)
        return Error{ErrorCode::CursorStale};
    return DirectoryCursor{SessionId{token->value("after").toString()}, revision, ClientAccessVersion{grant}};
}

Result<ContextCursor> contextCursor(const QString& encoded, const QByteArray& key)
{
    const auto token = verifyToken(encoded, key);
    bool revisionValid = false, grantValid = false, generationValid = false;
    const auto revision = token ? token->value("revision").toString().toULongLong(&revisionValid) : 0;
    const auto grant = token ? token->value("grant").toString().toULongLong(&grantValid) : 0;
    const auto generation = token ? token->value("generation").toString().toULongLong(&generationValid) : 0;
    if (!token || token->value("kind") != "context" || !revisionValid || !grantValid || !generationValid)
        return Error{ErrorCode::CursorStale};
    return ContextCursor{{SessionId{token->value("session").toString()}, Epoch{token->value("epoch").toString()}},
        revision, ClientAccessVersion{grant}, token->value("viewport").toBool(), generation};
}
} // namespace

QString searchScopeName(SearchScope scope)
{
    if (scope == SearchScope::Viewport) {
        return QStringLiteral("viewport");
    }
    if (scope == SearchScope::RecentOutput) {
        return QStringLiteral("recent_output");
    }
    return QStringLiteral("both");
}

QJsonObject encodeSearchContextPayload(
    const CaptureId& captureId, const CaptureRecord& record, const CaptureSearchResult& found)
{
    QJsonArray matches;
    for (const auto& match : found.matches) {
        matches.append(QJsonObject{
            {"source", match.source},
            {"lineIndex", match.lineIndex},
            {"startByte", match.startByte},
            {"endByte", match.endByte}
        });
    }
    return QJsonObject{
        {"captureId", captureId.str()},
        {"revision", record.revision},
        {"matches", matches},
        {"limited", found.limited},
        {"sourceTruncated", record.sourceTruncated},
        {"outputTruncated", record.outputTruncated}
    };
}

ReadUseCaseAdapter::ReadUseCaseAdapter(Ports ports, Capabilities::CapabilityDispatcher& dispatcher,
    const Capabilities::InvocationContext& context)
    : _ports(std::move(ports)), _dispatcher(dispatcher), _context(context) {}

quint64 ReadUseCaseAdapter::directoryRevision() const { return _ports.sessions->revision(); }
ClientAccessVersion ReadUseCaseAdapter::accessVersion(const ClientId& client) const
{
    return ClientAccessVersion{_ports.access->version(client.str())};
}

QList<ReadSession> ReadUseCaseAdapter::pageAfter(const ClientId& client,
    const SessionId& after, int limit) const
{
    const auto entries = _ports.sessions->pageAfter(after.str(), limit,
        [this, &client](const SessionDirectory::Entry& entry) {
            return (connectedSession(entry) || retainedLogSession(entry))
                && _ports.access->canRead(client.str(), entry);
        });
    QList<ReadSession> rows;
    for (const auto& entry : entries) {
        auto row = readSession(entry);
        row.capabilities = sessionCapabilities(entry, client.str(), *_ports.access);
        rows.append(std::move(row));
    }
    return rows;
}

Result<ContextSummary> ReadUseCaseAdapter::readContext(const ContextQuery& query) const
{
    const auto entry = _ports.sessions->find(query.session.session.str());
    if (!entry || !entry->session || entry->epoch != query.session.epoch.str()
        || !_ports.access->canRead(query.client.str(), *entry))
        return Error{ErrorCode::SessionNotAvailable};
    if (query.cacheGeneration != entry->session->core()->cacheGeneration())
        return Error{ErrorCode::CursorStale};
    ObservationReadRequest request;
    request.sessionId = query.session.session.str();
    request.epoch = query.session.epoch.str();
    request.owner = query.owner;
    request.captureId = query.capture.str();
    request.includeViewport = query.includeViewport;
    request.sinceProvided = query.sinceRevision.has_value();
    request.sinceRevision = query.sinceRevision.value_or(0);
    request.maxBytes = query.maxBytes;
    request.maxLines = query.maxLines;
    request.freshness = NovaTerm::publishedContextSnapshotEnabled()
        ? FreshnessPolicy::BoundedStaleness : FreshnessPolicy::StrictRevision;
    const auto observed = _ports.observation->read(request, *entry);
    if (observed.status != ObservationRead::Status::Ok) {
        const auto delay = observed.status == ObservationRead::Status::Busy ? 250 : 50;
        return Error{ErrorCode::Busy, observed.status == ObservationRead::Status::BusyShort
                ? QString::fromLatin1(SnapshotNotReadyMessage) : QStringLiteral("BUSY"),
            RetryHint{true, std::chrono::milliseconds(delay)}};
    }
    ContextSummary summary;
    summary.capture = CaptureId{observed.captureId};
    summary.revision = observed.revision.toULongLong();
    summary.cacheGeneration = observed.cacheGeneration;
    summary.capturedAt = observed.capturedAt;
    summary.title = observed.title;
    summary.sourceTruncated = observed.sourceTruncated;
    if (const auto status = recentOutputStatus(observed.historyStatus))
        summary.recentOutputStatus = QString::fromLatin1(status);
    summary.viewportPrefixMissing = observed.viewportPrefixMissing;
    summary.outputTruncated = observed.outputTruncated;
    summary.resetRequired = observed.resetRequired;
    summary.alternateScreen = observed.alternateScreen;
    summary.historyMayPrecedeEpoch = observed.historyMayPrecedeEpoch;
    summary.cursorRow = observed.cursorRow;
    summary.cursorColumn = observed.cursorColumn;
    summary.suppressedDuplicates = observed.suppressedDuplicates;
    for (const auto& line : observed.viewport) summary.viewport.append(line.text);
    for (const auto& line : observed.recent) summary.recent.append(line.text);
    if (summary.cacheGeneration != entry->session->core()->cacheGeneration())
        return Error{ErrorCode::CursorStale};
    return summary;
}

Result<QJsonObject> ReadUseCaseAdapter::listSessions(const QByteArray& key, const ListSessionsRequest& request) const
{
    std::optional<DirectoryCursor> cursor;
    if (request.cursor && !request.cursor->isEmpty()) {
        const auto decoded = directoryCursor(*request.cursor, key);
        if (const auto* error = errorIfAny(decoded)) return *error;
        cursor = std::get<DirectoryCursor>(decoded);
    }
    auto admitted = _dispatcher.admit(
        Capabilities::CapabilityId{QStringLiteral("session.list")}, _context);
    if (const auto* rejection = std::get_if<Capabilities::Rejection>(&admitted)) {
        return capabilityError(*rejection);
    }
    auto& lease = std::get<Capabilities::InvocationLease>(admitted);
    const auto result = ReadUseCases{*this}.listSessions(
        ClientId{lease.context().principal.value()}, request.limit, cursor);
    if (const auto reason = lease.check()) {
        return capabilityError(*reason);
    }
    if (const auto* error = errorIfAny(result)) {
        return *error;
    }
    const auto& page = std::get<SessionPage>(result);
    QJsonArray rows;
    for (const auto& row : page.sessions) {
        auto encoded = capabilityMetadata(row.capabilities);
        encoded.insert("sessionId", row.reference.session.str());
        encoded.insert("epoch", row.reference.epoch.str());
        encoded.insert("state", row.state);
        encoded.insert("connected", row.running);
        if (!row.running) {
            encoded.insert("capabilities", QJsonArray{"read_context"});
            auto permissions = encoded.value("permissions").toObject();
            permissions.insert("fileTransfer", false);
            permissions.insert("clearTerminal", false);
            encoded.insert("permissions", permissions);
        }
        encoded.insert("transport", row.transport);
        encoded.insert("displayName", row.displayName);
        encoded.insert("targetLabel", row.targetLabel);
        encoded.insert("displayNameTruncated", row.displayNameTruncated);
        rows.append(encoded);
    }
    QJsonValue next(QJsonValue::Null);
    if (page.next) next = signToken({{"kind", "directory"}, {"after", page.next->after.str()},
        {"version", QString::number(page.next->directoryRevision)},
        {"grant", QString::number(page.next->accessVersion.value())}}, key);
    return QJsonObject{{"instanceId", _ports.instance}, {"applicationVersion", NOVATERM_VERSION},
        {"sessions", rows}, {"nextCursor", next}};
}

Result<QJsonObject> ReadUseCaseAdapter::readContext(const SessionDirectory::Entry& entry,
    const QString& owner, const QByteArray& key,
    const ReadContextRequest& request) const
{
    std::optional<ContextCursor> cursor;
    if (request.sinceToken && !request.sinceToken->isEmpty()) {
        const auto decoded = contextCursor(*request.sinceToken, key);
        if (const auto* error = errorIfAny(decoded)) return *error;
        cursor = std::get<ContextCursor>(decoded);
    }
    ContextQuery query;
    query.session = {SessionId{entry.id}, Epoch{entry.epoch}};
    query.owner = owner;
    query.capture = CaptureId{newId()};
    query.includeViewport = request.includeViewport.value_or(true);
    query.maxBytes = request.maxBytes.value_or(Budget::ObservationDefaultPayloadBytes);
    query.maxLines = request.maxLines.value_or(Budget::ObservationDefaultLines);
    query.cacheGeneration = entry.session->core()->cacheGeneration();
    auto admitted = _dispatcher.admit(
        Capabilities::CapabilityId{QStringLiteral("terminal.context.read")}, _context);
    if (const auto* rejection = std::get_if<Capabilities::Rejection>(&admitted)) {
        return capabilityError(*rejection);
    }
    auto& lease = std::get<Capabilities::InvocationLease>(admitted);
    const auto* binding = std::get_if<Capabilities::SessionBinding>(&lease.context().resource);
    if (!binding || binding->session.value() != query.session.session.str()
        || binding->epoch.value() != query.session.epoch.str()) {
        return capabilityError(Capabilities::Rejection::ResourceMismatch);
    }
    if (query.maxBytes < 1 || query.maxBytes > Budget::MaxTextBytes
        || query.maxLines < 1 || query.maxLines > 1024) {
        return Error{ErrorCode::InvalidArgument};
    }
    const auto result = ReadUseCases{*this}.readContext(
        ClientId{lease.context().principal.value()}, std::move(query), cursor);
    if (const auto reason = lease.check()) {
        return capabilityError(*reason);
    }
    if (const auto* error = errorIfAny(result)) {
        return *error;
    }
    const auto& page = std::get<ContextPage>(result);
    const auto& observed = page.summary;
    if (observed.cacheGeneration != entry.session->core()->cacheGeneration())
        return Error{ErrorCode::CursorStale};
    QJsonValue next(QJsonValue::Null);
    if (page.next) next = signToken({{"kind", "context"}, {"session", page.next->session.session.str()},
        {"epoch", page.next->session.epoch.str()}, {"revision", QString::number(page.next->revision)},
        {"generation", QString::number(page.next->cacheGeneration)},
        {"grant", QString::number(page.next->accessVersion.value())}, {"viewport", page.next->includeViewport}}, key);
    QJsonArray screen, recent;
    for (const auto& line : observed.viewport) screen.append(QJsonObject{{"text", line}});
    for (const auto& line : observed.recent) recent.append(QJsonObject{{"text", line}});
    QJsonObject data{{"instanceId", _ports.instance}, {"sessionId", entry.id},
        {"epoch", entry.epoch}, {"revision", QString::number(observed.revision)},
        {"captureId", observed.capture.str()}, {"capturedAt", observed.capturedAt},
        {"state", SessionDirectory::stateName(entry.state)},
        {"transport", SessionDirectory::transportName(entry.kind)},
        {"title", observed.title}, {"alternateScreen", observed.alternateScreen},
        {"cursor", QJsonObject{{"row", observed.cursorRow}, {"column", observed.cursorColumn}}},
        {"viewport", screen}, {"recentOutput", recent}, {"coverage", "bounded_summary"},
        {"historyMayPrecedeEpoch", observed.historyMayPrecedeEpoch},
        {"sourceTruncated", observed.sourceTruncated}, {"outputTruncated", observed.outputTruncated},
        {"resetRequired", observed.resetRequired},
        {"suppressedDuplicates", QString::number(observed.suppressedDuplicates)}, {"nextToken", next}};
    if (!observed.recentOutputStatus.isEmpty())
        data.insert("recentOutputStatus", observed.recentOutputStatus);
    if (observed.viewportPrefixMissing)
        data.insert("viewportPrefixMissing", true);
    return data;
}


} // namespace NovaTerm::Mcp
