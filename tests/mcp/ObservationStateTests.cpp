#include "mcp/application/ObservationState.h"
#include "mcp/application/SnapshotStore.h"
#include "mcp/application/RequestScheduler.h"
#include <QTest>
using namespace NovaTerm::Mcp;
class ObservationStateTests final : public QObject {
    Q_OBJECT
private slots:
    void inputReplayAndGenerations();
    void readinessFailureDoesNotSuggestBlindResubmission();
    void releaseRequiresCurrentOwner();
    void queuedAdmissionChecksCurrentClockAndBinding_data();
    void queuedAdmissionChecksCurrentClockAndBinding();
    void expiredAdmissionReportsTimingWithoutResubmission();
    void inputTokenAllowsDelayedAdmissionButStillExpires();
    void waitReplacementAndBudget();
    void deadlineAndControlWake();
    void outputQuietWindow();
    void attentionHintsRemainBoundedAndRecover();
    void cursorAndCaptureBinding();
    void cacheGenerationInvalidatesInputReplayCursorCaptureAndWait();
    void cacheGenerationBypassesSnapshotCoalescing();
    void historyHasFixedExpiryAndKeepsBindingIsolation();
    void reservationsRollbackAndRespectCapacity();
    void globalHistoryCannotEvictLiveIdentities();
    void lateAcceptanceCannotReplaceNewerOperationFacts();
};
void ObservationStateTests::readinessFailureDoesNotSuggestBlindResubmission()
{
    ObservationState state{[] { return qint64(100); }};
    TerminalControlFacts facts;
    facts.session = {SessionId{"s"}, Epoch{"e"}};
    const ClientId client{"c"};
    InteractTerminalRequest request;
    request.session = facts.session.session;
    request.epoch = facts.session.epoch;
    request.operation = OperationId{"command"};
    request.actions = {TerminalAction::makeCommand("pwd")};
    for (bool strict : {false, true}) {
        facts.readyForCommand = strict;
        facts.integrated = false;
        request.requireVerifiedReady = strict;
        const auto result = state.prepareInput(client, request, state.inputClaims(client, facts), facts);
        const auto* error = errorIfAny(result);
        QVERIFY(error);
        QCOMPARE(error->code, ErrorCode::ContextNotReady);
        QVERIFY(error->message.contains("read_context"));
        if (strict) {
            QVERIFY(error->message.contains("requireVerifiedReady"));
            QVERIFY(!error->message.contains("line_ending"));
        } else {
            QVERIFY(error->message.contains("idle shell"));
            QVERIFY(error->message.contains("canInteract=true"));
        }
    }
}
void ObservationStateTests::queuedAdmissionChecksCurrentClockAndBinding_data()
{
    QTest::addColumn<int>("change"); QTest::addColumn<int>("delay");
    QTest::newRow("queue-45s") << 0 << 45000;
    QTest::newRow("queue-exact-expiry") << 0 << 120000;
    QTest::newRow("human-takeover") << 1 << 45000;
    QTest::newRow("control-generation") << 2 << 45000;
    QTest::newRow("permission-revoked") << 3 << 45000;
    QTest::newRow("session-epoch") << 4 << 45000;
    QTest::newRow("cache-cleared") << 5 << 45000;
}
void ObservationStateTests::queuedAdmissionChecksCurrentClockAndBinding()
{
    QFETCH(int, change); QFETCH(int, delay);
    qint64 now = 100; ObservationState state{[&] { return now; }};
    TerminalControlFacts facts; facts.session = {SessionId{"s"}, Epoch{"e"}};
    const ClientId client{"c"}; const auto claims = state.inputClaims(client, facts);
    InteractTerminalRequest request; request.session = facts.session.session;
    request.epoch = facts.session.epoch; request.operation = OperationId{"queued"};
    request.actions = {TerminalAction::makeText("one")};
    RequestScheduler scheduler{{1, 4}};
    QCOMPARE(scheduler.enqueue("peer", "long-read", [] {}), RequestScheduler::Admission::Accepted);
    auto active = scheduler.takeReady(); QCOMPARE(active.size(), size_t(1)); active.front().run();
    int writes = 0; std::optional<ErrorCode> error{std::nullopt};
    QCOMPARE(scheduler.enqueue("peer", "input", [&] {
        const auto result = state.prepareInput(client, request, claims, facts);
        if (const auto* failure = errorIfAny(result)) error = failure->code;
        else { ++writes; state.inputAccepted(client, request, facts); }
    }), RequestScheduler::Admission::Accepted);
    QVERIFY(scheduler.takeReady().empty()); now += delay;
    switch (change) {
    case 1: ++facts.user; break;
    case 2: ++facts.control; break;
    case 3: facts.unavailable = ErrorCode::PermissionDenied; break;
    case 4: facts.session.epoch = Epoch{"reconnected"}; break;
    case 5: ++facts.cacheGeneration; break;
    default: break;
    }
    scheduler.complete("peer", "long-read");
    auto ready = scheduler.takeReady(); QCOMPARE(ready.size(), size_t(1)); ready.front().run();
    if (!change && delay < 120000) {
        QCOMPARE(writes, 1); QVERIFY(!error);
        now = claims.expires + 1;
        QCOMPARE(std::get<InputAdmission>(state.prepareInput(client, request, claims, facts)), InputAdmission::Replay);
        request.actions = {TerminalAction::makeText("changed")};
        QCOMPARE(errorIfAny(state.prepareInput(client, request, claims, facts))->code, ErrorCode::InputSequenceConflict);
    } else {
        QCOMPARE(writes, 0); QVERIFY(error);
        QCOMPARE(*error, change == 3 ? ErrorCode::PermissionDenied : change ? ErrorCode::ControlInvalid : ErrorCode::InputTokenExpired);
    }
}
void ObservationStateTests::expiredAdmissionReportsTimingWithoutResubmission()
{
    qint64 now = 500; ObservationState state{[&] { return now; }};
    TerminalControlFacts facts; facts.session = {SessionId{"s"}, Epoch{"e"}};
    const ClientId client{"c"}; const auto claims = state.inputClaims(client, facts);
    now = claims.expires + 1234;
    const auto error = state.validateInput(claims, client, facts);
    QVERIFY(error); QCOMPARE(error->code, ErrorCode::InputTokenExpired);
    QVERIFY(error->message.contains("issuedMs=500"));
    QVERIFY(error->message.contains("expiresMs=120500"));
    QVERIFY(error->message.contains("admissionMs=121734"));
    QVERIFY(error->message.contains("No input was submitted"));
    auto legacy = claims; legacy.issued.reset();
    const auto legacyError = state.validateInput(legacy, client, facts);
    QVERIFY(legacyError); QCOMPARE(legacyError->code, ErrorCode::InputTokenExpired);
    QVERIFY(legacyError->message.contains("issuedMs=unavailable"));
    now = claims.expires - 1;
    QVERIFY(!state.validateInput(legacy, client, facts));
}
void ObservationStateTests::inputTokenAllowsDelayedAdmissionButStillExpires()
{
    qint64 now = 100;
    ObservationState state{[&] { return now; }};
    const ClientId client{"client"};
    TerminalControlFacts facts;
    facts.session = {SessionId{"session"}, Epoch{"epoch"}};
    facts.grant = ClientAccessVersion{2};
    const auto claims = state.inputClaims(client, facts);
    now += 45000;
    QVERIFY(!state.validateInput(claims, client, facts));
    auto changed = facts;
    ++changed.user;
    QCOMPARE(state.validateInput(claims, client, changed)->code, ErrorCode::ControlInvalid);
    changed = facts;
    ++changed.control;
    QCOMPARE(state.validateInput(claims, client, changed)->code, ErrorCode::ControlInvalid);
    changed = facts;
    ++changed.cacheGeneration;
    QCOMPARE(state.validateInput(claims, client, changed)->code, ErrorCode::ControlInvalid);
    changed = facts;
    changed.grant = ClientAccessVersion{3};
    QCOMPARE(state.validateInput(claims, client, changed)->code, ErrorCode::ControlInvalid);
    QCOMPARE(claims.expires - qint64{100}, qint64{120000});
    now = claims.expires - 1;
    QVERIFY(!state.validateInput(claims, client, facts));
    now = claims.expires;
    QCOMPARE(state.validateInput(claims, client, facts)->code, ErrorCode::InputTokenExpired);
}
void ObservationStateTests::inputReplayAndGenerations()
{
    qint64 now = 100;
    ObservationState state{[&] { return now; }};
    const ClientId client{"client"};
    TerminalControlFacts facts;
    facts.session = {SessionId{"session"}, Epoch{"epoch"}};
    facts.grant = ClientAccessVersion{2}; facts.control = 3;
    InteractTerminalRequest request;
    request.session = facts.session.session; request.epoch = facts.session.epoch;
    request.operation = OperationId{"op"}; request.actions = {TerminalAction::makeText("text")};
    const auto claims = state.inputClaims(client, facts);
    QCOMPARE(std::get<InputAdmission>(state.prepareInput(client, request, claims, facts)), InputAdmission::Submit);
    state.inputAccepted(client, request, facts);
    QCOMPARE(std::get<InputAdmission>(state.prepareInput(client, request, claims, facts)), InputAdmission::Replay);
    request.actions = {TerminalAction::makeText("different")};
    QCOMPARE(errorIfAny(state.prepareInput(client, request, claims, facts))->code, ErrorCode::InputSequenceConflict);
    request.operation = OperationId{"new"};
    QCOMPARE(errorIfAny(state.prepareInput(client, request, claims, facts))->code, ErrorCode::InputAlreadySubmitted);
    ++facts.user;
    QCOMPARE(state.validateInput(claims, client, facts)->code, ErrorCode::ControlInvalid);
    now = claims.expires;
    QCOMPARE(state.validateInput(claims, client, facts)->code, ErrorCode::InputTokenExpired);
}

void ObservationStateTests::releaseRequiresCurrentOwner()
{
    qint64 now = 100; ObservationState state{[&] { return now; }};
    const ClientId client{"client"}; const ClientId owner{"owner"};
    TerminalControlFacts facts;
    facts.session = {SessionId{"session"}, Epoch{"epoch"}};
    facts.owner = owner;
    InteractTerminalRequest request;
    request.session = facts.session.session; request.epoch = facts.session.epoch;
    request.operation = OperationId{"release"}; request.actions = {TerminalAction::makeRelease()};
    const auto claims = state.inputClaims(client, facts);
    const auto rejected = state.prepareInput(client, request, claims, facts);
    QVERIFY(isError(rejected));
    QCOMPARE(errorIfAny(rejected)->code, ErrorCode::TerminalBusy);
}

void ObservationStateTests::historyHasFixedExpiryAndKeepsBindingIsolation()
{
    qint64 now = 0; ObservationState state{[&] { return now; }};
    const ClientId client{"c"};
    TerminalControlFacts facts; facts.session = {SessionId{"s"}, Epoch{"e"}};
    InteractTerminalRequest a; a.session = facts.session.session; a.epoch = facts.session.epoch;
    a.operation = OperationId{"a"}; a.actions = {TerminalAction::makeText("one")};
    state.inputAccepted(client, a, facts);
    now = 10;
    auto b = a; b.operation = OperationId{"b"}; b.actions = {TerminalAction::makeText("two")};
    state.inputAccepted(client, b, facts);
    now = Budget::TerminalInputRecordRetention.count() - 1;
    QCOMPARE(errorIfAny(state.prepareInput(client, a, state.inputClaims(client, facts), facts))->code,
        ErrorCode::InputSequenceConflict);
    QCOMPARE(std::get<InputAdmission>(state.prepareInput(client, b, state.inputClaims(client, facts), facts)),
        InputAdmission::Replay);
    ++facts.control; // Releasing control is not permission to repeat a previous write.
    QCOMPARE(errorIfAny(state.prepareInput(client, b, state.inputClaims(client, facts), facts))->code,
        ErrorCode::InputSequenceConflict);
    auto c = a; c.operation = OperationId{"c"}; state.inputAccepted(client, c, facts);
    now = Budget::TerminalInputRecordRetention.count();
    QCOMPARE(std::get<InputAdmission>(state.prepareInput(client, a, state.inputClaims(client, facts), facts)),
        InputAdmission::Submit);
    now += 10; // Replaying b did not extend its first acceptance time.
    QCOMPARE(std::get<InputAdmission>(state.prepareInput(client, b, state.inputClaims(client, facts), facts)),
        InputAdmission::Submit);
    auto rebound = facts; ++rebound.cacheGeneration;
    QCOMPARE(std::get<InputAdmission>(state.prepareInput(client, c, state.inputClaims(client, rebound), rebound)),
        InputAdmission::Submit);
    rebound = facts; rebound.grant = ClientAccessVersion{99};
    QCOMPARE(std::get<InputAdmission>(state.prepareInput(client, c, state.inputClaims(client, rebound), rebound)),
        InputAdmission::Submit);
    const ClientId other{"other"};
    QCOMPARE(std::get<InputAdmission>(state.prepareInput(other, c, state.inputClaims(other, facts), facts)),
        InputAdmission::Submit);
    rebound = facts; rebound.session.epoch = Epoch{"new-epoch"};
    auto newBinding = c; newBinding.epoch = rebound.session.epoch;
    QCOMPARE(std::get<InputAdmission>(state.prepareInput(client, newBinding, state.inputClaims(client, rebound), rebound)), InputAdmission::Submit);
    rebound = facts; rebound.session.session = SessionId{"other-session"}; newBinding = c; newBinding.session = rebound.session.session;
    QCOMPARE(std::get<InputAdmission>(state.prepareInput(client, newBinding, state.inputClaims(client, rebound), rebound)), InputAdmission::Submit);
}

void ObservationStateTests::lateAcceptanceCannotReplaceNewerOperationFacts()
{
    ObservationState state{[] { return qint64(100); }};
    const ClientId client{"c"}; TerminalControlFacts facts;
    facts.session = {SessionId{"s"}, Epoch{"e"}}; facts.owner = client;
    InteractTerminalRequest first; first.session = facts.session.session; first.epoch = facts.session.epoch;
    first.operation = OperationId{"first"}; first.actions = {TerminalAction::makeText("x")};
    auto outer = state.reserveInput(client, first, facts); QVERIFY(!isError(outer));
    auto release = first; release.operation = OperationId{"release"}; release.actions = {TerminalAction::makeRelease()};
    auto inner = state.reserveInput(client, release, facts); QVERIFY(!isError(inner));
    QVERIFY(std::get<ObservationState::InputReservation>(inner).commit());
    ++facts.control; facts.owner = ClientId{}; state.inputAccepted(client, release, facts);
    QVERIFY(std::get<ObservationState::InputReservation>(outer).commit());
    state.inputAccepted(client, first, facts);
    QCOMPARE(std::get<InputAdmission>(state.prepareInput(client, release, state.inputClaims(client, facts), facts)), InputAdmission::Replay);
    QCOMPARE(errorIfAny(state.prepareInput(client, first, state.inputClaims(client, facts), facts))->code, ErrorCode::InputSequenceConflict);
}

void ObservationStateTests::reservationsRollbackAndRespectCapacity()
{
    qint64 now = 0; ObservationState state{[&] { return now; }};
    const ClientId client{"c"}; TerminalControlFacts facts;
    facts.session = {SessionId{"s"}, Epoch{"e"}}; facts.owner = client;
    InteractTerminalRequest input; input.session = facts.session.session; input.epoch = facts.session.epoch;
    input.operation = OperationId{"pending"}; input.actions = {TerminalAction::makeText("x")};
    auto pending = state.reserveInput(client, input, facts); QVERIFY(!isError(pending));
    QCOMPARE(errorIfAny(state.prepareInput(client, input, state.inputClaims(client, facts), facts))->code,
        ErrorCode::InputBusy);
    QVERIFY(std::get<ObservationState::InputReservation>(pending).rollback());
    QCOMPARE(std::get<InputAdmission>(state.prepareInput(client, input, state.inputClaims(client, facts), facts)), InputAdmission::Submit);
    for (int i = 0; i < Budget::MaxTerminalInputRecordsPerScope; ++i) {
        input.operation = OperationId{QString::number(i)};
        auto ticket = state.reserveInput(client, input, facts); QVERIFY(!isError(ticket));
        QVERIFY(std::get<ObservationState::InputReservation>(ticket).commit());
        state.inputAccepted(client, input, facts);
    }
    QCOMPARE(std::get<InputAdmission>(state.prepareInput(client, input, state.inputClaims(client, facts), facts)), InputAdmission::Replay);
    auto extra = input; extra.operation = OperationId{"extra"};
    QCOMPARE(errorIfAny(state.prepareInput(client, extra, state.inputClaims(client, facts), facts))->code, ErrorCode::Busy);
    input.operation = OperationId{"0"};
    QCOMPARE(errorIfAny(state.prepareInput(client, input, state.inputClaims(client, facts), facts))->code, ErrorCode::InputSequenceConflict);
    auto release = extra; release.actions = {TerminalAction::makeRelease()};
    QCOMPARE(std::get<InputAdmission>(state.prepareInput(client, release, state.inputClaims(client, facts), facts)), InputAdmission::Release);
    auto reserved = state.reserveInput(client, release, facts); QVERIFY(!isError(reserved));
    QVERIFY(std::get<ObservationState::InputReservation>(reserved).commit());
    ++facts.control; facts.owner = ClientId{}; state.inputAccepted(client, release, facts);
    auto noOpRelease = release; noOpRelease.operation = OperationId{"another-release"};
    QCOMPARE(errorIfAny(state.prepareInput(client, noOpRelease, state.inputClaims(client, facts), facts))->code, ErrorCode::Busy);
    now = Budget::TerminalInputRecordRetention.count();
    extra.operation = OperationId{"after-expiry"};
    QCOMPARE(std::get<InputAdmission>(state.prepareInput(client, extra, state.inputClaims(client, facts), facts)), InputAdmission::Submit);
    ObservationState::InputReservation surviving;
    {
        auto owned = std::make_unique<ObservationState>([&] { return now; });
        auto token = owned->reserveInput(client, extra, facts); QVERIFY(!isError(token));
        surviving = std::move(std::get<ObservationState::InputReservation>(token));
    }
    QVERIFY(!surviving.rollback());
}

void ObservationStateTests::globalHistoryCannotEvictLiveIdentities()
{
    ObservationState state{[] { return qint64(0); }};
    const ClientId client{"c"}; TerminalControlFacts facts;
    InteractTerminalRequest input; input.actions = {TerminalAction::makeText("x")};
    for (int i = 0; i < Budget::MaxTerminalInputRecords; ++i) {
        facts.session = {SessionId{QString::number(i / Budget::MaxTerminalInputRecordsPerScope)}, Epoch{"e"}};
        input.session = facts.session.session; input.epoch = facts.session.epoch;
        input.operation = OperationId{QString::number(i)};
        auto ticket = state.reserveInput(client, input, facts); QVERIFY(!isError(ticket));
        QVERIFY(std::get<ObservationState::InputReservation>(ticket).commit());
        state.inputAccepted(client, input, facts);
    }
    facts.session = {SessionId{"new-scope"}, Epoch{"e"}}; input.session = facts.session.session;
    QCOMPARE(errorIfAny(state.prepareInput(client, input, state.inputClaims(client, facts), facts))->code, ErrorCode::Busy);
    facts.session = {SessionId{"0"}, Epoch{"e"}}; input.session = facts.session.session; input.operation = OperationId{"0"};
    QCOMPARE(errorIfAny(state.prepareInput(client, input, state.inputClaims(client, facts), facts))->code, ErrorCode::InputSequenceConflict);
}
void ObservationStateTests::waitReplacementAndBudget()
{
    qint64 now = 0; ObservationState state{[&] { return now; }};
    ObservationWait wait;
    wait.client = ClientId{"client"}; wait.session = {SessionId{"session"}, Epoch{"epoch"}};
    wait.request = RequestId{"first"};
    QVERIFY(!isError(state.admit(wait)));
    wait.request = RequestId{"replacement"};
    const auto replaced = state.admit(wait);
    QCOMPARE(std::get<QList<ObservationCompletion>>(replaced).size(), 1);
    QCOMPARE(state.waiterCount(), 1);
    for (int i = 1; i < Budget::MaxObservationWaiters; ++i) {
        wait.client = ClientId{QString::number(i)}; wait.request = RequestId{QString::number(i)};
        QVERIFY(!isError(state.admit(wait)));
    }
    wait.client = ClientId{"overflow"}; wait.request = RequestId{"overflow"};
    QCOMPARE(errorIfAny(state.admit(wait))->code, ErrorCode::Busy);
    const auto revoked = state.revoke(ClientId{}, SessionId{});
    QCOMPARE(revoked.size(), Budget::MaxObservationWaiters);
    QVERIFY(!state.hasWaiters());
}
void ObservationStateTests::deadlineAndControlWake()
{
    qint64 now = 0; ObservationState state{[&] { return now; }};
    ObservationWait wait;
    wait.client = ClientId{"c"}; wait.request = RequestId{"r"}; wait.session = {SessionId{"s"}, Epoch{"e"}};
    ReadContextRequest read; read.wait = std::chrono::milliseconds{500}; read.waitFor = WaitCondition::Completion;
    wait.typed = read;
    QVERIFY(!isError(state.admit(wait)));
    ObservationFacts facts; facts.available = true; facts.snapshotAvailable = true;
    facts.session = wait.session; facts.running = true;
    QVERIFY(!state.evaluate(wait.request, facts));
    now = 500;
    QCOMPARE(state.evaluate(wait.request, facts)->wake, ObservationWake::Deadline);
    QVERIFY(!isError(state.admit(wait)));
    ++facts.user;
    QCOMPARE(state.evaluate(wait.request, facts)->wake, ObservationWake::ControlChanged);
    QVERIFY(!state.hasWaiters());
}
void ObservationStateTests::outputQuietWindow()
{
    qint64 now = 0; ObservationState state{[&] { return now; }};
    ObservationWait wait;
    wait.client = ClientId{"c"}; wait.request = RequestId{"r"}; wait.session = {SessionId{"s"}, Epoch{"e"}};
    ReadContextRequest read; read.wait = std::chrono::milliseconds{1000}; read.waitFor = WaitCondition::Change;
    wait.typed = read;
    QVERIFY(!isError(state.admit(wait)));
    state.outputChanged(wait.session.session, 1);
    ObservationFacts facts; facts.available = facts.snapshotAvailable = facts.running = true;
    facts.session = wait.session; facts.model = 1;
    now = 149; QVERIFY(!state.evaluate(wait.request, facts));
    now = 150; QCOMPARE(state.evaluate(wait.request, facts)->wake, ObservationWake::OutputChanged);
}
void ObservationStateTests::attentionHintsRemainBoundedAndRecover()
{
    qint64 now = 0; ObservationState state{[&] { return now; }};
    ObservationWait wait;
    wait.client = ClientId{"c"}; wait.request = RequestId{"r"}; wait.session = {SessionId{"s"}, Epoch{"e"}};
    ReadContextRequest read; read.wait = std::chrono::milliseconds{2000}; read.waitFor = WaitCondition::Attention;
    wait.typed = read;
    ObservationFacts facts; facts.available = facts.snapshotAvailable = facts.running = true;
    facts.session = wait.session;
    for (int i = 0; i <= Budget::MaxAttentionHints; ++i) {
        state.outputChanged(wait.session.session, quint64(i + 1));
        now += 200;
        facts.model = quint64(i + 1);
        facts.lastVisibleLine = QStringLiteral("Overwrite file? [y/n] option-%1").arg(i);
        QVERIFY(!isError(state.admit(wait)));
        const auto completed = state.evaluate(wait.request, facts);
        QVERIFY(completed);
        QCOMPARE(completed->wake, ObservationWake::AttentionCandidate);
    }
}
void ObservationStateTests::cursorAndCaptureBinding()
{
    qint64 now = 100; ObservationState state{[&] { return now; }};
    const ClientId client{"c"}; const SessionReference session{SessionId{"s"}, Epoch{"e"}};
    ObservationCursor cursor{{true, client, session, ClientAccessVersion{1}}, 5, 2, true, true};
    QVERIFY(!isError(state.restoreCursor(cursor, client, session, ClientAccessVersion{1}, true)));
    QCOMPARE(errorIfAny(state.restoreCursor(cursor, client, session, ClientAccessVersion{1}, false))->code, ErrorCode::CursorStale);
    CaptureRecord record; record.scope = CaptureScope::Client; record.owner = "c";
    record.session = "s"; record.epoch = "e"; record.grantVersion = 1; record.expires = 101;
    QVERIFY(state.captureAvailable(record, client, session, ClientAccessVersion{1}));
    now = 101; QVERIFY(!state.captureAvailable(record, client, session, ClientAccessVersion{1}));
}
void ObservationStateTests::cacheGenerationInvalidatesInputReplayCursorCaptureAndWait()
{
    ObservationState state{[] { return qint64(100); }};
    const ClientId client{"c"};
    TerminalControlFacts facts;
    facts.session = {SessionId{"s"}, Epoch{"e"}};
    facts.cacheGeneration = 7;
    InteractTerminalRequest input;
    input.session = facts.session.session; input.epoch = facts.session.epoch;
    input.operation = OperationId{"op"}; input.actions = {TerminalAction::makeText("x")};
    const auto claims = state.inputClaims(client, facts);
    state.inputAccepted(client, input, facts);
    QCOMPARE(std::get<InputAdmission>(state.prepareInput(client, input, claims, facts)), InputAdmission::Replay);
    facts.cacheGeneration = 8;
    const auto staleInput = state.prepareInput(client, input, claims, facts);
    QVERIFY(isError(staleInput));
    QCOMPARE(errorIfAny(staleInput)->code, ErrorCode::ControlInvalid);
    const auto freshClaims = state.inputClaims(client, facts);
    QCOMPARE(std::get<InputAdmission>(state.prepareInput(client, input, freshClaims, facts)), InputAdmission::Submit);
    state.inputAccepted(client, input, facts);
    const auto oldTokenForNewReplay = state.prepareInput(client, input, claims, facts);
    QVERIFY(isError(oldTokenForNewReplay));
    QCOMPARE(errorIfAny(oldTokenForNewReplay)->code, ErrorCode::ControlInvalid);

    ObservationCursor cursor{{true, client, facts.session, {}}, 4, 2};
    cursor.cacheGeneration = 7;
    QCOMPARE(errorIfAny(state.restoreCursor(cursor, client, facts.session, {}, true, 8))->code, ErrorCode::CursorStale);
    CaptureRecord capture;
    capture.scope = CaptureScope::Client; capture.owner = "c"; capture.session = "s";
    capture.epoch = "e"; capture.expires = 200; capture.cacheGeneration = 7;
    QVERIFY(state.captureAvailable(capture, client, facts.session, {}, 7));
    QVERIFY(!state.captureAvailable(capture, client, facts.session, {}, 8));

    ObservationWait wait;
    wait.client = client; wait.request = RequestId{"wait"}; wait.session = facts.session;
    wait.cacheGeneration = 7;
    ReadContextRequest read; read.wait = std::chrono::milliseconds{1000}; wait.typed = read;
    QVERIFY(!isError(state.admit(wait)));
    ObservationFacts observed;
    observed.available = observed.running = true; observed.session = facts.session;
    observed.cacheGeneration = 8;
    // A missing new snapshot must not keep an old-generation waiter alive.
    const auto completed = state.evaluate(wait.request, observed);
    QVERIFY(completed && completed->error);
    QCOMPARE(completed->error->code, ErrorCode::CursorStale);
}

void ObservationStateTests::cacheGenerationBypassesSnapshotCoalescing()
{
    SnapshotStore<int> store{[] { return qint64(100); }};
    int loads = 0;
    const auto load = [&] { return std::make_shared<const int>(++loads); };
    bool reused = false;
    QCOMPARE(*store.acquire("s", "e", load, &reused, 7), 1);
    QCOMPARE(*store.acquire("s", "e", load, &reused, 7), 1);
    QVERIFY(reused);
    QCOMPARE(*store.acquire("s", "e", load, &reused, 8), 2);
    QVERIFY(!reused);
}

QTEST_GUILESS_MAIN(ObservationStateTests)
#include "ObservationStateTests.moc"
