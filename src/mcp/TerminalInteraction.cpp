#include "TerminalInteraction.h"
#include "CapabilityAdmission.h"
#include "capabilities/terminal/LegacyTerminalMapping.h"
#include "McpAccess.h"
#include "McpProtocol.h"
#include "CapabilityAdapter.h"
#include "ObservationService.h"
#include "mcp/contracts/Budget.h"
#include "mcp/contracts/TerminalInputValidation.h"
#include "mcp/application/ObservationState.h"
#include "protocol/ToolCodec.h"
#include "session/SessionTerminalController.h"
#include "session/SessionInputPump.h"
#include "session/ShellIntegration.h"
#include "transport/SerialTransport.h"
#include <QElapsedTimer>
#include <QJsonArray>
#include <QDateTime>
#include <QSet>
#include <QTimer>
#include <QTimeZone>
#include <algorithm>
#include <map>

namespace NovaTerm::Mcp {
namespace {
QString number(quint64 value) { return QString::number(value); }
bool commandAction(const ToolRequest& request)
{
    if (const auto* value = std::get_if<InteractTerminalRequest>(&request))
        return !value->actions.empty()
            && value->actions.front().kind == TerminalActionKind::Command;
    return false;
}

std::optional<ProjectionMode> projectionOf(const ToolRequest& request)
{
    return std::visit([](const auto& value) -> std::optional<ProjectionMode> {
        using Type = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<Type, ReadContextRequest>
            || std::is_same_v<Type, InteractTerminalRequest>
            || std::is_same_v<Type, RequestElevationRequest>)
            return value.projection;
        else
            return std::nullopt;
    }, request);
}

std::optional<bool> includeViewportOf(const ToolRequest& request)
{
    if (const auto* value = std::get_if<ReadContextRequest>(&request))
        return value->includeViewport;
    return std::nullopt;
}

std::optional<int> maxBytesOf(const ToolRequest& request)
{
    if (const auto* value = std::get_if<ReadContextRequest>(&request))
        return value->maxBytes;
    return std::nullopt;
}

std::optional<int> maxLinesOf(const ToolRequest& request)
{
    if (const auto* value = std::get_if<ReadContextRequest>(&request))
        return value->maxLines;
    return std::nullopt;
}
bool leaseMatchesSession(const Capabilities::InvocationLease& lease,
                         const SessionReference& reference)
{
    const auto* binding = std::get_if<Capabilities::SessionBinding>(&lease.context().resource);
    return binding
        && binding->session.value() == reference.session.str()
        && binding->epoch.value() == reference.epoch.str();
}
}

class TerminalInteraction::Impl final {
public:
    using Pending = ObservationWait;
    struct ActiveObservation {
        Capabilities::InvocationLease lease;
        std::function<void(Capabilities::Result<ObservationCompletion>)> deliver;
    };
    Impl(TerminalInteraction* owner, AccessStore* store, SessionDirectory* directory,
         ObservationService* observationService, Capabilities::CapabilityDispatcher& dispatcher, Clock stateClock)
        : q(owner), access(store), sessions(directory), observation(observationService),
          key(randomBytes()), customClock(bool(stateClock)),
          state(stateClock ? std::move(stateClock) : Clock{[this] { return clock.elapsed(); }}), dispatcher(dispatcher) {
        clock.start();
        poll.setSingleShot(true);
        wake.setSingleShot(true);
        QObject::connect(&wake, &QTimer::timeout, q, [this] { flush(); });
        QObject::connect(&poll, &QTimer::timeout, q, [this] { flush(); });
        QObject::connect(sessions, &SessionDirectory::invalidated, q,
            [this](const QString& id) { revoke({}, id); });
    }
    ~Impl() {
        observationsClosed = true;
        auto owned = std::move(activeObservations);
        for (const auto& item : owned)
            state.cancel(RequestId{item.first});
    }
    TerminalInteraction* q;
    AccessStore* access;
    SessionDirectory* sessions;
    ObservationService* observation;
    QByteArray key;
    QElapsedTimer clock;
    bool customClock{false};
    ObservationState state;
    Capabilities::CapabilityDispatcher& dispatcher;
    std::map<QString, ActiveObservation> activeObservations;
    bool observationsClosed{false};
    bool snapshotRetryPending{false};
    QTimer poll;
    QTimer wake;
    QSet<TerminalSession*> watched;
    bool flushing{false};

    void watch(TerminalSession* session) {
        if (watched.contains(session)) return;
        watched.insert(session);
        QObject::connect(session, &TerminalSession::activityChanged, q, [this, session] {
            state.outputChanged(SessionId{session->id().toString(QUuid::WithoutBraces)},
                session->core()->modelRevision());
            scheduleFlush();
        });
        QObject::connect(session, &TerminalSession::terminalControlChanged, q, [this] {
            const QPointer<TerminalInteraction> owner(q);
            const auto changed = q->onChanged;
            if (changed) changed();
            if (!owner) return;
            scheduleFlush();
        });
        QObject::connect(session->core(), &TerminalCore::cacheInvalidated, q, [this] {
            // Entry and delivery guards remain authoritative when this queued hint is late.
            scheduleFlush();
        });
        QObject::connect(session, &QObject::destroyed, q, [this, session] { watched.remove(session); });
    }
    void scheduleFlush() {
        if (state.hasWaiters() && !wake.isActive()) wake.start(0);
    }
    void updatePolling() {
        if (!state.hasWaiters()) {
            poll.stop();
            wake.stop();
            snapshotRetryPending = false;
            return;
        }
        const auto next = state.nextDelay();
        if (!next) {
            poll.stop();
            return;
        }
        qint64 delay = *next;
        if (snapshotRetryPending)
            delay = qMin(delay, qint64{50});
        else if (customClock)
            delay = qMin(delay, qint64{250});
        poll.start(int(delay));
    }
    std::shared_ptr<const TerminalContextProvider::Snapshot> baseSnapshot(
        const SessionDirectory::Entry& entry, bool allowScreen = true) {
        const auto generation = entry.session->core()->cacheGeneration();
        auto base = observation->snapshot(entry.id, entry.epoch,
            [&entry] { return entry.session->tryTerminalContext(); }, nullptr, generation);
        return base && generation == entry.session->core()->cacheGeneration()
            && (allowScreen || !base->state.historyIncomplete()) ? base : nullptr;
    }
    QJsonObject capabilities(const QString& client, const QString& id) {
        const auto entry = sessions->find(id);
        if (!entry || !entry->session) return {};
        return capabilityMetadata(sessionCapabilities(*entry, client, *access));
    }
    std::optional<QJsonObject> token(const QString& encoded, const char* kind) const {
        const auto decoded = verifyToken(encoded, key);
        return decoded && decoded->value("k") == kind ? decoded : std::nullopt;
    }
    ObservationBinding binding(const std::optional<QJsonObject>& value) const {
        if (!value) return {};
        bool valid = false;
        const auto grant = value->value("g").toString().toULongLong(&valid);
        return {valid, ClientId{value->value("c").toString()},
            {SessionId{value->value("s").toString()}, Epoch{value->value("e").toString()}},
            ClientAccessVersion{grant}};
    }
    TerminalControlFacts controlFacts(const QString& client, const SessionDirectory::Entry& entry,
                                     bool admission = false) const {
        auto* ctrl = entry.session->terminalController();
        TerminalControlFacts facts;
        facts.session = {SessionId{entry.id}, Epoch{entry.epoch}};
        facts.grant = ClientAccessVersion{access->version(client)};
        facts.cacheGeneration = entry.session->core()->cacheGeneration();
        facts.user = ctrl->userGeneration();
        facts.control = ctrl->controlGeneration();
        facts.prompt = ctrl->promptGeneration();
        facts.execution = ExecutionId{ctrl->executionId()};
        facts.owner = ClientId{ctrl->owner()};
        facts.commandActive = ctrl->commandActive();
        facts.readyForCommand = ctrl->readyForCommand();
        facts.integrated = ctrl->integrated();
        facts.pending = ctrl->pending();
        if (admission) {
            const auto capability = sessionCapabilities(entry, client, *access);
            facts.relaxedPermission = capability.permissions.relaxedPermissions;
            if (!capability.terminalInputDisabledReason.isEmpty())
                facts.unavailable = errorCodeFromName(capability.terminalInputDisabledReason)
                    .value_or(ErrorCode::ControlInvalid);
            for (const auto& row : sessions->entries())
                if (row.session && !row.session->terminalController()->owner().isEmpty()) ++facts.controlledSessions;
        }
        return facts;
    }
    InputClaims inputClaims(const QString& encoded) const {
        const auto value = token(encoded, "i");
        InputClaims claims;
        claims.binding = binding(value);
        if (!value) return claims;
        bool valid = true;
        const auto count = [&](const char* name) {
            bool ok = false;
            const auto result = value->value(QLatin1String(name)).toString().toULongLong(&ok);
            valid &= ok;
            return result;
        };
        claims.user = count("u"); claims.control = count("t"); claims.prompt = count("p");
        claims.cacheGeneration = count("generation");
        claims.sequence = count("n"); claims.execution = ExecutionId{value->value("x").toString()};
        if (value->contains("issued")) {
            bool issuedValid = false;
            const auto issued = value->value("issued").toString().toLongLong(&issuedValid);
            valid &= issuedValid && issued >= 0;
            if (issuedValid) claims.issued = issued;
        }
        claims.expires = qint64(value->value("expires").toDouble());
        claims.binding.verified &= valid && value->value("expires").isDouble();
        return claims;
    }
    QJsonObject inputState(const QString& client, const SessionDirectory::Entry& entry) const {
        const auto claims = state.inputClaims(ClientId{client}, controlFacts(client, entry));
        return {{"k", "i"}, {"c", client}, {"s", entry.id}, {"e", entry.epoch},
            {"g", number(claims.binding.grant.value())}, {"u", number(claims.user)},
            {"generation", number(claims.cacheGeneration)},
            {"t", number(claims.control)}, {"p", number(claims.prompt)},
            {"x", claims.execution.str()}, {"n", number(claims.sequence)},
            {"issued", QString::number(*claims.issued)}, {"expires", double(claims.expires)}};
    }
    ObservationCursor readCursor(const QString& encoded, const QString& client,
                                 const QByteArray& legacyKey) const {
        ObservationCursor cursor;
        if (const auto value = token(encoded, "r")) {
            cursor.binding = binding(value);
            bool modelValid = false, eventValid = false, generationValid = false;
            cursor.model = value->value("r").toString().toULongLong(&modelValid);
            cursor.event = value->value("v").toString().toULongLong(&eventValid);
            cursor.cacheGeneration = value->value("generation").toString().toULongLong(&generationValid);
            cursor.binding.verified &= modelValid && eventValid && generationValid;
            if (value->contains("u") || value->contains("t")) {
                bool userValid = false, controlValid = false;
                cursor.user = value->value("u").toString().toULongLong(&userValid);
                cursor.control = value->value("t").toString().toULongLong(&controlValid);
                cursor.binding.verified &= userValid && controlValid;
            }
        } else if (const auto legacy = legacyKey.isEmpty() ? std::nullopt : verifyToken(encoded, legacyKey)) {
            bool modelValid = false, grantValid = false, generationValid = false;
            cursor.model = legacy->value("revision").toString().toULongLong(&modelValid);
            const auto grant = legacy->value("grant").toString().toULongLong(&grantValid);
            cursor.cacheGeneration = legacy->value("generation").toString().toULongLong(&generationValid);
            cursor.binding = {modelValid && grantValid && generationValid && legacy->value("kind") == "context", ClientId{client},
                {SessionId{legacy->value("session").toString()}, Epoch{legacy->value("epoch").toString()}},
                ClientAccessVersion{grant}};
            cursor.legacy = true; cursor.includeViewport = legacy->value("viewport").toBool();
        }
        return cursor;
    }
    void bindReceiptInputToken(ToolRequest& typed, const QString& client,
                               const SessionDirectory::Entry& entry,
                               const QString& receiptInputToken) const
    {
        // Bind a direct request only after receipt, preserving the same receipt
        // guard across server queueing and final admission. Never refresh a supplied token.
        std::visit([&](auto& value) {
            using T = std::decay_t<decltype(value)>;
            if constexpr (std::is_same_v<T, InteractTerminalRequest>
                          || std::is_same_v<T, RequestElevationRequest>) {
                if (value.inputToken.isEmpty()) {
                    value.inputToken = receiptInputToken.isEmpty()
                        ? signToken(inputState(client, entry), key)
                        : receiptInputToken;
                }
            }
        }, typed);
    }

    bool validateInteractionGeneration(const ToolRequest& typed,
                                       quint64 currentGeneration) const
    {
        const auto encoded = std::visit([](const auto& value) -> QString {
            using T = std::decay_t<decltype(value)>;
            if constexpr (std::is_same_v<T, InteractTerminalRequest>
                          || std::is_same_v<T, RequestElevationRequest>) {
                return value.inputToken;
            } else {
                return {};
            }
        }, typed);
        return inputClaims(encoded).cacheGeneration == currentGeneration;
    }

    bool applyRestoredReadCursor(Pending& job, const ObservationCursor& parsed,
                                 const ReadContextRequest& request,
                                 SessionTerminalController* ctrl,
                                 quint64 currentGeneration,
                                 QJsonObject& errorOut)
    {
        const auto restored = state.restoreCursor(
            parsed, job.client, job.session, job.grant,
            request.includeViewport.value_or(true), currentGeneration);
        if (const auto* error = errorIfAny(restored)) {
            errorOut = ToolCodec::encodeFailure(*error);
            return false;
        }
        const auto& cursor = std::get<ObservationCursor>(restored);
        job.since = cursor.model;
        if (!cursor.legacy)
            job.event = cursor.event;
        if (cursor.user && cursor.control) {
            job.user = *cursor.user;
            job.control = *cursor.control;
        } else if (cursor.legacy || cursor.event != ctrl->revision()) {
            // Older cursors cannot identify which control fact changed.
            // Return current state once rather than hiding a possible takeover.
            job.immediate = ObservationWake::StateChanged;
        }
        return true;
    }

    enum class InteractionAdmissionOutcome { Proceed, Completed, OwnerDestroyed };

    Result<InputAdmission> executeInputAdmission(
        const InteractTerminalRequest& input, const InputClaims& claims,
        bool allowReplay, const Submitted& submitted,
        const Capabilities::InvocationContext& inputContext,
        const QPointer<TerminalInteraction>& inputOwner)
    {
        auto admitted = dispatcher.admit(Capabilities::CapabilityId{"terminal.interact"}, inputContext);
        if (const auto* reason = std::get_if<Capabilities::Rejection>(&admitted))
            return capabilityError(*reason);
        auto lease = std::move(std::get<Capabilities::InvocationLease>(admitted));
        const auto finish = lease.completion();
        const auto finalize = [&finish](Capabilities::Result<Result<InputAdmission>> outcome) -> Result<InputAdmission> {
            const auto reason = finish();
            if (reason && reason != Capabilities::Rejection::AlreadyCompleted)
                return capabilityError(*reason);
            if (const auto* domain = std::get_if<Result<InputAdmission>>(&outcome))
                return *domain;
            return capabilityError(std::get<Capabilities::Rejection>(outcome));
        };

        if (!inputOwner)
            return finalize(Capabilities::Rejection::Unavailable);
        const SessionReference reference{input.session, input.epoch};
        if (!leaseMatchesSession(lease, reference))
            return finalize(Capabilities::Rejection::ResourceMismatch);
        const ClientId client{lease.context().principal.value()};
        const auto currentFacts = facts(client, reference);
        const auto prepared = state.prepareInput(client, input, claims, currentFacts);
        if (const auto* error = errorIfAny(prepared))
            return finalize(Result<InputAdmission>{*error});
        const auto admission = std::get<InputAdmission>(prepared);
        if (admission == InputAdmission::Replay && !allowReplay) {
            return finalize(Result<InputAdmission>{Error{
                ErrorCode::InputSequenceConflict,
                "A new task cannot attach to an existing terminal input operation."}});
        }
        if (admission != InputAdmission::Replay) {
            auto reserved = state.reserveInput(client, input, currentFacts);
            if (const auto* error = errorIfAny(reserved))
                return finalize(Result<InputAdmission>{*error});
            // InputReservation 析构时自动回滚未提交的预留。
            auto reservation = std::move(std::get<ObservationState::InputReservation>(reserved));
            if (const auto reason = lease.check())
                return finalize(*reason);
            if (admission == InputAdmission::Release) {
                release(client, input);
                reservation.commit();
            } else {
                const bool acquired = acquire(client, reference);
                if (!inputOwner)
                    return finalize(Capabilities::Rejection::Unavailable);
                if (!acquired) {
                    return finalize(Result<InputAdmission>{Error{
                        ErrorCode::TerminalBusy, "Terminal input is owned by another operation."}});
                }
                if (const auto reason = lease.check()) {
                    release(client, input);
                    return finalize(*reason);
                }
                const bool accepted = submit(client, input);
                if (accepted)
                    reservation.commit();
                if (!inputOwner)
                    return finalize(Capabilities::Rejection::Unavailable);
                if (!accepted) {
                    return finalize(Result<InputAdmission>{Error{
                        ErrorCode::InputBusy, "Input was not accepted."}});
                }
            }
            if (!inputOwner)
                return finalize(Capabilities::Rejection::Unavailable);
            const bool retained = reservation.commit();
            const auto after = facts(client, reference);
            if (retained && !after.unavailable
                && after.session.session == currentFacts.session.session
                && after.session.epoch == currentFacts.session.epoch
                && after.grant == currentFacts.grant
                && after.cacheGeneration == currentFacts.cacheGeneration
                && after.user == currentFacts.user) {
                state.inputAccepted(client, input, after);
            }
            if (admission == InputAdmission::Submit && submitted)
                submitted();
        }
        return finalize(prepared);
    }

    QJsonObject executeElevationAdmission(
        const RequestElevationRequest& elevation, const InputClaims& claims,
        const Capabilities::InvocationContext& inputContext,
        const QPointer<TerminalInteraction>& owner)
    {
        auto admitted = dispatcher.admit(
            Capabilities::CapabilityId{"terminal.elevation.request"}, inputContext);
        if (const auto* reason = std::get_if<Capabilities::Rejection>(&admitted))
            return ToolCodec::encodeFailure(capabilityError(*reason));
        const auto lease = std::move(std::get<Capabilities::InvocationLease>(admitted));
        const auto finish = lease.completion();
        const auto finalize = [&finish](Capabilities::Result<Result<std::monostate>> outcome) -> QJsonObject {
            const auto reason = finish();
            if (reason == Capabilities::Rejection::AlreadyCompleted)
                return {};
            if (reason)
                return ToolCodec::encodeFailure(capabilityError(*reason));
            if (const auto* domain = std::get_if<Result<std::monostate>>(&outcome)) {
                if (const auto* error = errorIfAny(*domain))
                    return ToolCodec::encodeFailure(*error);
                return {};
            }
            return ToolCodec::encodeFailure(capabilityError(std::get<Capabilities::Rejection>(outcome)));
        };

        if (!owner)
            return finalize(Capabilities::Rejection::Unavailable);
        const SessionReference reference{elevation.session, elevation.epoch};
        if (!leaseMatchesSession(lease, reference))
            return finalize(Capabilities::Rejection::ResourceMismatch);
        const ClientId client{lease.context().principal.value()};
        Result<std::monostate> result{Error{
            ErrorCode::ElevationAdapterUnavailable,
            "No trusted authentication adapter is installed for this connection."}};
        const auto currentFacts = facts(client, reference);
        if (!canElevate(client, reference)) {
            result = Error{ErrorCode::ElevationPermissionRequired,
                           "Managed elevation is not authorized."};
        } else if (const auto error = state.validateInput(claims, client, currentFacts)) {
            result = *error;
        }
        return finalize(result);
    }

    InteractionAdmissionOutcome admitInteraction(
        Pending& job, const QString& client, const SessionDirectory::Entry& entry,
        const ToolRequest& typed, SessionTerminalController* ctrl,
        const Capabilities::InvocationContext& context,
        InputReplayPolicy replayPolicy, Submitted submitted,
        Completion& done)
    {
        const auto currentFacts = controlFacts(client, entry, true);
        if (currentFacts.unavailable) {
            done(ToolCodec::encodeFailure(Error{*currentFacts.unavailable}));
            return InteractionAdmissionOutcome::Completed;
        }
        auto inputContext = context;
        inputContext.operation = Capabilities::OperationId{context.operation.value() + "/input"};
        const QPointer<TerminalInteraction> inputOwner(q);
        if (const auto* elevation = std::get_if<RequestElevationRequest>(&typed)) {
            done(executeElevationAdmission(
                *elevation, inputClaims(elevation->inputToken), inputContext, inputOwner));
            return InteractionAdmissionOutcome::Completed;
        }
        const auto& input = std::get<InteractTerminalRequest>(typed);
        const auto prepared = executeInputAdmission(
            input, inputClaims(input.inputToken),
            replayPolicy == InputReplayPolicy::Allow, submitted, inputContext, inputOwner);
        if (!inputOwner)
            return InteractionAdmissionOutcome::OwnerDestroyed;
        if (const auto* error = errorIfAny(prepared)) {
            done(ToolCodec::encodeFailure(*error));
            return InteractionAdmissionOutcome::Completed;
        }
        if (std::get<InputAdmission>(prepared) == InputAdmission::Replay) {
            job.immediate = ObservationWake::StateChanged;
        } else {
            job.event = ctrl->revision();
            job.control = ctrl->controlGeneration();
        }
        return InteractionAdmissionOutcome::Proceed;
    }

    void cancelObservation(const RequestId& id)
    {
        state.cancel(id);
        activeObservations.erase(id.str());
    }

    void startObservationWait(
        Pending job, bool isRead,
        const std::shared_ptr<const TerminalContextProvider::Snapshot>& initialScreen,
        const Capabilities::InvocationContext& context,
        Completion done)
    {
        auto waitContext = context;
        waitContext.operation = Capabilities::OperationId{context.operation.value() + "/observe"};
        const auto capability = isRead
            ? Capabilities::CapabilityId{"terminal.context.read"}
            : Capabilities::CapabilityId{"terminal.interact"};
        auto admitted = dispatcher.admit(capability, waitContext);
        if (const auto* reason = std::get_if<Capabilities::Rejection>(&admitted)) {
            done(ToolCodec::encodeFailure(capabilityError(*reason)));
            return;
        }
        auto lease = std::move(std::get<Capabilities::InvocationLease>(admitted));
        auto finish = lease.completion();
        const QPointer<TerminalInteraction> guard(q);
        auto deliverObservation = [this, guard, initialScreen, done = std::move(done),
                                   finish = std::move(finish)](
                                      Capabilities::Result<ObservationCompletion> result) mutable {
            const auto reason = finish();
            if (reason == Capabilities::Rejection::AlreadyCompleted)
                return;
            if (!guard)
                return;
            if (reason)
                result = *reason;
            const auto* completed = std::get_if<ObservationCompletion>(&result);
            if (!completed) {
                done(ToolCodec::encodeFailure(
                    capabilityError(std::get<Capabilities::Rejection>(result))));
                return;
            }
            if (completed->error) {
                done(ToolCodec::encodeFailure(*completed->error));
                return;
            }
            const auto current = sessions->find(completed->wait.session.session.str());
            if (!current || !current->session
                || current->epoch != completed->wait.session.epoch.str()
                || !access->canRead(completed->wait.client.str(), *current)
                || access->version(completed->wait.client.str()) != completed->wait.grant.value()) {
                done(failure("SESSION_NOT_AVAILABLE", "The observation connection changed."));
                return;
            }
            const auto base = initialScreen
                ? initialScreen
                : baseSnapshot(*current, includeViewportOf(completed->wait.typed).value_or(true));
            if (!base)
                done(failure("BUSY", SnapshotNotReadyMessage, true, 50));
            else
                done(project(completed->wait, *current, *base, wakeName(completed->wake)));
        };

        if (observationsClosed
            || !leaseMatchesSession(lease, job.session)
            || terminalCapability(job.typed) != lease.capability()) {
            deliverObservation(Capabilities::Rejection::ResourceMismatch);
            return;
        }
        if (job.request.isEmpty() || activeObservations.count(job.request.str())) {
            deliverObservation(Capabilities::Rejection::DuplicateOperation);
            return;
        }
        // onCancel 对已取消/已停止的租约会立即回调，此时等待尚未登记进 activeObservations，
        // 取消落空会留下永不完成的等待；故登记前先以租约拒绝原因结束。
        if (const auto reason = lease.check()) {
            deliverObservation(*reason);
            return;
        }
        job.client = ClientId{lease.context().principal.value()};
        job.grant = ClientAccessVersion{lease.context().accessVersion};
        const auto waitAdmitted = state.admit(job);
        if (const auto* error = errorIfAny(waitAdmitted)) {
            deliverObservation(ObservationCompletion{job, *error, ObservationWake::Deadline});
            return;
        }
        const auto id = job.request;
        lease.onCancel([this, guard, id] {
            if (guard && !observationsClosed)
                cancelObservation(id);
        });
        activeObservations.emplace(id.str(),
            ActiveObservation{std::move(lease), std::move(deliverObservation)});
        for (const auto& replaced : std::get<QList<ObservationCompletion>>(waitAdmitted)) {
            if (!guard || observationsClosed)
                break;
            deliver(replaced);
        }
    }

    void call(const QString& client, const QString& request, const ToolRequest& incoming,
              Completion done, const QByteArray& legacyCursorKey, const Capabilities::InvocationContext& context,
              InputReplayPolicy replayPolicy, Submitted submitted, const QString& receiptInputToken)
    {
        ToolRequest typed = incoming;
        const auto reference = sessionReference(typed);
        if (!reference) {
            done(failure("SESSION_NOT_AVAILABLE", "Session is not shared."));
            return;
        }
        const auto entry = sessions->find(reference->session.str());
        if (!entry || !entry->session || !access->canRead(client, *entry)) {
            done(failure("SESSION_NOT_AVAILABLE", "Session is not shared."));
            return;
        }
        if (entry->epoch != reference->epoch.str()) {
            done(failure("STALE_SESSION_EPOCH", "Refresh the session identity."));
            return;
        }

        bindReceiptInputToken(typed, client, *entry, receiptInputToken);
        watch(entry->session);
        auto* ctrl = entry->session->terminalController();

        if (const auto* searchRequest = std::get_if<SearchContextRequest>(&typed)) {
            search(client, *entry, *searchRequest, std::move(done), context);
            return;
        }
        const auto* readRequest = std::get_if<ReadContextRequest>(&typed);
        if (readRequest && readRequest->expandToken) {
            expand(client, *entry, *readRequest, std::move(done));
            return;
        }
        if (!state.canAdmit(ClientId{client}, SessionId{entry->id})) {
            done(failure("BUSY", "Observation waiter budget is full."));
            return;
        }

        Pending job;
        job.client = ClientId{client};
        job.request = RequestId{request};
        job.typed = typed;
        job.session = *reference;
        job.grant = ClientAccessVersion{access->version(client)};
        job.interaction = !readRequest;

        std::optional<ObservationCursor> parsedReadCursor;
        if (readRequest && readRequest->sinceToken && !readRequest->sinceToken->isEmpty()) {
            parsedReadCursor = readCursor(*readRequest->sinceToken, client, legacyCursorKey);
            const auto restored = state.restoreCursor(
                *parsedReadCursor, job.client, job.session, job.grant,
                readRequest->includeViewport.value_or(true),
                entry->session->core()->cacheGeneration());
            if (const auto* error = errorIfAny(restored)) {
                done(ToolCodec::encodeFailure(*error));
                return;
            }
        } else if (!readRequest
                   && !validateInteractionGeneration(typed, entry->session->core()->cacheGeneration())) {
            done(ToolCodec::encodeFailure(Error{ErrorCode::ControlInvalid}));
            return;
        }

        const auto snapshot = baseSnapshot(*entry, includeViewportOf(typed).value_or(true));
        if (!snapshot) {
            done(failure("BUSY", SnapshotNotReadyMessage, true, 50));
            return;
        }
        job.since = snapshot->state.revision;
        job.event = ctrl->revision();
        job.cacheGeneration = snapshot->state.cacheGeneration;
        job.user = ctrl->userGeneration();
        job.control = ctrl->controlGeneration();

        if (readRequest) {
            job.initial = !parsedReadCursor.has_value();
            if (parsedReadCursor) {
                QJsonObject cursorError;
                if (!applyRestoredReadCursor(
                        job, *parsedReadCursor, *readRequest, ctrl,
                        entry->session->core()->cacheGeneration(), cursorError)) {
                    done(std::move(cursorError));
                    return;
                }
            }
        } else {
            const auto outcome = admitInteraction(
                job, client, *entry, typed, ctrl, context, replayPolicy,
                std::move(submitted), done);
            if (outcome != InteractionAdmissionOutcome::Proceed)
                return;
        }

        const QPointer<TerminalInteraction> guard(q);
        const auto initialScreen = job.initial && snapshot->state.historyIncomplete()
            ? snapshot : nullptr;
        startObservationWait(job, readRequest != nullptr, initialScreen, context, std::move(done));
        if (!guard)
            return;
        ctrl->touch(client);
        updatePolling();
        scheduleFlush();
    }

    TerminalControlFacts facts(const ClientId& client, const SessionReference& reference) {
        const auto entry = sessions->find(reference.session.str());
        if (!entry || entry->epoch != reference.epoch.str() || !access->canRead(client.str(), *entry)) {
            TerminalControlFacts result; result.unavailable = ErrorCode::SessionNotAvailable; return result;
        }
        return controlFacts(client.str(), *entry, true);
    }
    bool acquire(const ClientId& client, const SessionReference& reference) {
        const auto entry = sessions->find(reference.session.str());
        return entry && entry->session && entry->epoch == reference.epoch.str()
            && entry->session->terminalController()->acquire(client.str());
    }
    bool submit(const ClientId& client, const InteractTerminalRequest& request) {
        const auto entry = sessions->find(request.session.str());
        if (!entry || !entry->session || entry->epoch != request.epoch.str()
            || !access->canControlTerminal(client.str(), *entry)) return false;
        if (request.requireRelaxedPermission
            && !access->grantSnapshot(client, *entry).selection.relaxedPermissions) return false;
        if (inputClaims(request.inputToken).cacheGeneration != entry->session->core()->cacheGeneration())
            return false;
        auto* controller = entry->session->terminalController();
        return controller->submit(client.str(), request.operation.str(), encode(request.actions, controller->lineEnding()),
            commandAction(ToolRequest{request}), int(request.actions.size()), inputClaims(request.inputToken).cacheGeneration);
    }
    void release(const ClientId& client, const InteractTerminalRequest& request) {
        const auto entry = sessions->find(request.session.str());
        if (entry && entry->session && entry->epoch == request.epoch.str())
            entry->session->terminalController()->release(client.str(), QStringLiteral("released"), request.operation.str());
    }
    bool canElevate(const ClientId& client, const SessionReference& reference) {
        const auto entry = sessions->find(reference.session.str());
        return entry && entry->epoch == reference.epoch.str() && access->canUseElevation(client.str(), *entry);
    }

    std::vector<NovaTerm::TerminalInputAction> encode(
        const std::vector<TerminalAction>& actions, const QByteArray& ending) {
        std::vector<NovaTerm::TerminalInputAction> result;
        const QStringList keys{"", "Enter", "Tab", "Backspace", "Escape", "Up", "Down", "Left", "Right",
            "Insert", "Delete", "Home", "End", "PageUp", "PageDown", "F1", "F2", "F3", "F4", "F5", "F6", "F7", "F8", "F9", "F10", "F11", "F12"};
        for (const auto& action : actions) {
            NovaTerm::TerminalInputAction input;
            bool command = false;
            switch (action.kind) {
            case TerminalActionKind::Text:
                input.kind = NovaTerm::TerminalInputAction::Kind::Text;
                input.text = action.text.toUtf8().toStdString();
                break;
            case TerminalActionKind::Paste:
                input.kind = NovaTerm::TerminalInputAction::Kind::Paste;
                input.text = action.text.toUtf8().toStdString();
                break;
            case TerminalActionKind::Command:
                command = true;
                input.kind = NovaTerm::TerminalInputAction::Kind::Text;
                input.text = action.text.toUtf8().toStdString();
                break;
            case TerminalActionKind::LineEnding:
                input.kind = NovaTerm::TerminalInputAction::Kind::Bytes;
                input.text = ending.toStdString();
                break;
            case TerminalActionKind::Key: {
                input.kind = NovaTerm::TerminalInputAction::Kind::Key;
                const auto index = keys.indexOf(action.text);
                if (index > 0)
                    input.key = static_cast<NovaTerm::InputKey>(index);
                else
                    input.text = action.text.toUtf8().toStdString();
                for (const auto modifier : action.modifiers) {
                    input.modifiers |= modifier == KeyModifier::Ctrl ? 4U
                        : modifier == KeyModifier::Alt ? 2U : 1U;
                }
                break;
            }
            case TerminalActionKind::Release:
            default:
                break;
            }
            result.push_back(std::move(input));
            if (command) {
                NovaTerm::TerminalInputAction enter;
                enter.kind = NovaTerm::TerminalInputAction::Kind::Bytes;
                enter.text = ending.toStdString();
                result.push_back(std::move(enter));
            }
        }
        return result;
    }

    static QString wakeName(ObservationWake wake) {
        switch (wake) {
        case ObservationWake::Initial: return QStringLiteral("initial");
        case ObservationWake::Deadline: return QStringLiteral("deadline");
        case ObservationWake::StateChanged: return QStringLiteral("state_changed");
        case ObservationWake::ControlChanged: return QStringLiteral("control_changed");
        case ObservationWake::CommandFinished: return QStringLiteral("command_finished");
        case ObservationWake::OutputChanged: return QStringLiteral("output_changed");
        case ObservationWake::AttentionCandidate: return QStringLiteral("attention_candidate");
        case ObservationWake::DiagnosticCandidate: return QStringLiteral("diagnostic_candidate");
        }
        return {};
    }
    void deliver(ObservationCompletion completed) {
        auto node = activeObservations.extract(completed.wait.request.str());
        if (node.empty())
            return;
        auto owned = std::move(node.mapped());
        owned.deliver(std::move(completed));
    }
    void flush() {
        if (flushing) return;
        const QPointer<TerminalInteraction> guard(q);
        flushing = true;
        snapshotRetryPending = false;
        for (const auto& job : state.waiters()) {
            const auto entry = sessions->find(job.session.session.str());
            ObservationFacts facts;
            facts.available = entry && entry->session && access->canRead(job.client.str(), *entry);
            std::shared_ptr<const TerminalContextProvider::Snapshot> snapshot;
            if (facts.available) {
                facts.session = {SessionId{entry->id}, Epoch{entry->epoch}};
                facts.grant = ClientAccessVersion{access->version(job.client.str())};
                facts.cacheGeneration = entry->session->core()->cacheGeneration();
                auto* ctrl = entry->session->terminalController();
                facts.event = ctrl->revision(); facts.user = ctrl->userGeneration();
                facts.control = ctrl->controlGeneration(); facts.running = entry->state == SessionState::Running;
                facts.commandFinished = ctrl->observation(job.client.str()).value("command").toObject().value("state") == "finished";
                snapshot = baseSnapshot(*entry, includeViewportOf(job.typed).value_or(true));
                facts.snapshotAvailable = bool(snapshot);
                if (!snapshot)
                    snapshotRetryPending = true;
                if (snapshot) {
                    facts.model = snapshot->state.revision;
                    for (auto it = snapshot->state.viewport.crbegin(); it != snapshot->state.viewport.crend(); ++it) {
                        auto line = QString::fromUtf8(it->text.data(), qsizetype(it->text.size()));
                        if (!line.trimmed().isEmpty()) { facts.lastVisibleLine = std::move(line); break; }
                    }
                }
            }
            if (const auto completed = state.evaluate(job.request, facts)) {
                if (!completed->error && entry && entry->session)
                    entry->session->terminalController()->touch(job.client.str());
                deliver(*completed);
                if (!guard) return;
            }
        }
        flushing = false;
        updatePolling();
    }

    void buildConfigurationAndIo(const SessionDirectory::Entry& entry,
                                 SessionTerminalController* ctrl,
                                 QJsonObject& configuration,
                                 QJsonObject& ioStatus) const
    {
        const auto ending = ctrl->lineEnding();
        const auto profile = ShellIntegration::profileFor(entry.session->runtimeConfig());
        configuration = {
            {"lineEnding", ending == "\r\n" ? "crlf" : ending == "\n" ? "lf" : "cr"},
            {"remoteEcho", profile ? QJsonValue(profile->remoteEcho) : QJsonValue(QJsonValue::Null)},
            {"promptConfigured", profile
                ? QJsonValue((profile->shellIntegration && !profile->allowUnverifiedPrompt)
                             || !profile->promptPattern.isEmpty())
                : QJsonValue(QJsonValue::Null)},
            {"serial", QJsonValue(QJsonValue::Null)}
        };
        const auto* serial = qobject_cast<const SerialTransport*>(entry.transport.data());
        QJsonValue serialIo(QJsonValue::Null);
        if (serial) {
            const auto& config = serial->config();
            const auto parity = config.parity == QSerialPort::NoParity ? "none"
                : config.parity == QSerialPort::EvenParity ? "even"
                : config.parity == QSerialPort::OddParity ? "odd"
                : config.parity == QSerialPort::SpaceParity ? "space" : "mark";
            const auto flow = config.flowControl == QSerialPort::NoFlowControl ? "none"
                : config.flowControl == QSerialPort::HardwareControl ? "hardware" : "software";
            const double stops = config.stopBits == QSerialPort::OneStop ? 1.0
                : config.stopBits == QSerialPort::TwoStop ? 2.0 : 1.5;
            configuration.insert("serial", QJsonObject{
                {"baudRate", config.baudRate},
                {"dataBits", int(config.dataBits)},
                {"parity", parity},
                {"stopBits", stops},
                {"flowControl", flow}
            });
            const auto io = serial->ioStatistics();
            serialIo = QJsonObject{
                {"generation", number(io.generation)},
                {"connected", io.connected},
                {"receivePendingBytes", double(io.receiveBytes)},
                {"sendPendingBytes", double(io.queuedWriteBytes + io.inFlightWriteBytes)},
                {"deliveryPaused", io.deliveryPaused},
                {"receiveFullEvents", number(io.generationReceiveFullCount)},
                {"discardedReceiveBytes", number(io.generationDiscardedReceiveBytes)}
            };
        }
        const auto* pump = entry.session->inputPump();
        const auto pumpStatus = pump
            ? QJsonValue(QJsonObject{
                {"pendingBytes", double(pump->statistics().pendingBytes)},
                {"readPaused", pump->readPaused()},
                {"overloaded", pump->overloaded()}})
            : QJsonValue(QJsonValue::Null);
        ioStatus = {
            {"sessionGeneration", number(entry.session->statistics().generation)},
            {"sampledAt", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
            {"pump", pumpStatus},
            {"serial", serialIo}
        };
    }

    QJsonArray collectProjectedLines(const Pending& job,
                                     const TerminalContextProvider::Snapshot& snapshot,
                                     bool compact, bool changed,
                                     bool historyIncomplete,
                                     bool& viewportIncluded) const
    {
        QJsonArray lines;
        if (!job.initial && changed && !snapshot.state.alternateScreen) {
            for (const auto& line : snapshot.entries) {
                if (line.revision > job.since) {
                    lines.append(QJsonObject{
                        {"text", QString::fromUtf8(line.text.data(), qsizetype(line.text.size()))},
                        {"source", "recent_output"}
                    });
                }
            }
        }
        const auto viewportOption = includeViewportOf(job.typed);
        const bool explicitViewport = viewportOption.value_or(false);
        viewportIncluded = viewportOption.value_or(
            !compact || job.initial || snapshot.state.alternateScreen || lines.isEmpty());
        if (viewportIncluded
            && (!compact || explicitViewport || job.initial || changed || historyIncomplete)) {
            const auto recent = std::move(lines);
            lines = {};
            int row = 0;
            for (const auto& line : snapshot.state.viewport) {
                lines.append(QJsonObject{
                    {"text", QString::fromUtf8(line.text.data(), qsizetype(line.text.size()))},
                    {"row", row++},
                    {"source", "viewport"}
                });
            }
            if (!compact) {
                for (const auto& line : recent)
                    lines.append(line);
            }
        }
        return lines;
    }

    void storeCaptureRecord(const Pending& job, const SessionDirectory::Entry& entry,
                            const TerminalContextProvider::Snapshot& snapshot,
                            quint64 generation, bool gap, const QJsonArray& lines,
                            const QString& captureId)
    {
        if (lines.isEmpty())
            return;
        const auto now = clock.elapsed();
        observation->captures().sweep(now);
        CaptureRecord record;
        record.scope = CaptureScope::Client;
        record.owner = job.client.str();
        record.session = entry.id;
        record.epoch = entry.epoch;
        record.grantVersion = job.grant.value();
        record.revision = number(snapshot.state.revision);
        record.cacheGeneration = generation;
        record.lines.reserve(lines.size());
        for (const auto& item : lines) {
            const auto line = item.toObject();
            record.lines.append(CaptureLine{
                line.value("text").toString(),
                line.value("source").toString(),
                line.value("row").toInt()
            });
        }
        record.sourceTruncated = gap;
        record.expires = now + Budget::CaptureLifetime.count();
        record.created = now;
        observation->captures().put(captureId, std::move(record));
    }

    QJsonObject project(const Pending& job, const SessionDirectory::Entry& entry,
                        const TerminalContextProvider::Snapshot& snapshot,
                        const QString& wakeReason)
    {
        const auto generation = entry.session->core()->cacheGeneration();
        if (job.cacheGeneration != generation || snapshot.state.cacheGeneration != generation)
            return failure("CURSOR_STALE", "The terminal cache changed; read a new baseline.");
        auto* ctrl = entry.session->terminalController();
        const bool compact = projectionOf(job.typed).value_or(
            job.interaction ? ProjectionMode::Compact : ProjectionMode::Full)
            == ProjectionMode::Compact;
        const bool changed = job.since != snapshot.state.revision;

        QJsonObject data = ctrl->observation(job.client.str());
        data.insert("sessionId", entry.id);
        data.insert("epoch", entry.epoch);
        data.insert("observationId", newId());
        data.insert("modelRevision", number(snapshot.state.revision));
        data.insert("eventRevision", number(ctrl->revision()));
        data.insert("sessionState", SessionDirectory::stateName(entry.state));
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            snapshot.capturedAt.time_since_epoch()).count();
        data.insert("capturedAt", QDateTime::fromMSecsSinceEpoch(ms, QTimeZone::UTC).toString(Qt::ISODateWithMs));
        data.insert("screenSize", QJsonObject{
            {"columns", snapshot.state.columns},
            {"rows", snapshot.state.rows}
        });

        QJsonObject configuration;
        QJsonObject ioStatus;
        buildConfigurationAndIo(entry, ctrl, configuration, ioStatus);
        data.insert("terminalConfiguration", configuration);
        data.insert("ioStatus", ioStatus);
        data.insert("wakeReason", wakeReason);
        data.insert("outputChanged", changed);
        data.insert("screenChanged", changed);
        data.insert("alternateScreen", snapshot.state.alternateScreen);
        data.insert("cursor", QJsonObject{
            {"row", snapshot.state.cursor.position.row},
            {"column", snapshot.state.cursor.position.col}
        });
        data.insert("operation", job.interaction ? QJsonValue(ctrl->operation()) : QJsonValue(QJsonValue::Undefined));

        QJsonObject cursor{
            {"k", "r"}, {"c", job.client.str()}, {"s", entry.id}, {"e", entry.epoch},
            {"generation", number(generation)}, {"g", number(job.grant.value())},
            {"r", number(snapshot.state.revision)}, {"v", number(ctrl->revision())},
            {"u", number(ctrl->userGeneration())}, {"t", number(ctrl->controlGeneration())}
        };
        data.insert("nextToken", signToken(cursor, key));
        const bool historyIncomplete = snapshot.state.historyIncomplete();
        if (const auto status = recentOutputStatus(snapshot.state.historyStatus)) {
            data.insert("recentOutputStatus", QString::fromLatin1(status));
            data.insert("nextToken", QJsonValue(QJsonValue::Null));
        }
        if (snapshot.state.viewportPrefixMissing)
            data.insert("viewportPrefixMissing", true);

        const bool canInput = capabilityMetadata(sessionCapabilities(entry, job.client.str(), *access))
            .value("availability").toObject().value("inputAvailable").toBool();
        if (canInput)
            data.insert("inputToken", signToken(inputState(job.client.str(), entry), key));
        auto readiness = data.value("inputReadiness").toObject();
        readiness.insert("canInteract", canInput && readiness.value("canInteract").toBool());
        readiness.insert("canSubmitCommand", canInput && readiness.value("canSubmitCommand").toBool());
        data.insert("inputReadiness", readiness);

        bool viewport = false;
        const QJsonArray lines = collectProjectedLines(
            job, snapshot, compact, changed, historyIncomplete, viewport);
        const bool gap = snapshot.state.truncated
            || (!job.initial && snapshot.cacheFloor > 0 && job.since <= snapshot.cacheFloor)
            || job.since > snapshot.state.revision
            || job.since < snapshot.resetRevision;
        data.insert("sourceGap", gap);
        data.insert("sourceTruncated", snapshot.state.truncated);
        data.insert("resetRequired", gap);
        data.insert("viewportPartial", viewport && (compact || snapshot.state.viewportTruncated));

        const QString captureId = newId();
        storeCaptureRecord(job, entry, snapshot, generation, gap, lines, captureId);
        data.insert("captureId", captureId);
        return fit(data, lines, compact, maxBytesOf(job.typed), maxLinesOf(job.typed),
                   captureId, job.client.str(), entry, generation, false);
    }
    QJsonObject fit(QJsonObject data, const QJsonArray& all, bool compact,
                   std::optional<int> maxBytes, std::optional<int> maxLinesOption,
                   const QString& id, const QString& client, const SessionDirectory::Entry& entry,
                   quint64 generation, bool expansion, int offset = 0, int byteOffset = 0) {
        int budget = maxBytes.value_or(compact
            ? Budget::CompactPayloadBytes : Budget::ObservationDefaultPayloadBytes);
        const int maxLines = maxLinesOption.value_or(compact
            ? Budget::CompactLines : Budget::ObservationDefaultLines);
        const int end = int(all.size());
        int start = expansion ? offset
            : compact ? (std::max)(0, end - maxLines) : 0;
        QJsonArray selected;
        QList<QPair<int, int>> starts;
        int position = start;
        int nextByte = expansion ? byteOffset : 0;
        bool clippedText = false;
        for (; position < end && selected.size() < maxLines;) {
            auto line = all[position].toObject(); const auto raw = line.value("text").toString().toUtf8();
            int from = expansion ? nextByte : 0;
            if (raw.size() - from > budget && !selected.isEmpty()) break;
            if (compact && !expansion && raw.size() > budget) {
                from = int(raw.size()) - budget;
                while (from < raw.size() && (static_cast<unsigned char>(raw[from]) & 0xc0) == 0x80) ++from;
            }
            const auto clipped = clipUtf8(raw.mid(from), budget);
            if (expansion && clipped.isEmpty() && from < raw.size())
                return failure("TEXT_BUDGET_TOO_SMALL", "maxBytes cannot hold the next UTF-8 scalar.");
            starts.append({position, from});
            line.insert("text", QString::fromUtf8(clipped));
            if (from || clipped.size() != raw.size()) line.insert("partial", true);
            budget -= int(clipped.size()); selected.append(line);
            nextByte = from + int(clipped.size());
            if (nextByte < raw.size()) { clippedText = true; break; }
            if (from) clippedText = true;
            ++position; nextByte = 0;
            if (budget <= 0) break;
        }
        const auto install = [&] {
            QJsonArray viewport, recent;
            for (const auto& item : selected) {
                auto line = item.toObject(); const auto source = line.take("source").toString();
                if (source == "viewport") viewport.append(line); else recent.append(line);
            }
            data.insert("viewport", viewport); data.insert("recentOutput", recent);
            const bool hasMore = expansion ? position < end : (start > 0 || position < end || clippedText);
            data.insert("projectionLimited", hasMore);
            data.insert("omittedLines", (std::max)(0, int(all.size() - selected.size())));
            data.insert("outputTruncated", data.value("projectionLimited"));
            if (!all.isEmpty() && data.value("projectionLimited").toBool()) {
                const int next = compact && !expansion ? 0 : position;
                data.insert("expandToken", signToken({{"k", "z"}, {"c", client}, {"s", entry.id}, {"e", entry.epoch},
                    {"generation", number(generation)},
                    {"g", number(access->version(client))}, {"id", id}, {"offset", next},
                    {"byte", expansion ? nextByte : 0}}, key));
            } else data.insert("expandToken", QJsonValue(QJsonValue::Null));
        };
        install();
        const auto encodedSize = [&] {
            return encodedToolResultBytes(data);
        };
        while (compact && encodedSize() > Budget::CompactFinalPayloadBytes
        && !selected.isEmpty()) {
            if (expansion) {
                if (selected.size() > 1) {
                    position = starts.last().first; nextByte = starts.last().second;
                    starts.removeLast(); selected.removeLast();
                } else {
                    const auto [lineIndex, from] = starts.constLast();
                    const auto original = all[lineIndex].toObject();
                    const auto raw = original.value("text").toString().toUtf8();
                    const int current = int(selected.at(selected.size() - 1).toObject()
                        .value("text").toString().toUtf8().size());
                    QByteArray best;
                    int low = 1;
                    int high = current;
                    while (low <= high) {
                        const int middle = low + (high - low) / 2;
                        const auto clipped = clipUtf8(raw.mid(from), middle);
                        if (clipped.isEmpty()) { low = middle + 1; continue; }
                        auto line = original;
                        line.insert("text", QString::fromUtf8(clipped));
                        if (from || from + clipped.size() != raw.size()) line.insert("partial", true);
                        selected[0] = line;
                        if (from + clipped.size() < raw.size()) {
                            position = lineIndex;
                            nextByte = from + int(clipped.size());
                        } else {
                            position = lineIndex + 1;
                            nextByte = 0;
                        }
                        install();
                        if (!clipped.isEmpty() && encodedSize() <= Budget::CompactFinalPayloadBytes) {
                            best = clipped;
                            low = middle + 1;
                        } else {
                            high = middle - 1;
                        }
                    }
                    if (best.isEmpty())
                        return failure("RESPONSE_METADATA_LIMIT", "Observation metadata leaves no room for text.");
                    auto line = original;
                    line.insert("text", QString::fromUtf8(best));
                    if (from || from + best.size() != raw.size()) line.insert("partial", true);
                    selected[0] = line;
                    if (from + best.size() < raw.size()) {
                        position = lineIndex;
                        nextByte = from + int(best.size());
                    } else {
                        position = lineIndex + 1;
                        nextByte = 0;
                    }
                }
            } else { selected.removeFirst(); starts.removeFirst(); ++start; }
            install();
        }
        if (compact && encodedSize() > Budget::CompactFinalPayloadBytes)
            return failure("RESPONSE_METADATA_LIMIT", "Observation metadata exceeds the compact budget.");
        if (!compact) {
            const bool truncated = data.value("outputTruncated").toBool();
            data.insert("resetRequired", data.value("resetRequired").toBool() || truncated);
            if (data.contains("nextToken") && (truncated || data.value("sourceTruncated").toBool()))
                data.insert("nextToken", QJsonValue(QJsonValue::Null));
        }
        if (generation != entry.session->core()->cacheGeneration())
            return failure("CURSOR_STALE", "The terminal cache changed; read a new baseline.");
        return success(data);
    }
    void expand(const QString& client, const SessionDirectory::Entry& entry,
                const ReadContextRequest& request, Completion done) {
        const auto value = token(request.expandToken.value_or(QString()), "z");
        const auto captured = value
            ? observation->captures().find(value->value("id").toString()) : std::optional<CaptureRecord>{};
        const SessionReference reference{SessionId{entry.id}, Epoch{entry.epoch}};
        const auto grant = ClientAccessVersion{access->version(client)};
        const auto generation = entry.session->core()->cacheGeneration();
        bool generationValid = false;
        const auto tokenGeneration = value ? value->value("generation").toString().toULongLong(&generationValid) : 0;
        if (!value || !state.matches(binding(value), ClientId{client}, reference, grant)
            || !generationValid) {
            done(failure("CAPTURE_EXPIRED", "The bounded capture is no longer available.")); return;
        }
        if (tokenGeneration != generation || (captured && captured->cacheGeneration != generation)) {
            done(failure("CAPTURE_NOT_AVAILABLE", "The terminal cache changed; read a new baseline.")); return;
        }
        if (!captured || !state.captureAvailable(*captured, ClientId{client}, reference, grant, generation)) {
            done(failure("CAPTURE_EXPIRED", "The bounded capture is no longer available.")); return;
        }
        QJsonObject data{{"sessionId", entry.id}, {"epoch", entry.epoch},
            {"captureId", value->value("id")}, {"wakeReason", "initial"},
            {"sourceGap", captured->sourceTruncated},
            {"sourceTruncated", captured->sourceTruncated},
            {"resetRequired", captured->sourceTruncated}};
        QJsonArray projected;
        for (const auto& line : captured->lines) {
            QJsonObject object{{"text", line.text}, {"source", line.source}};
            if (line.source == QLatin1String("viewport"))
                object.insert("row", line.row);
            projected.append(object);
        }
        done(fit(data, projected,
            request.projection.value_or(ProjectionMode::Compact) == ProjectionMode::Compact,
            request.maxBytes, request.maxLines, value->value("id").toString(), client, entry,
            generation, true, value->value("offset").toInt(), value->value("byte").toInt()));
    }
    void search(const QString& client, const SessionDirectory::Entry& entry,
                const SearchContextRequest& request, Completion done,
                const Capabilities::InvocationContext& context)
    {
        const auto captured = observation->captures().find(request.capture.str());
        if (!captured || !state.captureAvailable(*captured, ClientId{client},
            {SessionId{entry.id}, Epoch{entry.epoch}}, ClientAccessVersion{access->version(client)},
            entry.session->core()->cacheGeneration())) {
            done(failure("CAPTURE_NOT_AVAILABLE", "Capture is not available."));
            return;
        }
        auto searchContext = context;
        searchContext.operation = Capabilities::OperationId{context.operation.value() + "/search"};
        auto admitted = dispatcher.admit(
            Capabilities::CapabilityId{QStringLiteral("terminal.context.search")}, searchContext);
        if (const auto* rejection = std::get_if<Capabilities::Rejection>(&admitted)) {
            done(ToolCodec::encodeFailure(capabilityError(*rejection)));
            return;
        }
        auto& lease = std::get<Capabilities::InvocationLease>(admitted);
        const auto* binding = std::get_if<Capabilities::SessionBinding>(&lease.context().resource);
        if (!binding || binding->session.value() != request.session.str()
            || binding->epoch.value() != request.epoch.str()) {
            done(ToolCodec::encodeFailure(capabilityError(Capabilities::Rejection::ResourceMismatch)));
            return;
        }
        if (request.query.isEmpty() || request.query.toUtf8().size() > 1024
            || request.maxMatches < 1 || request.maxMatches > 100) {
            done(ToolCodec::encodeFailure(Error{ErrorCode::InvalidArgument}));
            return;
        }
        const auto& record = *captured;
        if (record.session != binding->session.value() || record.epoch != binding->epoch.value()
            || (record.scope == CaptureScope::Client && (record.owner != lease.context().principal.value()
                || record.grantVersion != lease.context().accessVersion))) {
            done(failure("CAPTURE_NOT_AVAILABLE", "Capture is not available."));
            return;
        }
        const auto found = searchCapture(record, request.query, request.caseSensitive,
            searchScopeName(request.scope), request.maxMatches);
        if (const auto reason = lease.check()) {
            done(ToolCodec::encodeFailure(capabilityError(*reason)));
            return;
        }
        const auto current = sessions->find(record.session);
        if (!current || !current->session || !access->canRead(client, *current)
            || !state.captureAvailable(record, ClientId{client},
                {SessionId{current->id}, Epoch{current->epoch}}, ClientAccessVersion{access->version(client)},
                current->session->core()->cacheGeneration())) {
            done(failure("CAPTURE_NOT_AVAILABLE", "Capture is not available."));
            return;
        }
        if (found.interrupted) {
            done(ToolCodec::encodeFailure(Error{ErrorCode::DeadlineExceeded}));
            return;
        }
        done(success(encodeSearchContextPayload(request.capture, record, found)));
    }
    void cancel(const QString& request) {
        cancelObservation(RequestId{request});
        updatePolling();
    }
    void revoke(const QString& client, const QString& session) {
        const QPointer<TerminalInteraction> guard(q);
        // Remove application state before releasing Session control or invoking a callback.
        const auto revoked = state.revoke(ClientId{client}, SessionId{session});
        for (const auto& entry : sessions->entries()) if ((session.isEmpty() || session == entry.id) && entry.session) {
            auto* ctrl = entry.session->terminalController();
            if (client.isEmpty() || ctrl->owner() == client) ctrl->release(client, "revoked");
            if (!guard) return;
        }
        if (client.isEmpty() && session.isEmpty()) observation->captures().clear();
        else if (session.isEmpty()) observation->captures().removeClient(client);
        else if (client.isEmpty()) observation->captures().removeSession(session);
        else observation->captures().removeClientSession(client, session);
        if (!session.isEmpty()) observation->removeSession(session);
        for (const auto& completed : revoked) {
            deliver(completed);
            if (!guard) return;
        }
        updatePolling();
    }
};

TerminalInteraction::TerminalInteraction(AccessStore* access, SessionDirectory* sessions,
    ObservationService* observation, Capabilities::CapabilityDispatcher& dispatcher, QObject* parent, Clock clock)
    : QObject(parent), _impl(std::make_unique<Impl>(this, access, sessions, observation, dispatcher, std::move(clock))) {}
TerminalInteraction::~TerminalInteraction() = default;
void TerminalInteraction::call(QString c, QString r,
    ToolRequest request, Completion done, QByteArray legacyCursorKey, Capabilities::InvocationContext context,
    InputReplayPolicy replayPolicy, Submitted submitted, QString receiptInputToken) {
    _impl->call(c, r, request, std::move(done), legacyCursorKey, context, replayPolicy, std::move(submitted), receiptInputToken);
}
void TerminalInteraction::cancel(const QString& request) { _impl->cancel(request); }
void TerminalInteraction::revoke(const QString& client, const QString& session) { _impl->revoke(client,session); }
Result<QString> TerminalInteraction::captureInputGuard(const QString& client, const SessionReference& reference) const {
    const auto entry = _impl->sessions->find(reference.session.str());
    if (!entry || !entry->session || !_impl->access->canRead(client, *entry))
        return Error{ErrorCode::SessionNotAvailable};
    if (entry->epoch != reference.epoch.str()) return Error{ErrorCode::StaleSessionEpoch};
    return signToken(_impl->inputState(client, *entry), _impl->key);
}
std::optional<Error> TerminalInteraction::validateNewInput(const QString& client,
    const SessionReference& reference, const QString& encoded) const {
    const auto entry = _impl->sessions->find(reference.session.str());
    if (!entry || !entry->session || !_impl->access->canRead(client, *entry))
        return Error{ErrorCode::SessionNotAvailable};
    if (entry->epoch != reference.epoch.str()) return Error{ErrorCode::StaleSessionEpoch};
    return _impl->state.validateInput(_impl->inputClaims(encoded), ClientId{client},
        _impl->controlFacts(client, *entry));
}
QJsonObject TerminalInteraction::capabilities(const QString& client,
    const QString& session)
{
    return _impl->capabilities(client, session);
}
bool TerminalInteraction::ownsCapture(const QString& client, const QString& capture) const {
    return _impl->observation->captures().ownedByClient(capture, client);
}
bool TerminalInteraction::ownsCursor(const QString& client, const QString& cursor) const {
    const auto value = verifyToken(cursor, _impl->key);
    return value && value->value("k") == "r" && value->value("c") == client;
}
}
