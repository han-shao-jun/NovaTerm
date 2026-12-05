#include "capabilities/CapabilityDispatcher.h"
#include "mcp/application/CaptureSearch.h"
#include "mcp/application/ObservationState.h"
#include "mcp/contracts/TerminalInputValidation.h"
#include "mcp/tasks/ReadUseCases.h"
#include <QtTest>

namespace C = NovaTerm::Capabilities;
namespace M = NovaTerm::Mcp;

namespace {
class ReadSessions final : public M::ReadSessionPort
{
public:
    mutable M::ClientId observed;
    quint64 directoryRevision() const override { return 1; }
    M::ClientAccessVersion accessVersion(const M::ClientId&) const override { return M::ClientAccessVersion{1}; }
    QList<M::ReadSession> pageAfter(const M::ClientId& client, const M::SessionId&, int) const override
    {
        observed = client;
        M::ReadSession row;
        row.reference = {M::SessionId{"session"}, M::Epoch{"epoch"}};
        row.displayName = "target";
        row.running = true;
        return {row};
    }
    M::Result<M::ContextSummary> readContext(const M::ContextQuery& request) const override
    {
        observed = request.client;
        M::ContextSummary summary;
        summary.viewport = {"hello"};
        summary.revision = 2;
        return summary;
    }
};
} // namespace

class EntryParityTests : public QObject
{
    Q_OBJECT
private slots:
    void observationAndSearchShareDispatcherAdmission()
    {
        auto registry = C::CapabilityRegistry::terminalCapabilities();
        C::CapabilityAuthorization auth{[](const C::PrincipalId&, C::EntryKind, const C::ResourceBinding& resource,
            const C::Definition&) { return std::optional<C::AuthorizationSnapshot>{{resource, 1}}; }};
        C::CapabilityDispatcher dispatcher{registry, auth};
        const auto principal = auth.trust(C::PrincipalId{"client"}, C::EntryKind::Mcp);
        const C::SessionBinding binding{C::SessionId{"session"}, C::AttachmentId{"attach"}, C::Epoch{"epoch"}, 1, {}};
        M::ObservationState state{[] { return 100; }};

        // 准入后绑定取消回调：dispatcher.cancel 必须移除等待者。
        auto observeCtx = auth.context(principal, binding, 1,
            C::OperationId{"cancel-observe"}, C::Clock::now() + std::chrono::seconds(5));
        auto admitted = dispatcher.admit(C::CapabilityId{"terminal.context.read"}, observeCtx);
        QVERIFY(std::holds_alternative<C::InvocationLease>(admitted));
        auto lease = std::move(std::get<C::InvocationLease>(admitted));
        M::ObservationWait wait;
        wait.client = M::ClientId{lease.context().principal.value()};
        wait.session = {M::SessionId{"session"}, M::Epoch{"epoch"}};
        wait.request = M::RequestId{"cancelled"};
        wait.initial = true;
        M::ReadContextRequest read;
        read.session = wait.session.session;
        read.epoch = wait.session.epoch;
        wait.typed = read;
        QVERIFY(!M::errorIfAny(state.admit(wait)));
        lease.onCancel([&state, id = wait.request] { state.cancel(id); });
        QCOMPARE(state.waiterCount(), 1);
        QVERIFY(dispatcher.cancel(C::PrincipalId{"client"}, C::OperationId{"cancel-observe"}));
        QCOMPARE(state.waiterCount(), 0);

        // 搜索路径直接经 dispatcher.admit + searchCapture。
        M::CaptureRecord record;
        record.scope = M::CaptureScope::Client;
        record.owner = "client";
        record.session = "session";
        record.epoch = "epoch";
        record.grantVersion = 1;
        record.lines = {{"needle", "viewport", 0}};
        auto searchCtx = auth.context(principal, binding, 1,
            C::OperationId{"search"}, C::Clock::now() + std::chrono::seconds(5));
        auto searchAdmitted = dispatcher.admit(C::CapabilityId{"terminal.context.search"}, searchCtx);
        QVERIFY(std::holds_alternative<C::InvocationLease>(searchAdmitted));
        auto searchLease = std::move(std::get<C::InvocationLease>(searchAdmitted));
        const auto found = M::searchCapture(record, QStringLiteral("needle"), true, QStringLiteral("both"), 20);
        QVERIFY(!searchLease.complete());
        QCOMPARE(found.matches.size(), 1);
        QCOMPARE(found.matches.front().startByte, 0);
    }

    void inputReservationRollsBackOnAuthorizationLoss()
    {
        bool allowed = true;
        auto registry = C::CapabilityRegistry::terminalCapabilities();
        C::CapabilityAuthorization auth{[&allowed](const C::PrincipalId&, C::EntryKind,
            const C::ResourceBinding& resource, const C::Definition&) -> std::optional<C::AuthorizationSnapshot> {
            if (!allowed) return std::nullopt;
            return C::AuthorizationSnapshot{resource, 1};
        }};
        C::CapabilityDispatcher dispatcher{registry, auth};
        const auto principal = auth.trust(C::PrincipalId{"client"}, C::EntryKind::Mcp);
        M::ObservationState state{[] { return 100; }};
        M::TerminalControlFacts facts;
        facts.session = {M::SessionId{"session"}, M::Epoch{"epoch"}};
        facts.grant = M::ClientAccessVersion{1};
        const C::SessionBinding binding{C::SessionId{"session"}, C::AttachmentId{"attach"}, C::Epoch{"epoch"}, 1, {}};

        M::InteractTerminalRequest request;
        request.session = M::SessionId{"session"};
        request.epoch = M::Epoch{"epoch"};
        request.operation = M::OperationId{"input-op"};
        request.actions = {M::TerminalAction::makeText(QStringLiteral("hello"))};
        const auto claims = state.inputClaims(M::ClientId{"client"}, facts);

        // 超限文本在输入校验阶段被拦截。
        QVERIFY(!M::validateTerminalActions({M::TerminalAction::makeText(QString(16385, 'x'))}).isEmpty());

        // 预留后权限撤销：InputReservation 析构自动回滚，权限恢复后同 operationId 仍可再次提交。
        auto ctx = auth.context(principal, binding, 1,
            C::OperationId{"revoke-on-acquire"}, C::Clock::now() + std::chrono::seconds(5));
        auto admitted = dispatcher.admit(C::CapabilityId{"terminal.interact"}, ctx);
        QVERIFY(std::holds_alternative<C::InvocationLease>(admitted));
        auto lease = std::move(std::get<C::InvocationLease>(admitted));
        {
            auto prepared = state.prepareInput(M::ClientId{"client"}, request, claims, facts);
            QCOMPARE(std::get<M::InputAdmission>(prepared), M::InputAdmission::Submit);
            auto reserved = state.reserveInput(M::ClientId{"client"}, request, facts);
            QVERIFY(!M::errorIfAny(reserved));
            auto reservation = std::move(std::get<M::ObservationState::InputReservation>(reserved));
            allowed = false;
            QCOMPARE(*lease.check(), C::Rejection::Denied);
            // 离开作用域未 commit，自动回滚。
        }
        allowed = true;
        auto retryPrepared = state.prepareInput(M::ClientId{"client"}, request, claims, facts);
        QCOMPARE(std::get<M::InputAdmission>(retryPrepared), M::InputAdmission::Submit);
        auto retryReserved = state.reserveInput(M::ClientId{"client"}, request, facts);
        QVERIFY(!M::errorIfAny(retryReserved));
        QVERIFY(std::get<M::ObservationState::InputReservation>(retryReserved).commit());
        state.inputAccepted(M::ClientId{"client"}, request, facts);

        // 已提交后的精确重试返回 Replay。
        auto replayPrepared = state.prepareInput(M::ClientId{"client"}, request, claims, facts);
        QVERIFY(!M::errorIfAny(replayPrepared));
        QCOMPARE(std::get<M::InputAdmission>(replayPrepared), M::InputAdmission::Replay);
    }

    void readUseCasesAndIndependentPrincipalsRespectClose()
    {
        auto registry = C::CapabilityRegistry::terminalCapabilities();
        C::CapabilityAuthorization auth{[](const C::PrincipalId&, C::EntryKind, const C::ResourceBinding& resource,
            const C::Definition&) { return std::optional<C::AuthorizationSnapshot>{{resource, 1}}; }};
        C::CapabilityDispatcher dispatcher{registry, auth};
        ReadSessions source;
        const auto first = auth.trust(C::PrincipalId{"client"}, C::EntryKind::Mcp);
        const auto second = auth.trust(C::PrincipalId{"client"}, C::EntryKind::Mcp);
        const C::SessionBinding binding{C::SessionId{"session"}, C::AttachmentId{"attachment"}, C::Epoch{"epoch"}, 1, {}};

        auto readWith = [&](const C::TrustedPrincipal& principal, const QString& op)
            -> C::Result<M::ContextPage> {
            auto ctx = auth.context(principal, binding, 1,
                C::OperationId{op}, C::Clock::now() + std::chrono::seconds(5));
            auto admitted = dispatcher.admit(C::CapabilityId{"terminal.context.read"}, ctx);
            if (const auto* reason = std::get_if<C::Rejection>(&admitted))
                return *reason;
            auto lease = std::move(std::get<C::InvocationLease>(admitted));
            M::ContextQuery query;
            query.session = {M::SessionId{"session"}, M::Epoch{"epoch"}};
            query.client = M::ClientId{"model-forged"};
            auto result = M::ReadUseCases{source}.readContext(
                M::ClientId{lease.context().principal.value()}, std::move(query), std::nullopt);
            if (const auto reason = lease.complete())
                return *reason;
            return std::get<M::ContextPage>(result);
        };

        const auto a = readWith(first, "first");
        const auto b = readWith(second, "second");
        QVERIFY(std::holds_alternative<M::ContextPage>(a));
        QVERIFY(std::holds_alternative<M::ContextPage>(b));
        QCOMPARE(std::get<M::ContextPage>(a).summary.viewport,
                 std::get<M::ContextPage>(b).summary.viewport);
        QCOMPARE(source.observed.str(), QString("client"));

        first.close();
        QVERIFY(std::holds_alternative<C::Rejection>(readWith(first, "first-closed")));
        QVERIFY(std::holds_alternative<M::ContextPage>(readWith(second, "second-still-open")));
        second.close();
        QVERIFY(std::holds_alternative<C::Rejection>(readWith(second, "second-closed")));
    }
};

QTEST_GUILESS_MAIN(EntryParityTests)
#include "EntryParityTests.moc"
