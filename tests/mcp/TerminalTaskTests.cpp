#include "mcp/TerminalTasks.h"
#include "mcp/TerminalInteraction.h"
#include "mcp/ObservationService.h"
#include "mcp/McpAccess.h"
#include "mcp/McpProtocol.h"
#include "mcp/LogReadAdapter.h"
#include "session/SessionDirectory.h"
#include "session/SessionTerminalController.h"
#include "TestGrantSupport.h"
#include <QTemporaryDir>
#include <QTest>
#include <QElapsedTimer>
#include <QJsonDocument>
#include <QDir>
#include <vector>

using namespace NovaTerm::Mcp;
namespace C = NovaTerm::Capabilities;
namespace {
class TaskTransport final : public ITransport {
public:
    bool connectToHost() override { online = true; emit connected(); return true; }
    void disconnect() override { online = false; emit disconnected(); }
    void write(const QByteArray& data) override { written += data; }
    void resizeTerminal(int, int) override {}
    bool isConnected() const override { return online; }
    QString errorString() const override { return {}; }
    bool online{false};
    QByteArray written;
};
struct Fixture {
    QTemporaryDir root{QDir::currentPath() + "/novaterm-task-XXXXXX"};
    TerminalCore core{80, 24};
    TaskTransport transport;
    TerminalSession session{&core};
    SessionDirectory directory;
    AccessStore access{root.path(), std::make_unique<MemoryCredentialStore>()};
    QString client;
    C::CapabilityRegistry registry{C::CapabilityRegistry::terminalCapabilities()};
    bool authorizationAllowed{true}; ///< 置 false 模拟执行途中撤权。
    C::CapabilityAuthorization auth{[this](const C::PrincipalId&, C::EntryKind,
        const C::ResourceBinding& resource, const C::Definition&) -> std::optional<C::AuthorizationSnapshot> {
        if (!authorizationAllowed)
            return std::nullopt;
        return C::AuthorizationSnapshot{resource, access.version(client)};
    }};
    C::CapabilityDispatcher dispatcher{registry, auth};
    ObservationService observations{[] { return clearTicketClock(); }};
    qint64 inputNow{100};
    TerminalInteraction interaction;
    TerminalTasks tasks{access, directory, interaction, "fixture", QByteArray(32, 'k')};
    explicit Fixture(bool fakeInputClock = false)
        : interaction(&access, &directory, &observations, dispatcher, nullptr,
            fakeInputClock ? TerminalInteraction::Clock{[this] { return inputNow; }} : TerminalInteraction::Clock{}) {
        session.attach(&transport, TerminalSession::Ownership::Borrowed, TransportKind::Serial);
        static_cast<void>(session.start()); directory.add(&session);
        if (!root.isValid()) qFatal("Task test directory is unavailable: %s", qPrintable(root.errorString()));
        if (!access.setEnabled(true)) qFatal("Task test AccessStore fixture is unavailable.");
        client = access.ensureAccess();
        if (client.isEmpty() || !TestSupport::setGrant(access, client, entry(), true)
            || !TestSupport::setTerminalGrant(access, client, entry(), true))
            qFatal("Task test terminal grants are unavailable.");
    }
    SessionDirectory::Entry entry() { return directory.entries().first(); }
    C::InvocationContext context(const QString& request) {
        const auto e = entry();
        C::SessionBinding binding{C::SessionId{e.id}, C::AttachmentId{e.attachmentId},
            C::Epoch{e.epoch}, e.generation, e.targetFingerprint};
        return auth.context(auth.trust(C::PrincipalId{client}, C::EntryKind::Mcp), binding,
            access.version(client), C::OperationId{request}, C::Clock::now() + std::chrono::seconds(10));
    }
    QJsonObject observe(TerminalInteraction* owner = nullptr) {
        QJsonObject result; const auto e = entry();
        ReadContextRequest request; request.session = NovaTerm::Mcp::SessionId{e.id}; request.epoch = Epoch{e.epoch};
        QElapsedTimer clock; clock.start();
        do {
            result = {};
            (owner ? *owner : interaction).call(client, newId(), ToolRequest{request}, [&result](auto r) { result = r; }, {}, context(newId()));
            while (result.isEmpty() && clock.elapsed() < 3000) QTest::qWait(1);
            if (result.value("error").toObject().value("code") != "BUSY") break;
            QTest::qWait(1);
        } while (clock.elapsed() < 3000);
        if (!result.value("ok").toBool()) qFatal("Task observation fixture failed: %s", QJsonDocument(result).toJson(QJsonDocument::Compact).constData());
        return result.value("data").toObject();
    }
    StartTerminalTaskRequest start(const QString& text = "work") {
        const auto e = entry();
        return {NovaTerm::Mcp::SessionId{e.id}, Epoch{e.epoch}, observe().value("inputToken").toString(),
            OperationId{newId()}, {TerminalAction::makeText(text), TerminalAction::makeLineEnding()}, std::chrono::milliseconds(600000)};
    }
    QJsonObject call(const TerminalTaskRequest& request) {
        QJsonObject result; const auto key = newId();
        tasks.call(client, key, request, [&result](auto r) { result = r; }, context(key));
        QElapsedTimer clock; clock.start();
        while (result.isEmpty() && clock.elapsed() < 3000) QTest::qWait(1);
        return result;
    }
    QJsonObject interact(const InteractTerminalRequest& request) {
        QJsonObject result; const auto key = newId();
        interaction.call(client, key, ToolRequest{request},
            [&result](auto value) { result = std::move(value); }, {}, context(key));
        QElapsedTimer clock; clock.start();
        while (result.isEmpty() && clock.elapsed() < 3000) QTest::qWait(1);
        return result;
    }
    QueryTerminalTaskRequest query(const QString& task) {
        const auto e = entry();
        return {NovaTerm::Mcp::SessionId{e.id}, Epoch{e.epoch}, TaskId{task}, {}, {}};
    }
};
}
class TerminalTaskTests final : public QObject {
    Q_OBJECT
private slots:
    void frequentQueriesPreserveTaskLease() {
        Fixture f;
        const auto accepted = f.call(f.start());
        QVERIFY(accepted.value("ok").toBool());
        QTRY_COMPARE(f.transport.written, QByteArray("work\r"));
        const auto task = accepted.value("data").toObject().value("taskId").toString();
        auto* controller = f.session.terminalController();
        // 缩短首次租期，续租仍走真实的控制器和任务定时器。
        controller->_idle.start(1000);
        QElapsedTimer elapsed;
        elapsed.start();
        while (elapsed.elapsed() < 1200) {
            QVERIFY(f.call(f.query(task)).value("ok").toBool());
            QTest::qWait(40);
        }
        QCOMPARE(controller->owner(), f.client);
    }

    void authorizationRevokedDuringInputAdmissionRollsBackOrRetainsId() {
        // 获取控制权后、提交前撤权：预留回滚且不写入，恢复授权后同一 operationId 可重新受理。
        // 提交后撤权：输入已受理并保留 ID，重试不得再次写入终端。
        Fixture f(true);
        static_cast<void>(f.observe());
        const auto e = f.entry();
        auto* controller = f.session.terminalController();
        QVERIFY(controller);
        enum class RevokeAt { None, Acquire, Submit };
        RevokeAt revokeAt = RevokeAt::None;
        QObject::connect(&f.session, &TerminalSession::terminalControlChanged, &f.session, [&] {
            if ((revokeAt == RevokeAt::Acquire && controller->owner() == f.client)
                || (revokeAt == RevokeAt::Submit && controller->pending())) {
                revokeAt = RevokeAt::None;
                f.authorizationAllowed = false;
            }
        });
        InteractTerminalRequest input{NovaTerm::Mcp::SessionId{e.id}, Epoch{e.epoch}, {}, OperationId{newId()},
            {TerminalAction::makeText("first"), TerminalAction::makeLineEnding()}, std::chrono::milliseconds(0), {}, {}, {}, false};

        revokeAt = RevokeAt::Acquire;
        const auto revokedOnAcquire = f.interact(input);
        QVERIFY2(!revokedOnAcquire.value("ok").toBool(), qPrintable(QJsonDocument(revokedOnAcquire).toJson()));
        QVERIFY2(f.authorizationAllowed == false, qPrintable(QJsonDocument(revokedOnAcquire).toJson(QJsonDocument::Compact)));
        QVERIFY(controller->owner().isEmpty());
        QTest::qWait(50);
        QVERIFY(f.transport.written.isEmpty());
        f.authorizationAllowed = true;
        const auto retried = f.interact(input);
        QVERIFY2(retried.value("ok").toBool(), qPrintable(QJsonDocument(retried).toJson()));
        QTRY_COMPARE(f.transport.written, QByteArray("first\r"));

        input.operation = OperationId{newId()};
        input.actions = {TerminalAction::makeText("second"), TerminalAction::makeLineEnding()};
        revokeAt = RevokeAt::Submit;
        const auto revokedOnSubmit = f.interact(input);
        QVERIFY2(!revokedOnSubmit.value("ok").toBool(), qPrintable(QJsonDocument(revokedOnSubmit).toJson()));
        QVERIFY2(f.authorizationAllowed == false, qPrintable(QJsonDocument(revokedOnSubmit).toJson(QJsonDocument::Compact)));
        QTRY_COMPARE(f.transport.written, QByteArray("first\rsecond\r"));
        f.authorizationAllowed = true;
        // 同一内容重试按已受理 ID 重放，不再写入；改变内容复用该 ID 则冲突。
        const auto replayed = f.interact(input);
        QVERIFY2(replayed.value("ok").toBool(), qPrintable(QJsonDocument(replayed).toJson()));
        input.actions = {TerminalAction::makeText("changed")};
        QCOMPARE(f.interact(input).value("error").toObject().value("code").toString(),
                 QString("INPUT_SEQUENCE_CONFLICT"));
        QTest::qWait(50);
        QCOMPARE(f.transport.written, QByteArray("first\rsecond\r"));
    }
    void taskEntrySnapshotsArgumentsBeforeSynchronousRelease() {
        Fixture f;
        auto start = f.start(); start.timeout = std::chrono::milliseconds(20);
        const auto accepted = f.call(start); QVERIFY(accepted.value("ok").toBool());
        QTRY_COMPARE(f.transport.written, QByteArray("work\r"));
        const auto task = accepted.value("data").toObject().value("taskId").toString();
        TerminalTaskRequest request = f.query(task);
        bool changed = false;
        f.interaction.onChanged = [&] {
            if (changed) return;
            changed = true;
            request = f.query("unrelated-task");
        };
        QTest::qSleep(30); // Avoid timer delivery: call() itself must sweep the overdue task.
        const auto response = f.call(request);
        f.interaction.onChanged = {};
        QVERIFY(changed);
        QVERIFY2(response.value("ok").toBool(), qPrintable(QJsonDocument(response).toJson()));
        QCOMPARE(response.value("data").toObject().value("taskId").toString(), task);
        QCOMPARE(response.value("data").toObject().value("status").toString(), QString("unknown"));
        QCOMPARE(f.transport.written, QByteArray("work\r"));
    }
    void directReceiptGuardRejectsTaskTakeover() {
        Fixture f(true); auto start = f.start(); start.inputToken.clear();
        const auto captured = f.interaction.captureInputGuard(f.client, {start.session, start.epoch});
        QVERIFY(!isError(captured));
        f.session.writeUserInput("human\r"); const auto before = f.transport.written;
        QJsonObject response;
        const auto key = newId();
        f.tasks.call(f.client, key, TerminalTaskRequest{start}, [&](auto result) { response = result; },
            f.context(key), std::get<QString>(captured));
        QTRY_VERIFY(!response.isEmpty());
        QCOMPARE(response.value("error").toObject().value("code").toString(), QString("CONTROL_INVALID"));
        QCOMPARE(f.transport.written, before);
    }
    void directInputAfterLongClientDelayPreservesReplayAndLegacyExpiry() {
        Fixture f(true); const auto e = f.entry();
        const auto oldToken = f.observe().value("inputToken").toString();
        f.inputNow += 600000; // Approval delay precedes receipt; no client token in the new request.
        InteractTerminalRequest input{NovaTerm::Mcp::SessionId{e.id}, Epoch{e.epoch}, {}, OperationId{newId()},
            {TerminalAction::makeText("direct"), TerminalAction::makeLineEnding()}, std::chrono::milliseconds(0), {}, {}, {}, false};
        auto legacy = input; legacy.inputToken = oldToken;
        QCOMPARE(f.interact(legacy).value("error").toObject().value("code").toString(), QString("INPUT_TOKEN_EXPIRED"));
        QVERIFY(f.transport.written.isEmpty());
        QVERIFY(f.interact(input).value("ok").toBool());
        QTRY_COMPARE(f.transport.written, QByteArray("direct\r"));
        f.inputNow += 300000;
        QVERIFY(f.interact(input).value("ok").toBool());
        QCOMPARE(f.transport.written, QByteArray("direct\r"));
        input.actions = {TerminalAction::makeText("changed")};
        QCOMPARE(f.interact(input).value("error").toObject().value("code").toString(), QString("INPUT_SEQUENCE_CONFLICT"));
        QCOMPARE(f.transport.written, QByteArray("direct\r"));
    }
    void directInputAndTaskCannotReuseOperationForAnotherWrite() {
        Fixture f(true);
        // This test covers operation identity, not the asynchronous initial snapshot publication.
        static_cast<void>(f.observe());
        const auto e = f.entry(); const auto operation = OperationId{newId()};
        InteractTerminalRequest input{NovaTerm::Mcp::SessionId{e.id}, Epoch{e.epoch}, {}, operation,
            {TerminalAction::makeText("first"), TerminalAction::makeLineEnding()}, std::chrono::milliseconds(0), {}, {}, {}, false};
        const auto firstInput = f.interact(input);
        QVERIFY2(firstInput.value("ok").toBool(), qPrintable(QJsonDocument(firstInput).toJson()));
        QTRY_COMPARE(f.transport.written, QByteArray("first\r"));
        StartTerminalTaskRequest task{input.session, input.epoch, {}, operation, input.actions, std::chrono::milliseconds(60000)};
        QCOMPARE(f.call(task).value("error").toObject().value("code").toString(), QString("INPUT_SEQUENCE_CONFLICT"));
        QCOMPARE(f.transport.written, QByteArray("first\r"));
        task.operation = OperationId{newId()}; task.actions = {TerminalAction::makeText("second"), TerminalAction::makeLineEnding()};
        QVERIFY(f.call(task).value("ok").toBool());
        QTRY_COMPARE(f.transport.written, QByteArray("first\rsecond\r"));
        input.operation = task.operation; input.actions = {TerminalAction::makeText("unexpected")};
        QCOMPARE(f.interact(input).value("error").toObject().value("code").toString(), QString("INPUT_SEQUENCE_CONFLICT"));
        QCOMPARE(f.transport.written, QByteArray("first\rsecond\r"));
    }
    void directTaskStartKeepsStableIdentity() {
        Fixture f(true); auto start = f.start(); start.inputToken.clear();
        f.inputNow += 600000;
        const auto result = f.call(start); QVERIFY(result.value("ok").toBool());
        const auto id = result.value("data").toObject().value("taskId").toString(); QVERIFY(!id.isEmpty());
        QTRY_COMPARE(f.transport.written, QByteArray("work\r"));
        f.inputNow += 300000;
        const auto repeated = f.call(start); QVERIFY(repeated.value("ok").toBool());
        QCOMPARE(repeated.value("data").toObject().value("taskId").toString(), id);
        QCOMPARE(f.transport.written, QByteArray("work\r"));
        start.actions = {TerminalAction::makeText("changed")};
        QCOMPARE(f.call(start).value("error").toObject().value("code").toString(), QString("INPUT_SEQUENCE_CONFLICT"));
        QCOMPARE(f.transport.written, QByteArray("work\r"));
    }
    void longTaskQueryDoesNotRefreshInputAndFreshObservationAllowsOneNewInput() {
        Fixture f(true);
        auto start = f.start(); start.timeout = std::chrono::milliseconds(20);
        const auto accepted = f.call(start); QVERIFY(accepted.value("ok").toBool());
        QTRY_COMPARE(f.transport.written, QByteArray("work\r"));
        const auto task = accepted.value("data").toObject().value("taskId").toString();
        const auto beforeQuery = f.observe();
        const auto oldToken = beforeQuery.value("inputToken").toString();
        f.inputNow += Budget::TerminalInputTokenLifetime.count();
        QTest::qWait(60); // Task has its own bounded real-time lifecycle.
        const auto queried = f.call(f.query(task)); QVERIFY(queried.value("ok").toBool());
        QCOMPARE(queried.value("data").toObject().value("status").toString(), QString("unknown"));
        QVERIFY(!queried.value("data").toObject().value("terminationConfirmed").toBool());
        const auto e = f.entry();
        const SessionReference reference{NovaTerm::Mcp::SessionId{e.id}, Epoch{e.epoch}};
        const auto expired = f.interaction.validateNewInput(f.client, reference, oldToken);
        QVERIFY(expired); QCOMPARE(expired->code, ErrorCode::InputTokenExpired);
        QVERIFY(expired->message.contains("issuedMs=100"));
        QVERIFY(expired->message.contains("admissionMs=120100"));
        const auto fresh = f.observe().value("inputToken").toString();
        QVERIFY(!f.interaction.validateNewInput(f.client, reference, fresh));
        InteractTerminalRequest input{reference.session, reference.epoch, fresh, OperationId{newId()},
            {TerminalAction::makeText("harmless"), TerminalAction::makeLineEnding()}, std::chrono::milliseconds(0), {}, {}, {}, false};
        QVERIFY(f.interact(input).value("ok").toBool());
        QTRY_COMPARE(f.transport.written, QByteArray("work\rharmless\r"));
        f.inputNow += Budget::TerminalInputTokenLifetime.count();
        QVERIFY(f.interact(input).value("ok").toBool()); // Exact retry returns fact even after token expiry.
        QCOMPARE(f.transport.written, QByteArray("work\rharmless\r"));
        input.actions = {TerminalAction::makeText("different")};
        QCOMPARE(f.interact(input).value("error").toObject().value("code").toString(), QString("INPUT_SEQUENCE_CONFLICT"));
        QCOMPARE(f.transport.written, QByteArray("work\rharmless\r"));
    }
    void capabilityRejectionKeepsItsCause_data() {
        QTest::addColumn<bool>("input"); QTest::addColumn<bool>("cancelled");
        for (bool input : {false, true}) for (bool cancelled : {false, true})
            QTest::newRow(qPrintable(QString("%1-%2").arg(input ? "input" : "read", cancelled ? "cancelled" : "deadline"))) << input << cancelled;
    }
    void capabilityRejectionKeepsItsCause() {
        QFETCH(bool, input); QFETCH(bool, cancelled);
        Fixture f; const auto start = f.start();
        ReadContextRequest read; read.session = start.session; read.epoch = start.epoch;
        ToolRequest request{read};
        if (input) request = InteractTerminalRequest{start.session, start.epoch, start.inputToken,
            start.operation, start.actions, std::chrono::milliseconds(0), {}, {}, {}, false};
        const auto key = newId(); auto context = f.context(key);
        if (cancelled) f.dispatcher.stop(); else context.deadline = C::Clock::now() - std::chrono::milliseconds(1);
        QJsonObject response;
        f.interaction.call(f.client, key, request, [&](auto value) { response = std::move(value); }, {}, context);
        QTRY_VERIFY(!response.isEmpty());
        QCOMPARE(response.value("error").toObject().value("code").toString(),
            cancelled ? QString("CANCELLED") : QString("DEADLINE_EXCEEDED"));
        QVERIFY(f.transport.written.isEmpty());
    }
    void observationOwnerMayBeDestroyedByCompletion_data() {
        QTest::addColumn<bool>("replace");
        QTest::newRow("deadline") << false; QTest::newRow("replacement") << true;
    }
    void busyCapabilityAdmissionRemainsRetryable() {
        Fixture f; static_cast<void>(f.observe());
        std::vector<C::InvocationLease> held;
        for (size_t i = 0; i < C::CapabilityDispatcher::MaxOperations; ++i) {
            auto admitted = f.dispatcher.admit(C::CapabilityId{"terminal.context.read"}, f.context(newId()));
            QVERIFY(std::holds_alternative<C::InvocationLease>(admitted));
            held.push_back(std::move(std::get<C::InvocationLease>(admitted)));
        }
        const auto e = f.entry(); ReadContextRequest read;
        read.session = NovaTerm::Mcp::SessionId{e.id}; read.epoch = Epoch{e.epoch};
        QJsonObject response;
        f.interaction.call(f.client, newId(), ToolRequest{read}, [&](auto value) { response = std::move(value); }, {}, f.context(newId()));
        const auto error = response.value("error").toObject();
        QCOMPARE(error.value("code").toString(), QString("BUSY"));
        QVERIFY(error.value("retryable").toBool()); QVERIFY(error.value("retryAfterMs").toInt() > 0);
    }
    void observationOwnerMayBeDestroyedByCompletion() {
        QFETCH(bool, replace); Fixture f;
        auto owner = std::make_unique<TerminalInteraction>(&f.access, &f.directory, &f.observations, f.dispatcher, nullptr);
        const auto observed = f.observe(owner.get()); const auto entry = f.entry();
        ReadContextRequest read; read.session = NovaTerm::Mcp::SessionId{entry.id}; read.epoch = Epoch{entry.epoch};
        read.sinceToken = observed.value("nextToken").toString(); read.wait = std::chrono::milliseconds(replace ? 1000 : 20);
        int delivered = 0; bool succeeded = false;
        owner->call(f.client, newId(), ToolRequest{read}, [&](auto result) {
            ++delivered; succeeded = result.value("ok").toBool(); owner.reset();
        }, {}, f.context(newId()));
        QVERIFY(owner);
        if (replace) owner->call(f.client, newId(), ToolRequest{read}, [](auto) {}, {}, f.context(newId()));
        QTRY_VERIFY(!owner); QCOMPARE(delivered, 1); QVERIFY(succeeded);
    }
    void observationOwnerMayBeDestroyedByRevocation() {
        Fixture f;
        auto owner = std::make_unique<TerminalInteraction>(&f.access, &f.directory, &f.observations, f.dispatcher, nullptr);
        const auto observed = f.observe(owner.get()); const auto entry = f.entry();
        InteractTerminalRequest input{NovaTerm::Mcp::SessionId{entry.id}, Epoch{entry.epoch},
            observed.value("inputToken").toString(), OperationId{newId()}, {TerminalAction::makeText("held")},
            std::chrono::milliseconds(0), {}, {}, {}, false};
        QJsonObject response;
        owner->call(f.client, newId(), ToolRequest{input}, [&](auto value) { response = std::move(value); }, {}, f.context(newId()));
        QTRY_VERIFY(response.value("ok").toBool());
        owner->onChanged = [&] { owner.reset(); };
        owner->revoke(f.client, entry.id);
        QVERIFY(!owner);
    }
    void taskOwnerMayBeDestroyedByRevocation() {
        Fixture f;
        auto owner = std::make_unique<TerminalTasks>(f.access, f.directory, f.interaction, "fixture", QByteArray(32, 'k'));
        const auto request = f.start(); const auto key = newId(); QJsonObject response;
        owner->call(f.client, key, TerminalTaskRequest{request}, [&](auto value) { response = std::move(value); }, f.context(key));
        QTRY_VERIFY(response.value("ok").toBool());
        f.interaction.onChanged = [&] { owner.reset(); };
        owner->revoke(f.client, f.entry().id);
        f.interaction.onChanged = {};
        QVERIFY(!owner);
    }
    void taskOwnerMayBeDestroyedWhileExpiring_data() {
        QTest::addColumn<bool>("capabilities");
        QTest::newRow("query") << false; QTest::newRow("capabilities") << true;
    }
    void taskOwnerMayBeDestroyedWhileExpiring() {
        QFETCH(bool, capabilities); Fixture f;
        auto owner = std::make_unique<TerminalTasks>(f.access, f.directory, f.interaction, "fixture", QByteArray(32, 'k'));
        auto request = f.start(); request.timeout = std::chrono::milliseconds(50);
        const auto key = newId(); QJsonObject response;
        owner->call(f.client, key, TerminalTaskRequest{request}, [&](auto value) { response = std::move(value); }, f.context(key));
        QElapsedTimer wait; wait.start();
        while (response.isEmpty() && wait.elapsed() < 3000) QTest::qWait(1);
        QVERIFY(response.value("ok").toBool());
        QCOMPARE(f.session.terminalController()->owner(), f.client);
        f.interaction.onChanged = [&] { owner.reset(); };
        QTest::qWait(60);
        if (owner) {
            if (capabilities) static_cast<void>(owner->capabilities(f.client, f.entry().id));
            else owner->call(f.client, newId(), TerminalTaskRequest{f.query(response.value("data").toObject().value("taskId").toString())},
                [](auto) {}, f.context(newId()));
        }
        f.interaction.onChanged = {};
        QVERIFY(!owner); QVERIFY(f.session.terminalController()->owner().isEmpty());
    }
    void reentrantInputCannotTakeReservedIdentity() {
        Fixture f; const auto start = f.start("first");
        InteractTerminalRequest input{start.session, start.epoch, start.inputToken,
            start.operation, start.actions, std::chrono::milliseconds(0), {}, {}, {}, false};
        QJsonObject nested; bool invoked = false;
        f.interaction.onChanged = [&] {
            if (invoked || f.session.terminalController()->owner().isEmpty()) return;
            invoked = true;
            auto reentrant = input; reentrant.inputToken = f.observe().value("inputToken").toString();
            nested = f.interact(reentrant);
        };
        const auto result = f.interact(input);
        f.interaction.onChanged = {};
        QVERIFY(invoked); QVERIFY(result.value("ok").toBool());
        QCOMPARE(nested.value("error").toObject().value("code").toString(), QString("INPUT_BUSY"));
        QTRY_COMPARE(f.transport.written, QByteArray("first\r"));
    }
    void inputOwnerMayBeDestroyedDuringAcquisition() {
        Fixture f;
        auto owner = std::make_unique<TerminalInteraction>(&f.access, &f.directory,
            &f.observations, f.dispatcher, nullptr);
        const auto entry = f.entry();
        ReadContextRequest read; read.session = NovaTerm::Mcp::SessionId{entry.id}; read.epoch = Epoch{entry.epoch};
        QJsonObject observed;
        QElapsedTimer timer; timer.start();
        do {
            owner->call(f.client, newId(), ToolRequest{read}, [&](auto r) { observed = std::move(r); }, {}, f.context(newId()));
            if (observed.value("ok").toBool()) break;
            QTest::qWait(1);
        } while (timer.elapsed() < 3000);
        QVERIFY(observed.value("ok").toBool());
        bool destroyed = false;
        owner->onChanged = [&] { destroyed = true; owner.reset(); };
        InteractTerminalRequest input{read.session, read.epoch,
            observed.value("data").toObject().value("inputToken").toString(), OperationId{newId()},
            {TerminalAction::makeText("must-not-send")}, std::chrono::milliseconds(0), {}, {}, {}, false};
        owner->call(f.client, newId(), ToolRequest{input}, [](auto) {}, {}, f.context(newId()));
        QVERIFY(destroyed); QVERIFY(!owner);
        QTest::qWait(20); QVERIFY(f.transport.written.isEmpty());
    }
    void olderInputIdCannotBeResubmitted_data() {
        QTest::addColumn<bool>("firstAsTask");
        QTest::addColumn<bool>("asTask");
        QTest::addColumn<bool>("changed");
        QTest::addColumn<bool>("released");
        for (bool asTask : {false, true})
            for (bool changed : {false, true})
                for (bool released : {false, true}) {
                    const auto name = QString("%1-%2-%3").arg(asTask ? "task" : "input",
                        changed ? "changed" : "same", released ? "release" : "same-control");
                    QTest::newRow(qPrintable(name)) << false << asTask << changed << released;
                }
        for (bool changed : {false, true})
            for (bool released : {false, true}) {
                const auto name = QString("task-to-input-%1-%2").arg(changed ? "changed" : "same",
                    released ? "release" : "same-control");
                QTest::newRow(qPrintable(name)) << true << false << changed << released;
            }
    }
    void olderInputIdCannotBeResubmitted() {
        QFETCH(bool, firstAsTask); QFETCH(bool, asTask); QFETCH(bool, changed); QFETCH(bool, released);
        Fixture f; const auto start = f.start("first");
        InteractTerminalRequest first{start.session, start.epoch, start.inputToken,
            start.operation, start.actions, std::chrono::milliseconds(0), {}, {}, {}, false};
        QVERIFY((firstAsTask ? f.call(start) : f.interact(first)).value("ok").toBool());
        QTRY_COMPARE(f.transport.written, QByteArray("first\r"));
        auto second = first; second.operation = OperationId{newId()};
        second.inputToken = f.observe().value("inputToken").toString();
        second.actions = {TerminalAction::makeText("second"), TerminalAction::makeLineEnding()};
        QVERIFY(f.interact(second).value("ok").toBool());
        QTRY_COMPARE(f.transport.written, QByteArray("first\rsecond\r"));
        QVERIFY(f.interact(second).value("ok").toBool());
        if (released) {
            auto release = second; release.operation = OperationId{newId()};
            release.inputToken = f.observe().value("inputToken").toString();
            release.actions = {TerminalAction::makeRelease()};
            QVERIFY(f.interact(release).value("ok").toBool());
        }
        auto old = first; old.inputToken = f.observe().value("inputToken").toString();
        if (changed) old.actions = {TerminalAction::makeText("UNEXPECTED"), TerminalAction::makeLineEnding()};
        const auto result = asTask ? f.call(StartTerminalTaskRequest{old.session, old.epoch,
            old.inputToken, old.operation, old.actions, std::chrono::milliseconds(60000)}) : f.interact(old);
        QVERIFY2(!result.value("ok").toBool(), QJsonDocument(result).toJson(QJsonDocument::Compact).constData());
        QCOMPARE(result.value("error").toObject().value("code").toString(), QString("INPUT_SEQUENCE_CONFLICT"));
        QTest::qWait(20); QCOMPARE(f.transport.written, QByteArray("first\rsecond\r"));
        auto next = second; next.operation = OperationId{newId()};
        next.inputToken = f.observe().value("inputToken").toString();
        next.actions = {TerminalAction::makeText("third"), TerminalAction::makeLineEnding()};
        QVERIFY(f.interact(next).value("ok").toBool());
        QTRY_COMPARE(f.transport.written, QByteArray("first\rsecond\rthird\r"));
    }
    void exactRetryNeverInputsTwiceAndOperationLookupSurvivesRpcCancel() {
        Fixture f; auto request = f.start(); QVERIFY(!request.inputToken.isEmpty());
        const auto first = f.call(request); QVERIFY2(first.value("ok").toBool(), qPrintable(QString::fromUtf8(QJsonDocument(first).toJson())));
        const auto task = first.value("data").toObject().value("taskId").toString(); QVERIFY(!task.isEmpty());
        QTRY_COMPARE(f.transport.written, QByteArray("work\r"));
        f.tasks.cancel("disconnected-rpc");
        const auto retry = f.call(request); QVERIFY(retry.value("ok").toBool());
        QCOMPARE(retry.value("data").toObject().value("taskId").toString(), task);
        QTest::qWait(20); QCOMPARE(f.transport.written, QByteArray("work\r"));
        auto query = f.query(task); query.task.reset(); query.operation = request.operation;
        QCOMPARE(f.call(query).value("data").toObject().value("taskId").toString(), task);
        request.actions = {TerminalAction::makeText("different")};
        QCOMPARE(f.call(request).value("error").toObject().value("code").toString(), QString("INPUT_SEQUENCE_CONFLICT"));
    }
    void serialSilenceIsRunningWithoutExitEvidence() {
        Fixture f; const auto result = f.call(f.start()); QVERIFY2(result.value("ok").toBool(), qPrintable(QString::fromUtf8(QJsonDocument(result).toJson())));
        QTRY_COMPARE(f.transport.written, QByteArray("work\r"));
        const auto value = f.call(f.query(result.value("data").toObject().value("taskId").toString())).value("data").toObject();
        QCOMPARE(value.value("status").toString(), QString("running"));
        QVERIFY(value.value("exitCode").isNull()); QVERIFY(!value.value("terminationConfirmed").toBool());
        QVERIFY(!value.value("completed").toBool());
    }
    void humanTakeoverMakesOldStopWriteNothing() {
        Fixture f; auto start = f.start(); const auto result = f.call(start); QVERIFY(result.value("ok").toBool());
        QTRY_COMPARE(f.transport.written, QByteArray("work\r"));
        f.session.writeUserInput("human-command\r"); const auto before = f.transport.written;
        const auto e = f.entry();
        StopTerminalTaskRequest stop{NovaTerm::Mcp::SessionId{e.id}, Epoch{e.epoch},
            TaskId{result.value("data").toObject().value("taskId").toString()}, OperationId{newId()}};
        const auto response = f.call(stop);
        QVERIFY(!response.value("ok").toBool());
        QTest::qWait(20); QCOMPARE(f.transport.written, before);
    }
    void deadlineUsesControllerUnknownAndNeverSendsInterrupt() {
        Fixture f; auto request = f.start(); request.timeout = std::chrono::milliseconds(10);
        const auto result = f.call(request); QVERIFY(result.value("ok").toBool());
        QTRY_COMPARE(f.transport.written, QByteArray("work\r"));
        QTest::qWait(30);
        const auto value = f.call(f.query(result.value("data").toObject().value("taskId").toString())).value("data").toObject();
        QCOMPARE(value.value("status").toString(), QString("unknown"));
        QVERIFY(value.value("exitCode").isNull()); QVERIFY(!value.value("terminationConfirmed").toBool());
        QVERIFY(f.session.terminalController()->owner().isEmpty()); QCOMPARE(f.transport.written, QByteArray("work\r"));
    }
    void cancelledStartDeliveryRetainsAcceptedOperation() {
        Fixture f; auto request = f.start(); int delivered = 0;
        const auto connection = QObject::connect(&f.session, &TerminalSession::terminalControlChanged,
            &f.tasks, [&f] { if (f.session.terminalController()->pending()) f.tasks.cancel("dropped"); });
        f.tasks.call(f.client, "dropped", request, [&delivered](auto) { ++delivered; }, f.context("dropped"));
        QObject::disconnect(connection);
        QTRY_COMPARE(f.transport.written, QByteArray("work\r")); QCOMPARE(delivered, 0);
        auto query = f.query({}); query.task.reset(); query.operation = request.operation;
        const auto result = f.call(query); QVERIFY(result.value("ok").toBool());
        QVERIFY(result.value("data").toObject().value("accepted").toBool());
        QVERIFY(f.call(request).value("ok").toBool());
        QTest::qWait(20); QCOMPARE(f.transport.written, QByteArray("work\r"));
    }
    void repeatedStopInputsOneCtrlCWithoutClaimingTermination() {
        Fixture f; const auto start = f.start(); const auto first = f.call(start); QVERIFY(first.value("ok").toBool());
        QTRY_COMPARE(f.transport.written, QByteArray("work\r"));
        const auto before = f.call(f.query(first.value("data").toObject().value("taskId").toString())).value("data").toObject();
        QCOMPARE(before.value("taskSubmission").toObject().value("operationId").toString(), start.operation.str());
        QCOMPARE(before.value("taskSubmission").toObject().value("status").toString(), QString("submitted"));
        QVERIFY(before.value("stopSubmission").isNull());
        const auto e = f.entry();
        StopTerminalTaskRequest stop{NovaTerm::Mcp::SessionId{e.id}, Epoch{e.epoch},
            TaskId{first.value("data").toObject().value("taskId").toString()}, OperationId{newId()}};
        QJsonObject queued;
        const auto connection = QObject::connect(&f.session, &TerminalSession::terminalControlChanged, &f.tasks,
            [&] {
                const auto* ctrl = f.session.terminalController();
                if (queued.isEmpty() && ctrl->pending() && ctrl->operation().value("id").toString() == stop.operation.str())
                    queued = f.call(f.query(stop.task.str())).value("data").toObject();
            });
        const auto result = f.call(stop); QVERIFY2(result.value("ok").toBool(), qPrintable(QString::fromUtf8(QJsonDocument(result).toJson())));
        QObject::disconnect(connection);
        QCOMPARE(queued.value("taskSubmission").toObject().value("status").toString(), QString("submitted"));
        QCOMPARE(queued.value("stopSubmission").toObject().value("status").toString(), QString("queued"));
        QVERIFY(!queued.value("stopSubmission").toObject().value("inputMayHaveBeenSent").toBool());
        QTRY_COMPARE(f.transport.written, QByteArray("work\r\x03"));
        QVERIFY(f.call(stop).value("ok").toBool());
        QTest::qWait(20); QCOMPARE(f.transport.written, QByteArray("work\r\x03"));
        const auto data = result.value("data").toObject();
        QVERIFY(data.value("stopRequested").toBool()); QVERIFY(!data.value("terminationConfirmed").toBool());
        const auto current = f.call(f.query(stop.task.str())).value("data").toObject();
        QCOMPARE(current.value("taskSubmission").toObject().value("operationId").toString(), start.operation.str());
        QCOMPARE(current.value("taskSubmission").toObject().value("status").toString(), QString("submitted"));
        QCOMPARE(current.value("stopSubmission").toObject().value("operationId").toString(), stop.operation.str());
        QCOMPARE(current.value("stopSubmission").toObject().value("status").toString(), QString("submitted"));
        QVERIFY(current.value("stopSubmission").toObject().value("inputMayHaveBeenSent").toBool());
    }
    void commandCompletionBetweenStopSubmissionAndEncodingPreventsCtrlC() {
        Fixture f; auto* ctrl = f.session.terminalController();
        ctrl->handleEvent({InteractiveStreamEventKind::PromptReady, 1, {}, 0});
        auto start = f.start(); start.actions = {TerminalAction::makeCommand("work")};
        const auto first = f.call(start); QVERIFY(first.value("ok").toBool());
        QTRY_COMPARE(f.transport.written, QByteArray("work\r"));
        const auto e = f.entry();
        StopTerminalTaskRequest stop{NovaTerm::Mcp::SessionId{e.id}, Epoch{e.epoch},
            TaskId{first.value("data").toObject().value("taskId").toString()}, OperationId{newId()}};
        bool injected = false;
        const auto connection = QObject::connect(&f.session, &TerminalSession::terminalControlChanged, &f.tasks,
            [&ctrl, &stop, &injected] {
                if (!injected && ctrl->pending() && ctrl->operation().value("id").toString() == stop.operation.str()) {
                    injected = true;
                    ctrl->handleEvent({InteractiveStreamEventKind::CommandFinishedAtPrompt, 2, 0, 0});
                }
            });
        static_cast<void>(f.call(stop)); QObject::disconnect(connection); QVERIFY(injected);
        QTest::qWait(20); QCOMPARE(f.transport.written, QByteArray("work\r"));
        const auto data = f.call(f.query(stop.task.str())).value("data").toObject();
        QCOMPARE(data.value("status").toString(), QString("completed"));
        QCOMPARE(data.value("exitCode").toInt(-1), 0); QVERIFY(data.value("terminationConfirmed").toBool());
        QCOMPARE(data.value("taskSubmission").toObject().value("status").toString(), QString("submitted"));
        const auto stopReceipt = data.value("stopSubmission").toObject();
        QCOMPARE(stopReceipt.value("operationId").toString(), stop.operation.str());
        QVERIFY(stopReceipt.value("status") == "failed" || stopReceipt.value("status") == "interrupted");
        QVERIFY(!stopReceipt.value("inputMayHaveBeenSent").toBool());
        QVERIFY(!stopReceipt.value("reason").toString().isEmpty());
    }
    void humanTakeoverWhileStopQueuedKeepsStopReceipt() {
        Fixture f; const auto start = f.start(); const auto first = f.call(start);
        QVERIFY(first.value("ok").toBool()); QTRY_COMPARE(f.transport.written, QByteArray("work\r"));
        const auto e = f.entry();
        StopTerminalTaskRequest stop{NovaTerm::Mcp::SessionId{e.id}, Epoch{e.epoch},
            TaskId{first.value("data").toObject().value("taskId").toString()}, OperationId{newId()}};
        bool injected = false;
        const auto connection = QObject::connect(&f.session, &TerminalSession::terminalControlChanged, &f.tasks,
            [&] {
                auto* ctrl = f.session.terminalController();
                if (!injected && ctrl->pending() && ctrl->operation().value("id").toString() == stop.operation.str()) {
                    injected = true; f.session.writeUserInput("human\r");
                }
            });
        static_cast<void>(f.call(stop)); QObject::disconnect(connection); QVERIFY(injected);
        QTest::qWait(50);
        const auto data = f.call(f.query(stop.task.str())).value("data").toObject();
        const auto receipt = data.value("stopSubmission").toObject();
        QCOMPARE(receipt.value("operationId").toString(), stop.operation.str());
        QVERIFY(receipt.value("status") == "interrupted" || receipt.value("status") == "failed");
        QVERIFY(!receipt.value("inputMayHaveBeenSent").toBool());
        QVERIFY(!receipt.value("reason").toString().isEmpty());
        QVERIFY(!f.transport.written.contains('\x03'));
    }
    void taskBudgetRejectsBeforeAnyExtraInput() {
        Fixture f;
        for (int i = 0; i < Budget::MaxTerminalTasksPerClient; ++i) {
            const auto result = f.call(f.start()); QVERIFY(result.value("ok").toBool());
            QTRY_COMPARE(f.transport.written.size(), qsizetype((i + 1) * 5));
        }
        const auto before = f.transport.written;
        const auto extra = f.call(f.start());
        QCOMPARE(extra.value("error").toObject().value("code").toString(), QString("BUSY"));
        QTest::qWait(20); QCOMPARE(f.transport.written, before);
    }
    void revokedAndForgedPrincipalsCannotQueryOldFacts() {
        Fixture f; const auto started = f.call(f.start()); QVERIFY(started.value("ok").toBool());
        const auto id = started.value("data").toObject().value("taskId").toString();
        QTRY_COMPARE(f.transport.written, QByteArray("work\r"));
        const auto original = f.client; f.client = newId();
        QCOMPARE(f.access.identityVersion(f.client), quint64(0));
        QVERIFY(!TestSupport::setGrant(f.access, f.client, f.entry(), true));
        QCOMPARE(f.call(f.query(id)).value("error").toObject().value("code").toString(), QString("SESSION_NOT_AVAILABLE"));
        f.client = original; QVERIFY(TestSupport::setGrant(f.access, original, f.entry(), false));
        QVERIFY(!f.call(f.query(id)).value("ok").toBool());
        QCOMPARE(f.transport.written, QByteArray("work\r"));
    }
    void cacheClearPreservesTaskFactsAndReportsLogInvalidation() {
        Fixture f; const auto started = f.call(f.start()); QVERIFY(started.value("ok").toBool());
        QTRY_COMPARE(f.transport.written, QByteArray("work\r"));
        const auto data = started.value("data").toObject();
        auto query = f.query(data.value("taskId").toString());
        query.sinceToken = data.value("baseline").toObject().value("nextToken").toString();
        QVERIFY(!query.sinceToken->isEmpty());
        const auto generation = f.core.cacheGeneration(); QVERIFY(f.core.clearScrollback());
        QTRY_VERIFY(f.core.cacheGeneration() != generation);
        const auto result = f.call(query); QVERIFY(result.value("ok").toBool());
        const auto facts = result.value("data").toObject();
        QCOMPARE(facts.value("taskId").toString(), data.value("taskId").toString());
        QCOMPARE(facts.value("status").toString(), QString("running"));
        QCOMPARE(facts.value("output").toObject().value("status").toString(), QString("invalidated"));
        QCOMPARE(f.transport.written, QByteArray("work\r"));
    }
    void trustedResetInvalidatesRawTaskStop_data() {
        QTest::addColumn<int>("eventKind"); QTest::addColumn<bool>("whileEncoding");
        QTest::newRow("shell-reset-before-stop") << int(InteractiveStreamEventKind::ShellReset) << false;
        QTest::newRow("framing-error-before-stop") << int(InteractiveStreamEventKind::FramingError) << false;
        QTest::newRow("shell-reset-during-encoding") << int(InteractiveStreamEventKind::ShellReset) << true;
        QTest::newRow("framing-error-during-encoding") << int(InteractiveStreamEventKind::FramingError) << true;
    }
    void trustedResetInvalidatesRawTaskStop() {
        QFETCH(int, eventKind); QFETCH(bool, whileEncoding);
        Fixture f; const auto started = f.call(f.start()); QVERIFY(started.value("ok").toBool());
        QTRY_COMPARE(f.transport.written, QByteArray("work\r"));
        auto* ctrl = f.session.terminalController(); const auto oldControl = ctrl->controlGeneration();
        const auto e = f.entry();
        StopTerminalTaskRequest stop{NovaTerm::Mcp::SessionId{e.id}, Epoch{e.epoch},
            TaskId{started.value("data").toObject().value("taskId").toString()}, OperationId{newId()}};
        bool injected = false;
        const auto reset = [&] {
            injected = true;
            ctrl->handleEvent({static_cast<InteractiveStreamEventKind>(eventKind), 0, {}, 0});
        };
        if (!whileEncoding) reset();
        const auto connection = QObject::connect(&f.session, &TerminalSession::terminalControlChanged, &f.tasks, [&] {
            if (whileEncoding && !injected && ctrl->pending()
                && ctrl->operation().value("id").toString() == stop.operation.str()) reset();
        });
        static_cast<void>(f.call(stop)); QObject::disconnect(connection); QVERIFY(injected);
        QTest::qWait(20); QCOMPARE(f.transport.written, QByteArray("work\r"));
        QVERIFY(ctrl->controlGeneration() != oldControl);
        const auto data = f.call(f.query(stop.task.str())).value("data").toObject();
        QCOMPARE(data.value("status").toString(), QString("unknown"));
        QVERIFY(data.value("exitCode").isNull()); QVERIFY(!data.value("terminationConfirmed").toBool());
    }
    void freshTaskCannotAttachToOrdinaryInteractionReplay() {
        Fixture f; const auto request = f.start();
        InteractTerminalRequest input{request.session, request.epoch, request.inputToken,
            request.operation, request.actions, std::chrono::milliseconds(0), {}, {}, {}, false};
        QJsonObject delivered;
        f.interaction.call(f.client, "ordinary", ToolRequest{input}, [&delivered](auto value) { delivered = value; }, {}, f.context("ordinary"));
        QTRY_COMPARE(f.transport.written, QByteArray("work\r"));
        QTRY_VERIFY(!delivered.isEmpty()); QVERIFY(delivered.value("ok").toBool());
        const auto task = f.call(request); QVERIFY(!task.value("ok").toBool());
        QCOMPARE(f.transport.written, QByteArray("work\r"));
    }
    void freshObservationCannotTurnOrdinaryReplayIntoNewTask_data() {
        QTest::addColumn<bool>("completedCommand");
        QTest::newRow("raw-input") << false;
        QTest::newRow("completed-command") << true;
    }
    void freshObservationCannotTurnOrdinaryReplayIntoNewTask() {
        QFETCH(bool, completedCommand);
        Fixture f; auto request = f.start();
        auto* controller = f.session.terminalController();
        if (completedCommand) {
            f.session.commandCoordinator()->notePromptReady(1, controller->userGeneration());
            QVERIFY(controller->readyForCommand());
            request.actions = {TerminalAction::makeCommand("work")};
            request.inputToken = f.observe().value("inputToken").toString();
        }
        InteractTerminalRequest input{request.session, request.epoch, request.inputToken,
            request.operation, request.actions, std::chrono::milliseconds(0), {}, {}, {}, false};
        QJsonObject delivered;
        f.interaction.call(f.client, "ordinary-fresh", ToolRequest{input},
            [&delivered](auto value) { delivered = std::move(value); }, {}, f.context("ordinary-fresh"));
        QTRY_VERIFY(!delivered.isEmpty()); QVERIFY(delivered.value("ok").toBool());
        QTRY_COMPARE(f.transport.written, QByteArray("work\r"));
        if (completedCommand) {
            QVERIFY(controller->commandActive());
            controller->handleEvent({InteractiveStreamEventKind::CommandFinishedAtPrompt, 2, 7, 0});
            QCOMPARE(controller->observation(f.client).value("command").toObject()
                .value("state").toString(), QString("finished"));
        }
        // 最新票据可以用于新意图，但不能将普通输入的旧操作当成新任务。
        const auto oldToken = request.inputToken;
        request.inputToken = f.observe().value("inputToken").toString();
        QVERIFY(request.inputToken != oldToken);
        const auto task = f.call(request);
        QVERIFY2(!task.value("ok").toBool(), QJsonDocument(task).toJson(QJsonDocument::Compact).constData());
        QCOMPARE(task.value("error").toObject().value("code").toString(), QString("INPUT_SEQUENCE_CONFLICT"));
        QCOMPARE(f.transport.written, QByteArray("work\r"));
        // 普通交互自身的精确重试仍兼容，不能因新任务拒绝而破坏它。
        delivered = {};
        f.interaction.call(f.client, "ordinary-retry", ToolRequest{input},
            [&delivered](auto value) { delivered = std::move(value); }, {}, f.context("ordinary-retry"));
        QTRY_VERIFY(!delivered.isEmpty()); QVERIFY(delivered.value("ok").toBool());
        QCOMPARE(f.transport.written, QByteArray("work\r"));
        if (completedCommand)
            f.session.commandCoordinator()->notePromptReady(2, controller->userGeneration());
        request.inputToken = f.observe().value("inputToken").toString();
        request.operation = OperationId{newId()};
        const auto newTask = f.call(request);
        QVERIFY(newTask.value("ok").toBool());
        QVERIFY(newTask.value("data").toObject().value("accepted").toBool());
        QTRY_COMPARE(f.transport.written, QByteArray("work\rwork\r"));
    }
};
QTEST_GUILESS_MAIN(TerminalTaskTests)
#include "TerminalTaskTests.moc"
