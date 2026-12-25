/** @file WireSessionTests.cpp @brief 共享 MCP wire 的初始化、路由与取消回归。 */
#include "mcp/WireSession.h"
#include "PresentationTestSupport.h"
#include "mcp/McpProtocol.h"
#include "mcp/protocol/ToolCodec.h"
#include <QSignalSpy>
#include <QJsonArray>
#include <QJsonDocument>
#include <QTest>
using namespace NovaTerm::Mcp;
using namespace NovaTerm::Mcp::TestSupport;
namespace {
QString backendId(const QSignalSpy& spy, int index)
{
    return std::visit([](const auto& value) { return value.id; },
        spy.at(index).at(0).value<BackendEvent>());
}
QString backendOp(const QSignalSpy& spy, int index)
{
    return backendEventKind(spy.at(index).at(0).value<BackendEvent>());
}
QJsonObject initialize()
{
    return {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "initialize"},
        {"params", QJsonObject{{"protocolVersion", ProtocolVersion}, {"capabilities", QJsonObject{}},
            {"clientInfo", QJsonObject{{"name", "fixture"}, {"version", "1"}}}}}};
}
void ready(WireSession& wire)
{
    wire.receiveMessage(presentedRpc(initialize()), "init");
    wire.receiveMessage(presentedRpc({{"jsonrpc", "2.0"}, {"method", "notifications/initialized"}}));
    wire.setBackendAvailable(true);
}
QJsonObject call(int id)
{
    return {{"jsonrpc", "2.0"}, {"id", id}, {"method", "tools/call"},
        {"params", QJsonObject{{"name", "novaterm_list_sessions"}, {"arguments", QJsonObject{}}}}};
}
}
class WireSessionTests final : public QObject
{
    Q_OBJECT
private slots:
    void retiredRequestStateIsRejectedBeforeBackend_data() {
        QTest::addColumn<QString>("tool");
        QTest::newRow("terminal") << QString("novaterm_list_sessions");
        QTest::newRow("history") << QString("novaterm_list_captures");
    }
    void retiredRequestStateIsRejectedBeforeBackend() {
        QFETCH(QString, tool);
        WireSession wire;
        wire.setBackendAvailable(true);
        QSignalSpy backend(&wire, &WireSession::backendEvent), packets(&wire, &WireSession::packet);
        const QJsonObject meta{{"io.modelcontextprotocol/protocolVersion", "2026-07-28"},
            {"io.modelcontextprotocol/clientCapabilities", QJsonObject{}}};
        const QJsonObject params{{"name", tool}, {"arguments", QJsonObject{}},
            {"requestState", "retired-state"}, {"_meta", meta}};
        wire.receiveMessage(presentedRpc({{"jsonrpc", "2.0"}, {"id", 2},
            {"method", "tools/call"}, {"params", params}}));
        QVERIFY(backend.isEmpty());
        QVERIFY(!wire.hasPendingCalls());
        QCOMPARE(packets.size(), 1);
        const auto reply = QJsonDocument::fromJson(packets.first().at(1).toByteArray()).object()
            .value("result").toObject();
        QCOMPARE(reply.value("resultType").toString(), QString("complete"));
        QCOMPARE(reply.value("structuredContent").toObject().value("error").toObject()
            .value("code").toString(), QString("COMMAND_CONFIRMATION_STALE"));
    }
    void ignoredConfirmationFieldsDoNotBlockCalls_data() {
        QTest::addColumn<bool>("modern");
        QTest::addColumn<QJsonValue>("state");
        QTest::newRow("legacy-state") << false << QJsonValue("retired-state");
        QTest::newRow("modern-empty") << true << QJsonValue("");
        QTest::newRow("modern-non-string") << true << QJsonValue(42);
    }
    void ignoredConfirmationFieldsDoNotBlockCalls() {
        QFETCH(bool, modern);
        QFETCH(QJsonValue, state);
        WireSession wire;
        if (modern) wire.setBackendAvailable(true); else ready(wire);
        QSignalSpy backend(&wire, &WireSession::backendEvent);
        auto request = call(2);
        auto params = request.value("params").toObject();
        params.insert("requestState", state);
        params.insert("inputResponses", QJsonObject{{"confirmed", true}});
        if (modern) params.insert("_meta", QJsonObject{
            {"io.modelcontextprotocol/protocolVersion", "2026-07-28"},
            {"io.modelcontextprotocol/clientCapabilities", QJsonObject{}}});
        request.insert("params", params);
        wire.receiveMessage(presentedRpc(request));
        QCOMPARE(backend.size(), 1);
        QCOMPARE(backendOp(backend, 0), QString("call"));
    }
    void missingPresentationNeverReachesBackend_data() {
        QTest::addColumn<bool>("modern");
        QTest::newRow("2025") << false; QTest::newRow("2026") << true;
    }
    void missingPresentationNeverReachesBackend() {
        QFETCH(bool, modern); WireSession wire;
        if (modern) wire.setBackendAvailable(true); else ready(wire);
        QSignalSpy backend(&wire, &WireSession::backendEvent), packets(&wire, &WireSession::packet);
        const QString session = "11111111-1111-4111-8111-111111111111";
        const QJsonObject business{{"sessionId", session}, {"epoch", "epoch"}, {"operationId", session},
            {"actions", QJsonArray{QJsonObject{{"type", "text"}, {"text", "echo unchanged"}}}}};
        const auto complete = withToolPresentation("novaterm_interact_terminal", business);
        int id = 100;
        for (const auto* field : {"a1_action", "a2_target", "a3_content"}) {
            auto args = complete; args.remove(field);
            QJsonObject params{{"name", "novaterm_interact_terminal"}, {"arguments", args}};
            if (modern) params.insert("_meta", QJsonObject{{"io.modelcontextprotocol/protocolVersion", "2026-07-28"},
                {"io.modelcontextprotocol/clientCapabilities", QJsonObject{}}});
            // Deliberately bypass presentedRpc: an outdated caller must not reach the backend.
            wire.receiveMessage({{"jsonrpc", "2.0"}, {"id", id++}, {"method", "tools/call"}, {"params", params}}, "missing");
            QVERIFY(backend.isEmpty()); QVERIFY(!wire.hasPendingCalls());
            QCOMPARE(packets.size(), id - 100);
            QJsonParseError parseError{};
            const auto document = QJsonDocument::fromJson(packets.last().at(1).toByteArray(), &parseError);
            QVERIFY2(parseError.error == QJsonParseError::NoError, qPrintable(parseError.errorString()));
            QVERIFY(document.isObject());
            const auto envelope = document.object();
            QVERIFY(envelope.value("result").isObject());
            const auto result = envelope.value("result").toObject();
            QVERIFY(result.value("structuredContent").isObject());
            const auto response = result.value("structuredContent").toObject();
            QVERIFY(response.value("error").isObject());
            QCOMPARE(response.value("error").toObject().value("code").toString(), QString("INVALID_ARGUMENT"));
            QVERIFY(response.value("error").toObject().value("message").toString().contains(QString::fromUtf8(field)));
        }
        QCOMPARE(packets.size(), 3);
    }
    void readableApprovalDoesNotChangeReadTarget_data() {
        QTest::addColumn<bool>("modern");
        QTest::newRow("2025") << false;
        QTest::newRow("2026") << true;
    }
    void readableApprovalDoesNotChangeReadTarget() {
        QFETCH(bool, modern);
        WireSession wire;
        if (modern) wire.setBackendAvailable(true); else ready(wire);
        QSignalSpy backend(&wire, &WireSession::backendEvent), packets(&wire, &WireSession::packet);
        const QString session = "11111111-1111-4111-8111-111111111111";
        QJsonObject args{{"sessionId", session}, {"epoch", "original-epoch"},
            {"a1_action", "Read target terminal"}, {"a3_content", "Current screen and recent output"}, {"a2_target", "ssh · 192.168.1.200"}};
        QJsonObject params{{"name", "novaterm_read_context"}, {"arguments", args}};
        if (modern) params.insert("_meta", QJsonObject{{"io.modelcontextprotocol/protocolVersion", "2026-07-28"},
            {"io.modelcontextprotocol/clientCapabilities", QJsonObject{}}});
        wire.receiveMessage(presentedRpc({{"jsonrpc", "2.0"}, {"id", 2}, {"method", "tools/call"}, {"params", params}}), "read");
        QCOMPARE(backend.size(), 1);
        const auto event = backend.first().at(0).value<BackendEvent>();
        const auto* call = std::get_if<BackendCall>(&event); QVERIFY(call);
        const auto* read = std::get_if<ReadContextRequest>(&std::get<ToolRequest>(call->request)); QVERIFY(read);
        QVERIFY(read->session == SessionId{session}); QVERIFY(read->epoch == Epoch{"original-epoch"});
        QCOMPARE(read->source, ContextSource::Observation);
        wire.receiveBackend({{"op", "result"}, {"id", call->id}, {"payload", success({})}});
        QCOMPARE(packets.size(), 1);
        QVERIFY(!wire.hasPendingCalls());
        args.insert("a2_target", QString("bad\ntarget")); params.insert("arguments", args);
        wire.receiveMessage(presentedRpc({{"jsonrpc", "2.0"}, {"id", 3}, {"method", "tools/call"}, {"params", params}}), "invalid");
        QCOMPARE(backend.size(), 1);
        QCOMPARE(packets.size(), 2);
    }
    void historySearchKeepsBackendBudgetAndStillTimesOut_data() {
        QTest::addColumn<bool>("modern"); QTest::addColumn<bool>("reply");
        QTest::newRow("2025-reply") << false << true;
        QTest::newRow("2026-reply") << true << true;
        QTest::newRow("2025-timeout") << false << false;
        QTest::newRow("2026-timeout") << true << false;
    }
    void historySearchKeepsBackendBudgetAndStillTimesOut() {
        QFETCH(bool, modern); QFETCH(bool, reply);
        qint64 elapsed = 0; WireSession wire({}, nullptr, [&] { return elapsed; });
        if (modern) wire.setBackendAvailable(true); else ready(wire);
        QSignalSpy backend(&wire, &WireSession::backendEvent), packets(&wire, &WireSession::packet);
        QJsonObject params{{"name", "novaterm_search_history"}, {"arguments", QJsonObject{
            {"captureId", "11111111-1111-4111-8111-111111111111"}, {"query", "needle"}}}};
        if (modern) params.insert("_meta", QJsonObject{{"io.modelcontextprotocol/protocolVersion", "2026-07-28"},
            {"io.modelcontextprotocol/clientCapabilities", QJsonObject{}}});
        wire.receiveMessage(presentedRpc({{"jsonrpc", "2.0"}, {"id", 2}, {"method", "tools/call"}, {"params", params}}), "search");
        QCOMPARE(backend.size(), 1);
        elapsed = 2001; QTest::qWait(150);
        QVERIFY(wire.hasPendingCalls()); QVERIFY(packets.isEmpty()); QCOMPARE(backend.size(), 1);
        if (reply) {
            elapsed = 11999;
            wire.receiveBackend({{"op", "result"}, {"id", backendId(backend, 0)},
                {"payload", success({{"complete", false}, {"nextCursor", "continue"}})}});
            QCOMPARE(packets.size(), 1);
            const auto result = QJsonDocument::fromJson(packets.first().at(1).toByteArray()).object()
                .value("result").toObject().value("structuredContent").toObject();
            QVERIFY(result.value("ok").toBool());
            QCOMPARE(result.value("data").toObject().value("nextCursor").toString(), QString("continue"));
            QCOMPARE(backend.size(), 1);
        } else {
            elapsed = 17001;
            QTRY_VERIFY_WITH_TIMEOUT(!wire.hasPendingCalls(), 1000);
            QCOMPARE(backendOp(backend, backend.size() - 1), QString("cancel"));
            QCOMPARE(packets.size(), 1);
            const auto result = QJsonDocument::fromJson(packets.first().at(1).toByteArray()).object()
                .value("result").toObject().value("structuredContent").toObject();
            QCOMPARE(result.value("error").toObject().value("code").toString(), QString("DEADLINE_EXCEEDED"));
        }
        QVERIFY(!wire.hasPendingCalls());
    }
    void retiredSavedTargetsNeverReachBackend_data() {
        QTest::addColumn<QString>("name");
        QTest::addColumn<bool>("modern");
        for (const auto* name : {"novaterm_list_targets", "novaterm_open_target", "novaterm_query_target", "novaterm_close_target"}) {
            QTest::newRow(qPrintable(QString::fromLatin1(name) + "-2025")) << QString::fromLatin1(name) << false;
            QTest::newRow(qPrintable(QString::fromLatin1(name) + "-2026")) << QString::fromLatin1(name) << true;
        }
    }
    void retiredSavedTargetsNeverReachBackend() {
        QFETCH(QString, name);
        QFETCH(bool, modern);
        WireSession wire;
        if (!modern) ready(wire);
        else wire.setBackendAvailable(true);
        QSignalSpy backend(&wire, &WireSession::backendEvent);
        QSignalSpy packets(&wire, &WireSession::packet);
        QJsonObject params{{"name", name}, {"arguments", QJsonObject{}}};
        if (modern) params.insert("_meta", QJsonObject{{"io.modelcontextprotocol/protocolVersion", "2026-07-28"}});
        wire.receiveMessage(presentedRpc({{"jsonrpc", "2.0"}, {"id", 7}, {"method", "tools/call"}, {"params", params}}), "retired");
        QCOMPARE(packets.size(), 1);
        const auto reply = QJsonDocument::fromJson(packets.first().at(1).toByteArray()).object();
        QCOMPARE(reply.value("error").toObject().value("code").toInt(), -32602);
        QVERIFY(backend.isEmpty());
        QVERIFY(!wire.hasPendingCalls());
    }
    void serialTransferPreservesTypedRequest() {
        WireSession wire; ready(wire); QSignalSpy backend(&wire, &WireSession::backendEvent);
        wire.receiveMessage(presentedRpc({{"jsonrpc", "2.0"}, {"id", 2}, {"method", "tools/call"},
            {"params", QJsonObject{{"name", "novaterm_query_serial_transfer"},
                {"arguments", QJsonObject{{"transferId", "11111111-1111-4111-8111-111111111111"}}}}}}), "serial-transfer");
        QCOMPARE(backend.size(), 1);
        const auto event = backend.first().at(0).value<BackendEvent>();
        QCOMPARE(backendEventKind(event), QString("call"));
        const auto* transfer = std::get_if<BackendCall>(&event); QVERIFY(transfer);
        QVERIFY(std::holds_alternative<QuerySerialFileTransferRequest>(std::get<SerialFileTransferRequest>(transfer->request)));
    }
    void retiredFileAuthorizationDirectoryNeverReachesBackend() {
        WireSession wire; ready(wire); QSignalSpy backend(&wire, &WireSession::backendEvent);
        QSignalSpy packets(&wire, &WireSession::packet);
        wire.receiveMessage(presentedRpc({{"jsonrpc", "2.0"}, {"id", 2}, {"method", "tools/call"},
            {"params", QJsonObject{{"name", "novaterm_list_serial_file_targets"}, {"arguments", QJsonObject{}}}}}), "serial-targets");
        QVERIFY(backend.isEmpty()); QCOMPARE(packets.size(), 1);
        QCOMPARE(QJsonDocument::fromJson(packets.first().at(1).toByteArray()).object().value("error").toObject().value("code").toInt(), -32602);
    }
    void bothHandshakesUseTheSameAgentInstructions() {
        WireSession legacy; QSignalSpy legacyPackets(&legacy, &WireSession::packet);
        legacy.receiveMessage(presentedRpc(initialize()), "init");
        const auto a = QJsonDocument::fromJson(legacyPackets.last()[1].toByteArray()).object()
            .value("result").toObject().value("instructions").toString();
        WireSession modern; QSignalSpy modernPackets(&modern, &WireSession::packet);
        modern.receiveMessage(presentedRpc({{"jsonrpc", "2.0"}, {"id", 1}, {"method", "server/discover"},
            {"params", QJsonObject{{"_meta", QJsonObject{{"io.modelcontextprotocol/protocolVersion", "2026-07-28"},
                {"io.modelcontextprotocol/clientCapabilities", QJsonObject{}}}}}}}), "discover");
        const auto b = QJsonDocument::fromJson(modernPackets.last()[1].toByteArray()).object()
            .value("result").toObject().value("instructions").toString();
        QCOMPARE(a, agentInstructions()); QCOMPARE(b, a);
        QVERIFY(a.contains("permissions.relaxedPermissions=true"));
        QVERIFY(a.contains("MUST set relaxedAdmission=true"));
        QVERIFY(a.contains("no per-command confirmation"));
        QVERIFY(a.contains("UART idle completion is unverified"));
        QVERIFY(a.contains("source=log")); QVERIFY(a.contains("Never rerun uncertain"));
        QVERIFY(a.contains("novaterm_wait_text")); QVERIFY(a.contains("novaterm_start_task"));
        QVERIFY(a.contains("novaterm_query_task")); QVERIFY(a.contains("novaterm_stop_task"));
        QVERIFY(a.contains("after human takeover"));
    }
    void historyCallsPreserveTypedRequest() {
        WireSession wire; ready(wire); QSignalSpy backend(&wire, &WireSession::backendEvent);
        wire.receiveMessage(presentedRpc({{"jsonrpc", "2.0"}, {"id", 2}, {"method", "tools/call"},
            {"params", QJsonObject{{"name", "novaterm_list_captures"}, {"arguments", QJsonObject{}}}}}), "history");
        QCOMPARE(backend.size(), 1); const auto event = backend.first().at(0).value<BackendEvent>();
        const auto* history = std::get_if<BackendCall>(&event); QVERIFY(history);
        QVERIFY(std::holds_alternative<ListCapturesRequest>(std::get<HistoryToolRequest>(history->request)));
    }
    void historyResponsesWithoutRequestStateDoNotBecomeConfirmation() {
        WireSession wire; wire.setBackendAvailable(true); QSignalSpy backend(&wire, &WireSession::backendEvent);
        wire.receiveMessage(presentedRpc({{"jsonrpc", "2.0"}, {"id", 2}, {"method", "tools/call"},
            {"params", QJsonObject{{"name", "novaterm_list_captures"}, {"arguments", QJsonObject{}},
                {"inputResponses", QJsonObject{{"confirmed", true}}},
                {"_meta", QJsonObject{{"io.modelcontextprotocol/protocolVersion", "2026-07-28"},
                    {"io.modelcontextprotocol/clientCapabilities", QJsonObject{}}}}}}}));
        QCOMPARE(backend.size(), 1); const auto event = backend.first().at(0).value<BackendEvent>();
        const auto* history = std::get_if<BackendCall>(&event); QVERIFY(history);
        QVERIFY(std::holds_alternative<HistoryToolRequest>(history->request));
    }
    void retiredConfirmationOutputCannotPromptClient_data() {
        QTest::addColumn<bool>("modern");
        QTest::newRow("2025") << false;
        QTest::newRow("2026") << true;
    }
    void retiredConfirmationOutputCannotPromptClient() {
        QFETCH(bool, modern);
        WireSession wire;
        auto init = initialize();
        auto params = init.value("params").toObject();
        params.insert("capabilities", QJsonObject{{"elicitation", QJsonObject{{"form", QJsonObject{}}}}});
        init.insert("params", params);
        wire.receiveMessage(presentedRpc(init));
        wire.receiveMessage(presentedRpc({{"jsonrpc", "2.0"}, {"method", "notifications/initialized"}}));
        wire.setBackendAvailable(true);
        QSignalSpy backend(&wire, &WireSession::backendEvent);
        QSignalSpy packets(&wire, &WireSession::packet);
        auto request = call(2);
        if (modern) {
            auto arguments = request.value("params").toObject();
            arguments.insert("_meta", QJsonObject{{"io.modelcontextprotocol/protocolVersion", "2026-07-28"},
                {"io.modelcontextprotocol/clientCapabilities", QJsonObject{}}});
            request.insert("params", arguments);
        }
        wire.receiveMessage(presentedRpc(request), "original");
        QCOMPARE(backend.size(), 1);
        const auto id = backendId(backend, 0);
        wire.receiveBackend({{"op", "elicitation"}, {"id", id}, {"message", "Retired confirmation"}});
        QVERIFY(packets.isEmpty());
        wire.receiveBackend({{"op", "input_required"}, {"id", id}, {"requestState", "retired-state"}});
        QVERIFY(packets.isEmpty());
        wire.receiveMessage(presentedRpc({{"jsonrpc", "2.0"}, {"id", "nt-elicit-retired"},
            {"result", QJsonObject{{"action", "accept"}, {"content", QJsonObject{{"confirmed", true}}}}}}));
        QCOMPARE(backend.size(), 1);
        wire.receiveBackend({{"op", "result"}, {"id", id}, {"payload", success({})}});
        QCOMPARE(packets.size(), 1);
        QVERIFY(!wire.hasPendingCalls());
    }
    void duplicateActiveRpcIdKeepsOriginalCall()
    {
        WireSession wire;
        ready(wire);
        QSignalSpy backend(&wire, &WireSession::backendEvent);
        QSignalSpy packets(&wire, &WireSession::packet);
        wire.receiveMessage(presentedRpc(call(7)), "original");
        wire.receiveMessage(presentedRpc(call(7)), "duplicate");
        QCOMPARE(backend.size(), 1);
        QCOMPARE(packets.size(), 1);
        QCOMPARE(packets.first().at(0).toString(), QStringLiteral("duplicate"));
        const auto rejected = QJsonDocument::fromJson(packets.first().at(1).toByteArray()).object();
        QCOMPARE(rejected.value("error").toObject().value("code").toInt(), -32600);
        QVERIFY(wire.hasPendingCalls());
        wire.receiveBackend({{"op", "result"}, {"id", backendId(backend, 0)}, {"payload", success({})}});
        QCOMPARE(packets.size(), 2);
        QCOMPARE(packets.last().at(0).toString(), QStringLiteral("original"));
        QVERIFY(!wire.hasPendingCalls());
    }
    void waitingTerminalCallsKeepTheirObservationBudget_data()
    {
        QTest::addColumn<QString>("tool");
        QTest::addColumn<QJsonObject>("extra");
        QTest::addColumn<qint64>("expiry");
        QTest::newRow("compact-read") << QString("novaterm_read_context")
            << QJsonObject{{"responseMode", "compact"}, {"waitMs", 30000}} << qint64(35001);
        QTest::newRow("waiting-legacy-read") << QString("novaterm_read_context")
            << QJsonObject{{"waitMs", 30000}} << qint64(35001);
        QTest::newRow("command") << QString("novaterm_interact_terminal")
            << QJsonObject{{"actions", QJsonArray{QJsonObject{{"type", "command"}, {"command", "pwd"}}}}}
            << qint64(35001);
        QTest::newRow("key") << QString("novaterm_interact_terminal")
            << QJsonObject{{"actions", QJsonArray{QJsonObject{{"type", "key"}, {"key", "Enter"}}}}}
            << qint64(6001);
        QTest::newRow("elevation") << QString("novaterm_request_elevation")
            << QJsonObject{{"method", "sudo"}, {"mode", "command"}, {"command", "pwd"}}
            << qint64(35001);
    }
    void waitingTerminalCallsKeepTheirObservationBudget()
    {
        QFETCH(QString, tool);
        QFETCH(QJsonObject, extra);
        QFETCH(qint64, expiry);
        qint64 elapsed = 0;
        WireSession wire({}, nullptr, [&elapsed] { return elapsed; });
        ready(wire);
        QSignalSpy backend(&wire, &WireSession::backendEvent);
        QSignalSpy packets(&wire, &WireSession::packet);
        QJsonObject arguments{{"sessionId", "11111111-1111-1111-1111-111111111111"}, {"epoch", "epoch"}};
        if (tool != "novaterm_read_context") {
            arguments.insert("inputToken", "input-token");
            arguments.insert("operationId", "22222222-2222-2222-2222-222222222222");
        }
        for (auto it = extra.begin(); it != extra.end(); ++it) arguments.insert(it.key(), it.value());
        wire.receiveMessage(presentedRpc({{"jsonrpc", "2.0"}, {"id", 2}, {"method", "tools/call"},
            {"params", QJsonObject{{"name", tool}, {"arguments", arguments}}}}));
        QCOMPARE(backend.size(), 1);
        elapsed = 2500;
        QTest::qWait(150);
        QVERIFY(wire.hasPendingCalls());
        QVERIFY(packets.isEmpty());
        elapsed = expiry;
        QTRY_VERIFY_WITH_TIMEOUT(!wire.hasPendingCalls(), 1000);
        QCOMPARE(backendOp(backend, backend.size() - 1), QString("cancel"));
        QCOMPARE(packets.size(), 1);
    }
    void terminalActionsAreStrictlyValidated()
    {
        const QJsonObject identity{{"sessionId", "11111111-1111-1111-1111-111111111111"},
            {"epoch", "epoch"}, {"inputToken", "token"},
            {"operationId", "22222222-2222-2222-2222-222222222222"}};
        const auto validate = [&](const QJsonArray& actions) {
            auto args = identity;
            args.insert("actions", actions);
            return validateBusinessArguments("novaterm_interact_terminal", args);
        };
        QVERIFY(validate({QJsonObject{{"type", "text"}, {"text", "hello"}},
            QJsonObject{{"type", "key"}, {"key", "c"}, {"modifiers", QJsonArray{"Ctrl"}}}}).isEmpty());
        QVERIFY(validate({QJsonObject{{"type", "paste"}, {"text", "one\ntwo\tthree\r"}}}).isEmpty());
        QVERIFY(validate({QJsonObject{{"type", "key"}, {"key", QString::fromUtf8("😀")}}}).isEmpty());
        QVERIFY(!validate({}).isEmpty());
        QVERIFY(!validate({QJsonObject{{"type", "text"}, {"text", "bad\ntext"}}}).isEmpty());
        QVERIFY(!validate({QJsonObject{{"type", "text"}, {"text", QString(QChar(127))}}}).isEmpty());
        QVERIFY(!validate({QJsonObject{{"type", "paste"}, {"text", QString(QChar::Null)}}}).isEmpty());
        QVERIFY(!validate({QJsonObject{{"type", "key"}, {"key", "Enter"}, {"text", "extra"}}}).isEmpty());
        QVERIFY(!validate({QJsonObject{{"type", "key"}, {"key", "ab"}}}).isEmpty());
        QVERIFY(!validate({QJsonObject{{"type", "key"}, {"key", "c"}, {"modifiers", QJsonArray{"Meta"}}}}).isEmpty());
        QVERIFY(!validate({QJsonObject{{"type", "line_ending"}, {"text", "extra"}}}).isEmpty());
        QVERIFY(!validate({QJsonObject{{"type", "release"}}, QJsonObject{{"type", "line_ending"}}}).isEmpty());
        QVERIFY(!validate({QJsonObject{{"type", "command"}, {"command", "pwd"}}, QJsonObject{{"type", "line_ending"}}}).isEmpty());
        QVERIFY(!validate({QJsonObject{{"type", "command"}, {"command", "one\ntwo"}}}).isEmpty());
        QVERIFY(!validate({QJsonObject{{"type", "text"}, {"text", QString(16385, QLatin1Char('a'))}}}).isEmpty());
        QVERIFY(!validate({QJsonObject{{"type", "text"}, {"text", QString(8193, QChar(0x4e00))}}}).isEmpty());
        QJsonArray tooMany;
        for (int i = 0; i < 65; ++i) tooMany.append(QJsonObject{{"type", "line_ending"}});
        QVERIFY(!validate(tooMany).isEmpty());
        auto badIdentity = identity;
        badIdentity.insert("operationId", "not-a-uuid");
        badIdentity.insert("actions", QJsonArray{QJsonObject{{"type", "release"}}});
        QVERIFY(!validateBusinessArguments("novaterm_interact_terminal", badIdentity).isEmpty());
        auto elevation = identity;
        elevation.insert("method", "sudo");
        elevation.insert("mode", "shell");
        QVERIFY(validateBusinessArguments("novaterm_request_elevation", elevation).isEmpty());
        elevation.insert("command", "pwd");
        QVERIFY(!validateBusinessArguments("novaterm_request_elevation", elevation).isEmpty());
        elevation.insert("mode", "command");
        QVERIFY(validateBusinessArguments("novaterm_request_elevation", elevation).isEmpty());
        elevation.remove("command");
        QVERIFY(!validateBusinessArguments("novaterm_request_elevation", elevation).isEmpty());
        QJsonObject read{{"sessionId", identity.value("sessionId")}, {"epoch", "epoch"},
            {"expandToken", "expand"}, {"sinceToken", "since"}};
        QVERIFY(!validateBusinessArguments("novaterm_read_context", read).isEmpty());
    }
    void terminalSchemasDescribeStrictActionsAndCompactObservations()
    {
        QJsonObject interact, read, sessions;
        for (const auto& entry : ToolCodec::catalog()) {
            const auto tool = entry.toObject();
            if (tool.value("name") == "novaterm_interact_terminal") interact = tool;
            if (tool.value("name") == "novaterm_read_context") read = tool;
            if (tool.value("name") == "novaterm_list_sessions") sessions = tool;
        }
        QVERIFY(!interact.isEmpty());
        const auto actions = interact.value("inputSchema").toObject().value("properties").toObject()
            .value("actions").toObject();
        QCOMPARE(actions.value("maxItems").toInt(), 64);
        const auto variants = actions.value("items").toObject().value("oneOf").toArray();
        QCOMPARE(variants.size(), 6);
        for (const auto& variant : variants)
            QCOMPARE(variant.toObject().value("additionalProperties"), QJsonValue(false));
        const auto readData = read.value("outputSchema").toObject().value("properties").toObject()
            .value("data").toObject();
        const auto sources = readData.value("anyOf").toArray(); QCOMPARE(sources.size(), 2);
        const auto observation = sources.first().toObject();
        QVERIFY(observation.value("additionalProperties").toBool());
        QVERIFY(!observation.value("required").toArray().contains("viewport"));
        QVERIFY(observation.value("properties").toObject().contains("inputToken"));
        const auto log = sources.last().toObject();
        QCOMPARE(log.value("additionalProperties"), QJsonValue(false));
        QVERIFY(log.value("required").toArray().contains("fragments"));
        QVERIFY(log.value("required").toArray().contains("earliestToken"));
        const auto sessionItem = sessions.value("outputSchema").toObject().value("properties").toObject()
            .value("data").toObject().value("properties").toObject().value("sessions").toObject()
            .value("items").toObject();
        QVERIFY(sessionItem.value("properties").toObject().contains("permissions"));
    }
    void releaseDoesNotWaitForObservation()
    {
        qint64 elapsed = 0;
        WireSession wire({}, nullptr, [&elapsed] { return elapsed; });
        ready(wire);
        QSignalSpy backend(&wire, &WireSession::backendEvent);
        const QJsonObject arguments{{"sessionId", "11111111-1111-1111-1111-111111111111"},
            {"epoch", "epoch"}, {"inputToken", "token"}, {"waitMs", 30000},
            {"operationId", "22222222-2222-2222-2222-222222222222"},
            {"actions", QJsonArray{QJsonObject{{"type", "release"}}}}};
        wire.receiveMessage(presentedRpc({{"jsonrpc", "2.0"}, {"id", 2}, {"method", "tools/call"},
            {"params", QJsonObject{{"name", "novaterm_interact_terminal"}, {"arguments", arguments}}}}));
        QCOMPARE(backend.size(), 1);
        elapsed = 2001;
        QTRY_VERIFY_WITH_TIMEOUT(!wire.hasPendingCalls(), 1000);
    }


    void packetCarriesEncodedJsonAndErrorMetadata()
    {
        WireSession wire;
        QSignalSpy packets(&wire, &WireSession::packet);
        wire.receiveMessage(presentedRpc({{"jsonrpc", "1.0"}, {"id", 9}, {"method", "ping"}}), "invalid-message");
        QCOMPARE(packets.size(), 1);
        const auto packet = packets.first();
        QCOMPARE(packet.at(1).userType(), int(QMetaType::QByteArray));
        const auto bytes = packet.at(1).toByteArray();
        QVERIFY(QJsonDocument::fromJson(bytes).isObject());
        QCOMPARE(packet.at(0).toString(), QString("invalid-message"));
        QCOMPARE(packet.at(3).toInt(), -32600);
        QVERIFY(packet.at(2).toBool());
    }

    void oversizedRequestsAreRejectedBeforeDispatch()
    {
        WireSession wire;
        ready(wire);
        QSignalSpy backend(&wire, &WireSession::backendEvent);
        QSignalSpy packets(&wire, &WireSession::packet);
        wire.receiveBytes(QByteArray(MaxRequestBytes + 1, 'x'), "too-large-bytes");
        QCOMPARE(packets.size(), 1);
        QCOMPARE(packets.last().at(0).toString(), QString("too-large-bytes"));
        QCOMPARE(packets.last().at(3).toInt(), -32600);
        wire.receiveMessage(presentedRpc({{"jsonrpc", "2.0"}, {"id", 23}, {"method", "ping"},
            {"params", QJsonObject{{"padding", QString(MaxRequestBytes, QLatin1Char('x'))}}}}),
            "too-large-object");
        QCOMPARE(packets.size(), 2);
        QCOMPARE(packets.last().at(0).toString(), QString("too-large-object"));
        QCOMPARE(packets.last().at(3).toInt(), -32600);
        QVERIFY(backend.isEmpty());
    }
    void encodedResultPreservesUnicodeAndOutputLimit()
    {
        WireSession wire;
        ready(wire);
        QSignalSpy backend(&wire, &WireSession::backendEvent);
        QSignalSpy packets(&wire, &WireSession::packet);
        const QString text = QString::fromUtf8("中文\r\n引号\"与反斜线\\");
        wire.receiveMessage(presentedRpc(call(20)), "unicode");
        wire.receiveBackend({{"op", "result"}, {"id", backendId(backend, backend.size() - 1)},
            {"payload", success({{"text", text}})}});
        const auto bytes = packets.last().at(1).toByteArray();
        QVERIFY(!bytes.contains('\n') && !bytes.contains('\r'));
        QCOMPARE(QJsonDocument::fromJson(bytes).object().value("result").toObject()
            .value("structuredContent").toObject().value("data").toObject().value("text").toString(), text);
        QCOMPARE(packets.last().at(3).toInt(), 0);
        wire.receiveMessage(presentedRpc(call(21)), "oversized");
        wire.receiveBackend({{"op", "result"}, {"id", backendId(backend, backend.size() - 1)},
            {"payload", success({{"text", QString(MaxFrameBytes, QLatin1Char('x'))}})}});
        const auto bounded = packets.last().at(1).toByteArray();
        QVERIFY(bounded.size() <= MaxFrameBytes);
        QCOMPARE(QJsonDocument::fromJson(bounded).object().value("result").toObject()
            .value("structuredContent").toObject().value("error").toObject().value("code").toString(),
            QString("RESPONSE_TOO_LARGE"));
    }
    void benchmarkLargeToolResult()
    {
        WireSession wire;
        ready(wire);
        const auto payload = success({{"text", QString(256 * 1024, QLatin1Char('x'))}});
        QObject::connect(&wire, &WireSession::backendEvent, &wire,
            [&wire, payload](const BackendEvent& event) {
                if (const auto* call = std::get_if<BackendCall>(&event))
                    wire.receiveBackend({{"op", "result"}, {"id", call->id},
                        {"payload", payload}});
            });
        int count = 0;
        QObject::connect(&wire, &WireSession::packet, &wire,
            [&count](const QString&, const QByteArray&, bool, int) { ++count; });
        int id = 100;
        QBENCHMARK {
            wire.receiveMessage(presentedRpc(call(++id)), "large-response");
        }
        QVERIFY(count > 0);
    }
    void initializationAndCatalog()
    {
        WireSession wire;
        QSignalSpy packets(&wire, &WireSession::packet);
        wire.receiveMessage(presentedRpc(initialize()), "http-initialize");
        QCOMPARE(packets.size(), 1);
        QCOMPARE(packets.first().at(0).toString(), QStringLiteral("http-initialize"));
        QCOMPARE(QJsonDocument::fromJson(packets.first().at(1).toByteArray()).object().value("result").toObject()
            .value("protocolVersion").toString(), QString::fromLatin1(ProtocolVersion));
        QVERIFY(!wire.initialized());
        wire.receiveMessage(presentedRpc({{"jsonrpc", "2.0"}, {"method", "notifications/initialized"}}));
        QVERIFY(wire.initialized());
        wire.receiveMessage(presentedRpc({{"jsonrpc", "2.0"}, {"id", 2}, {"method", "tools/list"}}), "catalog");
        const auto catalog = QJsonDocument::fromJson(packets.last().at(1).toByteArray()).object()
            .value("result").toObject();
        QCOMPARE(catalog.value("tools").toArray().size(), 20);
        // 2025-11-25 的列表结果没有缓存提示字段，只在 2026-07-28 请求上补齐。
        QVERIFY(!catalog.contains("ttlMs"));
        QVERIFY(!catalog.contains("cacheScope"));
    }
    void modernCatalogCarriesCacheHints()
    {
        WireSession wire;
        wire.setBackendAvailable(true);
        QSignalSpy packets(&wire, &WireSession::packet);
        const QJsonObject meta{{"io.modelcontextprotocol/protocolVersion", "2026-07-28"},
            {"io.modelcontextprotocol/clientCapabilities", QJsonObject{}}};
        wire.receiveMessage(presentedRpc({{"jsonrpc", "2.0"}, {"id", 2},
            {"method", "tools/list"}, {"params", QJsonObject{{"_meta", meta}}}}), "modern-catalog");
        QCOMPARE(packets.size(), 1);
        const auto result = QJsonDocument::fromJson(packets.first().at(1).toByteArray()).object()
            .value("result").toObject();
        QCOMPARE(result.value("resultType").toString(), QString("complete"));
        // 2026-07-28 的 CacheableResult 必填字段；严格客户端缺一个就判定响应非法。
        QCOMPARE(result.value("ttlMs").toInt(-1), 0);
        QCOMPARE(result.value("cacheScope").toString(), QString("private"));
        QCOMPARE(result.value("tools").toArray().size(), 20);
    }
    void asynchronousResultKeepsExchangeRoute()
    {
        WireSession wire("unique-prefix-");
        ready(wire);
        QSignalSpy backend(&wire, &WireSession::backendEvent);
        QSignalSpy packets(&wire, &WireSession::packet);
        wire.receiveMessage(presentedRpc(call(7)), "exchange-A");
        QCOMPARE(backend.size(), 1);
        const auto privateId = backendId(backend, 0);
        QVERIFY(privateId.startsWith("unique-prefix-"));
        QVERIFY(wire.hasPendingCalls());
        wire.receiveBackend({{"op", "result"}, {"id", privateId},
            {"payload", success({{"value", "ok"}})}});
        QCOMPARE(packets.size(), 1);
        QCOMPARE(packets.first().at(0).toString(), QStringLiteral("exchange-A"));
        QCOMPARE(QJsonDocument::fromJson(packets.first().at(1).toByteArray()).object().value("id"), QJsonValue(7));
        QVERIFY(packets.first().at(2).toBool());
        QVERIFY(!wire.hasPendingCalls());
    }
    void cancelledCallNeverProducesNormalResult()
    {
        WireSession wire;
        ready(wire);
        QSignalSpy backend(&wire, &WireSession::backendEvent);
        QSignalSpy packets(&wire, &WireSession::packet);
        QSignalSpy completed(&wire, &WireSession::completed);
        wire.receiveMessage(presentedRpc(call(8)), "cancelled-exchange");
        QCOMPARE(backend.size(), 1);
        const auto id = backendId(backend, 0);
        wire.receiveMessage(presentedRpc({{"jsonrpc", "2.0"}, {"method", "notifications/cancelled"},
            {"params", QJsonObject{{"requestId", 8}}}}));
        QCOMPARE(backendOp(backend, backend.size() - 1), QStringLiteral("cancel"));
        QCOMPARE(completed.size(), 1);
        QCOMPARE(completed.first().at(0).toString(), QStringLiteral("cancelled-exchange"));
        wire.receiveBackend({{"op", "result"}, {"id", id}, {"payload", success({})}});
        QVERIFY(packets.isEmpty());
    }
    void modernDiscoverDoesNotRequireInitialization()
    {
        WireSession wire;
        QSignalSpy packets(&wire, &WireSession::packet);
        wire.receiveMessage(presentedRpc({{"jsonrpc", "2.0"}, {"id", 9}, {"method", "server/discover"},
            {"params", QJsonObject{{"_meta", QJsonObject{
                {"io.modelcontextprotocol/protocolVersion", "2026-07-28"},
                {"io.modelcontextprotocol/clientCapabilities", QJsonObject{}}}}}}}), "modern");
        QCOMPARE(packets.size(), 1);
        QCOMPARE(QJsonDocument::fromJson(packets.first().at(1).toByteArray()).object().value("result").toObject()
            .value("resultType").toString(), QStringLiteral("complete"));
    }
    void invalidJsonKeepsItsHttpRoute()
    {
        WireSession wire;
        QSignalSpy packets(&wire, &WireSession::packet);
        wire.receiveBytes("{", "malformed");
        QCOMPARE(packets.size(), 1);
        QCOMPARE(packets.first().at(0).toString(), QStringLiteral("malformed"));
        QCOMPARE(QJsonDocument::fromJson(packets.first().at(1).toByteArray()).object().value("error").toObject().value("code").toInt(), -32700);
    }
};
QTEST_GUILESS_MAIN(WireSessionTests)
#include "WireSessionTests.moc"
