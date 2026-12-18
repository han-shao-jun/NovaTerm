/** @file McpTests.cpp
 *  @brief MCP 协议、授权、跨客户端摘要及受限命令的离线端到端检查。
 */
#include "mcp/McpService.h"
#include "mcp/SerialFileTransfers.h"
#include "transport/SerialTransport.h"
#include <QComboBox>
#include <QLineEdit>
#include <QLabel>
#include <QPlainTextEdit>
#include <QCheckBox>
#include <QTreeWidget>
#include "mcp/HistoryCapabilityAdapter.h"
#include "recording/HistoryService.h"
#include "mcp/TerminalClearAdapter.h"
#include "mcp/LogReadAdapter.h"
#include "mcp/McpProtocol.h"
#include "mcp/protocol/ToolCodec.h"
#include "renderer/TerminalRenderer.h"
#include "session/SftpSession.h"
#include "session/SessionInputArbiter.h"
#include "session/SessionTerminalController.h"
#include "session/ShellIntegration.h"
#include "transport/SshTransport.h"
#include "ui/widgets/McpSettingsDialog.h"
#include "TestGrantSupport.h"
#include "PresentationTestSupport.h"
#include "ElaApplication.h"
#include "ElaCheckBox.h"
#include "ElaComboBox.h"
#include "ElaTreeWidget.h"
#include "ElaTheme.h"
#include <QApplication>
#include <QClipboard>
#include <QFontDatabase>
#include <QCryptographicHash>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QJsonArray>
#include <QJsonDocument>
#include <QKeyEvent>
#include <QLockFile>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPersistentModelIndex>
#include <QAbstractItemDelegate>
#include <QMouseEvent>
#include <QStyleOptionViewItem>
#include <QSet>
#include <QPushButton>
#include <QSignalSpy>
#include <QSignalBlocker>
#include <QScopeGuard>
#include <QFile>
#include <QFileDialog>
#include <QMutexLocker>
#include <QDir>
#include <QTextStream>
#include <QSysInfo>
#include <QTimer>
#include <QTemporaryDir>
#include <QTcpServer>
#include <QTest>
#include <QWindow>

#include <algorithm>
#include <chrono>
#include <utility>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <aclapi.h>
#endif

using namespace NovaTerm::Mcp;

namespace {
/** @brief 权限列下标统一按具名列取，避免新增列后测试静默错位。 */
inline int permissionColumn(NovaTerm::Ui::SessionPermissionModel::Column value)
{
    return NovaTerm::Ui::SessionPermissionModel::index(value);
}
using UiColumn = NovaTerm::Ui::SessionPermissionModel::Column;
}
class SerialTransportIoTestAccess {
public:
    static void connected(SerialTransport& transport)
    {
        const auto generation = transport._state->requestOpen();
        transport._state->opened(generation);
        transport._connected = true;
    }
    static void changeConfig(SerialTransport& transport) { transport._config.baudRate = 9600; }
    static void closePending(SerialTransport& transport) { transport._state->requestClose(); }
    static void ioClosed(SerialTransport& transport) { transport._state->closed(transport._state->snapshot().generation); }
    static void sevenDataBits(SerialTransport& transport) { transport._config.dataBits = QSerialPort::Data7; }
};
class SshTransportTestAccess
{
public:
    static void knownHosts(SshTransport& transport, const QString& path)
    {
        transport._state->knownHostsPath = path;
        transport._state->processUserConfiguration = false;
    }
    static void connected(SshTransport& transport)
    {
        transport._state->connected = true;
        transport._state->serverHostKeyFingerprint = QString(64, QLatin1Char('a'));
    }
    static int queued(SshTransport& transport) { return int(transport._state->commandQueue.size()); }
    static void clearHostKey(SshTransport& transport) { transport._state->serverHostKeyFingerprint.clear(); }
};

class LocalFake final : public ITransport
{
public:
    bool connectToHost() override { online = true; emit connected(); return true; }
    void disconnect() override { if (online) { online = false; emit disconnected(); } }
    void write(const QByteArray& bytes) override { written += bytes; }
    void resizeTerminal(int, int) override {}
    bool isConnected() const override { return online; }
    QString errorString() const override { return {}; }
    bool setReadPaused(bool paused) override {
        if (!pauseSupported) return false;
        readPaused = paused; return true;
    }
    TransportCapabilities capabilities() const override {
        auto result = reconnectable ? TransportCapabilities{TransportCapability::Reconnect} : TransportCapabilities{};
        if (pauseSupported) result |= TransportCapability::PauseReads;
        return result;
    }
    bool online{false}, reconnectable{false}, pauseSupported{false}, readPaused{false};
    QByteArray written;
};

class Host
{
public:
    explicit Host(int networkCount = 1)
    {
        for (int i = 0; i < networkCount; ++i)
            _networks.append(new QNetworkAccessManager(&_networkOwner));
    }
    ~Host()
    {
        const auto pending = _replies;
        for (auto* reply : pending) {
            QObject::disconnect(reply, nullptr, reply->manager(), nullptr);
            reply->abort();
        }
        if (_session.isEmpty()) return;
        QNetworkRequest request{_endpoint};
        request.setTransferTimeout(std::chrono::seconds(1));
        request.setRawHeader("Authorization", "Bearer " + _token);
        request.setRawHeader("Mcp-Session-Id", _session);
        request.setRawHeader("MCP-Protocol-Version", _protocolVersion.toUtf8());
        auto* reply = _networks.front()->deleteResource(request);
        QElapsedTimer deadline;
        deadline.start();
        while (!reply->isFinished() && deadline.elapsed() < 1000) QTest::qWait(1);
        if (!reply->isFinished()) reply->abort();
        reply->deleteLater();
    }
    bool start(const QString& runtime, const QByteArray& token,
               const QString& instance = {}, bool humanForm = false,
               const QString& protocolVersion = ProtocolVersion)
    {
        _protocolVersion = protocolVersion;
        _humanForm = humanForm;
        _token = token;
        QStringList endpoints;
        QElapsedTimer discovery;
        discovery.start();
        // HTTP 监听与 manifest 发布是异步的；明确选择实例时有界等待发布。
        // 多个候选立即失败，由测试调用方显式选择，不能默认挑选其中一个。
        for (;;) {
            endpoints.clear();
            for (const auto& file : QDir(runtime).entryList({"*.json"}, QDir::Files)) {
                const auto manifest = readJson(QDir(runtime).filePath(file), 8192);
                if (!manifest || manifest->value("transport") != "streamable-http") continue;
                if (!instance.isEmpty() && manifest->value("instanceId").toString() != instance) continue;
                endpoints.append(manifest->value("endpoint").toString());
            }
            if (!endpoints.isEmpty() || discovery.elapsed() >= 3000) break;
            QTest::qWait(5);
        }
        if (endpoints.size() != 1) {
            selectionError = endpoints.isEmpty() ? "APP_NOT_RUNNING" : "INSTANCE_SELECTION_REQUIRED";
            return false;
        }
        _endpoint = QUrl(endpoints.first());
        if (!_endpoint.isValid() || _endpoint.scheme() != "http") return false;
        if (protocolVersion == QStringLiteral("2026-07-28")) {
            send({{"jsonrpc", "2.0"}, {"id", 1}, {"method", "server/discover"},
                {"params", QJsonObject{{"_meta", requestMeta()}}}});
            const auto response = next();
            if (!response.value("result").toObject().value("supportedVersions")
                    .toArray().contains(protocolVersion)) return false;
        } else {
            send({{"jsonrpc", "2.0"}, {"id", 1}, {"method", "initialize"},
                {"params", QJsonObject{{"protocolVersion", protocolVersion},
                    {"capabilities", humanForm
                        ? QJsonObject{{"elicitation", QJsonObject{{"form", QJsonObject{}}}}}
                        : QJsonObject{}},
                    {"clientInfo", QJsonObject{{"name", "NovaTerm fixture"}, {"version", "1"}}}}}});
            const auto response = next();
            if (response.value("result").toObject().value("protocolVersion") != protocolVersion) return false;
            send({{"jsonrpc", "2.0"}, {"method", "notifications/initialized"}});
            QElapsedTimer notified;
            notified.start();
            while (hasPendingRequests() && notified.elapsed() < 3000) QTest::qWait(1);
            if (hasPendingRequests() || lastHttpStatus != 202) return false;
        }
        return true;
    }
    QJsonObject requestMeta() const
    {
        return {{"io.modelcontextprotocol/protocolVersion", _protocolVersion},
            {"io.modelcontextprotocol/clientInfo", QJsonObject{{"name", "NovaTerm fixture"}, {"version", "1"}}},
            {"io.modelcontextprotocol/clientCapabilities", _humanForm
                ? QJsonObject{{"elicitation", QJsonObject{{"form", QJsonObject{}}}}}
                : QJsonObject{}}};
    }
    void setHumanForm(bool supported) { _humanForm = supported; }
    void send(QJsonObject message)
    {
        message = TestSupport::presentedRpc(std::move(message));
        if (_protocolVersion == QStringLiteral("2026-07-28")
            && message.contains("method")) {
            auto params = message.value("params").toObject();
            if (!params.contains("_meta")) params.insert("_meta", requestMeta());
            message.insert("params", params);
        }
        QNetworkRequest request{_endpoint};
        // 覆盖确认、脚本上传及执行三个独立预算，再留少量网络收尾时间。
        request.setTransferTimeout(std::chrono::seconds(220));
        request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
        request.setRawHeader("Accept", "application/json, text/event-stream");
        request.setRawHeader("Authorization", "Bearer " + _token);
        if (!_session.isEmpty()) request.setRawHeader("Mcp-Session-Id", _session);
        if (message.value("method") != "initialize") {
            const auto version = message.value("params").toObject().value("_meta").toObject()
                .value("io.modelcontextprotocol/protocolVersion").toString(_protocolVersion);
            request.setRawHeader("MCP-Protocol-Version", version.toUtf8());
        }
        if (_protocolVersion == QStringLiteral("2026-07-28")) {
            request.setRawHeader("Mcp-Method", message.value("method").toString().toUtf8());
            if (message.value("method") == "tools/call")
                request.setRawHeader("Mcp-Name", message.value("params").toObject().value("name").toString().toUtf8());
        }
        auto* network = _networks.at(_nextNetwork);
        _nextNetwork = (_nextNetwork + 1) % _networks.size();
        auto* reply = network->post(request, QJsonDocument(message).toJson(QJsonDocument::Compact));
        _replies.insert(reply);
        auto buffer = std::make_shared<QByteArray>();
        const auto collect = [this, reply, buffer] {
            const bool transferFailed = reply->error() != QNetworkReply::NoError
                && reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() < 400;
            if (transferFailed) {
                transportError = reply->errorString();
                buffer->clear();
                if (reply->isOpen()) static_cast<void>(reply->readAll());
                return;
            }
            if (reply->isOpen()) buffer->append(reply->readAll());
            if (!reply->rawHeader("Content-Type").startsWith("text/event-stream")) return;
            for (;;) {
                const auto end = buffer->indexOf('\n');
                if (end < 0) break;
                const auto line = buffer->left(end).trimmed();
                buffer->remove(0, end + 1);
                if (!line.startsWith("data:")) continue;
                const auto object = QJsonDocument::fromJson(line.mid(5).trimmed()).object();
                if (!object.isEmpty()) _messages.append(object);
            }
        };
        QObject::connect(reply, &QNetworkReply::readyRead, network, collect);
        QObject::connect(reply, &QNetworkReply::finished, network, [this, reply, buffer, collect] {
            collect();
            lastHttpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            if (reply->hasRawHeader("Mcp-Session-Id")) _session = reply->rawHeader("Mcp-Session-Id");
            if (!reply->rawHeader("Content-Type").startsWith("text/event-stream")) {
                const auto object = QJsonDocument::fromJson(*buffer).object();
                if (!object.isEmpty()) _messages.append(object);
            }
            if (reply->error() != QNetworkReply::NoError) transportError = reply->errorString();
            _replies.remove(reply);
            reply->deleteLater();
        });
    }
    int begin(const QString& name, const QJsonObject& arguments)
    {
        const int id = ++counter;
        send({{"jsonrpc", "2.0"}, {"id", id}, {"method", "tools/call"},
            {"params", QJsonObject{{"name", name}, {"arguments", arguments}}}});
        return id;
    }
    QJsonObject next(int timeout = 5000)
    {
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < timeout) {
            QCoreApplication::processEvents();
            if (!_messages.isEmpty()) return _messages.takeFirst();
            if (_replies.isEmpty()) return {};
            QTest::qWait(1);
        }
        return {};
    }
    QJsonObject call(const QString& name, const QJsonObject& arguments = {})
    {
        begin(name, arguments);
        return next().value("result").toObject().value("structuredContent").toObject();
    }
    bool hasPendingRequests() const { return !_replies.isEmpty(); }
    void cancelPendingRequests() { const auto replies = _replies; for (auto* reply : replies) reply->abort(); }
    QString selectionError, transportError;
    int lastHttpStatus{0};
    int counter{1};
    QString _protocolVersion{QString::fromLatin1(ProtocolVersion)};
    bool _humanForm{false};
private:
    QObject _networkOwner;
    QList<QNetworkAccessManager*> _networks;
    qsizetype _nextNetwork{0};
    QSet<QNetworkReply*> _replies;
    QList<QJsonObject> _messages;
    QUrl _endpoint;
    QByteArray _token, _session;
};

struct Fixture
{
    // 显式工作区模板，隔离 AppContainer 默认临时路径；私有权限断言保持。
    QTemporaryDir root{QDir::currentPath() + "/novaterm-mcp-fixture-XXXXXX"};
    TerminalCore core{80, 24};
    LocalFake local;
    std::unique_ptr<SshTransport> ssh;
    std::unique_ptr<SerialTransport> serial;
    TerminalSession session{&core};
    Service service{root.path() + "/state", root.path() + "/instances", std::make_unique<MemoryCredentialStore>()};
    QString client;
    explicit Fixture(bool createAccess = true, bool pauseSupported = false)
    {
        local.pauseSupported = pauseSupported;
        session.attach(&local, TerminalSession::Ownership::Borrowed, TransportKind::LocalShell);
        static_cast<void>(session.start());
        service.directory().add(&session);
        if (createAccess) client = service.access().ensureAccess();
    }
    void makeSsh(const QString& host = "fixture.invalid")
    {
        SshConfig config;
        config.host = host;
        config.username = "fixture";
        ssh = std::make_unique<SshTransport>(config);
        SshTransportTestAccess::connected(*ssh);
        session.attach(ssh.get(), TerminalSession::Ownership::Borrowed, TransportKind::Ssh);
        static_cast<void>(service.directory().entries());
        // This fixture intentionally models explicit local revocation after rebinding.
        if (service.access().enabled())
            static_cast<void>(NovaTerm::Mcp::TestSupport::setGrant(service.access(), client,
                service.directory().entries().first(), false));
    }
    void makeSerial(const QString& port = "COM-fixture-private")
    {
        SerialConfig config; config.portName = port;
        auto replacement = std::make_unique<SerialTransport>(config);
        SerialTransportIoTestAccess::connected(*replacement);
        session.attach(replacement.get(), TerminalSession::Ownership::Borrowed, TransportKind::Serial);
        serial = std::move(replacement);
        static_cast<void>(service.directory().entries());
        // This fixture intentionally models explicit local revocation after rebinding.
        if (service.access().enabled())
            static_cast<void>(NovaTerm::Mcp::TestSupport::setGrant(service.access(), client,
                service.directory().entries().first(), false));
    }
    bool makeIntegratedLocal()
    {
        session.close(CloseMode::Abort);
        if (!session.resetForReuse()) return false;
        RuntimeConfig runtime;
        runtime.transportKind = TransportKind::LocalShell;
        runtime.transport.insert(QStringLiteral("interactiveShellKind"), QStringLiteral("posix"));
        session.attach(&local, TerminalSession::Ownership::Borrowed, runtime);
        return session.start();
    }
    QJsonObject identity()
    {
        const auto entry = service.directory().entries().first();
        return {{"sessionId", entry.id}, {"epoch", entry.epoch}};
    }
    bool enable()
    {
        return !client.isEmpty() && enableWithoutSessionPermissions()
            && NovaTerm::Mcp::TestSupport::setGrant(service.access(), client,
                service.directory().entries().first(), true);
    }
    bool enableWithoutSessionPermissions()
    {
        return service.access().setEnabled(true)
            && NovaTerm::Mcp::TestSupport::setGrant(service.access(), client,
                service.directory().entries().first(), false);
    }
    /** @brief 只授予文件传输权限，用于验证传输独立于读取/输入授权。 */
    bool grantFileTransfer()
    {
        return !client.isEmpty() && NovaTerm::Mcp::TestSupport::setKind(service.access(), client,
            service.directory().entries().first(), PermissionKind::FileTransfer, true);
    }
    QByteArray token() { return service.access().exportToken().value_or(QByteArray{}); }
    QString runtime() { return root.path() + "/instances"; }
};

class McpTests final : public QObject
{
    Q_OBJECT
private slots:
    void historyPreferenceRestoresRelaxedPermissionOnReady()
    {
        bool saved = false;
        Fixture f;
        auto& access = f.service.access();
        access.setRelaxedPreferenceReader([&](ITransport* transport) {
            return transport == &f.local && saved;
        });
        connect(&access, &AccessStore::relaxedPreferenceChanged, &access,
                [&](ITransport* transport, bool enabled) {
            QCOMPARE(transport, static_cast<ITransport*>(&f.local));
            saved = enabled;
        });
        QVERIFY(access.setEnabled(true));
        const auto entry = [&] { return f.service.directory().entries().first(); };
        const auto selection = [&] { return access.grantSnapshot(ClientId{f.client}, entry()).selection; };
        QVERIFY(!selection().relaxedPermissions);
        QVERIFY(NovaTerm::Mcp::TestSupport::setKind(access, f.client, entry(),
            PermissionKind::RelaxedPermissions, true));
        QVERIFY(saved);
        QVERIFY(f.makeIntegratedLocal());
        QVERIFY(selection().fullTerminalInput);
        QVERIFY(selection().relaxedPermissions);
        QVERIFY(NovaTerm::Mcp::TestSupport::setKind(access, f.client, entry(),
            PermissionKind::FullTerminalInput, false));
        QVERIFY(!saved);
        QVERIFY(!access.initializeSessionDefaults(entry()));
        QVERIFY(!selection().fullTerminalInput);
        QVERIFY(f.makeIntegratedLocal());
        QVERIFY(!selection().relaxedPermissions);
    }

    void relaxedAdmissionUsesCurrentSessionPermission_data()
    {
        QTest::addColumn<QString>("version");
        QTest::addColumn<bool>("startTask");
        QTest::addColumn<bool>("textLine");
        QTest::addColumn<bool>("serial");
        for (const auto& version : {QString(ProtocolVersion), QString("2026-07-28")}) {
            QTest::newRow(qPrintable(version + "-interactive")) << version << false << false << false;
            QTest::newRow(qPrintable(version + "-task")) << version << true << false << false;
            QTest::newRow(qPrintable(version + "-interactive-text")) << version << false << true << false;
            QTest::newRow(qPrintable(version + "-task-text")) << version << true << true << false;
            QTest::newRow(qPrintable(version + "-serial-interactive")) << version << false << true << true;
            QTest::newRow(qPrintable(version + "-serial-task")) << version << true << true << true;
        }
    }
    void relaxedAdmissionUsesCurrentSessionPermission()
    {
        QFETCH(QString, version);
        QFETCH(bool, startTask);
        QFETCH(bool, textLine);
        QFETCH(bool, serial);
        Fixture f;
        if (serial) {
            f.session.close(CloseMode::Abort);
            QVERIFY(f.session.resetForReuse());
            f.session.attach(&f.local, TerminalSession::Ownership::Borrowed, TransportKind::Serial);
            QVERIFY(f.session.start());
        } else if (!textLine) {
            QVERIFY(f.makeIntegratedLocal());
        }
        QVERIFY(f.enable());
        QVERIFY(TestSupport::setTerminalGrant(f.service.access(), f.client,
            f.service.directory().entries().first(), true));
        Host host;
        QVERIFY(host.start(f.runtime(), f.token(), {}, false, version));
        if (textLine) {
            QVERIFY(!f.session.terminalController()->readyForCommand());
        } else {
            emit f.local.readyRead(QByteArrayLiteral("\x1b]633;NT;PROMPT;1;0\a"));
            QTRY_VERIFY(f.session.terminalController()->readyForCommand());
        }
        const auto tool = startTask ? "novaterm_start_task" : "novaterm_interact_terminal";
        auto args = f.identity();
        args.insert("operationId", newId());
        args.insert("actions", textLine
            ? QJsonArray{QJsonObject{{"type", "text"}, {"text", "pwd"}}, QJsonObject{{"type", "line_ending"}}}
            : QJsonArray{QJsonObject{{"type", "command"}, {"command", "pwd"}}});
        args.insert("relaxedAdmission", true);
        if (!startTask) args.insert("waitMs", 0);
        const auto grant = [&](bool enabled) {
            return TestSupport::setKind(f.service.access(), f.client,
                f.service.directory().entries().first(), PermissionKind::RelaxedPermissions, enabled);
        };
        auto rejected = host.call(tool, args);
        QCOMPARE(rejected.value("error").toObject().value("code").toString(), QString("PERMISSION_DENIED"));
        QVERIFY(f.local.written.isEmpty());

        QVERIFY(grant(true));
        const auto accepted = host.call(tool, args);
        QVERIFY2(accepted.value("ok").toBool(), qPrintable(QString::fromUtf8(QJsonDocument(accepted).toJson())));
        const auto written = QByteArray("pwd") + f.session.terminalController()->lineEnding();
        QTRY_COMPARE(f.local.written, written);

        QVERIFY(grant(false));
        args.insert("operationId", newId());
        rejected = host.call(tool, args);
        QCOMPARE(rejected.value("error").toObject().value("code").toString(), QString("PERMISSION_DENIED"));
        QCOMPARE(f.local.written, written);

        QVERIFY(grant(true));
        f.local.disconnect();
        QCOMPARE(f.session.state(), SessionState::Failed);
        QVERIFY(f.session.start());
        QVERIFY(TestSupport::setTerminalGrant(f.service.access(), f.client,
            f.service.directory().entries().first(), true));
        const auto reconnected = f.identity();
        QCOMPARE(reconnected.value("sessionId"), args.value("sessionId"));
        QVERIFY(reconnected.value("epoch") != args.value("epoch"));
        rejected = host.call(tool, args);
        QCOMPARE(rejected.value("error").toObject().value("code").toString(), QString("STALE_SESSION_EPOCH"));
        args.insert("epoch", reconnected.value("epoch"));
        rejected = host.call(tool, args);
        QCOMPARE(rejected.value("error").toObject().value("code").toString(), QString("PERMISSION_DENIED"));
        QCOMPARE(f.local.written, written);
    }
    void directInputQueueGuardsAndReplay_data() {
        QTest::addColumn<QString>("version"); QTest::addColumn<int>("change");
        for (const auto& version : {QString(ProtocolVersion), QString("2026-07-28")})
            for (int change = 0; change < 5; ++change)
                QTest::newRow(qPrintable(version + "-" + QString::number(change))) << version << change;
    }
    void directInputQueueGuardsAndReplay() {
        QFETCH(QString, version); QFETCH(int, change);
        Fixture f; QVERIFY(f.enable());
        QVERIFY(TestSupport::setTerminalGrant(f.service.access(), f.client, f.service.directory().entries().first(), true));
        QVERIFY(f.service.access().canControlTerminal(f.client, f.service.directory().entries().first()));
        Host host{2}; QVERIFY(host.start(f.runtime(), f.token(), {}, false, version));
        const auto count = f.service.statistics().value("requests").toString().toULongLong();
        auto wait = f.identity(); wait.insert("source", "log");
        wait.insert("texts", QJsonArray{"never-match"}); wait.insert("waitMs", 900);
        for (int i = 0; i < Budget::MaxActiveRequests; ++i)
            host.begin("novaterm_wait_text", wait);
        QTRY_COMPARE(f.service.statistics().value("requests").toString().toULongLong(),
                     count + quint64(Budget::MaxActiveRequests));
        auto input = f.identity(); input.insert("operationId", newId());
        input.insert("actions", QJsonArray{QJsonObject{{"type", "text"}, {"text", "once"}}, QJsonObject{{"type", "line_ending"}}});
        input.insert("waitMs", 0);
        const int requestId = host.begin("novaterm_interact_terminal", input);
        int replayId = 0;
        if (!change) replayId = host.begin("novaterm_interact_terminal", input);
        const int total = Budget::MaxActiveRequests + (change ? 1 : 2);
        QTRY_COMPARE(f.service.statistics().value("requests").toString().toULongLong(), count + quint64(total));
        QVERIFY(f.local.written.isEmpty()); // Both inputs are queued, not yet admitted.
        if (change == 1) f.session.writeUserInput("human\r");
        else if (change == 2) { QVERIFY(f.core.clearAll()); QVERIFY(f.core.waitForIdle()); }
        else if (change == 3) QVERIFY(TestSupport::setGrant(f.service.access(), f.client, f.service.directory().entries().first(), false));
        else if (change == 4) { f.session.close(CloseMode::Abort); QVERIFY(f.session.resetForReuse()); }
        QJsonObject result, repeated;
        for (int i = 0; i < total; ++i) {
            const auto message = host.next(3000); QVERIFY(!message.isEmpty());
            if (message.value("id").toInt() == requestId) result = message.value("result").toObject().value("structuredContent").toObject();
            if (message.value("id").toInt() == replayId) repeated = message.value("result").toObject().value("structuredContent").toObject();
        }
        QVERIFY(!result.isEmpty());
        if (!change) {
            QVERIFY2(result.value("ok").toBool(), qPrintable(QJsonDocument(result).toJson()));
            QVERIFY2(repeated.value("ok").toBool(), qPrintable(QJsonDocument(repeated).toJson()));
            QTRY_COMPARE(f.local.written, QByteArray("once\r"));
        } else {
            QVERIFY(!result.value("ok").toBool());
            const auto code = result.value("error").toObject().value("code").toString();
            QVERIFY2((QStringList{"CONTROL_INVALID", "SESSION_NOT_AVAILABLE", "STALE_SESSION_EPOCH", "TERMINAL_PERMISSION_REQUIRED", "PERMISSION_DENIED"}.contains(code)), qPrintable(code));
            QTest::qWait(20); QCOMPARE(f.local.written, change == 1 ? QByteArray("human\r") : QByteArray{});
        }
    }
    void httpRequestQueueCapacity_data() {
        QTest::addColumn<QString>("version");
        QTest::newRow("2025-11-25") << QString(ProtocolVersion);
        QTest::newRow("2026-07-28") << QString("2026-07-28");
    }
    void httpRequestQueueCapacity() {
        QFETCH(QString, version);
        Fixture f;
        QVERIFY(f.enable());
        // Qt 的单个 HTTP/1.1 客户端连接池无法同时打开 19 条 SSE 流。
        Host host{4};
        QVERIFY(host.start(f.runtime(), f.token(), {}, false, version));

        auto wait = f.identity();
        wait.insert("source", "screen");
        wait.insert("start", "current");
        wait.insert("texts", QJsonArray{"queue-capacity-marker"});
        wait.insert("waitMs", 5000);
        QSet<int> waiting;
        for (int i = 0; i < 8; ++i)
            waiting.insert(host.begin("novaterm_wait_text", wait));
        QTRY_COMPARE(f.service.statistics().value("peakRequests").toInt(), 8);

        QSet<int> queued;
        for (int i = 0; i < 10; ++i)
            queued.insert(host.begin("novaterm_list_sessions", {}));
        QTRY_COMPARE(f.service.statistics().value("peakRequests").toInt(), 18);
        const int overflow = host.begin("novaterm_list_sessions", {});
        const auto excess = host.next(1000);
        QCOMPARE(excess.value("id").toInt(), overflow);
        const auto error = excess.value("result").toObject().value("structuredContent")
            .toObject().value("error").toObject();
        QCOMPARE(error.value("code").toString(), QString("BUSY"));
        QCOMPARE(error.value("retryAfterMs").toInt(), 250);

        QVERIFY(f.core.writeInput("queue-capacity-marker\r\n").fullyAccepted());
        for (int i = 0; i < 18; ++i) {
            const auto reply = host.next();
            const int id = reply.value("id").toInt();
            const auto result = reply.value("result").toObject().value("structuredContent").toObject();
            QVERIFY2(result.value("ok").toBool(), qPrintable(QJsonDocument(reply).toJson()));
            if (waiting.remove(id))
                QCOMPARE(result.value("data").toObject().value("status").toString(), QString("matched"));
            else
                QVERIFY(queued.remove(id));
        }
        QVERIFY(waiting.isEmpty());
        QVERIFY(queued.isEmpty());
    }
    void coldHistoryPreservesScreenAndCursor_data() {
        QTest::addColumn<QString>("mode");
        QTest::newRow("full") << QString("full");
        QTest::newRow("compact") << QString("compact");
        QTest::newRow("compatibility") << QString{};
    }
    void coldHistoryPreservesScreenAndCursor() {
        QFETCH(QString, mode);
        auto history = std::make_shared<NovaTerm::HistoryCompressionService>();
        Fixture f;
        QVERIFY(f.enable());
        QVERIFY(f.core.waitForIdle());
        QVERIFY(f.core.clearAll());
        NovaTerm::HistoryCompressionPolicy policy;
        policy.enabled = true;
        QVERIFY(f.core.configureHistory(history, policy));
        QByteArray output;
        for (int i = 0; i < 2500; ++i)
            output += QByteArray::number(i) + QByteArray(65, 'x') + "\r\n";
        output += "current-screen-marker";
        QVERIFY(f.core.writeInput(output).fullyAccepted());
        QVERIFY(f.core.waitForIdle());
        QTRY_VERIFY(f.core.scrollbackStatistics().compressedBlocks > 0);
        QTRY_COMPARE(history->statistics().outstandingTasks, std::size_t(0));
        Host host;
        QVERIFY(host.start(f.runtime(), f.token()));
        const auto misses = history->statistics().resources.cacheMisses;
        auto screen = f.identity();
        screen.insert("source", "screen");
        screen.insert("start", "current");
        screen.insert("texts", QJsonArray{"current-screen-marker"});
        screen.insert("waitMs", 1000);
        const auto match = host.call("novaterm_wait_text", screen).value("data").toObject();
        QCOMPARE(match.value("status").toString(), QString("matched"));
        QCOMPARE(history->statistics().resources.cacheMisses, misses);

        auto args = f.identity();
        if (!mode.isEmpty()) args.insert("responseMode", mode);
        const auto first = host.call("novaterm_read_context", args);
        QVERIFY2(first.value("ok").toBool(), qPrintable(QJsonDocument(first).toJson()));
        const auto data = first.value("data").toObject();
        QCOMPARE(data.value("recentOutputStatus").toString(), QString("pending"));
        QVERIFY(data.value("resetRequired").toBool());
        QVERIFY(data.value("nextToken").isNull());
        QVERIFY(data.value("recentOutput").toArray().isEmpty());
        QVERIFY(QJsonDocument(data.value("viewport").toArray()).toJson().contains("current-screen-marker"));

        args.insert("includeViewport", false);
        const auto next = host.call("novaterm_read_context", args);
        QVERIFY2(next.value("ok").toBool(), qPrintable(QJsonDocument(next).toJson()));
        const auto recovered = next.value("data").toObject();
        QVERIFY(recovered.value("viewport").toArray().isEmpty());
        QVERIFY(!recovered.contains("recentOutputStatus"));
    }
    void compressedLogCursorTracksLogicalPosition() {
        NovaTerm::HistoryResourceLimits limits;
        limits.processDecodedBytes = limits.storeDecodedBytes = 1024 * 1024;
        auto history = std::make_shared<NovaTerm::HistoryCompressionService>(limits);
        Fixture f;
        QVERIFY(f.enable());
        QVERIFY(f.core.waitForIdle());
        QVERIFY(f.core.clearAll());
        NovaTerm::HistoryCompressionPolicy policy;
        policy.enabled = true;
        QVERIFY(f.core.configureHistory(history, policy));
        QVERIFY(f.core.writeInput((QByteArray(68, 'x') + "\r\n").repeated(2500)).fullyAccepted());
        QVERIFY(f.core.waitForIdle());
        QTRY_VERIFY(f.core.scrollbackStatistics().compressedBlocks > 0);
        QTRY_COMPARE(history->statistics().outstandingTasks, std::size_t(0));
        Host host;
        QVERIFY(host.start(f.runtime(), f.token()));
        auto args = f.identity();
        args.insert("source", "log");
        args.insert("start", "oldest");
        args.insert("maxBytes", 8);
        const auto pending = host.call("novaterm_read_context", args).value("data").toObject();
        QCOMPARE(pending.value("status").toString(), QString("pending"));
        QVERIFY(pending.value("fragments").toArray().isEmpty());
        QCOMPARE(pending.value("nextPosition"), pending.value("earliestPosition"));

        args.remove("start");
        args.insert("sinceToken", pending.value("nextToken"));
        QJsonObject page;
        QTRY_VERIFY(([&] {
            page = host.call("novaterm_read_context", args).value("data").toObject();
            return page.value("status") == "ok";
        })());
        const auto fragment = page.value("fragments").toArray().first().toObject();
        QCOMPARE(fragment.value("text").toString(), QString("xxxxxxxx"));
        const auto position = page.value("nextPosition").toObject();
        QCOMPARE(position.value("lineId"), fragment.value("lineId"));
        QCOMPARE(position.value("byteOffset").toString(), QString("8"));
        args.insert("sinceToken", page.value("nextToken"));

        // 固定第一块，让跨块响应交付前缀后停在第二块，再沿原签名游标续读。
        auto pinned = f.core.scrollbackSnapshot().lineAt(0);
        QVERIFY(pinned);
        auto crossing = args;
        crossing.remove("maxBytes");
        const auto prefix = host.call("novaterm_read_context", crossing).value("data").toObject();
        QCOMPARE(prefix.value("status").toString(), QString("busy"));
        QVERIFY(!prefix.value("fragments").toArray().isEmpty());
        const auto blockedPosition = prefix.value("nextPosition").toObject();
        crossing.insert("sinceToken", prefix.value("nextToken"));
        crossing.insert("maxBytes", 8);
        const auto blocked = host.call("novaterm_read_context", crossing).value("data").toObject();
        QCOMPARE(blocked.value("status").toString(), QString("busy"));
        QCOMPARE(blocked.value("nextToken"), prefix.value("nextToken"));
        QVERIFY(blocked.value("fragments").toArray().isEmpty());
        pinned = {};
        QJsonObject resumed;
        QTRY_VERIFY(([&] {
            resumed = host.call("novaterm_read_context", crossing).value("data").toObject();
            return resumed.value("status") == "ok";
        })());
        const auto recovered = resumed.value("fragments").toArray().first().toObject();
        QCOMPARE(recovered.value("lineId"), blockedPosition.value("lineId"));
        QCOMPARE(recovered.value("byteOffset"), blockedPosition.value("byteOffset"));
        QCOMPARE(recovered.value("text").toString(), QString("xxxxxxxx"));

        const auto generation = f.core.cacheGeneration();
        f.core.resize(100, 24);
        QVERIFY(f.core.waitForIdle());
        QCOMPARE(f.core.cacheGeneration(), generation);
        QJsonObject widened;
        QTRY_VERIFY(([&] {
            widened = host.call("novaterm_read_context", args).value("data").toObject();
            return widened.value("status") == "ok";
        })());
        const auto continued = widened.value("fragments").toArray().first().toObject();
        QCOMPARE(continued.value("lineId"), position.value("lineId"));
        QCOMPARE(continued.value("byteOffset"), position.value("byteOffset"));
        args.insert("sinceToken", widened.value("nextToken"));

        f.core.resize(100, 40);
        QVERIFY(f.core.waitForIdle());
        QVERIFY(f.core.cacheGeneration() != generation);
        const auto invalidated = host.call("novaterm_read_context", args).value("data").toObject();
        QCOMPARE(invalidated.value("status").toString(), QString("invalidated"));
        QVERIFY(invalidated.value("fragments").toArray().isEmpty());
        QCOMPARE(invalidated.value("nextToken"), widened.value("nextToken"));
    }
    void concurrentColdHistoryReturnsEachScreen() {
        struct Target {
            TerminalCore core{80, 24};
            LocalFake transport;
            TerminalSession session{&core};
        };
        auto history = std::make_shared<NovaTerm::HistoryCompressionService>();
        std::vector<std::unique_ptr<Target>> targets;
        Fixture f;
        QVERIFY(f.enable());
        NovaTerm::HistoryCompressionPolicy policy;
        policy.enabled = true;
        const auto lines = (QByteArray(68, 'x') + "\r\n").repeated(2500);

        for (int i = 0; i < 5; ++i) {
            targets.emplace_back(std::make_unique<Target>());
            auto& target = *targets.back();
            const auto kind = i == 0 ? TransportKind::Ssh : TransportKind::Serial;
            target.session.attach(&target.transport, TerminalSession::Ownership::Borrowed, kind);
            QVERIFY(target.session.start());
            f.service.directory().add(&target.session);
            const auto entry = f.service.directory().find(target.session.id().toString(QUuid::WithoutBraces));
            QVERIFY(entry);
            QVERIFY(TestSupport::setGrant(f.service.access(), f.client, *entry, true));
            QVERIFY(target.core.configureHistory(history, policy));
            QVERIFY(target.core.writeInput(lines + "screen-marker-" + QByteArray::number(i)).fullyAccepted());
            QVERIFY(target.core.waitForIdle());
        }
        for (const auto& target : targets)
            QTRY_VERIFY(target->core.scrollbackStatistics().compressedBlocks > 0);
        QTRY_COMPARE(history->statistics().outstandingTasks, std::size_t(0));

        Host host;
        QVERIFY(host.start(f.runtime(), f.token()));
        QHash<int, QByteArray> expected;
        for (int i = 0; i < int(targets.size()); ++i) {
            const auto entry = f.service.directory().find(targets[std::size_t(i)]->session.id().toString(QUuid::WithoutBraces));
            QVERIFY(entry);
            const int id = host.begin("novaterm_read_context", {{"sessionId", entry->id},
                {"epoch", entry->epoch}, {"responseMode", i == 0 ? "full" : "compact"}});
            expected.insert(id, "screen-marker-" + QByteArray::number(i));
        }
        for (int i = 0; i < int(targets.size()); ++i) {
            const auto reply = host.next();
            const auto marker = expected.take(reply.value("id").toInt());
            QVERIFY(!marker.isEmpty());
            const auto result = reply.value("result").toObject().value("structuredContent").toObject();
            QVERIFY2(result.value("ok").toBool(), qPrintable(QJsonDocument(result).toJson()));
            const auto data = result.value("data").toObject();
            QVERIFY(data.contains("recentOutputStatus"));
            QVERIFY(data.value("nextToken").isNull());
            QVERIFY(QJsonDocument(data.value("viewport").toArray()).toJson().contains(marker));
        }
        QVERIFY(expected.isEmpty());
    }
    void performanceTransportHandlesCoreBackpressure() {
        Fixture f(true, true);
        QVERIFY(f.local.capabilities().testFlag(TransportCapability::PauseReads));
        emit f.core.inputBackpressureChanged(true);
        QVERIFY(f.local.readPaused);
        QCOMPARE(f.session.state(), SessionState::Running);
        emit f.core.inputBackpressureChanged(false);
        QVERIFY(!f.local.readPaused);
        QCOMPARE(f.session.state(), SessionState::Running);
    }
    void retiredCommandToolsRefuseBothHttpProtocols_data()
    {
        QTest::addColumn<QString>("protocol");
        QTest::newRow("2025") << QString("2025-11-25");
        QTest::newRow("2026") << QString("2026-07-28");
    }
    void retiredCommandToolsRefuseBothHttpProtocols()
    {
        QFETCH(QString, protocol);
        Fixture f;
        QVERIFY(f.enable());
        Host host;
        host._protocolVersion = protocol;
        QVERIFY(host.start(f.runtime(), f.token()));
        for (const auto* name : {"novaterm_list_commands", "novaterm_execute_command",
                 "novaterm_run_command", "novaterm_run_script", "novaterm_list_targets",
                 "novaterm_open_target", "novaterm_query_target", "novaterm_close_target",
                 "novaterm_list_file_resources", "novaterm_list_serial_file_targets"}) {
            auto arguments = f.identity();
            arguments.insert("command", "echo obsolete");
            arguments.insert("scriptContent", "echo obsolete");
            host.begin(QString::fromLatin1(name), arguments);
            const auto reply = host.next();
            QCOMPARE(reply.value("error").toObject().value("code").toInt(), -32602);
            QCOMPARE(reply.value("error").toObject().value("message").toString(), QString("Unknown tool."));
            QVERIFY(f.local.written.isEmpty());
        }
        const auto sessions = host.call("novaterm_list_sessions");
        QVERIFY(sessions.value("ok").toBool());
        const auto capabilities = sessions.value("data").toObject().value("sessions").toArray().first().toObject().value("capabilities").toArray();
        for (const auto* name : {"list_commands", "execute_command", "run_command", "run_script", "human_confirmation"})
            QVERIFY(!capabilities.contains(QString::fromLatin1(name)));
    }
    void directoryIdentityUsesCurrentConnectionFacts()
    {
        Fixture fixture;
#if defined(Q_OS_WIN) || defined(Q_OS_LINUX)
        const auto local = fixture.service.directory().entries().first();
        const auto machineId = QSysInfo::machineUniqueId();
        if (!machineId.isEmpty()) {
#ifdef Q_OS_WIN
            const QByteArray identity = machineId + '\0' + "windows-local-v1";
#else
            const QByteArray identity = machineId + '\0' + "linux-local-v1";
#endif
            QCOMPARE(local.targetFingerprint, QString::fromLatin1(
                QCryptographicHash::hash(identity, QCryptographicHash::Sha256).toHex()));
        }
#endif
        fixture.makeSsh();
        const auto original = fixture.service.directory().entries().first();
        const auto& config = fixture.ssh->sessionConfig();
        const auto identity = fixture.ssh->serverHostKeyFingerprint().toUtf8() + '\0'
            + QByteArray::number(config.port) + '\0' + config.username.trimmed().toUtf8();
        QCOMPARE(original.targetFingerprint, QString::fromLatin1(
            QCryptographicHash::hash(identity, QCryptographicHash::Sha256).toHex()));
        QVERIFY(fixture.service.access().elevationTargetIdentityVerified(original));
        fixture.service.directory().setDisplayTitle(&fixture.session, "renamed");
        QCOMPARE(fixture.service.directory().entries().first().epoch, original.epoch);
        SshTransportTestAccess::clearHostKey(*fixture.ssh);
        QVERIFY(!fixture.service.access().elevationTargetIdentityVerified(original));
        const auto unverified = fixture.service.directory().entries().first();
        QVERIFY(unverified.targetFingerprint.isEmpty());
        QVERIFY(unverified.epoch != original.epoch);
    }
    void settingsDialogUsesSharedAccess()
    {
        eApp->init();
        Fixture f;
        QVERIFY(f.enable());
        McpSettingsDialog dialog(&f.service, nullptr);
        auto* sessions = dialog.findChild<ElaTreeWidget*>();
        QVERIFY(sessions);
        QCOMPARE(sessions->columnCount(), NovaTerm::Ui::SessionPermissionModel::ColumnCount);
        QCOMPARE(sessions->topLevelItem(0)->childCount(), 0);
        QVERIFY(!dialog.findChild<QComboBox*>("mcpClientSelector"));
        QVERIFY(!dialog.findChild<QPushButton*>("mcpManageClients"));
        QVERIFY(!dialog.findChild<QPushButton*>("mcpAddClient"));
        QVERIFY(!dialog.findChild<QPushButton*>("mcpRemoveClient"));
        QVERIFY(dialog.findChild<QPushButton*>("mcpRotateAccessToken"));
        QVERIFY(!dialog.findChild<QPlainTextEdit*>());
        QVERIFY(!dialog.findChild<QTreeWidget*>("mcpSavedTargets"));
        auto* lanAccess = dialog.findChild<QCheckBox*>("mcpLanAccess");
        auto* listenAddress = dialog.findChild<QComboBox*>("mcpListenAddress");
        QVERIFY(lanAccess);
        QVERIFY(listenAddress);
        QVERIFY(!lanAccess->isChecked());
        QVERIFY(!listenAddress->isEnabled());
    }
    void serviceListenAddressSelection()
    {
        Fixture f;
        const auto addresses = NovaTerm::Mcp::Service::availableLanAddresses();
        if (addresses.isEmpty())
            QSKIP("No LAN IPv4 address available");
        QCOMPARE(f.service.listenAddress(), QStringLiteral("127.0.0.1"));
        QVERIFY(f.enable());
        QTRY_COMPARE(f.service.status(), QStringLiteral("Listening"));
        QCOMPARE(f.service.httpEndpoints().size(), 1);
        QVERIFY(f.service.setListenAddress(addresses.first()));
        QTRY_COMPARE(f.service.status(), QStringLiteral("Listening"));
        QVERIFY(f.service.httpEndpoint().contains(addresses.first()));
        QCOMPARE(f.service.httpEndpoints().size(), 2);
        QVERIFY(f.service.setListenAddress(QStringLiteral("127.0.0.1")));
        QTRY_COMPARE(f.service.status(), QStringLiteral("Listening"));
        QCOMPARE(f.service.httpEndpoints().size(), 1);
        QVERIFY(!f.service.setListenAddress(QStringLiteral("192.0.2.1")));
    }
    void settingsDialogAutomaticallyCreatesAccess()
    {
        eApp->init();
        Fixture f(false);
        McpSettingsDialog dialog(&f.service, nullptr);
        QVERIFY(f.service.access().accessId().isEmpty());
        auto* enabled = dialog.findChild<QCheckBox*>();
        QVERIFY(enabled);
        enabled->setChecked(true);
        QVERIFY(f.service.access().enabled());
        const auto client = f.service.access().accessId();
        QVERIFY(!client.isEmpty());
        const auto token = f.service.access().exportToken();
        QVERIFY(token);
        const auto identity = f.service.access().identityVersion(client);
        auto* rotate = dialog.findChild<QPushButton*>("mcpRotateAccessToken");
        QVERIFY(rotate);
        rotate->click();
        QTRY_VERIFY(f.service.access().identityVersion(client) != identity);
        QVERIFY(f.service.access().authenticate(*token).isEmpty());
        const auto replacement = f.service.access().exportToken();
        QVERIFY(replacement);
        QCOMPARE(f.service.access().authenticate(*replacement), client);
    }
    void settingsDialogShowsUnknownCredentialStorageBeforeSaving()
    {
        eApp->init();
        Fixture f;
        QVERIFY(f.enable());
        QWidget owner;
        McpSettingsDialog dialog(&f.service, &owner);
        auto* tree = dialog.findChild<ElaTreeWidget*>();
        QVERIFY(tree && tree->topLevelItemCount() == 1);
        auto* credentialsCell = tree->itemWidget(tree->topLevelItem(0),
            NovaTerm::Ui::SessionPermissionModel::index(
                NovaTerm::Ui::SessionPermissionModel::Column::Credentials));
        auto* credentials = credentialsCell ? credentialsCell->findChild<QPushButton*>(
            QStringLiteral("mcpElevationCredentials")) : nullptr;
        QVERIFY(credentials && credentials->isEnabled());
        credentials->click();
        auto* status = dialog.findChild<QLabel*>("mcpElevationCredentialStorageStatus");
        QVERIFY(status);
        QVERIFY2(status->text().contains(QStringLiteral("尚未确认")), qPrintable(status->text()));
        QVERIFY(!status->text().contains(QStringLiteral("仅本次运行")));
    }
    void sharedTokenConnectionsObserveSamePermissions()
    {
        Fixture f;
        QVERIFY(f.enable());
        QTRY_COMPARE(f.service.status(), QStringLiteral("Listening"));
        Host first, second;
        QVERIFY(first.start(f.runtime(), f.token()));
        QVERIFY(second.start(f.runtime(), f.token()));
        const auto sessions = [](Host& host) {
            return host.call("novaterm_list_sessions").value("data").toObject().value("sessions").toArray();
        };
        QCOMPARE(sessions(first).size(), 1);
        QCOMPARE(sessions(second).size(), 1);
        const auto entry = f.service.directory().entries().first();
        QVERIFY(NovaTerm::Mcp::TestSupport::setGrant(f.service.access(), f.client, entry, false));
        QVERIFY(sessions(first).isEmpty());
        QVERIFY(sessions(second).isEmpty());
        QVERIFY(NovaTerm::Mcp::TestSupport::setGrant(f.service.access(), f.client, entry, true));
        QCOMPARE(sessions(first).size(), 1);
        QCOMPARE(sessions(second).size(), 1);
    }
    void sessionApprovalTargetUsesConnectionAddress_data()
    {
        QTest::addColumn<QString>("transport"); QTest::addColumn<QString>("address");
        QTest::addColumn<QString>("expected");
        QTest::newRow("ssh-ipv4") << QString("ssh") << QString("192.168.1.200") << QString("ssh · 192.168.1.200");
        QTest::newRow("ssh-ipv6") << QString("ssh") << QString("2001:db8::20") << QString("ssh · 2001:db8::20");
        QTest::newRow("hostname-no-invented-ip") << QString("ssh") << QString("fixture.invalid") << QString("ssh · IP unavailable");
        QTest::newRow("serial-linux") << QString("serial") << QString("/dev/ttyUSB0") << QString("/dev/ttyUSB0");
        QTest::newRow("serial-windows") << QString("serial") << QString("COM3") << QString("COM3");
        QTest::newRow("ssh-trimmed") << QString("ssh") << QString(" 192.168.1.201 ") << QString("ssh · 192.168.1.201");
        QTest::newRow("serial-trimmed") << QString("serial") << QString(" COM4 ") << QString("COM4");
        QTest::newRow("telnet-not-local") << QString("telnet") << QString() << QString("telnet · endpoint unavailable");
        QTest::newRow("custom-not-local") << QString("custom") << QString() << QString("custom · endpoint unavailable");

    }
    void sessionApprovalTargetUsesConnectionAddress()
    {
        QFETCH(QString, transport); QFETCH(QString, address); QFETCH(QString, expected);
        Fixture f;
        if (transport == "ssh") f.makeSsh(address);
        else if (transport == "serial") f.makeSerial(address);
        else {
            f.session.close(CloseMode::Abort); QVERIFY(f.session.resetForReuse());
            f.session.attach(&f.local, TerminalSession::Ownership::Borrowed,
                transport == "telnet" ? TransportKind::Telnet : TransportKind::Custom);
            QVERIFY(f.session.start());
        }
        f.service.directory().setDisplayTitle(&f.session, "nickname-not-endpoint");
        QVERIFY(f.enable());
        Host host; QVERIFY(host.start(f.runtime(), f.token()));
        const auto listed = host.call("novaterm_list_sessions");
        QVERIFY(listed.value("ok").toBool());
        const auto rows = listed.value("data").toObject().value("sessions").toArray();
        QCOMPARE(rows.size(), 1);
        QCOMPARE(rows.first().toObject().value("targetLabel").toString(), expected);
        QCOMPARE(rows.first().toObject().value("displayName").toString(), QString("nickname-not-endpoint"));
        f.service.directory().setDisplayTitle(&f.session, "renamed-again");
        const auto renamed = host.call("novaterm_list_sessions");
        QCOMPARE(renamed.value("data").toObject().value("sessions").toArray().first().toObject().value("targetLabel").toString(), expected);
    }
    void disconnectedSessionExposesRetainedLog()
    {
        Fixture f;
        QVERIFY(f.enable());
        Host host;
        QVERIFY(host.start(f.runtime(), f.token()));
        const auto online = host.call("novaterm_list_sessions");
        QVERIFY(online.value("ok").toBool());
        const auto onlineRows = online.value("data").toObject().value("sessions").toArray();
        QCOMPARE(onlineRows.size(), 1);
        QCOMPARE(onlineRows.first().toObject().value("connected"), QJsonValue(true));

        f.core.resize(40, 2);
        QVERIFY(f.core.waitForIdle());
        QVERIFY(f.core.writeInput("retained log\r\nsecond\r\nthird\r\n").fullyAccepted());
        QVERIFY(f.core.waitForIdle());

        f.local.disconnect();
        QCOMPARE(f.session.state(), SessionState::Failed);
        const auto listed = host.call("novaterm_list_sessions");
        const auto rows = listed.value("data").toObject().value("sessions").toArray();
        QCOMPARE(rows.size(), 1);
        const auto row = rows.first().toObject();
        QCOMPARE(row.value("state").toString(), QString("failed"));
        QCOMPARE(row.value("connected"), QJsonValue(false));
        QVERIFY(!row.value("availability").toObject().value("inputAvailable").toBool());
        QVERIFY(!row.value("availability").toObject().value("textWait").toBool());

        const QJsonObject identity{{"sessionId", row.value("sessionId")}, {"epoch", row.value("epoch")}};
        auto args = identity;
        args.insert("source", "log");
        args.insert("start", "oldest");
        const auto result = host.call("novaterm_read_context", args);
        QVERIFY(result.value("ok").toBool());
        const auto fragments = result.value("data").toObject().value("fragments").toArray();
        QVERIFY(!fragments.isEmpty());
        QVERIFY(fragments.first().toObject().value("text").toString().startsWith("retained log"));
        QCOMPARE(host.call("novaterm_read_context", identity).value("error").toObject().value("code").toString(),
            QString("SESSION_NOT_AVAILABLE"));

        f.service.directory().remove(&f.session);
        QVERIFY(host.call("novaterm_list_sessions").value("data").toObject().value("sessions").toArray().isEmpty());
        QCOMPARE(host.call("novaterm_read_context", args).value("error").toObject().value("code").toString(),
            QString("SESSION_NOT_AVAILABLE"));
    }
    void otherSessionDefaultsPreserveActiveWork_data()
    {
        QTest::addColumn<QString>("version");
        QTest::addColumn<QString>("work");
        QTest::addColumn<bool>("reconnect");
        for (const auto& version : {QString(ProtocolVersion), QString("2026-07-28")})
            for (const auto& work : {QString("task"), QString("resume"), QString("active-wait")})
                for (const bool reconnect : {false, true})
                    QTest::newRow(qPrintable(version + '-' + work + (reconnect ? "-reconnect" : "-connect")))
                        << version << work << reconnect;
    }
    void otherSessionDefaultsPreserveActiveWork()
    {
        QFETCH(QString, version); QFETCH(QString, work); QFETCH(bool, reconnect);
        Fixture f;
        f.session.close(CloseMode::Abort);
        QVERIFY(f.session.resetForReuse());
        RuntimeConfig runtime; runtime.transportKind = TransportKind::Serial;
        runtime.transport.insert("interactiveLineEnding", "crlf");
        f.session.attach(&f.local, TerminalSession::Ownership::Borrowed, runtime);
        QVERIFY(f.session.start());
        TerminalCore otherCore{80, 24}; LocalFake otherTransport; TerminalSession other{&otherCore};
        if (reconnect) {
            other.attach(&otherTransport, TerminalSession::Ownership::Borrowed, TransportKind::LocalShell);
            QVERIFY(other.start());
            f.service.directory().add(&other);
        }
        QVERIFY(f.service.access().setEnabled(true));
        const auto target = f.service.directory().find(f.session.id().toString(QUuid::WithoutBraces));
        QVERIFY(target);
        const QJsonObject identity{{"sessionId", target->id}, {"epoch", target->epoch}};
        f.core.resize(80, 2); QVERIFY(f.core.waitForIdle());
        Host host, waiter;
        QVERIFY(host.start(f.runtime(), f.token(), {}, false, version));
        auto wait = identity;
        wait.insert("source", "log"); wait.insert("texts", QJsonArray{"AFTER_OTHER_CONNECTION"});
        wait.insert("waitMs", 0);
        QJsonObject start;
        QString task;
        if (work == "task") {
            auto read = identity; read.insert("responseMode", "compact");
            const auto observed = host.call("novaterm_read_context", read);
            QVERIFY(observed.value("ok").toBool());
            start = identity;
            start.insert("inputToken", observed.value("data").toObject().value("inputToken"));
            start.insert("operationId", newId()); start.insert("timeoutMs", 600000);
            start.insert("actions", QJsonArray{QJsonObject{{"type", "text"}, {"text", "long-job"}},
                QJsonObject{{"type", "line_ending"}}});
            const auto accepted = host.call("novaterm_start_task", start);
            QVERIFY2(accepted.value("ok").toBool(), qPrintable(QString::fromUtf8(QJsonDocument(accepted).toJson())));
            task = accepted.value("data").toObject().value("taskId").toString();
            QVERIFY(!task.isEmpty());
            QTRY_COMPARE(f.local.written, QByteArray("long-job\r\n"));
        } else if (work == "resume") {
            const auto first = host.call("novaterm_wait_text", wait);
            QVERIFY(first.value("ok").toBool());
            const auto resume = first.value("data").toObject().value("resumeToken").toString();
            QVERIFY(!resume.isEmpty()); wait.insert("resumeToken", resume);
        } else {
            QVERIFY(waiter.start(f.runtime(), f.token(), {}, false, version));
            wait.insert("waitMs", 30000);
            const auto before = f.service.statistics().value("requests").toString().toULongLong();
            waiter.begin("novaterm_wait_text", wait);
            QTRY_COMPARE(f.service.statistics().value("requests").toString().toULongLong(), before + 1);
        }
        const auto original = f.service.directory().find(f.session.id().toString(QUuid::WithoutBraces));
        QVERIFY(original);
        const auto originalGrant = f.service.access().grantSnapshot(ClientId{f.client}, *original);
        if (reconnect) {
            other.close(CloseMode::Abort); QVERIFY(other.resetForReuse());
        }
        other.attach(&otherTransport, TerminalSession::Ownership::Borrowed, TransportKind::LocalShell);
        QVERIFY(other.start());
        if (!reconnect) f.service.directory().add(&other);
        const auto added = f.service.directory().find(other.id().toString(QUuid::WithoutBraces));
        QVERIFY(added);
        QVERIFY(f.service.access().canControlTerminal(f.client, *added));
        const auto unchanged = f.service.access().grantSnapshot(ClientId{f.client}, *original);
        QCOMPARE(unchanged.revision, originalGrant.revision);
        QCOMPARE(unchanged.selection, originalGrant.selection);
        if (work == "task") {
            auto query = identity; query.insert("taskId", task);
            const auto current = host.call("novaterm_query_task", query);
            QVERIFY2(current.value("ok").toBool(), qPrintable(QString::fromUtf8(QJsonDocument(current).toJson())));
            QCOMPARE(current.value("data").toObject().value("taskId").toString(), task);
            const auto replay = host.call("novaterm_start_task", start);
            QVERIFY(replay.value("ok").toBool());
            QCOMPARE(replay.value("data").toObject().value("taskId").toString(), task);
            QCOMPARE(f.local.written, QByteArray("long-job\r\n"));
            auto stop = identity; stop.insert("taskId", task); stop.insert("operationId", newId());
            const auto stopped = host.call("novaterm_stop_task", stop);
            QVERIFY2(stopped.value("ok").toBool(), qPrintable(QString::fromUtf8(QJsonDocument(stopped).toJson())));
            QTRY_VERIFY(f.local.written.endsWith(QByteArray(1, char(3))));
            QVERIFY(TestSupport::setGrant(f.service.access(), f.client, *original, false));
            QVERIFY(!host.call("novaterm_query_task", query).value("ok").toBool());
        } else {
            QVERIFY(f.core.writeInput("AFTER_OTHER_CONNECTION\r\nnext\r\nlast\r\n").fullyAccepted());
            QVERIFY(f.core.waitForIdle());
            const auto matched = work == "resume" ? host.call("novaterm_wait_text", wait)
                : waiter.next().value("result").toObject().value("structuredContent").toObject();
            QVERIFY2(matched.value("ok").toBool(), qPrintable(QString::fromUtf8(QJsonDocument(matched).toJson())));
            QCOMPARE(matched.value("data").toObject().value("status").toString(), QString("matched"));
            QVERIFY(f.local.written.isEmpty());
            QVERIFY(TestSupport::setGrant(f.service.access(), f.client, *original, false));
            wait.insert("waitMs", 0);
            QVERIFY(!host.call("novaterm_wait_text", wait).value("ok").toBool());
        }
    }
    void sharedAccessDefaultsAllSessionPermissionsAndKeepsManualChanges()
    {
        Fixture f;
        QVERIFY(f.service.access().setEnabled(true));
        const auto entry = f.service.directory().entries().first();
        QVERIFY(f.service.access().canRead(f.client, entry));
        QVERIFY(f.service.access().canControlTerminal(f.client, entry));
        QVERIFY(f.service.access().canUseElevation(f.client, entry));
        QVERIFY(f.service.access().canClearTerminal(f.client, entry));
        QVERIFY(TestSupport::setGrant(f.service.access(), f.client, entry, false));
        static_cast<void>(f.service.directory().entries());
        QCoreApplication::processEvents();
        QVERIFY(!f.service.access().canRead(f.client, entry));
        QVERIFY(!f.service.access().canControlTerminal(f.client, entry));
        TerminalCore core{80, 24}; LocalFake local; TerminalSession second{&core};
        second.attach(&local, TerminalSession::Ownership::Borrowed, TransportKind::LocalShell);
        QVERIFY(second.start());
        f.service.directory().add(&second);
        const auto added = f.service.directory().find(second.id().toString(QUuid::WithoutBraces));
        QVERIFY(added);
        QVERIFY(f.service.access().canRead(f.client, *added));
        QVERIFY(f.service.access().canControlTerminal(f.client, *added));
        QVERIFY(f.service.access().canUseElevation(f.client, *added));
        QVERIFY(f.service.access().canClearTerminal(f.client, *added));
        QVERIFY(!f.service.access().canRead(f.client, entry));
        // Bypass fixture rebind helpers: production defaults must cover a genuine new connection.
        f.session.close(CloseMode::Abort);
        QVERIFY(f.session.resetForReuse());
        f.session.attach(&f.local, TerminalSession::Ownership::Borrowed, TransportKind::LocalShell);
        QVERIFY(f.session.start());
        const auto reconnected = f.service.directory().find(f.session.id().toString(QUuid::WithoutBraces));
        QVERIFY(reconnected);
        QVERIFY(reconnected->epoch != entry.epoch);
        QVERIFY(f.service.access().canRead(f.client, *reconnected));
        QVERIFY(f.service.access().canControlTerminal(f.client, *reconnected));
        QVERIFY(f.service.access().canUseElevation(f.client, *reconnected));
        QVERIFY(f.service.access().canClearTerminal(f.client, *reconnected));
    }
    void httpSerialFileTargetsAreIndependentAndBound_data();
    void httpSerialFileTargetsAreIndependentAndBound();
    void httpSerialFileUploadRoutesIndependentAuthority_data();
    void httpSerialFileUploadRoutesIndependentAuthority();
    void serialFileTargetsRejectChangedConnection_data();
    void serialFileTargetsRejectChangedConnection();
    void httpFileResourcesAreIndependentAndBound_data();
    void httpFileResourcesAreIndependentAndBound();
    void httpFileUploadConfirmationBoundAndRemembered_data();
    void httpFileUploadConfirmationBoundAndRemembered();
    void httpFileDownloadUsesSharedTransferLifecycle_data();
    void httpFileDownloadUsesSharedTransferLifecycle();
    void httpFileOverwriteRequiresExplicitIntent_data();
    void httpFileOverwriteRequiresExplicitIntent();
    void httpFileUploadIsIndependentOfTerminalPermissions_data();
    void httpFileUploadIsIndependentOfTerminalPermissions();
    void fileResourceWindowUsesSharedAccess_data();
    void fileResourceWindowUsesSharedAccess();
    void workflowWaitAndTasksUseBothProtocols_data();
    void workflowWaitAndTasksUseBothProtocols();
    void historicalInputIdsCannotCrossToolBoundaries_data();
    void historicalInputIdsCannotCrossToolBoundaries();
    void workflowWaitCancellationAndMcpReenable_data();
    void workflowWaitCancellationAndMcpReenable();
    void clearTerminalIsExplicitIdempotentAndInvalidatesObservation_data();
    void clearTerminalIsExplicitIdempotentAndInvalidatesObservation();
    void localCacheMutationsInvalidateRetainedObservations_data();
    void localCacheMutationsInvalidateRetainedObservations();
    void expandDistinguishesEvictionFromCacheInvalidation();
    void clearAdapterTracksSessionObjectReuseAndDestruction();
    void clearTicketRejectsHumanTakeoverBeforeAdmission();
    void logReadsPageAndBindClientEpochAndMode_data();
    void logReadsPageAndBindClientEpochAndMode();
    void historyOfflineAccessUsesUnifiedIdentity();
    void historyAvailableAcrossAdapterRestartWithCurrentIdentity();
    void obsoleteHistoryGrantFilesDoNotGateCurrentCaptures();
    void revokedPendingImportsCannotPublishAcrossSharedConnections();
    void localImportsDoNotRequireRecordingSource();
    void historyAdapterBindsTheInjectedSourceGeneration();
    void terminalInteractionSupportsEveryTransport_data();
    void terminalInteractionSupportsEveryTransport();
    void compactCapturesRetainNewestFour();
    void compactBaseSnapshotsAreRateLimited();
    void elevationAvailabilityUsesIdentityNotConnectionType();
    void terminalInputReportsSequenceAndReleaseAdmission();
    void terminalInteractionRequiresNewGrantAndDeduplicates();
    void humanTakeoverObservationResume_data();
    void humanTakeoverObservationResume();
    void humanInputKeepsLogCursorUntilClear_data();
    void humanInputKeepsLogCursorUntilClear();
    void compactAttentionWaitCoalescesScrollAndExpires();
    void observationReportsConfigurationAndIoAvailability();
    void managedElevationRejectsWithoutAdapter();
    void terminalCommandCompletionAndReadinessAreSeparateFromOutput();
    void compactCaptureExpansionDoesNotMoveLiveCursor();
    void fullProjectionExpansionStartsAtOmittedLine();
    void compactExpansionAdvancesForEscapedLongLine();
    void compactExpansionRejectsTooSmallUtf8Budget();
    void compactCursorSupportsFullProjection();
    void fullProjectionTruncationRequiresReset_data();
    void fullProjectionTruncationRequiresReset();
    void compactExpansionPreservesSourceGap();
    void maximumTerminalCommandIncludesConfiguredLineEnding();
    void tokenSigningAndAuthentication();
    void rejectsDangerousAndOversizedArguments();
    void nonblockingSnapshotPreservesIndependentProgress();
    void httpRequiresRunningApplication();
    void httpConfigurationUsesApplicationEndpoint();
    void httpInitializedSessionReadsWithAuthorization();
    void httpRejectsMissingTokenAndForeignOrigin();
    void httpRequestsFailWhenApplicationStops();
    void httpInitializedSessionStopsWithApplication();
    void httpClientReleasesLegacySession();
    void httpClientConnectsAfterApplicationStarts();
    void readSearchAndClientIsolation();
    void truncatedOutputNeverAdvancesCursor();
    void revokeAndReconnectInvalidateAccess();
    void utf8ExpansionIsBounded();
    void settingsDialogRoundTripsTerminalPermissions();
    void settingsDialogRoundTripsClearPermission();
    void settingsDialogPublishesRelaxedPermissions();
    void settingsDialogKeepsPendingGrantsForEveryTerminal_data();
    void settingsDialogKeepsPendingGrantsForEveryTerminal();
    void settingsDialogRejectsStaleConnectionRow_data();
    void settingsDialogRejectsStaleConnectionRow();
    void settingsDialogRejectsRowFromPreviousIdentity();
    void settingsDialogRejectsElevationWithoutResettingActiveModel_data();
    void settingsDialogRejectsElevationWithoutResettingActiveModel();
    void settingsDialogElevationCheckboxRequiresSupportedContext_data();
    void settingsDialogElevationCheckboxRequiresSupportedContext();
    void settingsDialogUsesTabDisplayTitle();
    void accessStoreReportsDistinctSaveFailureReasons();
    void stateDirectoryOwnedByTokenDefaultOwnerIsSecurable();
    void administratorOwnedObjectsMigrateToCurrentUser_data();
    void administratorOwnedObjectsMigrateToCurrentUser();
    void unrelatedGroupOwnedDirectoryIsRejected();
    void settingsDialogCopiesCcSwitchConfiguration();
    void settingsDialogExplainsCopyFailure();
    void duplicateIndexSurvivesEvictionAndReset();
    void protocolLifecycleAndOversizedInput();
    void instanceSelectionAndDisconnectStayExplicit();
    void ccSwitchConfigurationIsSingleServerObject();
    void publishedSnapshotSwitchDefaultsToEnabled();
    void publishedSnapshotPreservesCaptureTime();
    void readGrantPrewarmsPublishedSnapshotOnlyOnce();
};

void McpTests::logReadsPageAndBindClientEpochAndMode_data()
{
    QTest::addColumn<QString>("version"); QTest::addColumn<bool>("serial");
    QTest::newRow("2025-ssh") << QString(ProtocolVersion) << false;
    QTest::newRow("2026-ssh") << QString("2026-07-28") << false;
    QTest::newRow("2025-uart") << QString(ProtocolVersion) << true;
    QTest::newRow("2026-uart") << QString("2026-07-28") << true;
}

void McpTests::logReadsPageAndBindClientEpochAndMode()
{
    QFETCH(QString, version); QFETCH(bool, serial);
    Fixture f;
    if (serial) {
        f.session.close(CloseMode::Abort); QVERIFY(f.session.resetForReuse());
        f.session.attach(&f.local, TerminalSession::Ownership::Borrowed, TransportKind::Serial);
        QVERIFY(f.session.start());
    } else f.makeSsh();
    QVERIFY(f.enable());
    f.core.resize(40, 2); QVERIFY(f.core.waitForIdle());
    QVERIFY(f.core.clearAll()); QVERIFY(f.core.waitForIdle());
    Host host; QVERIFY(host.start(f.runtime(), f.token(), {}, false, version));
    auto args = f.identity(); args.insert("source", "log"); args.insert("start", "tail");
    const auto bookmark = host.call("novaterm_read_context", args);
    QVERIFY2(bookmark.value("ok").toBool(), qPrintable(QString::fromUtf8(QJsonDocument(bookmark).toJson())));
    const auto token = bookmark.value("data").toObject().value("nextToken").toString(); QVERIFY(!token.isEmpty());
    const auto empty = bookmark.value("data").toObject();
    QCOMPARE(empty.value("earliestToken").toString(), token);
    QCOMPARE(empty.value("sampledEndToken").toString(), token);
    const auto input = QByteArray("same\r\nsame\r\nsame\r\nsame\r\nsame\r\n");
    QVERIFY(f.core.writeInput(input).fullyAccepted()); QVERIFY(f.core.waitForIdle());
    args.remove("start"); args.insert("sinceToken", token); args.insert("maxBytes", 3); args.insert("maxLines", 1);
    QString joined; QJsonObject page;
    QString firstPageToken;
    for (int count = 0; count < 30; ++count) {
        const auto response = host.call("novaterm_read_context", args);
        QVERIFY2(response.value("ok").toBool(), qPrintable(QString::fromUtf8(QJsonDocument(response).toJson())));
        page = response.value("data").toObject(); QCOMPARE(page.value("status").toString(), QString("ok"));
        const auto fragments = page.value("fragments").toArray(); QVERIFY(fragments.size() <= 1);
        for (const auto& part : fragments) joined += part.toObject().value("text").toString();
        if (firstPageToken.isEmpty()) firstPageToken = page.value("nextToken").toString();
        args.insert("sinceToken", page.value("nextToken"));
        if (page.value("caughtUp").toBool()) break;
    }
    QCOMPARE(joined, QString("same\nsame\nsame\nsame\n"));
    QVERIFY(page.value("caughtUp").toBool()); QVERIFY(!page.value("hasMore").toBool());
    QCOMPARE(page.value("nextToken"), page.value("sampledEndToken"));
    QVERIFY(page.value("nextToken") != page.value("earliestToken"));
    QVERIFY(page.value("historyMayPrecedeEpoch").toBool());
    auto retry = args; retry.insert("sinceToken", token);
    const auto again = host.call("novaterm_read_context", retry).value("data").toObject();
    QCOMPARE(again.value("nextToken").toString(), firstPageToken);
    // Observation tokens never become log positions, and log tokens cannot observe.
    auto observation = f.identity(); observation.insert("responseMode", "compact");
    const auto observed = host.call("novaterm_read_context", observation).value("data").toObject();
    auto wrongMode = args; wrongMode.insert("sinceToken", observed.value("nextToken"));
    QCOMPARE(host.call("novaterm_read_context", wrongMode).value("error").toObject().value("code").toString(), QString("CURSOR_STALE"));
    wrongMode = f.identity(); wrongMode.insert("sinceToken", token);
    QVERIFY(!host.call("novaterm_read_context", wrongMode).value("ok").toBool());
    auto wrongEpoch = args; wrongEpoch.insert("epoch", "different-epoch");
    QCOMPARE(host.call("novaterm_read_context", wrongEpoch).value("error").toObject().value("code").toString(), QString("STALE_SESSION_EPOCH"));
    const auto entry = f.service.directory().entries().first();
    Host second; QVERIFY(second.start(f.runtime(), *f.service.access().exportToken(), {}, false, version));
    QVERIFY(second.call("novaterm_read_context", args).value("ok").toBool());
    auto forgedCursor = args;
    auto encoded = args.value("sinceToken").toString();
    QVERIFY(!encoded.isEmpty()); encoded[0] = encoded[0] == 'a' ? 'b' : 'a';
    forgedCursor.insert("sinceToken", encoded);
    QCOMPARE(second.call("novaterm_read_context", forgedCursor).value("error").toObject().value("code").toString(), QString("CURSOR_STALE"));
    f.core.clearScrollback(); QVERIFY(f.core.waitForIdle());
    const auto invalid = host.call("novaterm_read_context", args).value("data").toObject();
    QCOMPARE(invalid.value("status").toString(), QString("invalidated"));
    // 清空未新增逻辑行，旧尾游标与新空历史位置相同，但所属代际不同。
    QCOMPARE(invalid.value("nextPosition"), invalid.value("sampledEndPosition"));
    QCOMPARE(invalid.value("nextToken"), page.value("nextToken"));
    QCOMPARE(invalid.value("earliestToken"), invalid.value("sampledEndToken"));
    QVERIFY(invalid.value("nextToken") != invalid.value("sampledEndToken"));
    args.insert("sinceToken", invalid.value("nextToken"));
    QCOMPARE(host.call("novaterm_read_context", args).value("data").toObject().value("status").toString(), QString("invalidated"));
    args.insert("sinceToken", invalid.value("earliestToken"));
    QVERIFY(host.call("novaterm_read_context", args).value("data").toObject().value("caughtUp").toBool());
    QVERIFY(NovaTerm::Mcp::TestSupport::setGrant(f.service.access(), f.client, entry, false));
    QCOMPARE(host.call("novaterm_read_context", args).value("error").toObject().value("code").toString(), QString("SESSION_NOT_AVAILABLE"));
    QVERIFY(f.enable());
    QCOMPARE(host.call("novaterm_read_context", args).value("error").toObject().value("code").toString(), QString("CURSOR_STALE"));
    QVERIFY(f.local.written.isEmpty());
}

void McpTests::historyAdapterBindsTheInjectedSourceGeneration()
{
    Fixture f; const NovaTerm::Recording::HistoryCaptureId capture{QUuid::createUuid()};
    auto resources = std::make_shared<NovaTerm::Resources::ResourceSharingService>(
        [principal = f.client](const QString& id) -> quint64 { return id == principal ? 7 : 0; });
    resources->setHistorySource({[capture](auto id) -> std::optional<NovaTerm::Recording::HistoryResource> {
        if (id != capture) return {};
        NovaTerm::Recording::HistoryResource resource;
        resource.capture.id = capture; resource.generation = 3; return resource;
    }, {}});
    HistoryCapabilityAdapter adapter(f.service.access(), resources);
    const auto binding = adapter.binding(HistoryToolRequest{ReadHistoryRequest{HistoryResourceId{capture.text()}, {}, 1}});
    QCOMPARE(std::get<NovaTerm::Capabilities::HistoryCaptureBinding>(binding).generation, quint64(3));
    QVERIFY(f.enable()); QVERIFY(adapter.snapshot(f.client, binding));
}

void McpTests::localImportsDoNotRequireRecordingSource()
{
    Fixture f; QVERIFY(f.enableWithoutSessionPermissions()); QFile file(f.root.path() + "/offline.log"); QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write("offline contents"), qint64(16)); file.close();
    std::optional<HistoryCapabilityAdapter::ImportResult> imported;
    f.service.history().importFile(f.client, file.fileName(), [&](auto value) { imported = std::move(value); });
    QTRY_VERIFY(imported.has_value()); QVERIFY2(imported->error.isEmpty(), qPrintable(imported->error));
    QVERIFY(!imported->resourceId.isEmpty());
}

void McpTests::revokedPendingImportsCannotPublishAcrossSharedConnections()
{
    Fixture f; QVERIFY(f.enableWithoutSessionPermissions()); NovaTerm::Recording::HistoryService recording(f.root.path() + "/import-revocation");
    QTRY_VERIFY(recording.ready()); f.service.setHistorySource(&recording);
    QFile file(f.root.path() + "/explicit.log"); QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write("explicit shared contents"), qint64(24)); file.close();
    const auto other = f.client;
    std::optional<HistoryCapabilityAdapter::ImportResult> revoked, unaffected, reshared;
    auto& adapter = f.service.history();
    adapter.importFile(f.client, file.fileName(), [&](auto result) { revoked = std::move(result); });
    adapter.importFile(other, file.fileName(), [&](auto result) { unaffected = std::move(result); });
    // No event loop turn: even a completed worker cannot have delivered its result yet.
    adapter.clearImportedFiles(f.client);
    QTRY_VERIFY(revoked.has_value() && unaffected.has_value());
    QVERIFY(!revoked->error.isEmpty()); QVERIFY(revoked->resourceId.isEmpty());
    QVERIFY(!unaffected->error.isEmpty()); QVERIFY(unaffected->resourceId.isEmpty());
    adapter.importFile(f.client, file.fileName(), [&](auto result) { reshared = std::move(result); });
    QTRY_VERIFY(reshared.has_value()); QVERIFY2(reshared->error.isEmpty(), qPrintable(reshared->error));
    QVERIFY(!reshared->resourceId.isEmpty());
    f.service.setHistorySource(nullptr);
}

void McpTests::historyAvailableAcrossAdapterRestartWithCurrentIdentity()
{
    using namespace NovaTerm::Recording;
    Fixture f;
    QVERIFY(f.enableWithoutSessionPermissions());
    HistoryService recording(f.root.path() + "/history-persistent"); QTRY_VERIFY(recording.ready());
    HistoryCaptureId capture; bool started = false;
    QVERIFY(recording.start({f.session.id(), 1}, [&](auto r) { capture = r.captureId; started = r.success; })); QTRY_VERIFY(started);
    QCOMPARE(recording.submit(f.session.id(), 1, "public"), SubmitResult::Accepted);
    QCOMPARE(recording.submit(f.session.id(), 1, "secret"), SubmitResult::Accepted);
    recording.stop({f.session.id(), 1}); QTRY_VERIFY(!recording.captures().front().active);
    HistoryCaptureId temporary; started = false;
    QVERIFY(recording.start({f.session.id(), 1}, [&](auto r) { temporary = r.captureId; started = r.success; }));
    QTRY_VERIFY(started);
    recording.stop({f.session.id(), 1}); QTRY_VERIFY(!recording.captures().front().active);
    const auto state = f.root.path() + "/separate-history-grants";
    {
        HistoryCapabilityAdapter first(f.service.access(), state); first.setSource(&recording);
        QCOMPARE(first.resources()->list(first.resources()->context(f.client), {}).captures.size(), size_t(2));
    }
    HistoryCapabilityAdapter restored(f.service.access(), state); restored.setSource(&recording);
    QCOMPARE(restored.resources()->list(restored.resources()->context(f.client), {}).captures.size(), size_t(2));
    auto identity = restored.binding(HistoryToolRequest{ReadHistoryRequest{HistoryResourceId{capture.text()}, {}, 1}});
    QVERIFY(restored.accessVersion(f.client, identity) != 0);
    const auto previous = restored.resources()->context(f.client);
    QVERIFY(f.service.access().rotateToken());
    QVERIFY(!restored.resources()->authorize(previous, capture));
    QVERIFY(restored.resources()->authorize(restored.resources()->context(f.client), capture));
}

void McpTests::obsoleteHistoryGrantFilesDoNotGateCurrentCaptures()
{
    using namespace NovaTerm::Recording;
    Fixture f; QVERIFY(f.enableWithoutSessionPermissions()); HistoryService recording(f.root.path() + "/history-capacity"); QTRY_VERIFY(recording.ready());
    HistoryCaptureId capture; bool started = false;
    QVERIFY(recording.start({f.session.id(), 1}, [&](auto r) { capture = r.captureId; started = r.success; })); QTRY_VERIFY(started);
    recording.stop({f.session.id(), 1}); QTRY_VERIFY(!recording.captures().front().active);
    const auto state = f.root.path() + "/history-capacity-grants";
    quint64 tokenEpoch = 0;
    { HistoryCapabilityAdapter adapter(f.service.access(), state);
      tokenEpoch = adapter.accessVersion(f.client, NovaTerm::Capabilities::DirectoryBinding{}); }
    QJsonArray expired;
    HistoryCaptureId firstExpired;
    for (int i = 0; i < 128; ++i) {
        const HistoryCaptureId id{QUuid::createUuid()}; if (!i) firstExpired = id;
        expired.append(QJsonObject{{"principal", f.client}, {"tokenEpoch", QString::number(tokenEpoch)},
            {"captureId", id.text()}, {"generation", "1"}, {"first", "1"}, {"last", "0"}});
    }
    QVERIFY(secureDirectory(state));
    QVERIFY(writePrivateJson(state + "/history-grants.json", {{"version", 1}, {"grants", expired}}));
    HistoryCapabilityAdapter restored(f.service.access(), state); restored.setSource(&recording);
    const auto current = restored.resources()->context(f.client);
    QVERIFY(restored.resources()->authorize(current, capture));
    QVERIFY(!restored.resources()->authorize(current, firstExpired));
    QCOMPARE(restored.resources()->list(current, {}).captures.size(), size_t(1));
}

void McpTests::historyOfflineAccessUsesUnifiedIdentity()
{
    using namespace NovaTerm::Recording;
    Fixture f;
    HistoryService recording(f.root.path() + "/history");
    QTRY_VERIFY(recording.ready());
    f.service.setHistorySource(&recording);
    HistoryCaptureId capture;
    QString startError;
    bool started = false;
    QVERIFY(recording.start({f.session.id(), 1}, [&](RecordingResult r) { capture = r.captureId; startError = r.error; started = r.success; }));
    QTRY_VERIFY(capture.valid());
    QVERIFY2(started, qPrintable(startError));
    const auto payload = QByteArray::fromHex("61626300ff6572726f720a") + " a a a a\n";
    QCOMPARE(recording.submit(f.session.id(), 1, payload), SubmitResult::Accepted);
    recording.stop({f.session.id(), 1});
    QTRY_VERIFY(!recording.captures().empty() && !recording.captures().front().active);
    QVERIFY(f.enable());
    QTRY_COMPARE(f.service.status(), QStringLiteral("Listening"));
    Host host;
    QVERIFY(host.start(f.runtime(), f.token()));
    QCOMPARE(host.call("novaterm_list_captures").value("data").toObject().value("captures").toArray().size(), 1);
    QVERIFY(host.call("novaterm_read_history", {{"captureId", capture.text()}}).value("ok").toBool());
    f.session.close(CloseMode::Abort);
    QCOMPARE(host.call("novaterm_list_captures").value("data").toObject().value("captures").toArray().size(), 1);
    const auto response = host.call("novaterm_read_history", {{"captureId", capture.text()}});
    QVERIFY2(response.value("ok").toBool(), qPrintable(QString::fromUtf8(QJsonDocument(response).toJson())));
    QByteArray actual;
    for (const auto& item : response.value("data").toObject().value("records").toArray())
        actual += QByteArray::fromBase64(item.toObject().value("base64").toString().toLatin1());
    QCOMPARE(actual, payload);
    const auto search = host.call("novaterm_search_history", {{"captureId", capture.text()}, {"query", "error"}, {"mode", "text"}});
    QVERIFY2(search.value("ok").toBool(), qPrintable(QString::fromUtf8(QJsonDocument(search).toJson())));
    const auto hits = search.value("data").toObject().value("matches").toArray();
    QCOMPARE(hits.size(), 1);
    QVERIFY(!hits[0].toObject().value("evidenceId").toString().isEmpty());
    QJsonObject pages{{"captureId", capture.text()}, {"query", "YQ=="}, {"mode", "raw_bytes"}, {"maxMatches", 1}};
    const auto firstPage = host.call("novaterm_search_history", pages);
    const auto firstCursor = firstPage.value("data").toObject().value("nextCursor").toString(); QVERIFY(!firstCursor.isEmpty());
    pages.insert("cursor", firstCursor);
    const auto secondPage = host.call("novaterm_search_history", pages); QVERIFY(secondPage.value("ok").toBool());
    QCOMPARE(host.call("novaterm_search_history", pages), secondPage); // Exact retry keeps the same evidence reference.
    auto changedLimits = pages; changedLimits.insert("maxMatches", 2);
    QCOMPARE(host.call("novaterm_search_history", changedLimits).value("error").toObject().value("code").toString(), QString("CURSOR_MISMATCH"));
    pages.insert("cursor", secondPage.value("data").toObject().value("nextCursor"));
    QVERIFY(host.call("novaterm_search_history", pages).value("ok").toBool());
    pages.insert("cursor", firstCursor);
    QVERIFY(!host.call("novaterm_search_history", pages).value("ok").toBool());
    f.service.setHistorySource(nullptr);
    QVERIFY(!host.call("novaterm_read_history", {{"captureId", capture.text()}}).value("ok").toBool());
    f.service.setHistorySource(nullptr);
}



void McpTests::publishedSnapshotSwitchDefaultsToEnabled()
{
    const QByteArray previous = qgetenv("NOVATERM_MCP_PUBLISHED_SNAPSHOT");
    const auto restore = qScopeGuard([previous] {
        if (previous.isNull())
            qunsetenv("NOVATERM_MCP_PUBLISHED_SNAPSHOT");
        else
            qputenv("NOVATERM_MCP_PUBLISHED_SNAPSHOT", previous);
    });
    // 未设置必须等于「启用」。qEnvironmentVariableIntValue 在变量缺失时返回 0，
    // 判据若只比较数值就会把默认启用悄悄退化成默认关闭。
    qunsetenv("NOVATERM_MCP_PUBLISHED_SNAPSHOT");
    QVERIFY(NovaTerm::publishedContextSnapshotEnabled());
    qputenv("NOVATERM_MCP_PUBLISHED_SNAPSHOT", "0");
    QVERIFY(!NovaTerm::publishedContextSnapshotEnabled());
    qputenv("NOVATERM_MCP_PUBLISHED_SNAPSHOT", "1");
    QVERIFY(NovaTerm::publishedContextSnapshotEnabled());
    qputenv("NOVATERM_MCP_PUBLISHED_SNAPSHOT", "2");
    QVERIFY(NovaTerm::publishedContextSnapshotEnabled());
    // 关闭开关时不得向解析器请求发布。
    qputenv("NOVATERM_MCP_PUBLISHED_SNAPSHOT", "0");
    TerminalCore core{80, 24};
    TerminalContextProvider provider{&core};
    QVERIFY(core.waitForIdle());
    QVERIFY(provider.trySnapshot());
    QCOMPARE(core.publishedContextStatistics().requestCount, 0u);
}

void McpTests::publishedSnapshotPreservesCaptureTime()
{
    const QByteArray previous = qgetenv("NOVATERM_MCP_PUBLISHED_SNAPSHOT");
    const auto restore = qScopeGuard([previous] {
        if (previous.isNull())
            qunsetenv("NOVATERM_MCP_PUBLISHED_SNAPSHOT");
        else
            qputenv("NOVATERM_MCP_PUBLISHED_SNAPSHOT", previous);
    });
    qputenv("NOVATERM_MCP_PUBLISHED_SNAPSHOT", "1");

    TerminalCore core{80, 24};
    TerminalContextProvider provider{&core};
    QVERIFY(core.waitForIdle());
    // try-read 是主路径：模型空闲时直接取到最新数据，根本不必请求发布。
    const auto first = provider.trySnapshot();
    QVERIFY(first);
    QCOMPARE(core.publishedContextStatistics().requestCount, 0u);
    // 同一 revision 的重复读取复用同一份不可变快照，capturedAt 不得被刷新
    // 成「刚刚捕获」——它是底层快照真实形成的时间。
    QTest::qWait(20);
    const auto second = provider.trySnapshot();
    QVERIFY(second);
    QCOMPARE(second.get(), first.get());
    QCOMPARE(second->capturedAt, first->capturedAt);
    QCOMPARE(second->state.revision, first->state.revision);
    // 新内容出现后必须立即反映新 revision，而不是停在旧快照上。
    core.writeInput(QByteArrayLiteral("more\r\n"));
    QVERIFY(core.waitForIdle());
    const auto refreshed = provider.trySnapshot();
    QVERIFY(refreshed);
    QVERIFY(refreshed->state.revision > first->state.revision);

    // 发布物兜底只在模型被持续输出占满时触发（try-read 失败），单元测试的空闲
    // 核心无法稳定构造该状态；该路径由 tests/mcp/performance_check.py 在持续
    // 输出的同轮 A/B 中覆盖（coreContextPublishCount > 0 才算覆盖到）。
    qputenv("NOVATERM_MCP_PUBLISHED_SNAPSHOT", "0");
    TerminalContextProvider legacy{&core};
    const auto before = core.publishedContextStatistics().requestCount;
    QVERIFY(legacy.trySnapshot());
    QCOMPARE(core.publishedContextStatistics().requestCount, before);
}

void McpTests::readGrantPrewarmsPublishedSnapshotOnlyOnce()
{
    const auto previous = qgetenv("NOVATERM_MCP_PUBLISHED_SNAPSHOT");
    const auto restore = qScopeGuard([previous] {
        if (previous.isNull()) qunsetenv("NOVATERM_MCP_PUBLISHED_SNAPSHOT");
        else qputenv("NOVATERM_MCP_PUBLISHED_SNAPSHOT", previous);
    });
    qputenv("NOVATERM_MCP_PUBLISHED_SNAPSHOT", "1");
    Fixture fixture;
    QVERIFY(fixture.enableWithoutSessionPermissions());
    const auto entry = fixture.service.directory().entries().first();
    QCOMPARE(entry.state, SessionState::Running);
    const auto before = fixture.core.publishedContextStatistics().requestCount;
    QVERIFY(NovaTerm::Mcp::TestSupport::setGrant(fixture.service.access(), fixture.client, entry, true));
    QCOMPARE(fixture.core.publishedContextStatistics().requestCount, before + 1);
    QVERIFY(NovaTerm::Mcp::TestSupport::setGrant(fixture.service.access(), fixture.client, entry, true));
    QCOMPARE(fixture.core.publishedContextStatistics().requestCount, before + 1);
    QVERIFY(NovaTerm::Mcp::TestSupport::setGrant(fixture.service.access(), fixture.client, entry, true));
    QCOMPARE(fixture.core.publishedContextStatistics().requestCount, before + 1);
    QVERIFY(NovaTerm::Mcp::TestSupport::setGrant(fixture.service.access(), fixture.client, entry, false));
    QVERIFY(NovaTerm::Mcp::TestSupport::setGrant(fixture.service.access(), fixture.client, entry, true));
    QCOMPARE(fixture.core.publishedContextStatistics().requestCount, before + 2);
    qputenv("NOVATERM_MCP_PUBLISHED_SNAPSHOT", "0");
    QVERIFY(NovaTerm::Mcp::TestSupport::setGrant(fixture.service.access(), fixture.client, entry, false));
    QVERIFY(NovaTerm::Mcp::TestSupport::setGrant(fixture.service.access(), fixture.client, entry, true));
    QCOMPARE(fixture.core.publishedContextStatistics().requestCount, before + 2);
}



void McpTests::protocolLifecycleAndOversizedInput()
{
    Fixture f;
    QVERIFY(f.enable());
    QTRY_COMPARE(f.service.status(), QStringLiteral("Listening"));
    Host host;
    QVERIFY(host.start(f.runtime(), f.token()));
    host.send({{"jsonrpc", "2.0"}, {"id", "7"}, {"method", "ping"}});
    host.send({{"jsonrpc", "2.0"}, {"id", 7}, {"method", "ping"}});
    const auto first = host.next().value("id");
    const auto second = host.next().value("id");
    QVERIFY((first == QJsonValue("7") && second == QJsonValue(7))
        || (first == QJsonValue(7) && second == QJsonValue("7")));
    host.send({{"jsonrpc", "2.0"}, {"id", 8}, {"method", "unknown/method"}});
    QCOMPARE(host.next().value("error").toObject().value("code").toInt(), -32601);
    // 原始 HTTP 的 413 另有覆盖。完整上传期间提前拒绝并关闭 TCP，
    // Windows/Qt 也可能将其呈现为连接失败；均不得进入工具调度。
    const auto admitted = f.service.statistics().value("http").toObject().value("acceptedRequests");
    host.send({{"jsonrpc", "2.0"}, {"id", 9}, {"method", "ping"},
        {"params", QJsonObject{{"padding", QString(MaxRequestBytes + 1, QLatin1Char('x'))}}}});
    QTRY_VERIFY_WITH_TIMEOUT(!host.hasPendingRequests(), 5000);
    QVERIFY(host.lastHttpStatus == 413
        || (host.lastHttpStatus == 0 && !host.transportError.isEmpty()));
    QCOMPARE(f.service.statistics().value("http").toObject().value("acceptedRequests"), admitted);
}

void McpTests::instanceSelectionAndDisconnectStayExplicit()
{
    Fixture f;
    QVERIFY(f.enable());
    QTRY_COMPARE(f.service.status(), QStringLiteral("Listening"));
    const auto other = f.runtime() + "/other.json";
    QVERIFY(writePrivateJson(other, {{"instanceId", newId()}, {"transport", "streamable-http"},
        {"endpoint", "http://127.0.0.1:1/mcp"}}));
    Host ambiguous;
    QVERIFY(!ambiguous.start(f.runtime(), f.token()));
    QCOMPARE(ambiguous.selectionError, QStringLiteral("INSTANCE_SELECTION_REQUIRED"));
    const auto configuration = f.service.clientConfiguration()
        .value("mcpServers").toObject().value("novaterm").toObject();
    QCOMPARE(configuration.value("url").toString(), f.service.httpEndpoint());
    Host selected;
    QVERIFY(selected.start(f.runtime(), f.token(), f.service.instanceId()));
    QVERIFY(selected.call("novaterm_list_sessions").value("ok").toBool());
    QVERIFY(QFile::remove(other));
    QVERIFY(f.service.access().setEnabled(false));
    QVERIFY(selected.call("novaterm_list_sessions").isEmpty());
    QVERIFY(!selected.transportError.isEmpty());
    QVERIFY(f.enable());
    QTRY_COMPARE(f.service.status(), QStringLiteral("Listening"));
    // 恢复后显式初始化新 HTTP 会话，不重放旧请求。
    Host replacement;
    QVERIFY(replacement.start(f.runtime(), f.token(), f.service.instanceId()));
    QVERIFY(replacement.call("novaterm_list_sessions").value("ok").toBool());
}

void McpTests::ccSwitchConfigurationIsSingleServerObject()
{
    Fixture f;
    QVERIFY(f.enable());
    QTRY_COMPARE(f.service.status(), QStringLiteral("Listening"));
    const auto configuration = f.service.ccSwitchConfiguration();
    QCOMPARE(configuration.value(QStringLiteral("type")).toString(), QStringLiteral("http"));
    QCOMPARE(configuration.value(QStringLiteral("url")).toString(), f.service.httpEndpoint());
    QVERIFY(!configuration.contains(QStringLiteral("command")));
    QVERIFY(!configuration.contains(QStringLiteral("args")));
    QCOMPARE(configuration.value(QStringLiteral("headers")).toObject()
        .value(QStringLiteral("Authorization")).toString(),
        QStringLiteral("Bearer ") + QString::fromLatin1(f.token()));
    QVERIFY(!configuration.contains(QStringLiteral("novaterm")));
    QVERIFY(!configuration.contains(QStringLiteral("mcpServers")));
    QVERIFY(f.service.clientConfiguration().value(QStringLiteral("mcpServers"))
        .toObject().contains(QStringLiteral("novaterm")));
}

void McpTests::settingsDialogCopiesCcSwitchConfiguration()
{
    eApp->init();
    Fixture f;
    QVERIFY(f.enable());
    QTRY_COMPARE(f.service.status(), QStringLiteral("Listening"));
    QWidget owner;
    QPointer<McpSettingsDialog> dialog = new McpSettingsDialog(&f.service, &owner);
    const auto closeDialog = qScopeGuard([&] { if (dialog) delete dialog.data(); });
    const auto buttons = dialog->findChildren<QPushButton*>();
    const auto button = std::find_if(buttons.cbegin(), buttons.cend(), [](QPushButton* candidate) {
        return candidate->text() == QStringLiteral("Copy for CC Switch");
    });
    QVERIFY(button != buttons.cend());
    auto* clipboard = QApplication::clipboard();
    const auto previousText = clipboard->text();
    const auto restoreClipboard = qScopeGuard([&] { clipboard->setText(previousText); });
    clipboard->setText(QStringLiteral("not a configuration"));
    (*button)->click();
    const auto configuration = QJsonDocument::fromJson(clipboard->text().toUtf8()).object();
    QCOMPARE(configuration.value("type").toString(), QStringLiteral("http"));
    QCOMPARE(configuration.value("url").toString(), f.service.httpEndpoint());
    QCOMPARE(configuration.value("headers").toObject().value("Authorization").toString(),
        QStringLiteral("Bearer ") + QString::fromLatin1(f.token()));
    QVERIFY(!configuration.contains("mcpServers"));
    QVERIFY(!configuration.contains("novaterm"));
}

void McpTests::settingsDialogExplainsCopyFailure()
{
    eApp->init();
    const auto buttonByText = [](McpSettingsDialog& dialog, const QString& text) -> QPushButton* {
        const auto buttons = dialog.findChildren<QPushButton*>();
        const auto found = std::find_if(buttons.cbegin(), buttons.cend(),
            [&text](QPushButton* candidate) { return candidate->text() == text; });
        return found == buttons.cend() ? nullptr : *found;
    };

    // 未启用时复制配置应提示先启用，而不是落到通用“操作失败”。
    {
        Fixture f(false);
        QWidget owner;
        McpSettingsDialog dialog(&f.service, &owner);
        auto* status = dialog.findChild<QLabel*>(QStringLiteral("mcpStatus"));
        QVERIFY(status);
        auto* copy = buttonByText(dialog, QStringLiteral("Copy MCP configuration"));
        QVERIFY(copy);
        QVERIFY(copy->isEnabled());
        copy->click();
        QVERIFY2(status->text().contains(QStringLiteral("启用")), qPrintable(status->text()));
    }

    // 端口被另一个实例占用时，应明确报告端口冲突和处置方式。
    {
        QTcpServer blocker;
        QVERIFY(blocker.listen(QHostAddress::LocalHost, 0));
        QTemporaryDir root;
        QVERIFY(root.isValid());
        const QString stateDir = root.path() + "/state";
        QVERIFY(QDir().mkpath(stateDir));
        QFile accessFile(stateDir + "/access.json");
        QVERIFY(accessFile.open(QIODevice::WriteOnly));
        const QJsonObject accessSnapshot{
            {"version", 2},
            {"revision", "1"},
            {"enabled", true},
            {"access", QJsonObject{{"id", QStringLiteral("00000000-0000-4000-8000-000000000001")},
                                   {"digest", QString(64, QLatin1Char('a'))},
                                   {"persistent", true}}},
            {"elevationReferences", QJsonArray{}},
            {"elevationRevision", "0"}};
        const QByteArray snapshotBytes =
            QJsonDocument(accessSnapshot).toJson(QJsonDocument::Compact);
        QCOMPARE(accessFile.write(snapshotBytes), qint64(snapshotBytes.size()));
        accessFile.close();
        Service service(stateDir, root.path() + "/instances",
            std::make_unique<MemoryCredentialStore>(), nullptr, blocker.serverPort());
        QVERIFY(service.access().enabled());
        QTRY_COMPARE(service.status(), QStringLiteral("HTTP startup failed"));
        QWidget owner;
        McpSettingsDialog dialog(&service, &owner);
        auto* status = dialog.findChild<QLabel*>(QStringLiteral("mcpStatus"));
        QVERIFY(status);
        auto* copy = buttonByText(dialog, QStringLiteral("Copy MCP configuration"));
        auto* copyForCcSwitch = buttonByText(dialog, QStringLiteral("Copy for CC Switch"));
        QVERIFY(copy);
        QVERIFY(copyForCcSwitch);
        QVERIFY2(!copy->isEnabled(), "startup failure must disable copy configuration");
        QVERIFY2(!copyForCcSwitch->isEnabled(), "startup failure must disable CC Switch copy");
        QVERIFY2(status->text().contains(QStringLiteral("端口")), qPrintable(status->text()));
        QVERIFY2(status->text().contains(QString::number(blocker.serverPort())),
                 qPrintable(status->text()));
    }
}

void McpTests::tokenSigningAndAuthentication()
{
    const auto secret = randomBytes();
    auto token = signToken({{"scope", "test"}}, secret);
    QVERIFY(verifyToken(token, secret));
    QVERIFY(!verifyToken(token, randomBytes()));
    token[4] = token[4] == 'x' ? 'y' : 'x';
    QVERIFY(!verifyToken(token, secret));
}

void McpTests::rejectsDangerousAndOversizedArguments()
{
    QCOMPARE(ToolCodec::catalog().size(), 20);
    const QJsonObject identity{{"sessionId", newId()}, {"epoch", "epoch"}};
    auto arguments = identity;
    arguments.insert("command", "rm -rf /");
    QVERIFY(!TestSupport::validateBusinessArguments("novaterm_read_context", arguments).isEmpty());
    arguments = identity;
    arguments.insert("maxBytes", MaxTextBytes + 1);
    QVERIFY(!TestSupport::validateBusinessArguments("novaterm_read_context", arguments).isEmpty());
    arguments = identity;
    arguments.insert("maxLines", 0.5);
    QVERIFY(!TestSupport::validateBusinessArguments("novaterm_read_context", arguments).isEmpty());
    qsizetype remaining = 5;
    bool truncated = false;
    const auto result = outputText(QStringLiteral("中文测试").toUtf8(), remaining, truncated);
    QCOMPARE(result, QStringLiteral("中"));
    QVERIFY(truncated);
    QVERIFY(result.toUtf8().size() <= 5);
}

void McpTests::nonblockingSnapshotPreservesIndependentProgress()
{
    TerminalCore core(20, 4);
    core.writeInput("first\r\nsecond\r\n");
    QVERIFY(core.waitForIdle());
    TerminalContextProvider provider(&core);
    const auto first = provider.trySnapshot();
    QVERIFY(first);
    const auto second = provider.trySnapshot();
    QCOMPARE(first.get(), second.get());
    QVERIFY(!first->entries.empty());
    auto before = first->state.revision;
    core.writeInput("third\r\n");
    QVERIFY(core.waitForIdle());
    auto after = provider.trySnapshot();
    QVERIFY(after && after->state.revision > before);
    QCOMPARE(first->state.revision, before);
}

void McpTests::httpRequiresRunningApplication()
{
    QTemporaryDir directory;
    Host host;
    QVERIFY(!host.start(directory.path(), {}));
    QCOMPARE(host.selectionError, QStringLiteral("APP_NOT_RUNNING"));
}

namespace {
struct HttpResult {
    int status{0};
    QJsonObject message;
    QByteArray session;
};
HttpResult httpPost(Service& service, QByteArray token, QJsonObject message,
                    QByteArray session = {}, QByteArray origin = {})
{
    QNetworkAccessManager network;
    QNetworkRequest request{QUrl(service.httpEndpoint())};
    request.setTransferTimeout(std::chrono::seconds(5));
    request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    request.setRawHeader("Accept", "application/json, text/event-stream");
    if (!token.isEmpty()) request.setRawHeader("Authorization", "Bearer " + token);
    if (!session.isEmpty()) {
        request.setRawHeader("Mcp-Session-Id", session);
        request.setRawHeader("MCP-Protocol-Version", ProtocolVersion);
    }
    if (!origin.isEmpty()) request.setRawHeader("Origin", origin);
    auto* reply = network.post(request, QJsonDocument(message).toJson(QJsonDocument::Compact));
    QEventLoop loop;
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QTimer::singleShot(5000, &loop, &QEventLoop::quit);
    if (!reply->isFinished()) loop.exec();
    if (!reply->isFinished()) reply->abort();
    const bool transferFailed = reply->error() != QNetworkReply::NoError
        && reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() < 400;
    const auto bytes = !transferFailed && reply->isOpen() ? reply->readAll() : QByteArray{};
    QJsonObject result = QJsonDocument::fromJson(bytes).object();
    if (reply->rawHeader("Content-Type").startsWith("text/event-stream")) {
        for (auto line : bytes.split('\n')) {
            if (line.startsWith("data:")) {
                const auto parsed = QJsonDocument::fromJson(line.mid(5).trimmed()).object();
                if (!parsed.isEmpty()) result = parsed;
            }
        }
    }
    const HttpResult response{reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt(), result,
        reply->rawHeader("Mcp-Session-Id")};
    reply->deleteLater();
    return response;
}
QJsonObject httpInitialize()
{
    return {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "initialize"},
        {"params", QJsonObject{{"protocolVersion", ProtocolVersion}, {"capabilities", QJsonObject{}},
            {"clientInfo", QJsonObject{{"name", "HTTP fixture"}, {"version", "1"}}}}}};
}
}
void McpTests::httpConfigurationUsesApplicationEndpoint()
{
    Fixture f;
    QVERIFY(f.enable());
    QTRY_COMPARE(f.service.status(), QStringLiteral("Listening"));
    QVERIFY(!f.service.httpEndpoint().isEmpty());
    const auto config = f.service.ccSwitchConfiguration();
    QCOMPARE(config.value("type").toString(), QStringLiteral("http"));
    QCOMPARE(config.value("url").toString(), f.service.httpEndpoint());
    QVERIFY(!config.contains("command"));
    QCOMPARE(config.value("headers").toObject().value("Authorization").toString(),
        QStringLiteral("Bearer ") + QString::fromLatin1(f.token()));
}
void McpTests::httpInitializedSessionReadsWithAuthorization()
{
    Fixture f;
    QVERIFY(f.enable());
    QTRY_COMPARE(f.service.status(), QStringLiteral("Listening"));
    QVERIFY(!f.service.httpEndpoint().isEmpty());
    const auto initialized = httpPost(f.service, f.token(), httpInitialize());
    QCOMPARE(initialized.status, 200);
    QVERIFY(!initialized.session.isEmpty());
    QCOMPARE(initialized.message.value("result").toObject().value("protocolVersion").toString(),
        QString::fromLatin1(ProtocolVersion));
    const auto notification = httpPost(f.service, f.token(),
        {{"jsonrpc", "2.0"}, {"method", "notifications/initialized"}}, initialized.session);
    QCOMPARE(notification.status, 202);
    const auto listed = httpPost(f.service, f.token(),
        {{"jsonrpc", "2.0"}, {"id", 2}, {"method", "tools/call"},
         {"params", QJsonObject{{"name", "novaterm_list_sessions"}, {"arguments", TestSupport::withToolPresentation("novaterm_list_sessions", {})}}}},
        initialized.session);
    QCOMPARE(listed.status, 200);
    QVERIFY(listed.message.value("result").toObject().value("structuredContent").toObject()
        .value("ok").toBool());
}
void McpTests::httpFileResourcesAreIndependentAndBound_data()
{
    QTest::addColumn<QString>("version");
    QTest::newRow("2025") << QString(ProtocolVersion);
    QTest::newRow("2026") << QString("2026-07-28");
}
void McpTests::httpSerialFileTargetsAreIndependentAndBound_data()
{
    QTest::addColumn<QString>("version");
    QTest::newRow("2025") << QString(ProtocolVersion);
    QTest::newRow("2026") << QString("2026-07-28");
}
void McpTests::httpSerialFileTargetsAreIndependentAndBound()
{
    QFETCH(QString, version);
    Fixture f; QVERIFY(f.enableWithoutSessionPermissions()); f.makeSerial();
    Host host; QVERIFY(host.start(f.runtime(), f.token(), {}, false, version));
    QVERIFY(!host.call("novaterm_list_serial_file_targets", {}).value("ok").toBool());
    QCOMPARE(f.serial->pendingWriteBytes(), qint64(0));
}

void McpTests::httpSerialFileUploadRoutesIndependentAuthority_data()
{
    QTest::addColumn<QString>("version");
    QTest::newRow("2025") << QString(ProtocolVersion);
    QTest::newRow("2026") << QString("2026-07-28");
}
void McpTests::httpSerialFileUploadRoutesIndependentAuthority()
{
    QFETCH(QString, version);
    Fixture f; QVERIFY(f.enableWithoutSessionPermissions()); f.makeSerial();
    QVERIFY(f.grantFileTransfer());
    const auto entry = f.service.directory().entries().first();
    QVERIFY(!f.service.access().canRead(f.client, entry));
    QJsonObject arguments{{"sessionId", entry.id}, {"epoch", entry.epoch},
        {"localPath", f.root.filePath("missing-artifact.bin")}, {"operationId", newId()}};
    Host host; QVERIFY(host.start(f.runtime(), f.token(), {}, false, version));
    const auto challenge = host.call("novaterm_upload_serial_file", arguments);
    QVERIFY(challenge.value("ok").toBool());
    QCOMPARE(challenge.value("data").toObject().value("state").toString(), QString("confirmation_required"));
    QCOMPARE(f.serial->pendingWriteBytes(), qint64(0));
    arguments.insert("confirmationToken", challenge.value("data").toObject().value("confirmationToken"));
    arguments.insert("confirmed", true);
    const auto accepted = host.call("novaterm_upload_serial_file", arguments);
    QVERIFY2(accepted.value("ok").toBool(), QJsonDocument(accepted).toJson().constData());
    const auto transfer = accepted.value("data").toObject().value("transferId").toString(); QVERIFY(!transfer.isEmpty());
    const QJsonObject query{{"transferId", transfer}};
    // Exercise the real Service/Session/controller/worker route. A missing source
    // settles asynchronously before any protocol output or physical UART access.
    QJsonObject finished;
    QTRY_VERIFY_WITH_TIMEOUT(([&] {
        const auto response = host.call("novaterm_query_serial_transfer", query);
        if (!response.value("ok").toBool()) return false;
        finished = response.value("data").toObject();
        return finished.value("state").toString() == "failed";
    })(), 5000);
    QCOMPARE(finished.value("errorCode").toString(), QString("TRANSFER_LOCAL_NOT_FOUND"));
    QCOMPARE(finished.value("sessionId").toString(), entry.id);
    QCOMPARE(finished.value("epoch").toString(), entry.epoch);
    QCOMPARE(finished.value("operationId"), arguments.value("operationId"));
    QCOMPARE(finished.value("protocol").toString(), QString("zmodem"));
    QVERIFY(!finished.value("fileConfirmed").toBool()); QVERIFY(!finished.value("protocolCompleted").toBool());
    QCOMPARE(finished.value("completedFiles").toInt(-1), 0);
    QCOMPARE(finished.value("confirmedBytes").toInt(-1), 0);
    QVERIFY(finished.value("totalBytes").isNull());
    QCOMPARE(finished.value("remotePublication").toString(), QString("unknown"));
    QVERIFY(!finished.value("contentVerified").toBool(true));
    QVERIFY(!QJsonDocument(finished).toJson().contains(f.root.path().toUtf8()));
    QCOMPARE(host.call("novaterm_upload_serial_file", arguments).value("data").toObject(), finished);
    auto conflict = arguments; conflict.insert("remoteName", "different.bin");
    QCOMPARE(host.call("novaterm_upload_serial_file", conflict).value("error").toObject().value("code").toString(),
        QString("TARGET_OPERATION_CONFLICT"));
    Host outsider; QVERIFY(outsider.start(f.runtime(), f.service.access().exportToken().value(), {}, false, version));
    QCOMPARE(outsider.call("novaterm_upload_serial_file", arguments).value("data").toObject(), finished);
    for (const auto* tool : {"novaterm_query_serial_transfer", "novaterm_cancel_serial_transfer"})
        QCOMPARE(outsider.call(tool, query).value("data").toObject(), finished);
    Host unauthorized; QVERIFY(!unauthorized.start(f.runtime(), QByteArray(64, 'z'), {}, false, version));
    QCOMPARE(unauthorized.lastHttpStatus, 401);
    const auto cancelled = host.call("novaterm_cancel_serial_transfer", query);
    QVERIFY(cancelled.value("ok").toBool()); QCOMPARE(cancelled.value("data").toObject(), finished);
    f.serial->disconnect();
    arguments.insert("operationId", newId());
    arguments.remove("confirmationToken"); arguments.remove("confirmed");
    QVERIFY(!host.call("novaterm_upload_serial_file", arguments).value("ok").toBool());
    QCOMPARE(host.call("novaterm_query_serial_transfer", query).value("data").toObject(), finished);
    QVERIFY(!f.service.access().canRead(f.client, entry));
    QCOMPARE(f.serial->pendingWriteBytes(), qint64(0));
}
void McpTests::serialFileTargetsRejectChangedConnection_data()
{
    QTest::addColumn<int>("change");
    for (int change = 0; change < 6; ++change)
        QTest::newRow(qPrintable(QString::number(change))) << change;
}
void McpTests::serialFileTargetsRejectChangedConnection()
{
    QFETCH(int, change);
    Fixture f; QVERIFY(f.enableWithoutSessionPermissions()); f.makeSerial();
    const auto id = f.session.id().toString(QUuid::WithoutBraces);
    const auto original = SerialFileTransfers::liveBinding(f.service.directory(), id); QVERIFY(original);
    if (change == 0) SerialTransportIoTestAccess::connected(*f.serial);
    if (change == 1) SerialTransportIoTestAccess::changeConfig(*f.serial);
    if (change == 2) SerialTransportIoTestAccess::closePending(*f.serial);
    if (change == 3) SerialTransportIoTestAccess::ioClosed(*f.serial);
    if (change == 4) f.makeSerial();
    if (change == 5) { f.service.directory().remove(&f.session); f.service.directory().add(&f.session); }
    const auto current = SerialFileTransfers::liveBinding(f.service.directory(), id);
    QVERIFY(!current || !sameTransferBinding(*original, *current));
    SerialTransportIoTestAccess::sevenDataBits(*f.serial);
    QVERIFY(!SerialFileTransfers::liveBinding(f.service.directory(), id));
}
void McpTests::httpFileOverwriteRequiresExplicitIntent_data()
{
    QTest::addColumn<QString>("version"); QTest::addColumn<bool>("download");
    QTest::newRow("2025-upload") << QString(ProtocolVersion) << false;
    QTest::newRow("2025-download") << QString(ProtocolVersion) << true;
    QTest::newRow("2026-upload") << QString("2026-07-28") << false;
    QTest::newRow("2026-download") << QString("2026-07-28") << true;
}
void McpTests::httpFileOverwriteRequiresExplicitIntent()
{
    QFETCH(QString, version); QFETCH(bool, download);
    Fixture f; QVERIFY(f.enableWithoutSessionPermissions()); f.makeSsh();
    QVERIFY(f.grantFileTransfer());
    const auto entry = f.service.directory().entries().first();
    QVERIFY(!f.service.access().canRead(f.client, entry));
    QList<SftpFileUploadRequest> requests;
    QList<FileTransfers::Delivery> deliveries;
    f.service.setFileUploadStarter([&](TerminalSession&, const SftpFileUploadRequest& request, FileTransfers::Delivery delivery) {
        requests.append(request); deliveries.append(std::move(delivery)); return true;
    });
    auto args = f.identity();
    args.insert("localPath", f.root.filePath("files/result.bin"));
    args.insert("remotePath", "/board/files/result.bin"); args.insert("operationId", newId());
    const auto tool = download ? "novaterm_download_file" : "novaterm_upload_file";
    Host host; QVERIFY(host.start(f.runtime(), f.token(), {}, false, version));
    auto first = host.call(tool, args); QVERIFY(first.value("ok").toBool());
    if (!download) {
        QCOMPARE(first.value("data").toObject().value("state").toString(), QString("confirmation_required"));
        QVERIFY(requests.isEmpty());
        args.insert("confirmationToken", first.value("data").toObject().value("confirmationToken"));
        args.insert("confirmed", true); first = host.call(tool, args); QVERIFY(first.value("ok").toBool());
    }
    QCOMPARE(requests.size(), 1); QVERIFY(!requests.first().overwrite);
    args.insert("overwrite", false);
    QCOMPARE(host.call(tool, args).value("data"), first.value("data")); QCOMPARE(requests.size(), 1);
    args.insert("overwrite", true);
    QCOMPARE(host.call(tool, args).value("error").toObject().value("code").toString(), QString("TARGET_OPERATION_CONFLICT"));
    SftpFileUploadResult stopped; stopped.requestId = requests.first().requestId;
    stopped.errorCode = "TRANSFER_CANCELLED"; requests.first().control->cancel(); deliveries.first().finished(stopped);
    args.insert("operationId", newId());
    args.remove("confirmationToken"); args.remove("confirmed");
    auto second = host.call(tool, args); QVERIFY(second.value("ok").toBool());
    if (!download) {
        QCOMPARE(second.value("data").toObject().value("state").toString(), QString("confirmation_required"));
        QCOMPARE(requests.size(), 1);
        args.insert("confirmationToken", second.value("data").toObject().value("confirmationToken"));
        args.insert("confirmed", true); second = host.call(tool, args); QVERIFY(second.value("ok").toBool());
    }
    QCOMPARE(requests.size(), 2); QVERIFY(requests.last().overwrite);
    const auto id = second.value("data").toObject().value("transferId").toString(); QVERIFY(!id.isEmpty());
    QCOMPARE(host.call(tool, args).value("data").toObject().value("transferId").toString(), id);
    QCOMPARE(requests.size(), 2);
    requests.last().control->state = SftpFileUploadControl::State::Publishing;
    SftpFileUploadResult published; published.requestId = requests.last().requestId; published.totalBytes = 7;
    published.transferredBytes = 7; published.published = true; published.publication = "published"; published.temporary = "removed";
    deliveries.last().finished(published);
    const auto cancelled = host.call("novaterm_cancel_transfer", {{"transferId", id}}).value("data").toObject();
    QVERIFY(cancelled.value("published").toBool()); QCOMPARE(cancelled.value("state").toString(), QString("completed"));
    QCOMPARE(SshTransportTestAccess::queued(*f.ssh), 0);
}
void McpTests::httpFileDownloadUsesSharedTransferLifecycle_data()
{
    QTest::addColumn<QString>("version");
    QTest::newRow("2025") << QString(ProtocolVersion);
    QTest::newRow("2026") << QString("2026-07-28");
}
void McpTests::httpFileDownloadUsesSharedTransferLifecycle()
{
    QFETCH(QString, version);
    Fixture f; QVERIFY(f.enableWithoutSessionPermissions()); f.makeSsh();
    QVERIFY(f.grantFileTransfer());
    const auto entry = f.service.directory().entries().first();
    QVERIFY(!f.service.access().canRead(f.client, entry));
    int starts = 0;
    std::optional<SftpFileUploadRequest> request;
    std::optional<FileTransfers::Delivery> delivery;
    f.service.setFileUploadStarter([&](TerminalSession&, const SftpFileUploadRequest& started, FileTransfers::Delivery done) {
        ++starts; request = started; delivery = std::move(done); return true;
    });
    auto arguments = f.identity();
    arguments.insert("localPath", f.root.filePath("downloads/result.bin"));
    arguments.insert("remotePath", "/board/results/result.bin");
    arguments.insert("operationId", newId());
    Host host; QVERIFY(host.start(f.runtime(), f.token(), {}, false, version));
    const auto accepted = host.call("novaterm_download_file", arguments);
    QVERIFY2(accepted.value("ok").toBool(), QJsonDocument(accepted).toJson().constData());
    QCOMPARE(starts, 1); QVERIFY(request); QVERIFY(delivery);
    QCOMPARE(request->direction, SftpFileTransferDirection::Download);
    const auto id = accepted.value("data").toObject().value("transferId").toString(); QVERIFY(!id.isEmpty());
    const QJsonObject query{{"transferId", id}};
    delivery->progress(3, 7);
    QCOMPARE(host.call("novaterm_query_transfer", query).value("data").toObject().value("state").toString(), QString("downloading"));
    QCOMPARE(host.call("novaterm_download_file", arguments).value("data").toObject().value("transferId").toString(), id);
    QCOMPARE(starts, 1);
    QCOMPARE(host.call("novaterm_upload_file", arguments).value("error").toObject().value("code").toString(), QString("TARGET_OPERATION_CONFLICT"));
    Host outsider; QVERIFY(outsider.start(f.runtime(), f.service.access().exportToken().value(), {}, false, version));
    QCOMPARE(outsider.call("novaterm_query_transfer", query).value("data").toObject().value("state").toString(), QString("downloading"));
    Host unauthorized; QVERIFY(!unauthorized.start(f.runtime(), QByteArray(64, 'z'), {}, false, version));
    QCOMPARE(unauthorized.lastHttpStatus, 401);
    f.ssh->disconnect();
    request->control->state = SftpFileUploadControl::State::AwaitingPublication;
    delivery->publicationReady();
    QCOMPARE(request->control->state.load(), SftpFileUploadControl::State::Cancelled);
    SftpFileUploadResult result;
    result.requestId = request->requestId; result.transferredBytes = 3; result.totalBytes = 7;
    result.temporary = "removed"; result.errorCode = "TRANSFER_CANCELLED";
    delivery->finished(result);
    const auto cancelled = host.call("novaterm_cancel_transfer", query).value("data").toObject();
    QCOMPARE(cancelled.value("state").toString(), QString("failed"));
    QCOMPARE(cancelled.value("errorCode").toString(), QString("PERMISSION_DENIED"));
    QVERIFY(!cancelled.value("published").toBool()); QCOMPARE(cancelled.value("transferredBytes").toInt(), 3);
    QCOMPARE(starts, 1); QCOMPARE(SshTransportTestAccess::queued(*f.ssh), 0);
}
void McpTests::httpFileUploadConfirmationBoundAndRemembered_data()
{
    QTest::addColumn<QString>("version");
    QTest::newRow("2025") << QString(ProtocolVersion);
    QTest::newRow("2026") << QString("2026-07-28");
}
void McpTests::httpFileUploadConfirmationBoundAndRemembered()
{
    QFETCH(QString, version);
    Fixture f; QVERIFY(f.enableWithoutSessionPermissions()); f.makeSsh();
    QVERIFY(f.grantFileTransfer());
    QList<SftpFileUploadRequest> requests;
    QList<FileTransfers::Delivery> deliveries;
    f.service.setFileUploadStarter([&](TerminalSession&, const SftpFileUploadRequest& request, FileTransfers::Delivery delivery) {
        requests.append(request); deliveries.append(std::move(delivery)); return true;
    });
    Host host; QVERIFY(host.start(f.runtime(), f.token(), {}, false, version));
    auto arguments = f.identity();
    arguments.insert("localPath", f.root.filePath("build output/module-测试.ko"));
    arguments.insert("remotePath", "/tmp/nvt-builds/module-测试.ko");
    arguments.insert("operationId", newId());
    const auto initial = host.call("novaterm_upload_file", arguments);
    QVERIFY2(initial.value("ok").toBool(), QJsonDocument(initial).toJson().constData());
    const auto challenge = initial.value("data").toObject();
    QCOMPARE(challenge.value("state").toString(), QString("confirmation_required"));
    QCOMPARE(challenge.value("localPath"), arguments.value("localPath"));
    QCOMPARE(challenge.value("remotePath"), arguments.value("remotePath"));
    const auto token = challenge.value("confirmationToken").toString(); QVERIFY(!token.isEmpty());
    QVERIFY(requests.isEmpty());
    QCOMPARE(host.call("novaterm_upload_file", arguments).value("data").toObject().value("confirmationToken").toString(), token);
    auto forged = arguments; forged.insert("confirmationToken", "forged-token"); forged.insert("confirmed", true);
    QCOMPARE(host.call("novaterm_upload_file", forged).value("error").toObject().value("code").toString(), QString("UPLOAD_CONFIRMATION_STALE"));
    auto changed = arguments; changed.insert("remotePath", "/tmp/nvt-builds/other.ko");
    QCOMPARE(host.call("novaterm_upload_file", changed).value("error").toObject().value("code").toString(), QString("TARGET_OPERATION_CONFLICT"));
    QVERIFY(requests.isEmpty());
    arguments.insert("confirmationToken", token); arguments.insert("confirmed", true);
    const auto accepted = host.call("novaterm_upload_file", arguments);
    QVERIFY2(accepted.value("ok").toBool(), QJsonDocument(accepted).toJson().constData());
    const auto transfer = accepted.value("data").toObject().value("transferId").toString(); QVERIFY(!transfer.isEmpty());
    QCOMPARE(requests.size(), 1);
    QCOMPARE(host.call("novaterm_upload_file", arguments).value("data").toObject().value("transferId").toString(), transfer);
    QCOMPARE(requests.size(), 1);
    const auto finishLast = [&] {
        SftpFileUploadResult result; result.requestId = requests.last().requestId;
        result.published = true; result.publication = "published"; result.temporary = "removed";
        deliveries.last().finished(result);
    };
    finishLast();
    arguments.insert("operationId", newId()); arguments.remove("confirmationToken"); arguments.remove("confirmed");
    const auto remembered = host.call("novaterm_upload_file", arguments);
    QVERIFY2(remembered.value("ok").toBool(), QJsonDocument(remembered).toJson().constData());
    QVERIFY(!remembered.value("data").toObject().value("transferId").toString().isEmpty());
    QCOMPARE(requests.size(), 2); finishLast();
    changed = arguments; changed.insert("operationId", newId()); changed.insert("remotePath", "/tmp/nvt-builds/other.ko");
    QCOMPARE(host.call("novaterm_upload_file", changed).value("data").toObject().value("state").toString(), QString("confirmation_required"));
    changed = arguments; changed.insert("operationId", newId()); changed.insert("overwrite", true);
    QCOMPARE(host.call("novaterm_upload_file", changed).value("data").toObject().value("state").toString(), QString("confirmation_required"));
    QCOMPARE(requests.size(), 2);
    McpSettingsDialog settings(&f.service, nullptr);
    QVERIFY(!settings.findChild<QPushButton*>("mcpFileResourceSharing"));
    auto* clearMemory = settings.findChild<QPushButton*>("mcpClearUploadMemory"); QVERIFY(clearMemory);
    clearMemory->click();
    arguments.insert("operationId", newId());
    const auto cleared = host.call("novaterm_upload_file", arguments).value("data").toObject();
    QCOMPARE(cleared.value("state").toString(), QString("confirmation_required"));
    arguments.insert("confirmationToken", cleared.value("confirmationToken")); arguments.insert("confirmed", false);
    QCOMPARE(host.call("novaterm_upload_file", arguments).value("data").toObject().value("state").toString(), QString("declined"));
    QCOMPARE(requests.size(), 2);
    arguments.insert("operationId", newId()); arguments.remove("confirmationToken"); arguments.remove("confirmed");
    const auto pending = host.call("novaterm_upload_file", arguments).value("data").toObject();
    QCOMPARE(pending.value("state").toString(), QString("confirmation_required"));
    arguments.insert("confirmationToken", pending.value("confirmationToken")); arguments.insert("confirmed", true);
    f.ssh->disconnect();
    QVERIFY(!host.call("novaterm_upload_file", arguments).value("ok").toBool());
    QCOMPARE(requests.size(), 2); QCOMPARE(SshTransportTestAccess::queued(*f.ssh), 0);
}

void McpTests::httpFileResourcesAreIndependentAndBound()
{
    QFETCH(QString, version);
    Fixture f; QVERIFY(f.enableWithoutSessionPermissions()); f.makeSsh();
    Host host; QVERIFY(host.start(f.runtime(), f.token(), {}, false, version));
    QVERIFY(!host.call("novaterm_list_file_resources", {}).value("ok").toBool());
    QCOMPARE(SshTransportTestAccess::queued(*f.ssh), 0);
}

void McpTests::httpFileUploadIsIndependentOfTerminalPermissions_data()
{
    QTest::addColumn<QString>("version");
    QTest::newRow("2025") << QString(ProtocolVersion);
    QTest::newRow("2026") << QString("2026-07-28");
}
void McpTests::httpFileUploadIsIndependentOfTerminalPermissions()
{
    QFETCH(QString, version);
    Fixture f; QVERIFY(f.enableWithoutSessionPermissions()); f.makeSsh();
    QVERIFY(f.grantFileTransfer());
    const auto entry = f.service.directory().entries().first();
    int uploads = 0;
    std::optional<SftpFileUploadRequest> started;
    std::optional<FileTransfers::Delivery> delivery;
    f.service.setFileUploadStarter([&](TerminalSession&, const SftpFileUploadRequest& request, FileTransfers::Delivery done) {
        ++uploads; started = request; delivery = std::move(done); return true;
    });
    Host host; QVERIFY(host.start(f.runtime(), f.token(), {}, false, version));
    auto arguments = f.identity();
    arguments.insert("localPath", f.root.filePath("build/module.ko"));
    arguments.insert("remotePath", "/tmp/nvt-builds/module-build-123.ko");
    arguments.insert("operationId", newId());
    const auto challenge = host.call("novaterm_upload_file", arguments);
    QCOMPARE(challenge.value("data").toObject().value("state").toString(), QString("confirmation_required"));
    QCOMPARE(uploads, 0);
    arguments.insert("confirmationToken", challenge.value("data").toObject().value("confirmationToken"));
    arguments.insert("confirmed", true);
    const auto response = host.call("novaterm_upload_file", arguments);
    QVERIFY2(response.value("ok").toBool(), QJsonDocument(response).toJson().constData());
    const auto transfer = response.value("data").toObject().value("transferId").toString();
    QVERIFY(!transfer.isEmpty()); QCOMPARE(uploads, 1);
    QVERIFY(!f.service.access().canRead(f.client, entry));
    QVERIFY(started && delivery);
    delivery->progress(3, 7);
    const auto progress = host.call("novaterm_query_transfer", {{"transferId", transfer}}).value("data").toObject();
    QCOMPARE(progress.value("transferredBytes").toInt(), 3); QCOMPARE(uploads, 1);
    QVERIFY(!progress.value("published").toBool());
    QVERIFY(host.call("novaterm_cancel_transfer", {{"transferId", transfer}}).value("ok").toBool());
    QCOMPARE(started->control->state.load(), SftpFileUploadControl::State::Cancelled);
    SftpFileUploadResult result; result.requestId = started->requestId;
    result.transferredBytes = 3; result.totalBytes = 7; result.temporary = "removed";
    result.errorCode = "TRANSFER_CANCELLED"; delivery->finished(result);
    const auto cancelled = host.call("novaterm_query_transfer", {{"transferId", transfer}}).value("data").toObject();
    QCOMPARE(cancelled.value("state").toString(), QString("cancelled"));
    QCOMPARE(cancelled.value("publication").toString(), QString("not_started"));
    QCOMPARE(uploads, 1); QCOMPARE(SshTransportTestAccess::queued(*f.ssh), 0);
}
void McpTests::fileResourceWindowUsesSharedAccess_data()
{
    QTest::addColumn<int>("scenario");
    QTest::newRow("shared-access-and-modal") << 0;
    QTest::newRow("token-reset") << 1;
    QTest::newRow("reuse-shared-access-window") << 2;
}
void McpTests::fileResourceWindowUsesSharedAccess()
{
    QFETCH(int, scenario);
    Fixture f; QVERIFY(f.enableWithoutSessionPermissions());
    McpSettingsDialog settings(&f.service, nullptr); settings.show();
    QVERIFY(!settings.findChild<QPushButton*>("mcpFileResourceSharing"));
    if (scenario == 1) QVERIFY(f.service.access().rotateToken());
    if (scenario == 2) { settings.hide(); settings.show(); }
    QCoreApplication::processEvents();
    QVERIFY(!settings.findChild<QPushButton*>("mcpFileResourceSharing"));
}

void McpTests::httpRejectsMissingTokenAndForeignOrigin()
{
    Fixture f;
    QVERIFY(f.enable());
    QTRY_COMPARE(f.service.status(), QStringLiteral("Listening"));
    QVERIFY(!f.service.httpEndpoint().isEmpty());
    QCOMPARE(httpPost(f.service, {}, httpInitialize()).status, 401);
    QCOMPARE(httpPost(f.service, f.token(), httpInitialize(), {}, "http://evil.invalid").status, 403);
}

void McpTests::httpRequestsFailWhenApplicationStops()
{
    Fixture f;
    QVERIFY(f.enable());
    QTRY_COMPARE(f.service.status(), QStringLiteral("Listening"));
    Host host;
    QVERIFY(host.start(f.runtime(), f.token()));
    QVERIFY(host.call("novaterm_list_sessions").value("ok").toBool());
    f.service.stop();
    QVERIFY(host.call("novaterm_list_sessions").isEmpty());
    QVERIFY(!host.transportError.isEmpty());
}

void McpTests::httpInitializedSessionStopsWithApplication()
{
    Fixture f;
    QVERIFY(f.enable());
    QTRY_COMPARE(f.service.status(), QStringLiteral("Listening"));
    Host host;
    QVERIFY(host.start(f.runtime(), f.token()));
    f.service.stop();
    host.send({{"jsonrpc", "2.0"}, {"id", 2}, {"method", "ping"}});
    QVERIFY(host.next().isEmpty());
    QVERIFY(!host.transportError.isEmpty());
}

void McpTests::httpClientReleasesLegacySession()
{
    Fixture f;
    QVERIFY(f.enable());
    QTRY_COMPARE(f.service.status(), QStringLiteral("Listening"));
    QCOMPARE(f.service.statistics().value("activeClients").toInt(), 0);
    {
        Host host;
        QVERIFY(host.start(f.runtime(), f.token()));
        QCOMPARE(f.service.statistics().value("activeClients").toInt(), 1);
    }
    // HTTP socket 断开不足以结束 2025 逻辑会话；客户端析构应 DELETE。
    QTRY_COMPARE(f.service.statistics().value("activeClients").toInt(), 0);
}

void McpTests::httpClientConnectsAfterApplicationStarts()
{
    Fixture f;
    Host offline;
    QVERIFY(!offline.start(f.runtime(), f.token()));
    QCOMPARE(offline.selectionError, QStringLiteral("APP_NOT_RUNNING"));
    QVERIFY(f.enable());
    QTRY_COMPARE(f.service.status(), QStringLiteral("Listening"));
    Host host;
    QVERIFY(host.start(f.runtime(), f.token()));
    QVERIFY(host.call("novaterm_list_sessions").value("ok").toBool());
}


void McpTests::readSearchAndClientIsolation()
{
    Fixture f;
    QVERIFY(f.enable());
    QTRY_COMPARE(f.service.status(), QStringLiteral("Listening"));
    f.core.writeInput("build ok\r\nERROR sample\r\n");
    QVERIFY(f.core.waitForIdle());
    Host a, b;
    QVERIFY(a.start(f.runtime(), f.token()));
    QVERIFY(b.start(f.runtime(), f.token()));
    const auto sessions = a.call("novaterm_list_sessions").value("data").toObject().value("sessions").toArray();
    QCOMPARE(sessions.size(), 1);
    auto arguments = f.identity();
    const auto first = a.call("novaterm_read_context", arguments);
    QVERIFY2(first.value("ok").toBool(), qPrintable(QJsonDocument(first).toJson()));
    const auto second = b.call("novaterm_read_context", arguments);
    const auto one = first.value("data").toObject();
    const auto two = second.value("data").toObject();
    QCOMPARE(one.value("recentOutput"), two.value("recentOutput"));
    QVERIFY(!one.value("recentOutput").toArray().isEmpty());
    arguments.insert("captureId", one.value("captureId"));
    arguments.insert("query", "ERROR");
    const auto found = a.call("novaterm_search_context", arguments);
    QVERIFY(found.value("ok").toBool());
    QVERIFY(!found.value("data").toObject().value("matches").toArray().isEmpty());
    QCOMPARE(b.call("novaterm_search_context", arguments).value("error").toObject().value("code").toString(),
        QStringLiteral("CAPTURE_NOT_AVAILABLE"));
    Host invalid;
    QVERIFY(!invalid.start(f.runtime(), QByteArray(64, 'z')));
    QCOMPARE(invalid.lastHttpStatus, 401);
}

void McpTests::truncatedOutputNeverAdvancesCursor()
{
    Fixture f;
    QVERIFY(f.enable());
    QTRY_COMPARE(f.service.status(), QStringLiteral("Listening"));
    f.core.writeInput("alpha\r\nbeta\r\ngamma\r\n");
    QVERIFY(f.core.waitForIdle());
    Host host;
    QVERIFY(host.start(f.runtime(), f.token()));
    auto arguments = f.identity();
    arguments.insert("maxBytes", 1);
    arguments.insert("maxLines", 1);
    const auto data = host.call("novaterm_read_context", arguments).value("data").toObject();
    QVERIFY(data.value("outputTruncated").toBool());
    QVERIFY(data.value("resetRequired").toBool());
    QVERIFY(data.value("nextToken").isNull());
    const auto complete = host.call("novaterm_read_context", f.identity()).value("data").toObject();
    QVERIFY(!complete.value("recentOutput").toArray().isEmpty());
    arguments = f.identity();
    arguments.insert("sinceToken", complete.value("nextToken"));
    const auto delta = host.call("novaterm_read_context", arguments).value("data").toObject();
    QVERIFY(delta.value("recentOutput").toArray().isEmpty());
}

void McpTests::revokeAndReconnectInvalidateAccess()
{
    Fixture f;
    QVERIFY(f.enable());
    QTRY_COMPARE(f.service.status(), QStringLiteral("Listening"));
    Host host;
    QVERIFY(host.start(f.runtime(), f.token()));
    const auto old = f.identity();
    QVERIFY(NovaTerm::Mcp::TestSupport::setGrant(f.service.access(), f.client, f.service.directory().entries().first(), false));
    QCOMPARE(host.call("novaterm_read_context", old).value("error").toObject().value("code").toString(),
        QStringLiteral("SESSION_NOT_AVAILABLE"));
    QVERIFY(NovaTerm::Mcp::TestSupport::setGrant(f.service.access(), f.client, f.service.directory().entries().first(), true));
    f.session.close();
    QVERIFY(f.session.resetForReuse());
    QCOMPARE(host.call("novaterm_read_context", old).value("error").toObject().value("code").toString(),
        QStringLiteral("SESSION_NOT_AVAILABLE"));
}


void McpTests::utf8ExpansionIsBounded()
{
    qsizetype budget = 8;
    bool truncated = false;
    const auto invalid = outputText(QByteArray::fromHex(QByteArray(40, 'f')), budget, truncated);
    QVERIFY(truncated);
    QVERIFY(invalid.toUtf8().size() <= 8);
    budget = 16;
    truncated = false;
    QCOMPARE(outputText(QByteArray("\xe4\xb8", 2), budget, truncated), QString(QChar(0xfffd)));
}

void McpTests::duplicateIndexSurvivesEvictionAndReset()
{
    TerminalStateCache cache;
    for (std::size_t i = 0; i <= TerminalStateCache::MaxLines; ++i)
        cache.append(i + 1, "line-" + std::to_string(i));
    QCOMPARE(cache.entries().size(), TerminalStateCache::MaxLines);
    cache.append(2000, "line-0");
    QCOMPARE(cache.entries().back().text, std::string("line-0"));
    QCOMPARE(cache.duplicates(), NovaTerm::u64(0));
    cache.append(2001, "line-0");
    QCOMPARE(cache.duplicates(), NovaTerm::u64(1));
    cache.clear();
    cache.append(3000, "line-0");
    QCOMPARE(cache.entries().size(), std::size_t(1));
    QCOMPARE(cache.duplicates(), NovaTerm::u64(0));
}


void McpTests::settingsDialogUsesTabDisplayTitle()
{
    eApp->init();
    Fixture f;
    auto& directory = f.service.directory();
    directory.setDisplayTitle(&f.session, QStringLiteral("本地终端"));
    const auto before = directory.entries().first();
    QWidget owner;
    QPointer<McpSettingsDialog> dialog = new McpSettingsDialog(&f.service, &owner);
    dialog->show();
    auto* tree = dialog->findChild<ElaTreeWidget*>();
    QVERIFY(tree && tree->topLevelItemCount() == 1);
    QCOMPARE(tree->topLevelItem(0)->text(0), QStringLiteral("本地终端"));

    // Shell 的 OSC 标题不应覆盖标签名称，未上报标题也不再只显示 UUID。
    emit f.session.titleChanged(QStringLiteral("super@rocket: ~/Documents"));
    QCOMPARE(directory.entries().first().title, QStringLiteral("本地终端"));
    directory.setDisplayTitle(&f.session, QStringLiteral("开发终端"));
    QTRY_COMPARE(tree->topLevelItem(0)->text(0), QStringLiteral("开发终端"));
    QVERIFY(tree->topLevelItem(0)->toolTip(0).contains(before.id));
    const auto after = directory.entries().first();
    QCOMPARE(after.id, before.id);
    QCOMPARE(after.epoch, before.epoch);
    QCOMPARE(after.attachmentId, before.attachmentId);

    // 相同名称不反复触发刷新；目录仍保留既有的标题长度上限。
    const auto revision = directory.revision();
    directory.setDisplayTitle(&f.session, after.title);
    QCOMPARE(directory.revision(), revision);
    directory.setDisplayTitle(&f.session, QString(2048, QLatin1Char('x')));
    QCOMPARE(directory.entries().first().title.size(), 1024);
    dialog->close();
    QTRY_VERIFY(dialog.isNull());
}


void McpTests::accessStoreReportsDistinctSaveFailureReasons()
{
    // 锁被别的实例占用与状态目录未加固是两种失败：前者要用户关掉另一个实例，
    // 后者要修目录权限/属主。设置界面据此分别提示，因此原因必须能被区分。
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const auto state = root.path() + "/state";
    QVERIFY(QDir().mkpath(state));
    AccessStore store(state, std::make_unique<MemoryCredentialStore>());
    QVERIFY(store.setEnabled(true));
    QVERIFY(store.lastSaveFailure() == AccessStore::SaveFailure::None);
    // 另一个实例持有同一把共享文件锁。
    QLockFile foreign(QDir(state).filePath("access.lock"));
    QVERIFY(foreign.tryLock(0));
    QVERIFY(!store.setEnabled(false));
    QCOMPARE(store.lastSaveFailure(),
             AccessStore::SaveFailure::Locked);
    // 原因被界面读走即清空，不能污染下一次成功保存。
    foreign.unlock();
    QVERIFY(store.setEnabled(false));
    QVERIFY(store.lastSaveFailure() == AccessStore::SaveFailure::None);
#ifndef Q_OS_WIN
    // 目录是符号链接时 secureDirectory() 必失败，属于"目录"这一类原因。
    const auto link = root.path() + "/link";
    QVERIFY(QFile::link(state, link));
    AccessStore linked(link, {});
    QVERIFY(!linked.setEnabled(true));
    QCOMPARE(linked.lastSaveFailure(),
             AccessStore::SaveFailure::Directory);
#endif
}

void McpTests::stateDirectoryOwnedByTokenDefaultOwnerIsSecurable()
{
    // 提权运行时进程创建的对象属主是令牌的默认属主（Administrators，带
    // SE_GROUP_OWNER），不是 TokenUser。只按 TokenUser 比对属主会让进程无法加固
    // 自己刚创建的状态目录：AccessStore::setEnabled(true) 返回 false，设置界面的
    // “启用本机 MCP 接入”因此表现为点不动（McpSettingsDialog::reportFailure）。
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const auto directory = root.filePath("state");
    QVERIFY(QDir().mkpath(directory));
    QVERIFY(secureDirectory(directory));
    AccessStore store(directory, std::make_unique<MemoryCredentialStore>());
    QVERIFY(store.setEnabled(true));
    QVERIFY(store.enabled());
    QVERIFY(QFile::exists(QDir(directory).filePath("access.json")));
    QVERIFY(store.setEnabled(false));
    QVERIFY(!store.enabled());
}

void McpTests::administratorOwnedObjectsMigrateToCurrentUser_data()
{
    QTest::addColumn<bool>("directory");
    QTest::newRow("endpoint-directory") << true;
    QTest::newRow("private-file") << false;
}

void McpTests::administratorOwnedObjectsMigrateToCurrentUser()
{
#ifdef Q_OS_WIN
    QFETCH(bool, directory);
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const auto path = root.filePath(directory ? "instances" : "access.json");
    if (directory) {
        QVERIFY(QDir().mkpath(path));
    } else {
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write("fixture"), qint64(7));
    }
    BYTE adminSid[SECURITY_MAX_SID_SIZE];
    DWORD adminSize = sizeof(adminSid);
    QVERIFY(CreateWellKnownSid(WinBuiltinAdministratorsSid, nullptr, adminSid, &adminSize));
    auto native = QDir::toNativeSeparators(path).toStdWString();
    const auto setup = SetNamedSecurityInfoW(native.data(), SE_FILE_OBJECT,
        OWNER_SECURITY_INFORMATION, adminSid, nullptr, nullptr, nullptr);
    if (setup == ERROR_INVALID_OWNER || setup == ERROR_PRIVILEGE_NOT_HELD
        || setup == ERROR_ACCESS_DENIED) {
        QSKIP("Creating an Administrators-owned fixture requires an elevated test process.");
    }
    QCOMPARE(setup, DWORD(ERROR_SUCCESS));
    QVERIFY(directory ? secureDirectory(path) : secureFile(path));

    HANDLE token = nullptr;
    QVERIFY(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token));
    const auto closeToken = qScopeGuard([&] { CloseHandle(token); });
    DWORD tokenSize = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &tokenSize);
    QByteArray userStorage(qsizetype(tokenSize), Qt::Uninitialized);
    QVERIFY(GetTokenInformation(token, TokenUser, userStorage.data(), tokenSize, &tokenSize));
    const auto* user = reinterpret_cast<const TOKEN_USER*>(userStorage.constData());
    PSID objectOwner = nullptr;
    PACL dacl = nullptr;
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    QCOMPARE(GetNamedSecurityInfoW(native.data(), SE_FILE_OBJECT,
        OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
        &objectOwner, nullptr, &dacl, nullptr, &descriptor), DWORD(ERROR_SUCCESS));
    const auto freeDescriptor = qScopeGuard([&] { LocalFree(descriptor); });
    QVERIFY2(EqualSid(objectOwner, user->User.Sid),
        "A legacy administrator-owned object must become owned by the current user.");
    QVERIFY(dacl);
    QCOMPARE(dacl->AceCount, WORD(1));
    void* entry = nullptr;
    QVERIFY(GetAce(dacl, 0, &entry));
    const auto* ace = static_cast<const ACCESS_ALLOWED_ACE*>(entry);
    QCOMPARE(ace->Header.AceType, BYTE(ACCESS_ALLOWED_ACE_TYPE));
    QVERIFY(EqualSid(const_cast<DWORD*>(&ace->SidStart), user->User.Sid));
    QCOMPARE(ace->Mask, DWORD(FILE_ALL_ACCESS));
    SECURITY_DESCRIPTOR_CONTROL control = 0;
    DWORD revision = 0;
    QVERIFY(GetSecurityDescriptorControl(descriptor, &control, &revision));
    QVERIFY(control & SE_DACL_PROTECTED);
    // Repeated startup must still be securable after migration.
    QVERIFY(directory ? secureDirectory(path) : secureFile(path));
#else
    QSKIP("Windows object ownership migration.");
#endif
}

void McpTests::unrelatedGroupOwnedDirectoryIsRejected()
{
#ifdef Q_OS_WIN
    QTemporaryDir root;
    QVERIFY(root.isValid());
    const auto path = root.filePath("foreign");
    QVERIFY(QDir().mkpath(path));
    HANDLE token = nullptr;
    QVERIFY(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY | TOKEN_ADJUST_PRIVILEGES, &token));
    const auto closeToken = qScopeGuard([&] { CloseHandle(token); });
    TOKEN_PRIVILEGES enable{}, previous{};
    enable.PrivilegeCount = 1;
    QVERIFY(LookupPrivilegeValueW(nullptr, SE_RESTORE_NAME, &enable.Privileges[0].Luid));
    enable.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    DWORD previousSize = sizeof(previous);
    QVERIFY(AdjustTokenPrivileges(token, FALSE, &enable, sizeof(previous), &previous, &previousSize));
    const auto restorePrivileges = qScopeGuard([&] {
        AdjustTokenPrivileges(token, FALSE, &previous, 0, nullptr, nullptr);
    });
    if (GetLastError() == ERROR_NOT_ALL_ASSIGNED)
        QSKIP("Creating a foreign group-owned fixture requires SeRestorePrivilege.");
    // Everyone belongs to the token but is not a valid owner identity. Accepting
    // every token group would silently take over this shared directory.
    BYTE everyoneSid[SECURITY_MAX_SID_SIZE];
    DWORD sidSize = sizeof(everyoneSid);
    QVERIFY(CreateWellKnownSid(WinWorldSid, nullptr, everyoneSid, &sidSize));
    auto native = QDir::toNativeSeparators(path).toStdWString();
    const auto setup = SetNamedSecurityInfoW(native.data(), SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION,
        everyoneSid, nullptr, nullptr, nullptr);
    if (setup == ERROR_PRIVILEGE_NOT_HELD || setup == ERROR_NOT_ALL_ASSIGNED
        || setup == ERROR_ACCESS_DENIED || setup == ERROR_INVALID_OWNER)
        QSKIP("Creating a foreign group-owned fixture requires SeRestorePrivilege.");
    QCOMPARE(setup, DWORD(ERROR_SUCCESS));
    // The production call must not rely on privileges enabled only for setup.
    QVERIFY(AdjustTokenPrivileges(token, FALSE, &previous, 0, nullptr, nullptr));
    QVERIFY(!secureDirectory(path));
#else
    QSKIP("Windows object ownership validation.");
#endif
}

namespace {
bool waitFor(const std::function<bool()>& condition, int milliseconds)
{
    QElapsedTimer timer;
    timer.start();
    while (!condition() && timer.elapsed() < milliseconds) QTest::qWait(5);
    return condition();
}

int interopFixture(QCoreApplication& application, const QString& configurationFile)
{
    Fixture fixture;
    fixture.makeSsh();
    if (!fixture.enable()) return 1;
    if (!NovaTerm::Mcp::TestSupport::setTerminalGrant(fixture.service.access(), fixture.client,
            fixture.service.directory().entries().first(), true)) return 1;
    fixture.core.writeInput("SDK_READY\r\nbuild ok\r\nERROR sample\r\n");
    if (!fixture.core.waitForIdle()) return 1;
    QTimer timer;
    timer.setInterval(20);
    bool exported = false;
    QObject::connect(&timer, &QTimer::timeout, &application, [&] {
        if (!exported && fixture.service.status() == "Listening") {
            exported = writePrivateJson(configurationFile, fixture.service.clientConfiguration());
            if (!exported) application.exit(1);
        }
        if (QFile::exists(configurationFile + ".stop")) application.quit();
    });
    timer.start();
    QTimer::singleShot(60000, &application, &QCoreApplication::quit);
    return application.exec();
}

int performanceFixture(QCoreApplication& application, const QString& file, bool enabled)
{
    Fixture fixture(true, true);
    fixture.core.setScrollbackLimit(1000000);
    if (!fixture.core.waitForIdle()) return 1;
    if (enabled && !fixture.enable()) return 1;
    // 与吞吐同轮测量 CPU 帧时间。渲染器直接订阅 Core 的损伤，不需要
    // TerminalView，因此不引入主题/Ela 接线。注意口径：这里记录的是
    // render() 入口到出口的 CPU 时间，不是端到端 GUI 帧延迟 ——
    // QRhiWidget 没有 frameSwapped 信号，端到端口径当前无法测量。
    TerminalRenderer renderer(&fixture.core);
    bool renderFailed = false;
    QObject::connect(&renderer, &QRhiWidget::renderFailed,
                     [&renderFailed]() { renderFailed = true; });
    renderer.setTargetRefreshRate(60);
    renderer.resize(1152, 760);
    renderer.show();
    // 用真实事件循环等待窗口被窗口管理器映射（与 P3 GPU 基准同一模式；
    // processEvents 的定长轮询不足以让 XCB 的 expose 事件完成投递）。
    {
        QEventLoop exposeLoop;
        QTimer::singleShot(2000, &exposeLoop, &QEventLoop::quit);
        exposeLoop.exec();
    }
    if (renderFailed || !renderer.windowHandle() || !renderer.windowHandle()->isExposed()) {
        QTextStream(stderr)
            << "performance fixture: QRhiWidget 不可用，无法测量 CPU 帧时间。"
               "请在有显示服务的会话中运行，并显式设置 QT_QPA_PLATFORM=xcb "
               "QT_WIDGETS_RHI=1 NOVATERM_RHI_API=opengl（当前 QT_QPA_PLATFORM="
            << qEnvironmentVariable("QT_QPA_PLATFORM", "<未设置>")
            << "，renderFailed=" << (renderFailed ? "true" : "false")
            << "，windowHandle=" << (renderer.windowHandle() ? "有" : "无")
            << "，isExposed="
            << (renderer.windowHandle() && renderer.windowHandle()->isExposed()
                    ? "true" : "false") << "）\n";
        return 3;
    }
    bool bytesOk = false;
    const qint64 configuredBytes = qEnvironmentVariable(
        "NOVATERM_MCP_PERF_BYTES").toLongLong(&bytesOk);
    const qsizetype byteCount = bytesOk
        ? qsizetype(std::clamp<qint64>(configuredBytes, 1024 * 1024,
                                      512LL * 1024 * 1024))
        : qsizetype(64 * 1024 * 1024);
    QByteArray input;
    input.reserve(byteCount + 128);
    for (quint64 index = 0; input.size() < byteCount; ++index)
        input += QByteArray::number(index).rightJustified(8, '0')
            + " build output abcdefghijklmnopqrstuvwxyz 0123456789 abcdefghijklmnop\r\n";
    input.truncate(byteCount);
    QElapsedTimer elapsed;
    qsizetype offset = 0;
    QTimer feed, control;
    feed.setTimerType(Qt::PreciseTimer);
    feed.setInterval(1);
    bool ready = false, started = false, finished = false;
    quint64 feedTicks = 0; qint64 submittedAllNs = -1;
    QObject::connect(&feed, &QTimer::timeout, &application, [&] {
        ++feedTicks;
        if (fixture.local.readPaused && offset < input.size()) return;
        // 一次最多四块，避免 Windows 定时器粒度成为输入速率上限；满队列立即让出 GUI。
        for (int batch = 0; batch < 4 && offset < input.size(); ++batch) {
            const auto length = std::min(qsizetype(65536), input.size() - offset);
            const auto accepted = fixture.core.writeInput(QByteArrayView(input).sliced(offset, length)).acceptedBytes;
            offset += accepted;
            if (accepted == 0) break;
        }
        if (offset == input.size() && submittedAllNs < 0) submittedAllNs = elapsed.nsecsElapsed();
        if (offset == input.size() && fixture.core.waitForIdle(0)) {
            feed.stop();
            finished = true;
            const double seconds = elapsed.nsecsElapsed() / 1.0e9;
            auto result = fixture.service.statistics();
            result.insert("seconds", seconds);
            result.insert("bytes", double(offset));
            result.insert("throughputMiBps", double(offset) / (1024.0 * 1024.0) / seconds);
            result.insert("mcpEnabled", enabled);
            result.insert("sessionReady", fixture.session.state() == SessionState::Running);
            if (fixture.session.state() != SessionState::Running) {
                QTextStream(stderr) << "performance fixture lost its test session\n";
                application.exit(5); return;
            }
            result.insert("feedTicks", double(feedTicks));
            result.insert("feedIntervalMs", feed.interval());
            result.insert("submittedAllNs", double(submittedAllNs));
            // 取整轮结束时的快照（与 P3/P5 基准同口径，不对分位数做差）：
            // P50/P95/P99 是渲染器最近 2048 帧的滚动窗口，不是整轮分布。
            const auto frames = renderer.renderStatistics();
            result.insert("framesRendered", double(frames.framesRendered));
            result.insert("cpuFrameP50Ns", double(frames.cpuFrameP50Nanoseconds));
            result.insert("cpuFrameP95Ns", double(frames.cpuFrameP95Nanoseconds));
            result.insert("cpuFrameP99Ns", double(frames.cpuFrameP99Nanoseconds));
            result.insert("cpuFramesOverBudget", double(frames.cpuFramesOverBudget));
            result.insert("lastRenderedRevision", double(frames.lastRenderedRevision));
            // 直接带上 Core 侧发布统计，用于区分「服务端口径」与「解析器真没发布」。
            const auto published = fixture.core.publishedContextStatistics();
            result.insert("coreContextRequestCount", double(published.requestCount));
            result.insert("coreContextPublishCount", double(published.publishCount));
            result.insert("coreContextReuseCount", double(published.reuseCount));
            if (frames.framesRendered == 0) {
                // 零帧必须判为「没画过」，不能当成 0 ms 的极好成绩。
                QTextStream(stderr)
                    << "performance fixture: 负载期间渲染器一帧也没有产出，"
                       "CPU 帧时间无意义（core revision="
                    << double(fixture.core.modelRevision()) << "）\n";
                application.exit(4);
                return;
            }
            if (!writePrivateJson(file + ".result", result)) application.exit(1);
        }
    });
    control.setInterval(20);
    QObject::connect(&control, &QTimer::timeout, &application, [&] {
        if (!ready && (!enabled || fixture.service.status() == "Listening")) {
            ready = writePrivateJson(file, enabled ? fixture.service.clientConfiguration() : QJsonObject{});
            if (!ready) application.exit(1);
        }
        if (!started && ready && QFile::exists(file + ".start")) {
            started = true;
            elapsed.start();
            feed.start();
        }
        if (QFile::exists(file + ".stop")) application.quit();
        if (started && !finished && elapsed.elapsed() > 30000) {
            const auto queue = fixture.core.queueStatistics();
            QTextStream(stderr) << "performance fixture timeout: submitted=" << offset
                << "/" << input.size() << ", queued=" << queue.queuedBytes
                << ", enqueued=" << queue.totalEnqueued << ", dequeued=" << queue.totalDequeued
                << ", ticks=" << feedTicks << ", interval=" << feed.interval()
                << ", idle=" << fixture.core.waitForIdle(0) << "\n";
            application.exit(2);
        }
    });
    control.start();
    QTimer::singleShot(60000, &application, &QCoreApplication::quit);
    return application.exec();
}
}

void McpTests::settingsDialogRoundTripsTerminalPermissions()
{
    eApp->init();
    Fixture f;
    QVERIFY(f.enableWithoutSessionPermissions());
    QWidget owner;
    QPointer<McpSettingsDialog> dialog = new McpSettingsDialog(&f.service, &owner);
    auto* tree = dialog->findChild<ElaTreeWidget*>();
    QVERIFY(tree && tree->topLevelItemCount() == 1);
    const auto entry = f.service.directory().entries().first();
    QVERIFY(!f.service.access().canRead(f.client, entry));
    tree->topLevelItem(0)->setCheckState(permissionColumn(UiColumn::TerminalInput), Qt::Checked);
    QTRY_VERIFY(f.service.access().canControlTerminal(f.client, entry));
    QVERIFY(f.service.access().canRead(f.client, entry));
    QVERIFY(!f.service.access().canUseElevation(f.client, entry));
    QCoreApplication::processEvents();
    tree->topLevelItem(0)->setCheckState(permissionColumn(UiColumn::Elevation), Qt::Checked);
    QTRY_VERIFY(f.service.access().canUseElevation(f.client, entry));
    QCoreApplication::processEvents();
    tree->topLevelItem(0)->setCheckState(permissionColumn(UiColumn::TerminalInput), Qt::Unchecked);
    QTRY_VERIFY(!f.service.access().canControlTerminal(f.client, entry));
    QVERIFY(!f.service.access().canUseElevation(f.client, entry));
    QVERIFY(f.service.access().canRead(f.client, entry));
    QCoreApplication::processEvents();
    tree->topLevelItem(0)->setCheckState(permissionColumn(UiColumn::TerminalInput), Qt::Checked);
    tree->topLevelItem(0)->setCheckState(permissionColumn(UiColumn::Elevation), Qt::Checked);
    QVERIFY(f.service.access().canUseElevation(f.client, entry));
    tree->topLevelItem(0)->setCheckState(permissionColumn(UiColumn::ReadOutput), Qt::Unchecked);
    QTRY_VERIFY(!f.service.access().canRead(f.client, entry));
    QVERIFY(!f.service.access().canControlTerminal(f.client, entry));
    QVERIFY(!f.service.access().canUseElevation(f.client, entry));
    QCoreApplication::processEvents();
    QCOMPARE(tree->topLevelItem(0)->checkState(permissionColumn(UiColumn::TerminalInput)), Qt::Unchecked);
    QCOMPARE(tree->topLevelItem(0)->checkState(permissionColumn(UiColumn::Elevation)), Qt::Unchecked);
}

void McpTests::settingsDialogPublishesRelaxedPermissions()
{
    using Model = NovaTerm::Ui::SessionPermissionModel;
    eApp->init();
    Fixture f;
    QVERIFY(f.enable());
    QVERIFY(NovaTerm::Mcp::TestSupport::setTerminalGrant(f.service.access(), f.client,
        f.service.directory().entries().first(), true));
    QWidget owner;
    QPointer<McpSettingsDialog> dialog = new McpSettingsDialog(&f.service, &owner);
    auto* tree = dialog->findChild<ElaTreeWidget*>();
    QVERIFY(tree && tree->topLevelItemCount() == 1);
    int relaxedColumn = -1;
    for (int column = 0; column < tree->columnCount(); ++column)
        if (tree->headerItem()->text(column) == QStringLiteral("宽松权限"))
            relaxedColumn = column;
    QVERIFY2(relaxedColumn >= 0, "Missing per-session relaxed permission control");
    Host host;
    QVERIFY(host.start(f.runtime(), f.token()));
    const auto permissions = [&host] {
        return host.call("novaterm_list_sessions").value("data").toObject()
            .value("sessions").toArray().first().toObject().value("permissions").toObject();
    };
    QCOMPARE(permissions().value("relaxedPermissions"), QJsonValue(false));
    QStyleOptionViewItem option;
    option.rect = QRect(0, 0, 180, 30);
    const auto clickRelaxed = [&] {
        QMouseEvent release(QEvent::MouseButtonRelease, QPointF(70, 15),
            QPointF(70, 15), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        return tree->itemDelegateForColumn(relaxedColumn)->editorEvent(&release,
            tree->model(), option, tree->model()->index(0, relaxedColumn));
    };
    QVERIFY(clickRelaxed());
    QCOMPARE(permissions().value("relaxedPermissions"), QJsonValue(true));
    QCoreApplication::processEvents();
    QCOMPARE(tree->topLevelItem(0)->checkState(relaxedColumn), Qt::Checked);
    const auto preview = qEnvironmentVariable("NOVATERM_MCP_PERMISSION_PREVIEW");
    if (!preview.isEmpty()) {
        const auto originalTheme = eTheme->getThemeMode();
        const auto restoreTheme = qScopeGuard([originalTheme] { eTheme->setThemeMode(originalTheme); });
        dialog->show();
        for (const auto theme : {ElaThemeType::Light, ElaThemeType::Dark}) {
            eTheme->setThemeMode(theme);
            QTest::qWait(20);
            QVERIFY(dialog->grab().save(preview + (theme == ElaThemeType::Dark
                ? "-relaxed-dark.png" : "-relaxed-light.png")));
        }
        dialog->hide();
    }
    QVERIFY(clickRelaxed());
    QCOMPARE(permissions().value("relaxedPermissions"), QJsonValue(false));
    QCoreApplication::processEvents();
    QVERIFY(clickRelaxed());
    QCoreApplication::processEvents();
    tree->topLevelItem(0)->setCheckState(Model::index(Model::Column::TerminalInput), Qt::Unchecked);
    QCOMPARE(permissions().value("relaxedPermissions"), QJsonValue(false));
    QCoreApplication::processEvents();
    QCOMPARE(tree->topLevelItem(0)->checkState(relaxedColumn), Qt::Unchecked);
    QVERIFY(!clickRelaxed());
}

void McpTests::settingsDialogRoundTripsClearPermission()
{
    using Model = NovaTerm::Ui::SessionPermissionModel;
    eApp->init();
    Fixture f;
    QVERIFY(f.enableWithoutSessionPermissions());
    QWidget owner;
    QPointer<McpSettingsDialog> dialog = new McpSettingsDialog(&f.service, &owner);
    auto* tree = dialog->findChild<ElaTreeWidget*>();
    QVERIFY(tree && tree->topLevelItemCount() == 1);
    const auto entry = f.service.directory().entries().first();
    const int clearColumn = Model::index(Model::Column::ClearTerminal);
    const int readColumn = Model::index(Model::Column::ReadOutput);
    const int inputColumn = Model::index(Model::Column::TerminalInput);
    const auto clickClear = [tree] {
        QStyleOptionViewItem option;
        option.rect = QRect(0, 0, 180, 30);
        QMouseEvent release(QEvent::MouseButtonRelease, QPointF(70, 15),
            QPointF(70, 15), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        return tree->itemDelegateForColumn(clearColumn)->editorEvent(&release,
            tree->model(), option, tree->model()->index(0, clearColumn));
    };
    QVERIFY(!f.service.access().canClearTerminal(f.client, entry));
    QVERIFY(!clickClear());
    tree->topLevelItem(0)->setCheckState(inputColumn, Qt::Checked);
    QCoreApplication::processEvents();
    QVERIFY(!f.service.access().canClearTerminal(f.client, entry));
    QCOMPARE(tree->topLevelItem(0)->checkState(clearColumn), Qt::Unchecked);
    QVERIFY(clickClear());
    QVERIFY(f.service.access().canClearTerminal(f.client, entry));
    QCoreApplication::processEvents();
    QCOMPARE(tree->topLevelItem(0)->checkState(clearColumn), Qt::Checked);
    tree->topLevelItem(0)->setCheckState(inputColumn, Qt::Unchecked);
    QCoreApplication::processEvents();
    QVERIFY(f.service.access().canClearTerminal(f.client, entry));
    QVERIFY(clickClear());
    QVERIFY(!f.service.access().canClearTerminal(f.client, entry));
    QCoreApplication::processEvents();
    QVERIFY(clickClear());
    QVERIFY(f.service.access().canClearTerminal(f.client, entry));
    QCoreApplication::processEvents();
    tree->topLevelItem(0)->setCheckState(readColumn, Qt::Unchecked);
    QCoreApplication::processEvents();
    QVERIFY(!f.service.access().canClearTerminal(f.client, entry));
    QCOMPARE(tree->topLevelItem(0)->checkState(clearColumn), Qt::Unchecked);
}

void McpTests::settingsDialogRejectsElevationWithoutResettingActiveModel_data()
{
    QTest::addColumn<bool>("telnet");
    QTest::newRow("serial") << false;
    QTest::newRow("telnet") << true;
}

void McpTests::settingsDialogRejectsElevationWithoutResettingActiveModel()
{
    QFETCH(bool, telnet);
    eApp->init();
    Fixture f;
    // 使用假传输；MCP 状态变化后，旧 UI 项目的后端拒绝仍不得删除活动节点。
    f.session.close(CloseMode::Abort);
    QVERIFY(f.session.resetForReuse());
    f.session.attach(&f.local, TerminalSession::Ownership::Borrowed,
        telnet ? TransportKind::Telnet : TransportKind::Serial);
    QVERIFY(f.session.start());
    QVERIFY(f.enable());
    const auto entry = f.service.directory().entries().first();
    QVERIFY(NovaTerm::Mcp::TestSupport::setTerminalGrant(f.service.access(), f.client, entry, true));
    QVERIFY(!f.service.access().canUseElevation(f.client, entry));
    QWidget owner;
    QPointer<McpSettingsDialog> dialog = new McpSettingsDialog(&f.service, &owner);
    auto* tree = dialog->findChild<ElaTreeWidget*>();
    QVERIFY(tree && tree->topLevelItemCount() == 1);
    const auto index = tree->indexFromItem(tree->topLevelItem(0),
        permissionColumn(UiColumn::Elevation));
    const QPersistentModelIndex retained(index);
    QSignalSpy resets(tree->model(), &QAbstractItemModel::modelReset);
    QVERIFY(f.service.access().setEnabled(false));
    // 即使程序直接写入模型而绕过禁用的 UI，后端拒绝也不得同步删除活动节点。
    QVERIFY(tree->model()->setData(index, Qt::Checked, Qt::CheckStateRole));
    // Qt setData 尚在使用当前 item 时，权限拒绝不能同步 clear/rebuild 模型。
    QVERIFY(retained.isValid());
    QCOMPARE(resets.size(), 0);
    QVERIFY(!f.service.access().canUseElevation(f.client, entry));
    QTRY_VERIFY(!retained.isValid());
    QVERIFY(tree->topLevelItemCount() == 1);
    QCOMPARE(tree->topLevelItem(0)->checkState(permissionColumn(UiColumn::Elevation)), Qt::Unchecked);
    QVERIFY(!f.service.access().canControlTerminal(f.client, entry));
}

void McpTests::settingsDialogElevationCheckboxRequiresSupportedContext_data()
{
    QTest::addColumn<QString>("connection");
    QTest::addColumn<bool>("control");
    QTest::addColumn<bool>("canGrant");
    QTest::newRow("serial") << QString("serial") << true << true;
    QTest::newRow("telnet") << QString("telnet") << true << true;
    QTest::newRow("local-without-input") << QString("local") << false << false;
    QTest::newRow("local-with-input") << QString("local") << true << true;
}

void McpTests::settingsDialogElevationCheckboxRequiresSupportedContext()
{
    QFETCH(QString, connection);
    QFETCH(bool, control);
    QFETCH(bool, canGrant);
    eApp->init();
    Fixture f;
    if (connection != "local") {
        f.session.close(CloseMode::Abort);
        QVERIFY(f.session.resetForReuse());
        f.session.attach(&f.local, TerminalSession::Ownership::Borrowed,
            connection == "serial" ? TransportKind::Serial : TransportKind::Telnet);
        QVERIFY(f.session.start());
    }
    QVERIFY(f.enable());
    QTRY_COMPARE(f.service.status(), QStringLiteral("Listening"));
    const auto entry = f.service.directory().entries().first();
    if (control) QVERIFY(NovaTerm::Mcp::TestSupport::setTerminalGrant(f.service.access(), f.client, entry, true));
    QWidget owner;
    QPointer<McpSettingsDialog> dialog = new McpSettingsDialog(&f.service, &owner);
    auto* tree = dialog->findChild<ElaTreeWidget*>();
    QVERIFY(tree && tree->topLevelItemCount() == 1);
    const auto preview = qEnvironmentVariable("NOVATERM_MCP_PERMISSION_PREVIEW");
    if (!preview.isEmpty()) {
        const auto originalTheme = eTheme->getThemeMode();
        const auto restoreTheme = qScopeGuard([originalTheme] { eTheme->setThemeMode(originalTheme); });
        dialog->resize(1400, 860);
        dialog->show();
        for (const auto theme : {ElaThemeType::Light, ElaThemeType::Dark}) {
            eTheme->setThemeMode(theme);
            QTest::qWait(20);
            const auto path = preview + '-' + connection + (control ? "-input-" : "-no-input-")
                + (theme == ElaThemeType::Dark ? "dark.png" : "light.png");
            QVERIFY(dialog->grab().save(path));
        }
        dialog->hide();
    }
    const auto index = tree->indexFromItem(tree->topLevelItem(0),
        permissionColumn(UiColumn::Elevation));
    const QPersistentModelIndex retained(index);
    QSignalSpy revoked(&f.service.access(), &AccessStore::revoked);
    QStyleOptionViewItem option;
    option.rect = QRect(0, 0, 120, 30);
    QMouseEvent release(QEvent::MouseButtonRelease, QPointF(60, 15), QPointF(60, 15),
        Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    auto* delegate = tree->itemDelegateForColumn(permissionColumn(UiColumn::Elevation));
    QVERIFY(delegate);
    QCOMPARE(delegate->editorEvent(&release, tree->model(), option, index), canGrant);
    QCOMPARE(f.service.access().canUseElevation(f.client, entry), canGrant);
    if (!canGrant) {
        QVERIFY(!tree->topLevelItem(0)->text(permissionColumn(UiColumn::Elevation)).isEmpty());
        QVERIFY(!tree->topLevelItem(0)->toolTip(permissionColumn(UiColumn::Elevation)).isEmpty());
        QCOMPARE(revoked.size(), 0);
        QCOMPARE(tree->topLevelItem(0)->checkState(permissionColumn(UiColumn::Elevation)), Qt::Unchecked);
        QCoreApplication::processEvents();
        QVERIFY(retained.isValid());
        QCOMPARE(f.service.access().canControlTerminal(f.client, entry), control);
    }
    if (connection == "local" && !control) {
        tree->topLevelItem(0)->setCheckState(permissionColumn(UiColumn::TerminalInput), Qt::Checked);
        QTRY_VERIFY(f.service.access().canControlTerminal(f.client, entry));
        QCoreApplication::processEvents();
        const auto enabledIndex = tree->indexFromItem(tree->topLevelItem(0),
            permissionColumn(UiColumn::Elevation));
        QVERIFY(delegate->editorEvent(&release, tree->model(), option, enabledIndex));
        QVERIFY(f.service.access().canUseElevation(f.client, entry));
    }
}

void McpTests::terminalInteractionRequiresNewGrantAndDeduplicates()
{
    Fixture f;
    QVERIFY(f.enable());
    Host host;
    QVERIFY(host.start(f.runtime(), f.token()));
    auto read = f.identity(); read.insert("responseMode", "compact");
    auto initial = host.call("novaterm_read_context", read);
    QVERIFY(initial.value("ok").toBool());
    QVERIFY(initial.value("data").toObject().value("inputToken").toString().isEmpty());
    QVERIFY(NovaTerm::Mcp::TestSupport::setTerminalGrant(f.service.access(), f.client, f.service.directory().entries().first(), true));
    initial = host.call("novaterm_read_context", read);
    const auto inputToken = initial.value("data").toObject().value("inputToken").toString();
    QVERIFY(!inputToken.isEmpty());
    auto input = f.identity();
    input.insert("inputToken", inputToken);
    input.insert("operationId", QUuid::createUuid().toString(QUuid::WithoutBraces));
    input.insert("waitMs", 0);
    input.insert("actions", QJsonArray{QJsonObject{{"type", "text"}, {"text", "python -i"}},
        QJsonObject{{"type", "key"}, {"key", "Enter"}}});
    QVERIFY(host.call("novaterm_interact_terminal", input).value("ok").toBool());
    QTRY_COMPARE(f.local.written, QByteArray("python -i\r"));
    QVERIFY(host.call("novaterm_interact_terminal", input).value("ok").toBool());
    QTest::qWait(20);
    QCOMPARE(f.local.written, QByteArray("python -i\r"));
    f.session.writeUserInput("x");
    input.insert("operationId", QUuid::createUuid().toString(QUuid::WithoutBraces));
    const auto stale = host.call("novaterm_interact_terminal", input);
    QVERIFY(!stale.value("ok").toBool());
    QCOMPARE(f.local.written, QByteArray("python -i\rx"));
}


void McpTests::terminalInteractionSupportsEveryTransport_data()
{
    QTest::addColumn<int>("kind");
    QTest::newRow("local") << int(TransportKind::LocalShell);
    QTest::newRow("ssh") << int(TransportKind::Ssh);
    QTest::newRow("serial") << int(TransportKind::Serial);
    QTest::newRow("telnet") << int(TransportKind::Telnet);
    QTest::newRow("custom") << int(TransportKind::Custom);
}

void McpTests::terminalInteractionSupportsEveryTransport()
{
    QFETCH(int, kind);
    Fixture f;
    f.session.close(CloseMode::Abort);
    QVERIFY(f.session.resetForReuse());
    RuntimeConfig config;
    config.transportKind = static_cast<TransportKind>(kind);
    config.transport.insert("interactiveLineEnding", "crlf");
    f.session.attach(&f.local, TerminalSession::Ownership::Borrowed, config);
    QVERIFY(f.session.start());
    QVERIFY(f.enable());
    const auto entry = f.service.directory().entries().first();
    QVERIFY(NovaTerm::Mcp::TestSupport::setTerminalGrant(f.service.access(), f.client, entry, true));
    Host host; QVERIFY(host.start(f.runtime(), f.token()));
    auto read = f.identity(); read.insert("responseMode", "compact");
    const auto observed = host.call("novaterm_read_context", read);
    QVERIFY(observed.value("ok").toBool());
    const auto inputToken = observed.value("data").toObject().value("inputToken").toString();
    QVERIFY2(!inputToken.isEmpty(), "A connected terminal must not be denied by its transport kind.");
    QVERIFY(f.local.written.isEmpty()); // No hidden Shell/OS probe.
    auto args = f.identity();
    args.insert("inputToken", inputToken);
    args.insert("operationId", QUuid::createUuid().toString(QUuid::WithoutBraces));
    args.insert("waitMs", 0);
    args.insert("actions", QJsonArray{QJsonObject{{"type", "text"}, {"text", "echo"}},
        QJsonObject{{"type", "paste"}, {"text", " hello"}},
        QJsonObject{{"type", "key"}, {"key", "c"}, {"modifiers", QJsonArray{"Ctrl"}}},
        QJsonObject{{"type", "line_ending"}}});
    const auto result = host.call("novaterm_interact_terminal", args);
    QVERIFY(result.value("ok").toBool());
    QTRY_COMPARE(f.local.written, QByteArray("echo hello\x03\r\n"));
    QCOMPARE(result.value("data").toObject().value("operation").toObject()
        .value("acceptedActionCount").toInt(-1), 4);
}

void McpTests::compactCapturesRetainNewestFour()
{
    Fixture f; QVERIFY(f.enable()); Host host; QVERIFY(host.start(f.runtime(), f.token()));
    emit f.local.readyRead(QByteArrayLiteral("capture-retention-marker\r\n"));
    QVERIFY(f.core.waitForIdle(1000));
    auto read = f.identity(); read.insert("responseMode", "compact");
    QStringList newest;
    for (int i = 0; i < 12; ++i) {
        const auto response = host.call("novaterm_read_context", read);
        QVERIFY(response.value("ok").toBool());
        newest.append(response.value("data").toObject().value("captureId").toString());
        if (newest.size() > 4) {
            auto search = f.identity(); search.insert("captureId", newest.takeFirst());
            search.insert("query", "capture-retention-marker");
            QVERIFY(!host.call("novaterm_search_context", search).value("ok").toBool());
        }
        for (const auto& id : newest) {
            auto search = f.identity(); search.insert("captureId", id);
            search.insert("query", "capture-retention-marker");
            const auto found = host.call("novaterm_search_context", search);
            QVERIFY2(found.value("ok").toBool(), "A newer capture was evicted before an older one.");
            QVERIFY(!found.value("data").toObject().value("matches").toArray().isEmpty());
        }
    }
}

void McpTests::compactBaseSnapshotsAreRateLimited()
{
    Fixture f; QVERIFY(f.enable()); Host host; QVERIFY(host.start(f.runtime(), f.token()));
    auto read = f.identity(); read.insert("responseMode", "compact");
    QList<qint64> captured;
    for (int i = 0; i < 14; ++i) {
        emit f.local.readyRead(QByteArray("snapshot-") + QByteArray::number(i) + "\r\n");
        QVERIFY(f.core.waitForIdle(1000));
        const auto response = host.call("novaterm_read_context", read);
        QVERIFY(response.value("ok").toBool());
        const auto stamp = QDateTime::fromString(response.value("data").toObject()
            .value("capturedAt").toString(), Qt::ISODateWithMs).toMSecsSinceEpoch();
        if (captured.isEmpty() || captured.last() != stamp) captured.append(stamp);
        QTest::qWait(30);
    }
    QVERIFY(captured.size() >= 2); // Must eventually publish new output, not freeze forever.
    for (int i = 1; i < captured.size(); ++i)
        QVERIFY2(captured[i] - captured[i - 1] >= 240,
            "Ordinary output must share one base snapshot for a 250 ms sampling interval.");
}

void McpTests::elevationAvailabilityUsesIdentityNotConnectionType()
{
    for (const auto kind : {TransportKind::Serial, TransportKind::Telnet, TransportKind::Custom}) {
        Fixture f;
        f.session.close(CloseMode::Abort); QVERIFY(f.session.resetForReuse());
        f.session.attach(&f.local, TerminalSession::Ownership::Borrowed, kind);
        QVERIFY(f.session.start()); QVERIFY(f.enable());
        const auto entry = f.service.directory().entries().first();
        QCOMPARE(f.service.access().elevationGrantDisabledReason(f.client, entry),
            QString("TERMINAL_PERMISSION_REQUIRED"));
        QVERIFY(NovaTerm::Mcp::TestSupport::setTerminalGrant(f.service.access(), f.client, entry, true));
        QCOMPARE(f.service.access().elevationGrantDisabledReason(f.client, entry),
            QString{});
        QVERIFY(NovaTerm::Mcp::TestSupport::setTerminalGrant(f.service.access(), f.client, entry, true, true));
        QVERIFY(f.service.access().canUseElevation(f.client, entry));
        QVERIFY(!f.service.access().hasElevationCredential(entry, "sudo"));
        QVERIFY(f.local.written.isEmpty());
    }
}

void McpTests::settingsDialogKeepsPendingGrantsForEveryTerminal_data()
{
    QTest::addColumn<int>("kind");
    QTest::addColumn<bool>("identityVerified");
#if defined(Q_OS_WIN) || defined(Q_OS_LINUX)
    QTest::newRow("local-ready") << int(TransportKind::LocalShell) << true;
#endif
    QTest::newRow("ssh-ready") << int(TransportKind::Ssh) << true;
    QTest::newRow("ssh-unverified-identity") << int(TransportKind::Ssh) << false;
    QTest::newRow("serial") << int(TransportKind::Serial) << false;
    QTest::newRow("telnet") << int(TransportKind::Telnet) << false;
    QTest::newRow("custom") << int(TransportKind::Custom) << false;
}

void McpTests::settingsDialogKeepsPendingGrantsForEveryTerminal()
{
    QFETCH(int, kind); QFETCH(bool, identityVerified);
    eApp->init();
    Fixture f;
    if (static_cast<TransportKind>(kind) == TransportKind::Ssh) f.makeSsh();
    else if (static_cast<TransportKind>(kind) != TransportKind::LocalShell) {
        f.session.close(CloseMode::Abort); QVERIFY(f.session.resetForReuse());
        f.session.attach(&f.local, TerminalSession::Ownership::Borrowed, static_cast<TransportKind>(kind));
        QVERIFY(f.session.start());
    }
    if (!identityVerified && f.ssh) SshTransportTestAccess::clearHostKey(*f.ssh);
    QVERIFY(f.enable());
    f.service.directory().setDisplayTitle(&f.session, QString::fromLatin1(QTest::currentDataTag()));
    const auto entry = f.service.directory().entries().first();
    QVERIFY(NovaTerm::Mcp::TestSupport::setTerminalGrant(f.service.access(), f.client, entry, true));
    QWidget owner; McpSettingsDialog dialog(&f.service, &owner);
    auto* tree = dialog.findChild<ElaTreeWidget*>();
    QVERIFY(tree && tree->topLevelItemCount() == 1);
    QCOMPARE(tree->topLevelItem(0)->childCount(), 0);
    QStyleOptionViewItem option; option.rect = QRect(0, 0, 120, 30);
    QMouseEvent release(QEvent::MouseButtonRelease, QPointF(60, 15), QPointF(60, 15),
        Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    const auto click = [&](int column) {
        return tree->itemDelegateForColumn(column)->editorEvent(&release, tree->model(), option,
            tree->indexFromItem(tree->topLevelItem(0), column));
    };
    QVERIFY(click(permissionColumn(UiColumn::Elevation)));
    QTRY_VERIFY(f.service.access().canUseElevation(f.client, entry));
    QCoreApplication::processEvents();
    QCOMPARE(tree->topLevelItem(0)->checkState(permissionColumn(UiColumn::Elevation)), Qt::Checked);
    QVERIFY(!tree->topLevelItem(0)->text(permissionColumn(UiColumn::Elevation)).isEmpty());
    QCOMPARE(tree->itemWidget(tree->topLevelItem(0),
        NovaTerm::Ui::SessionPermissionModel::index(
            NovaTerm::Ui::SessionPermissionModel::Column::Credentials))->isEnabled(), identityVerified);
    const auto preview = qEnvironmentVariable("NOVATERM_MCP_GRANT_PREVIEW");
    if (!preview.isEmpty()) {
        const auto previousTheme = eTheme->getThemeMode();
        const auto restoreTheme = qScopeGuard([previousTheme] { eTheme->setThemeMode(previousTheme); });
        dialog.resize(1600, 900); dialog.show();
        for (const auto theme : {ElaThemeType::Light, ElaThemeType::Dark}) {
            eTheme->setThemeMode(theme); QTest::qWait(20);
            QVERIFY(dialog.grab().save(preview + '-' + QTest::currentDataTag()
                + (theme == ElaThemeType::Dark ? "-dark.png" : "-light.png")));
        }
        dialog.hide();
    }
    Host host; QVERIFY(host.start(f.runtime(), f.token()));
    const auto sessions = host.call("novaterm_list_sessions", {});
    const auto listed = sessions.value("data").toObject().value("sessions").toArray();
    QCOMPARE(listed.size(), 1);
    QVERIFY(listed[0].toObject().value("permissions").toObject().value("useElevation").toBool());
    QVERIFY(!listed[0].toObject().value("availability").toObject().value("elevationAvailable").toBool());
    QVERIFY(!listed[0].toObject().value("availability").toObject().value("elevationDisabledReason").toString().isEmpty());
    auto read = f.identity(); read.insert("responseMode", "compact");
    const auto observed = host.call("novaterm_read_context", read);
    auto elevate = f.identity(); elevate.insert("inputToken", observed.value("data").toObject().value("inputToken"));
    elevate.insert("operationId", QUuid::createUuid().toString(QUuid::WithoutBraces));
    elevate.insert("method", "sudo"); elevate.insert("mode", "shell");
    const auto denied = host.call("novaterm_request_elevation", elevate);
    QVERIFY(!denied.value("ok").toBool());
    if (!identityVerified) QVERIFY(!f.service.access().setElevationCredential(entry, "sudo", "not-a-real-password"));
    QVERIFY(!f.service.access().hasElevationCredential(entry, "sudo"));
    QVERIFY(f.local.written.isEmpty());
    tree->topLevelItem(0)->setCheckState(permissionColumn(UiColumn::ReadOutput), Qt::Unchecked);
    QTRY_VERIFY(!f.service.access().canUseElevation(f.client, entry));
}

void McpTests::settingsDialogRejectsRowFromPreviousIdentity()
{
    eApp->init();
    Fixture fixture;
    QVERIFY(fixture.enable());
    const auto entry = fixture.service.directory().entries().first();
    QWidget owner;
    McpSettingsDialog dialog(&fixture.service, &owner);
    auto* tree = dialog.findChild<ElaTreeWidget*>();
    QVERIFY(tree && tree->topLevelItemCount() == 1);
    auto* oldRow = tree->topLevelItem(0);
    QCOMPARE(oldRow->checkState(permissionColumn(UiColumn::ReadOutput)), Qt::Checked);
    const QPersistentModelIndex retained(tree->indexFromItem(oldRow,
        permissionColumn(UiColumn::ReadOutput)));
    QVERIFY(fixture.service.access().rotateToken());
    const auto version = fixture.service.access().version(fixture.client);
    oldRow->setCheckState(permissionColumn(UiColumn::ReadOutput), Qt::Unchecked);
    QVERIFY(retained.isValid());
    QCOMPARE(fixture.service.access().version(fixture.client), version);
    QVERIFY(fixture.service.access().canRead(fixture.client, entry));
    QTRY_VERIFY(!retained.isValid());
    QCOMPARE(tree->topLevelItem(0)->checkState(permissionColumn(UiColumn::ReadOutput)), Qt::Checked);
    QVERIFY(fixture.local.written.isEmpty());
}

void McpTests::settingsDialogRejectsStaleConnectionRow_data()
{
    QTest::addColumn<int>("kind");
    QTest::newRow("local") << int(TransportKind::LocalShell);
    QTest::newRow("ssh") << int(TransportKind::Ssh);
    QTest::newRow("serial") << int(TransportKind::Serial);
    QTest::newRow("telnet") << int(TransportKind::Telnet);
    QTest::newRow("custom") << int(TransportKind::Custom);
}

void McpTests::settingsDialogRejectsStaleConnectionRow()
{
    QFETCH(int, kind);
    eApp->init(); Fixture f;
    f.session.close(CloseMode::Abort); QVERIFY(f.session.resetForReuse());
    f.session.attach(&f.local, TerminalSession::Ownership::Borrowed, static_cast<TransportKind>(kind));
    QVERIFY(f.session.start()); QVERIFY(f.enable());
    const auto original = f.service.directory().entries().first();
    QVERIFY(NovaTerm::Mcp::TestSupport::setTerminalGrant(f.service.access(), f.client, original, true, true));
    LocalFake replacement; QVERIFY(replacement.connectToHost());
    QWidget owner; McpSettingsDialog dialog(&f.service, &owner);
    auto* tree = dialog.findChild<ElaTreeWidget*>();
    QVERIFY(tree && tree->topLevelItemCount() == 1);
    auto* oldRow = tree->topLevelItem(0);
    QCOMPARE(oldRow->checkState(permissionColumn(UiColumn::TerminalInput)), Qt::Checked);
    QCOMPARE(oldRow->checkState(permissionColumn(UiColumn::Elevation)), Qt::Checked);
    const QPersistentModelIndex retained(tree->indexFromItem(oldRow,
        NovaTerm::Ui::SessionPermissionModel::index(
            NovaTerm::Ui::SessionPermissionModel::Column::Operation)));
    f.session.attach(&replacement, TerminalSession::Ownership::Borrowed, static_cast<TransportKind>(kind));
    const auto current = f.service.directory().entries().first();
    QCOMPARE(current.id, original.id);
    QVERIFY(current.epoch != original.epoch);
    QVERIFY(f.service.access().canControlTerminal(f.client, current));
    // New bindings default to full access. Explicitly revoke this replacement's
    // grants without processing the queued refresh of the old connection's row.
    QVERIFY(NovaTerm::Mcp::TestSupport::setGrant(f.service.access(), f.client, current, false));
    const auto revoked = f.service.access().grantSnapshot(ClientId{f.client}, current);
    const auto accessVersion = f.service.access().version(f.client);
    QVERIFY(!f.service.access().canControlTerminal(f.client, current));
    // A revoke on the previous connection must never copy its still-checked
    // input permission onto the replacement connection.
    oldRow->setCheckState(permissionColumn(UiColumn::Elevation), Qt::Unchecked);
    QVERIFY(retained.isValid()); // No deletion while itemChanged/setData is active.
    const auto after = f.service.access().grantSnapshot(ClientId{f.client}, current);
    QCOMPARE(after.revision, revoked.revision);
    QCOMPARE(after.selection, revoked.selection);
    QCOMPARE(f.service.access().version(f.client), accessVersion);
    QVERIFY(!f.service.access().canControlTerminal(f.client, current));
    QVERIFY(!f.service.access().canUseElevation(f.client, current));
    QVERIFY(!f.service.access().canRead(f.client, current));
    QTRY_VERIFY(!retained.isValid());
    QCOMPARE(f.service.access().grantSnapshot(ClientId{f.client}, current).revision, revoked.revision);
    QVERIFY(!f.service.access().canRead(f.client, current));
    QVERIFY(replacement.written.isEmpty());
}

void McpTests::terminalInputReportsSequenceAndReleaseAdmission()
{
    Fixture f; QVERIFY(f.enable());
    QVERIFY(NovaTerm::Mcp::TestSupport::setTerminalGrant(f.service.access(), f.client, f.service.directory().entries().first(), true));
    Host host; QVERIFY(host.start(f.runtime(), f.token()));
    auto read = f.identity(); read.insert("responseMode", "compact");
    auto input = f.identity(); input.insert("waitMs", 0);
    const auto observe = [&] { return host.call("novaterm_read_context", read).value("data").toObject(); };
    input.insert("inputToken", observe().value("inputToken"));
    input.insert("operationId", QUuid::createUuid().toString(QUuid::WithoutBraces));
    input.insert("actions", QJsonArray{QJsonObject{{"type", "text"}, {"text", "a"}}});
    QVERIFY(host.call("novaterm_interact_terminal", input).value("ok").toBool());
    QTRY_COMPARE(f.local.written, QByteArray("a"));
    input.insert("inputToken", observe().value("inputToken"));
    input.insert("operationId", QUuid::createUuid().toString(QUuid::WithoutBraces));
    QVERIFY(host.call("novaterm_interact_terminal", input).value("ok").toBool());
    QTRY_COMPARE(f.local.written, QByteArray("aa"));
    input.insert("operationId", QUuid::createUuid().toString(QUuid::WithoutBraces));
    const auto stale = host.call("novaterm_interact_terminal", input);
    QCOMPARE(stale.value("error").toObject().value("code").toString(), QString("INPUT_ALREADY_SUBMITTED"));
    QCOMPARE(f.local.written, QByteArray("aa"));
    input.insert("inputToken", observe().value("inputToken"));
    const auto releaseId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    input.insert("operationId", releaseId);
    input.insert("actions", QJsonArray{QJsonObject{{"type", "release"}}});
    const auto released = host.call("novaterm_interact_terminal", input);
    QVERIFY(released.value("ok").toBool());
    const auto operation = released.value("data").toObject().value("operation").toObject();
    QCOMPARE(operation.value("id").toString(), releaseId);
    QCOMPARE(operation.value("acceptedActionCount").toInt(-1), 1);
    QVERIFY(!operation.value("inputMayHaveBeenSent").toBool());
    QCOMPARE(f.local.written, QByteArray("aa"));
}

void McpTests::humanTakeoverObservationResume_data()
{
    QTest::addColumn<QString>("version"); QTest::addColumn<QString>("waitFor"); QTest::addColumn<bool>("during"); QTest::addColumn<bool>("owned");
    for (const auto& version : {QString(ProtocolVersion), QString("2026-07-28")})
        for (const auto& mode : {QString("attention"), QString("completion"), QString("change")})
            for (bool during : {false, true})
                for (bool owned : {false, true})
                    QTest::newRow(qPrintable(version + mode + (during ? "during" : "before") + (owned ? "owned" : "reading")))
                        << version << mode << during << owned;
}
void McpTests::humanTakeoverObservationResume()
{
    QFETCH(QString, version); QFETCH(QString, waitFor); QFETCH(bool, during); QFETCH(bool, owned);
    Fixture f; QVERIFY(f.enable());
    QVERIFY(NovaTerm::Mcp::TestSupport::setTerminalGrant(f.service.access(), f.client, f.service.directory().entries().first(), true));
    Host host; QVERIFY(host.start(f.runtime(), f.token(), {}, false, version));
    auto read = f.identity(); read.insert("responseMode", "compact");
    const auto initial = host.call("novaterm_read_context", read).value("data").toObject();
    auto input = f.identity(); input.insert("inputToken", initial.value("inputToken"));
    input.insert("operationId", newId()); input.insert("waitMs", 0);
    input.insert("actions", QJsonArray{QJsonObject{{"type", "text"}, {"text", "agent"}}});
    if (owned) {
        QVERIFY(host.call("novaterm_interact_terminal", input).value("ok").toBool());
        QTRY_COMPARE(f.local.written, QByteArray("agent"));
    }
    const auto expectedBytes = owned ? QByteArray("agenthuman") : QByteArray("human");
    const auto baseline = host.call("novaterm_read_context", read).value("data").toObject();
    QVERIFY(!baseline.value("nextToken").toString().isEmpty());
    const auto takeover = [&f] { f.session.inputArbiter()->submitUserInput("human"); };
    if (during) QTimer::singleShot(30, &f.session, takeover); else takeover();
    read.insert("sinceToken", baseline.value("nextToken")); read.insert("waitMs", 400); read.insert("waitFor", waitFor);
    const auto response = host.call("novaterm_read_context", read);
    QVERIFY2(response.value("ok").toBool(), QJsonDocument(response).toJson().constData());
    const auto data = response.value("data").toObject();
    QCOMPARE(data.value("wakeReason").toString(), QString("control_changed"));
    QVERIFY(f.session.terminalController()->owner().isEmpty());
    QCOMPARE(f.local.written, expectedBytes);
    input.insert("inputToken", baseline.value("inputToken")); input.insert("operationId", newId());
    QCOMPARE(host.call("novaterm_interact_terminal", input).value("error").toObject().value("code").toString(), QString("CONTROL_INVALID"));
    QCOMPARE(f.local.written, expectedBytes);
    read.insert("sinceToken", data.value("nextToken")); read.insert("waitMs", 0);
    const auto next = host.call("novaterm_read_context", read);
    QVERIFY(next.value("ok").toBool());
    QCOMPARE(next.value("data").toObject().value("wakeReason").toString(), QString("deadline"));
}
void McpTests::humanInputKeepsLogCursorUntilClear_data()
{
    QTest::addColumn<QString>("version");
    QTest::newRow("2025") << QString(ProtocolVersion);
    QTest::newRow("2026") << QString("2026-07-28");
}
void McpTests::humanInputKeepsLogCursorUntilClear()
{
    QFETCH(QString, version); Fixture f; QVERIFY(f.enable());
    Host host; QVERIFY(host.start(f.runtime(), f.token(), {}, false, version));
    auto observation = f.identity(); observation.insert("responseMode", "compact");
    const auto observationToken = host.call("novaterm_read_context", observation).value("data").toObject().value("nextToken");
    auto read = f.identity(); read.insert("source", "log"); read.insert("start", "tail");
    const auto baseline = host.call("novaterm_read_context", read).value("data").toObject();
    QVERIFY(!baseline.value("nextToken").toString().isEmpty());
    f.session.inputArbiter()->submitUserInput("human-command\r");
    emit f.local.readyRead(QByteArray("manual-output\r\n").repeated(40));
    QVERIFY(f.core.waitForIdle());
    read.remove("start"); read.insert("sinceToken", baseline.value("nextToken"));
    const auto continued = host.call("novaterm_read_context", read);
    QVERIFY(continued.value("ok").toBool());
    QCOMPARE(continued.value("data").toObject().value("status").toString(), QString("ok"));
    QVERIFY(QJsonDocument(continued).toJson().contains("manual-output"));
    QVERIFY(f.core.clearAll()); QVERIFY(f.core.waitForIdle());
    observation.insert("sinceToken", observationToken);
    QCOMPARE(host.call("novaterm_read_context", observation).value("error").toObject().value("code").toString(), QString("CURSOR_STALE"));
    read.insert("sinceToken", continued.value("data").toObject().value("nextToken"));
    const auto cleared = host.call("novaterm_read_context", read);
    QVERIFY(cleared.value("ok").toBool());
    QCOMPARE(cleared.value("data").toObject().value("status").toString(), QString("invalidated"));
    QVERIFY(cleared.value("data").toObject().value("fragments").toArray().isEmpty());
    read.insert("sinceToken", cleared.value("data").toObject().value("earliestToken"));
    QCOMPARE(host.call("novaterm_read_context", read).value("data").toObject().value("status").toString(), QString("ok"));
}

void McpTests::compactAttentionWaitCoalescesScrollAndExpires()
{
    Fixture f;
    QVERIFY(f.enable());
    Host host;
    QVERIFY(host.start(f.runtime(), f.token()));
    auto read = f.identity(); read.insert("responseMode", "compact");
    const auto first = host.call("novaterm_read_context", read);
    QVERIFY(first.value("ok").toBool());
    read.insert("sinceToken", first.value("data").toObject().value("nextToken"));
    read.insert("waitMs", 400); read.insert("waitFor", "attention");
    QElapsedTimer time; time.start();
    host.begin("novaterm_read_context", read);
    emit f.local.readyRead(QByteArray(10000, 'a') + "\r\n");
    const auto response = host.next(2000);
    QVERIFY(time.elapsed() >= 350);
    const auto result = response.value("result").toObject();
    QVERIFY(QJsonDocument(result).toJson(QJsonDocument::Compact).size() <= 8192);
    const auto data = result.value("structuredContent").toObject().value("data").toObject();
    QCOMPARE(data.value("wakeReason").toString(), QString("deadline"));
    QVERIFY(data.value("command").toObject().value("state") != "finished");
}

void McpTests::observationReportsConfigurationAndIoAvailability()
{
    Fixture f; QVERIFY(f.enable()); Host host; QVERIFY(host.start(f.runtime(), f.token()));
    auto args = f.identity(); args.insert("responseMode", "compact");
    const auto response = host.call("novaterm_read_context", args);
    QVERIFY(response.value("ok").toBool());
    const auto data = response.value("data").toObject();
    const auto config = data.value("terminalConfiguration").toObject();
    QCOMPARE(config.value("lineEnding").toString(), QStringLiteral("cr"));
    QVERIFY(config.contains("remoteEcho")); QVERIFY(config.contains("promptConfigured"));
    const auto io = data.value("ioStatus").toObject();
    QCOMPARE(io.value("sessionGeneration").toString(), QString::number(f.session.statistics().generation));
    QVERIFY(!io.value("sampledAt").toString().isEmpty());
    QVERIFY(io.value("serial").isNull());

    Fixture serialFixture; serialFixture.makeSerial(); QVERIFY(serialFixture.enable());
    Host serialHost; QVERIFY(serialHost.start(serialFixture.runtime(), serialFixture.token()));
    auto serialArgs = serialFixture.identity(); serialArgs.insert("responseMode", "compact");
    const auto serialResponse = serialHost.call("novaterm_read_context", serialArgs);
    QVERIFY(serialResponse.value("ok").toBool());
    const auto serialData = serialResponse.value("data").toObject();
    const auto serialConfig = serialData.value("terminalConfiguration").toObject().value("serial").toObject();
    QCOMPARE(serialConfig.value("baudRate").toInt(), 115200);
    QCOMPARE(serialConfig.value("dataBits").toInt(), 8);
    QCOMPARE(serialConfig.value("parity").toString(), QStringLiteral("none"));
    const auto serialStatus = serialData.value("ioStatus").toObject().value("serial").toObject();
    QCOMPARE(serialStatus.value("generation").toString(), QString::number(serialFixture.serial->ioStatistics().generation));
    QVERIFY(serialStatus.contains("receivePendingBytes")); QVERIFY(serialStatus.contains("sendPendingBytes"));
    QVERIFY(serialStatus.contains("discardedReceiveBytes"));
    QVERIFY(QJsonDocument(serialResponse).toJson(QJsonDocument::Compact).size() <= 8192);
}

void McpTests::terminalCommandCompletionAndReadinessAreSeparateFromOutput()
{
    Fixture f;
    QVERIFY(f.makeIntegratedLocal());
    QVERIFY(f.enable());
    QVERIFY(NovaTerm::Mcp::TestSupport::setTerminalGrant(f.service.access(), f.client, f.service.directory().entries().first(), true));
    Host host; QVERIFY(host.start(f.runtime(), f.token()));
    auto read = f.identity(); read.insert("responseMode", "compact");
    QVERIFY(host.call("novaterm_read_context", read).value("ok").toBool());
    emit f.local.readyRead(QByteArrayLiteral("\x1b]633;NT;PROMPT;1;0\a"));
    QTRY_VERIFY(f.session.terminalController()->readyForCommand());
    const auto observed = host.call("novaterm_read_context", read).value("data").toObject();
    auto args = f.identity(); args.insert("inputToken", observed.value("inputToken"));
    args.insert("operationId", QUuid::createUuid().toString(QUuid::WithoutBraces));
    args.insert("actions", QJsonArray{QJsonObject{{"type", "command"}, {"command", "pwd"}}});
    args.insert("waitMs", 1500);
    QTimer::singleShot(100, &f.session, [&f] {
        emit f.local.readyRead(QByteArrayLiteral("/tmp\r\n\x1b]633;NT;PROMPT;2;0\a"));
    });
    const auto result = host.call("novaterm_interact_terminal", args);
    QVERIFY2(result.value("ok").toBool(), qPrintable(QString::fromUtf8(QJsonDocument(result).toJson())));
    const auto data = result.value("data").toObject();
    QCOMPARE(data.value("wakeReason").toString(), QString("command_finished"));
    QCOMPARE(data.value("command").toObject().value("state").toString(), QString("finished"));
    QCOMPARE(data.value("command").toObject().value("exitCode").toInt(-1), 0);
    QVERIFY(data.value("inputReadiness").toObject().value("canSubmitCommand").toBool());
    QCOMPARE(f.local.written, QByteArray("pwd\r"));
}

void McpTests::compactCaptureExpansionDoesNotMoveLiveCursor()
{
    Fixture f; QVERIFY(f.enable()); Host host; QVERIFY(host.start(f.runtime(), f.token()));
    emit f.local.readyRead(QByteArrayLiteral("first-line\r\nsecond-line\r\n"));
    QVERIFY(f.core.waitForIdle(1000));
    auto read = f.identity(); read.insert("responseMode", "compact"); read.insert("maxLines", 1);
    auto result = host.call("novaterm_read_context", read);
    QVERIFY(result.value("ok").toBool());
    const auto data = result.value("data").toObject();
    const auto expand = data.value("expandToken").toString();
    QVERIFY(!expand.isEmpty());
    auto args = f.identity(); args.insert("responseMode", "compact");
    args.insert("expandToken", expand); args.insert("maxBytes", 3); args.insert("maxLines", 2);
    QByteArray text;
    for (int page = 0; page < 200; ++page) {
        const auto expanded = host.call("novaterm_read_context", args);
        QVERIFY(expanded.value("ok").toBool());
        const auto body = expanded.value("data").toObject();
        QVERIFY(!body.contains("inputToken"));
        for (const auto& line : body.value("viewport").toArray()) text += line.toObject().value("text").toString().toUtf8();
        if (body.value("expandToken").isNull()) break;
        QVERIFY(body.value("expandToken").toString() != args.value("expandToken").toString());
        args.insert("expandToken", body.value("expandToken"));
    }
    QVERIFY(text.contains("first-line")); QVERIFY(text.contains("second-line"));
    read.insert("sinceToken", data.value("nextToken")); read.remove("maxLines");
    const auto unchanged = host.call("novaterm_read_context", read).value("data").toObject();
    QVERIFY(!unchanged.value("outputChanged").toBool());
}

void McpTests::fullProjectionExpansionStartsAtOmittedLine()
{
    Fixture f; QVERIFY(f.enable()); Host host; QVERIFY(host.start(f.runtime(), f.token()));
    emit f.local.readyRead(QByteArrayLiteral("alpha\r\nbeta\r\ngamma\r\n"));
    QVERIFY(f.core.waitForIdle(1000));
    auto read = f.identity(); read.insert("responseMode", "full"); read.insert("maxLines", 1);
    const auto first = host.call("novaterm_read_context", read);
    QVERIFY(first.value("ok").toBool());
    const auto token = first.value("data").toObject().value("expandToken").toString();
    QVERIFY(!token.isEmpty());
    auto expand = f.identity(); expand.insert("responseMode", "full");
    expand.insert("expandToken", token); expand.insert("maxLines", 1);
    const auto second = host.call("novaterm_read_context", expand);
    QVERIFY(second.value("ok").toBool());
    QString text;
    for (const auto& line : second.value("data").toObject().value("viewport").toArray())
        text += line.toObject().value("text").toString();
    QVERIFY(text.contains(QStringLiteral("beta")));
    QVERIFY(!text.contains(QStringLiteral("alpha")));
}

void McpTests::compactExpansionAdvancesForEscapedLongLine()
{
    Fixture f; QVERIFY(f.enable()); Host host; QVERIFY(host.start(f.runtime(), f.token()));
    f.core.resize(8000, 2); QVERIFY(f.core.waitForIdle(1000));
    QByteArray text;
    for (int i = 0; i < 2500; ++i) text += QByteArrayLiteral("\\\"");
    emit f.local.readyRead(text + "\r\n"); QVERIFY(f.core.waitForIdle(1000));
    auto read = f.identity(); read.insert("responseMode", "compact"); read.insert("maxLines", 1);
    const auto first = host.call("novaterm_read_context", read).value("data").toObject();
    auto token = first.value("expandToken").toString(); QVERIFY(!token.isEmpty());
    auto expand = f.identity(); expand.insert("responseMode", "compact");
    QByteArray expanded;
    for (int page = 0; page < 100 && !token.isEmpty(); ++page) {
        expand.insert("expandToken", token);
        const auto response = host.call("novaterm_read_context", expand);
        QVERIFY(response.value("ok").toBool());
        QVERIFY(QJsonDocument(toolResult(response)).toJson(QJsonDocument::Compact).size() <= 8192);
        const auto result = response.value("data").toObject();
        const auto viewport = result.value("viewport").toArray();
        QVERIFY(!viewport.isEmpty());
        for (const auto& line : viewport)
            expanded += line.toObject().value("text").toString().toUtf8();
        const auto next = result.value("expandToken").toString();
        QVERIFY(next != token);
        token = next;
    }
    QVERIFY(token.isEmpty());
    QVERIFY(expanded.contains(text));
}

void McpTests::compactExpansionRejectsTooSmallUtf8Budget()
{
    Fixture f; QVERIFY(f.enable()); Host host; QVERIFY(host.start(f.runtime(), f.token()));
    emit f.local.readyRead(QString::fromUtf8(u8"中").toUtf8());
    QVERIFY(f.core.waitForIdle(1000));
    auto read = f.identity(); read.insert("responseMode", "compact"); read.insert("maxLines", 1);
    const auto first = host.call("novaterm_read_context", read).value("data").toObject();
    const auto token = first.value("expandToken").toString(); QVERIFY(!token.isEmpty());
    auto expand = f.identity(); expand.insert("responseMode", "compact");
    expand.insert("expandToken", token); expand.insert("maxBytes", 1); expand.insert("maxLines", 1);
    const auto response = host.call("novaterm_read_context", expand);
    QVERIFY(!response.value("ok").toBool());
    QCOMPARE(response.value("error").toObject().value("code").toString(),
        QStringLiteral("TEXT_BUDGET_TOO_SMALL"));
}

void McpTests::compactCursorSupportsFullProjection()
{
    Fixture f; QVERIFY(f.enable()); Host host; QVERIFY(host.start(f.runtime(), f.token()));
    emit f.local.readyRead(QByteArrayLiteral("full-snapshot-marker\r\n"));
    QVERIFY(f.core.waitForIdle(1000));
    auto read = f.identity(); read.insert("responseMode", "compact");
    const auto first = host.call("novaterm_read_context", read);
    QVERIFY(first.value("ok").toBool());
    read.insert("responseMode", "full");
    read.insert("includeViewport", true);
    read.insert("sinceToken", first.value("data").toObject().value("nextToken"));
    const auto full = host.call("novaterm_read_context", read);
    QVERIFY2(full.value("ok").toBool(), qPrintable(QString::fromUtf8(QJsonDocument(full).toJson())));
    const auto containsMarker = [](const QJsonObject& response) {
        const auto viewport = response.value("data").toObject().value("viewport").toArray();
        return std::any_of(viewport.begin(), viewport.end(), [](const QJsonValue& line) {
            return line.toObject().value("text").toString().contains("full-snapshot-marker");
        });
    };
    QVERIFY(containsMarker(full));
    read.remove("responseMode");
    read.insert("sinceToken", full.value("data").toObject().value("nextToken"));
    const auto implicitFull = host.call("novaterm_read_context", read);
    QVERIFY(implicitFull.value("ok").toBool());
    QVERIFY(containsMarker(implicitFull));

    const auto legacy = host.call("novaterm_read_context", f.identity());
    QVERIFY(legacy.value("ok").toBool());
    read.insert("responseMode", "full");
    read.insert("sinceToken", legacy.value("data").toObject().value("nextToken"));
    const auto migratedFull = host.call("novaterm_read_context", read);
    QVERIFY(migratedFull.value("ok").toBool());
    QVERIFY(containsMarker(migratedFull));
    read.insert("responseMode", "compact");
    read.insert("sinceToken", migratedFull.value("data").toObject().value("nextToken"));
    const auto explicitViewport = host.call("novaterm_read_context", read);
    QVERIFY(explicitViewport.value("ok").toBool());
    QVERIFY(containsMarker(explicitViewport));
    read.remove("includeViewport");
    const auto compact = host.call("novaterm_read_context", read);
    QVERIFY(compact.value("ok").toBool());
    QVERIFY(compact.value("data").toObject().value("viewport").toArray().isEmpty());
}

void McpTests::fullProjectionTruncationRequiresReset_data()
{
    QTest::addColumn<bool>("byteBudget");
    QTest::newRow("line-budget") << false;
    QTest::newRow("byte-budget") << true;
}

void McpTests::fullProjectionTruncationRequiresReset()
{
    QFETCH(bool, byteBudget);
    Fixture f; QVERIFY(f.enable()); Host host; QVERIFY(host.start(f.runtime(), f.token()));
    emit f.local.readyRead(QByteArrayLiteral("full-first\r\nfull-second\r\n"));
    QVERIFY(f.core.waitForIdle(1000));
    auto read = f.identity(); read.insert("responseMode", "full");
    read.insert("includeViewport", true);
    read.insert("maxBytes", byteBudget ? 3 : 65536);
    read.insert("maxLines", byteBudget ? 1024 : 1);
    const auto response = host.call("novaterm_read_context", read);
    QVERIFY(response.value("ok").toBool());
    const auto data = response.value("data").toObject();
    QVERIFY(!data.value("sourceTruncated").toBool());
    QVERIFY(data.value("outputTruncated").toBool());
    QVERIFY(data.value("resetRequired").toBool());
    QVERIFY(data.value("nextToken").isNull());
    const auto viewport = data.value("viewport").toArray();
    QVERIFY(!viewport.isEmpty());
    QCOMPARE(viewport.first().toObject().value("text").toString(),
        byteBudget ? QStringLiteral("ful") : QStringLiteral("full-first"));
    read.insert("responseMode", "compact");
    const auto compact = host.call("novaterm_read_context", read);
    QVERIFY(compact.value("ok").toBool());
    const auto compactData = compact.value("data").toObject();
    QVERIFY(compactData.value("projectionLimited").toBool());
    QVERIFY(!compactData.value("resetRequired").toBool());
    QVERIFY(!compactData.value("nextToken").toString().isEmpty());
    QVERIFY(!compactData.value("expandToken").toString().isEmpty());
}

void McpTests::compactExpansionPreservesSourceGap()
{
    Fixture f; QVERIFY(f.enable()); Host host; QVERIFY(host.start(f.runtime(), f.token()));
    QByteArray output;
    for (int line = 0; line < 1100; ++line) output += QByteArrayLiteral("x\r\n");
    emit f.local.readyRead(output); QVERIFY(f.core.waitForIdle(1000));
    auto read = f.identity(); read.insert("responseMode", "compact"); read.insert("maxLines", 1);
    const auto first = host.call("novaterm_read_context", read).value("data").toObject();
    QVERIFY(first.value("sourceGap").toBool());
    auto expand = f.identity(); expand.insert("responseMode", "compact");
    expand.insert("expandToken", first.value("expandToken")); expand.insert("maxLines", 1);
    const auto response = host.call("novaterm_read_context", expand);
    QVERIFY(response.value("ok").toBool());
    const auto data = response.value("data").toObject();
    QVERIFY(data.value("sourceGap").toBool());
    QVERIFY(data.value("sourceTruncated").toBool());
    QVERIFY(data.value("resetRequired").toBool());
}

void McpTests::maximumTerminalCommandIncludesConfiguredLineEnding()
{
    Fixture f; QVERIFY(f.makeIntegratedLocal()); QVERIFY(f.enable());
    QVERIFY(NovaTerm::Mcp::TestSupport::setTerminalGrant(f.service.access(),
        f.client, f.service.directory().entries().first(), true));
    Host host; QVERIFY(host.start(f.runtime(), f.token()));
    emit f.local.readyRead(QByteArrayLiteral("\x1b]633;NT;PROMPT;1;0\a"));
    QTRY_VERIFY(f.session.terminalController()->readyForCommand());
    auto read = f.identity(); read.insert("responseMode", "compact");
    const auto observed = host.call("novaterm_read_context", read).value("data").toObject();
    const QString command(16 * 1024, QLatin1Char('a'));
    auto args = f.identity(); args.insert("inputToken", observed.value("inputToken"));
    args.insert("operationId", QUuid::createUuid().toString(QUuid::WithoutBraces));
    args.insert("actions", QJsonArray{QJsonObject{{"type", "command"}, {"command", command}}});
    args.insert("waitMs", 0);
    const auto response = host.call("novaterm_interact_terminal", args);
    QVERIFY2(response.value("ok").toBool(), qPrintable(QString::fromUtf8(QJsonDocument(response).toJson())));
    QTRY_COMPARE(f.local.written, command.toUtf8() + '\r');
}

void McpTests::managedElevationRejectsWithoutAdapter()
{
    Fixture f; QVERIFY(f.enable());
    const auto entry = f.service.directory().entries().first();
    QVERIFY(NovaTerm::Mcp::TestSupport::setTerminalGrant(f.service.access(), f.client, entry, true, true));
    Host host; QVERIFY(host.start(f.runtime(), f.token()));
    auto read = f.identity(); read.insert("responseMode", "compact");
    const auto data = host.call("novaterm_read_context", read).value("data").toObject();
    auto args = f.identity(); args.insert("inputToken", data.value("inputToken"));
    args.insert("operationId", QUuid::createUuid().toString(QUuid::WithoutBraces));
    args.insert("method", "su"); args.insert("mode", "shell");
    const auto result = host.call("novaterm_request_elevation", args);
    QVERIFY(!result.value("ok").toBool());
    QVERIFY(f.local.written.isEmpty());
}

int directoryLoopbackCheck(quint16 port)
{
    QTemporaryDir root;
    SshConfig config; config.host = "127.0.0.1"; config.port = port;
    config.username = "fixture"; config.password = "fixture-only";
    SshTransport transport(config);
    SshTransportTestAccess::knownHosts(transport, root.filePath("known_hosts"));
    QObject::connect(&transport, &SshTransport::hostKeyRequired, &transport, [&transport] { transport.acceptHostKey(); });
    if (!transport.connectToHost() || !waitFor([&] { return transport.isConnected(); }, 10000)) return 1;
    SftpSession backend;
    QSignalSpy connected(&backend, &SftpSession::connected);
    QSignalSpy received(&backend, &SftpSession::directoryRequestFinished);
    QSignalSpy legacy(&backend, &SftpSession::directoryListed);
    QSignalSpy errors(&backend, &SftpSession::errorOccurred);
    backend.connectToHost(config, transport.serverHostKeyFingerprint(), root.filePath("known_hosts"));
    if (!waitFor([&] { return !connected.isEmpty() || !errors.isEmpty(); }, 10000) || connected.isEmpty()) {
        std::fprintf(stderr, "SFTP connect failed: %s\n", errors.isEmpty() ? "timeout" : qPrintable(errors.first().first().toString())); return 2;
    }
    const auto list = [&](const QString& path) -> std::optional<SftpDirectoryResult> {
        const auto request = backend.requestDirectory(path);
        if (!request || !waitFor([&] {
            for (const auto& row : received) if (row.first().toULongLong() == request) return true;
            return false;
        }, 6000)) return std::nullopt;
        for (const auto& row : received)
            if (row.first().toULongLong() == request) return qvariant_cast<SftpDirectoryResult>(row.at(1));
        return std::nullopt;
    };
    const auto first = list("/browser");
    if (!first || !first->error.isEmpty() || first->path != "/browser") return 3;
    QStringList names;
    for (const auto& entry : first->entries) {
        if (!entry.directory && !entry.linkTargetDirectory) return 4;
        names.append(entry.name);
    }
    if (!names.contains("a") || !names.contains("b") || !names.contains(QStringLiteral("带 空格"))
        || names.contains("ordinary-file") || first->truncated || !legacy.isEmpty()) return 5;
    const auto canonical = list("/browser/a/..");
    if (!canonical || canonical->path != "/browser" || !canonical->error.isEmpty()) return 6;
    if (names.contains("link-a")) {
        const auto linked = list("/browser/link-a");
        if (!linked || linked->path != "/browser/a" || !linked->error.isEmpty()) return 6;
    }
    const auto large = list("/browser/big");
    if (!large || !large->truncated || large->entries.size() != 1024 || !large->error.isEmpty()) return 7;
    const auto missing = list("/does-not-exist");
    if (!missing || missing->error.isEmpty() || !errors.isEmpty()) return 8;
    const auto count = received.size(); backend.listDirectory("/browser");
    if (!waitFor([&] { return legacy.size() == 1; }, 6000) || received.size() != count) return 9;
    std::printf("SFTP directories, UTF-8, canonical paths, 1024-entry bound, errors and legacy isolation: PASS\n");
    backend.disconnectFromHost(); transport.disconnect();
    return 0;
}

int main(int argc, char** argv)
{
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication application(argc, argv);
#ifdef Q_OS_WIN
    // offscreen 后端不自动读取 Windows 字体目录，显式装入系统字体供布局截图使用。
    const auto fontRoot = qEnvironmentVariable("WINDIR", "C:/Windows") + "/Fonts/";
    if (QFontDatabase::addApplicationFont(fontRoot + "segoeui.ttf") >= 0)
        application.setFont(QFont(QStringLiteral("Segoe UI"), 10));
    QFontDatabase::addApplicationFont(fontRoot + "msyh.ttc");
#endif
    const auto arguments = application.arguments();
    if (arguments.size() == 3 && arguments[1] == "--directory-loopback-check") {
        bool ok = false; const auto port = arguments[2].toUShort(&ok);
        return ok && port ? directoryLoopbackCheck(port) : 1;
    }
    if (arguments.size() == 3 && arguments[1] == "--interop-fixture")
        return interopFixture(application, arguments[2]);
    if (arguments.size() == 3 && arguments[1] == "--shutdown-fixture")
        return interopFixture(application, arguments[2]);
    if (arguments.size() == 3 && (arguments[1] == "--perf-fixture" || arguments[1] == "--perf-baseline"))
        return performanceFixture(application, arguments[2], arguments[1] == "--perf-fixture");
    McpTests tests;
    return QTest::qExec(&tests, argc, argv);
}
void McpTests::clearTerminalIsExplicitIdempotentAndInvalidatesObservation_data()
{
    QTest::addColumn<QString>("version"); QTest::addColumn<bool>("serial"); QTest::addColumn<bool>("all");
    QTest::newRow("2025-ssh-all") << QString(ProtocolVersion) << false << true;
    QTest::newRow("2025-uart-history") << QString(ProtocolVersion) << true << false;
    QTest::newRow("2026-ssh-history") << QString("2026-07-28") << false << false;
    QTest::newRow("2026-uart-all") << QString("2026-07-28") << true << true;
}
void McpTests::workflowWaitAndTasksUseBothProtocols_data()
{
    QTest::addColumn<QString>("version"); QTest::addColumn<int>("kind");
    for (const auto& version : {QString(ProtocolVersion), QString("2026-07-28")})
        for (const auto kind : {TransportKind::Ssh, TransportKind::Serial})
            QTest::newRow(qPrintable(version + (kind == TransportKind::Ssh ? "-ssh" : "-uart")))
                << version << int(kind);
}

void McpTests::historicalInputIdsCannotCrossToolBoundaries_data()
{
    workflowWaitAndTasksUseBothProtocols_data();
}

void McpTests::historicalInputIdsCannotCrossToolBoundaries()
{
    QFETCH(QString, version); QFETCH(int, kind);
    Fixture f;
    f.session.close(CloseMode::Abort); QVERIFY(f.session.resetForReuse());
    RuntimeConfig config; config.transportKind = static_cast<TransportKind>(kind);
    config.transport.insert("interactiveLineEnding", "crlf");
    f.session.attach(&f.local, TerminalSession::Ownership::Borrowed, config);
    QVERIFY(f.session.start()); QVERIFY(f.enable());
    QVERIFY(NovaTerm::Mcp::TestSupport::setTerminalGrant(f.service.access(), f.client,
        f.service.directory().entries().first(), true));
    Host host; QVERIFY(host.start(f.runtime(), f.token(), {}, false, version));
    const auto token = [&] {
        auto read = f.identity(); read.insert("responseMode", "full");
        return host.call("novaterm_read_context", read).value("data").toObject().value("inputToken").toString();
    };
    auto first = f.identity(); first.insert("inputToken", token());
    QVERIFY(!first.value("inputToken").toString().isEmpty());
    first.insert("operationId", newId()); first.insert("waitMs", 0);
    first.insert("actions", QJsonArray{QJsonObject{{"type", "text"}, {"text", "first"}},
        QJsonObject{{"type", "line_ending"}}});
    QVERIFY(host.call("novaterm_interact_terminal", first).value("ok").toBool());
    QTRY_COMPARE(f.local.written, QByteArray("first\r\n"));
    auto second = first; second.insert("inputToken", token()); second.insert("operationId", newId());
    second.insert("actions", QJsonArray{QJsonObject{{"type", "text"}, {"text", "second"}},
        QJsonObject{{"type", "line_ending"}}});
    QVERIFY(host.call("novaterm_interact_terminal", second).value("ok").toBool());
    QTRY_COMPARE(f.local.written, QByteArray("first\r\nsecond\r\n"));
    QVERIFY(host.call("novaterm_interact_terminal", second).value("ok").toBool());
    auto task = f.identity(); task.insert("inputToken", token());
    task.insert("operationId", first.value("operationId")); task.insert("timeoutMs", 60000);
    task.insert("actions", QJsonArray{QJsonObject{{"type", "text"}, {"text", "UNEXPECTED"}}});
    QCOMPARE(host.call("novaterm_start_task", task).value("error").toObject().value("code").toString(),
        QString("INPUT_SEQUENCE_CONFLICT"));
    auto release = second; release.insert("inputToken", token()); release.insert("operationId", newId());
    release.insert("actions", QJsonArray{QJsonObject{{"type", "release"}}});
    QVERIFY(host.call("novaterm_interact_terminal", release).value("ok").toBool());
    first.insert("inputToken", token());
    QCOMPARE(host.call("novaterm_interact_terminal", first).value("error").toObject().value("code").toString(),
        QString("INPUT_SEQUENCE_CONFLICT"));
    QCOMPARE(f.local.written, QByteArray("first\r\nsecond\r\n"));
    task.insert("operationId", newId()); task.insert("inputToken", token());
    task.insert("actions", QJsonArray{QJsonObject{{"type", "text"}, {"text", "third"}}});
    const auto started = host.call("novaterm_start_task", task); QVERIFY(started.value("ok").toBool());
    const auto taskId = started.value("data").toObject().value("taskId").toString();
    QVERIFY(!taskId.isEmpty());
    QCOMPARE(host.call("novaterm_start_task", task).value("data").toObject().value("taskId").toString(), taskId);
    QTRY_COMPARE(f.local.written, QByteArray("first\r\nsecond\r\nthird"));
    auto query = f.identity(); query.insert("operationId", task.value("operationId"));
    QCOMPARE(host.call("novaterm_query_task", query).value("data").toObject().value("taskId").toString(), taskId);
}
void McpTests::workflowWaitCancellationAndMcpReenable_data()
{
    QTest::addColumn<QString>("version");
    QTest::newRow("2025") << QString(ProtocolVersion);
    QTest::newRow("2026") << QString("2026-07-28");
}
void McpTests::workflowWaitCancellationAndMcpReenable()
{
    QFETCH(QString, version);
    Fixture f; QVERIFY(f.enable());
    auto entry = f.service.directory().entries().first();
    QVERIFY(NovaTerm::Mcp::TestSupport::setTerminalGrant(f.service.access(), f.client, entry, true));
    Host host; QVERIFY(host.start(f.runtime(), f.token(), {}, false, version));
    auto wait = f.identity(); wait.insert("source", "log"); wait.insert("texts", QJsonArray{"NEVER_MATCH"});
    wait.insert("waitMs", 30000);
    for (int i = 0; i < 20; ++i) {
        const auto cancelled = f.service.statistics().value("cancelled").toString().toULongLong();
        const auto admitted = f.service.statistics().value("requests").toString().toULongLong();
        const int id = host.begin("novaterm_wait_text", wait);
        // RPC 已进入后端后取消；下一次同客户端等待不能被不可达续扫记录堵住。
        QTRY_COMPARE(f.service.statistics().value("requests").toString().toULongLong(), admitted + 1);
        if (version == "2026-07-28") host.cancelPendingRequests();
        else host.send({{"jsonrpc", "2.0"}, {"method", "notifications/cancelled"},
            {"params", QJsonObject{{"requestId", id}}}});
        QTRY_COMPARE(f.service.statistics().value("cancelled").toString().toULongLong(), cancelled + 1);
    }
    wait.insert("waitMs", 0);
    const auto after = host.call("novaterm_wait_text", wait);
    QVERIFY2(after.value("ok").toBool(), qPrintable(QString::fromUtf8(QJsonDocument(after).toJson())));
    QCOMPARE(after.value("data").toObject().value("status").toString(), "timeout");
    QVERIFY(f.local.written.isEmpty());
    QVERIFY(f.service.access().setEnabled(false));
    QVERIFY(f.enable());
    entry = f.service.directory().entries().first();
    QVERIFY(NovaTerm::Mcp::TestSupport::setTerminalGrant(f.service.access(), f.client, entry, true));
    Host enabled; QVERIFY(enabled.start(f.runtime(), f.token(), {}, false, version));
    auto read = f.identity(); read.insert("responseMode", "compact");
    auto start = f.identity(); start.insert("operationId", newId());
    start.insert("inputToken", enabled.call("novaterm_read_context", read).value("data").toObject().value("inputToken"));
    start.insert("actions", QJsonArray{QJsonObject{{"type", "text"}, {"text", "after-enable"}}});
    const auto admitted = enabled.call("novaterm_start_task", start);
    QVERIFY2(admitted.value("ok").toBool(), qPrintable(QString::fromUtf8(QJsonDocument(admitted).toJson())));
    QTRY_COMPARE(f.local.written, QByteArray("after-enable"));
}
void McpTests::workflowWaitAndTasksUseBothProtocols()
{
    QFETCH(QString, version); QFETCH(int, kind);
    Fixture f;
    f.session.close(CloseMode::Abort); QVERIFY(f.session.resetForReuse());
    RuntimeConfig config; config.transportKind = static_cast<TransportKind>(kind);
    config.transport.insert("interactiveLineEnding", "crlf");
    f.session.attach(&f.local, TerminalSession::Ownership::Borrowed, config);
    QVERIFY(f.session.start()); QVERIFY(f.enable());
    const auto entry = f.service.directory().entries().first();
    QVERIFY(NovaTerm::Mcp::TestSupport::setTerminalGrant(f.service.access(), f.client, entry, true));
    f.core.resize(80, 2); QVERIFY(f.core.waitForIdle());
    QVERIFY(f.core.writeInput("PASS_OLD\r\nold\r\nend\r\n").fullyAccepted()); QVERIFY(f.core.waitForIdle());
    Host host; QVERIFY(host.start(f.runtime(), f.token(), {}, false, version));
    const auto directory = host.call("novaterm_list_sessions").value("data").toObject().value("sessions").toArray();
    const auto taskCapabilities = directory.first().toObject().value("availability").toObject().value("terminalTasks").toObject();
    QVERIFY(taskCapabilities.value("canStart").toBool()); QVERIFY(taskCapabilities.value("canObserve").toBool());
    auto wait = f.identity(); wait.insert("source", "log"); wait.insert("texts", QJsonArray{"PASS"});
    const auto old = host.call("novaterm_wait_text", wait);
    QVERIFY2(old.value("ok").toBool(), qPrintable(QString::fromUtf8(QJsonDocument(old).toJson())));
    QCOMPARE(old.value("data").toObject().value("status").toString(), "timeout");
    wait.insert("sinceToken", old.value("data").toObject().value("nextToken"));
    QVERIFY(f.core.writeInput("PASS_NEW\r\nnext\r\nend\r\n").fullyAccepted()); QVERIFY(f.core.waitForIdle());
    const auto matched = host.call("novaterm_wait_text", wait);
    QCOMPARE(matched.value("data").toObject().value("status").toString(), "matched");
    QVERIFY(!matched.value("data").toObject().value("provesSuccess").toBool());
    QVERIFY(f.local.written.isEmpty());
    auto screen = f.identity(); screen.insert("source", "screen"); screen.insert("start", "current");
    screen.insert("texts", QJsonArray{"login:"});
    QVERIFY(f.core.writeInput("\rlogin: ").fullyAccepted()); QVERIFY(f.core.waitForIdle());
    screen.insert("waitMs", 1000);
    const auto prompt = host.call("novaterm_wait_text", screen);
    QCOMPARE(prompt.value("data").toObject().value("status").toString(), "matched");
    QVERIFY(!prompt.value("data").toObject().value("revision").toString().isEmpty());
    auto observe = f.identity(); observe.insert("responseMode", "compact");
    const auto context = host.call("novaterm_read_context", observe).value("data").toObject();
    auto start = f.identity(); start.insert("inputToken", context.value("inputToken"));
    start.insert("operationId", newId()); start.insert("timeoutMs", 600000);
    start.insert("actions", QJsonArray{QJsonObject{{"type", "text"}, {"text", "long-job"}},
        QJsonObject{{"type", "line_ending"}}});
    const auto admitted = host.call("novaterm_start_task", start);
    QVERIFY2(admitted.value("ok").toBool(), qPrintable(QString::fromUtf8(QJsonDocument(admitted).toJson())));
    const auto task = admitted.value("data").toObject().value("taskId").toString(); QVERIFY(!task.isEmpty());
    QTRY_COMPARE(f.local.written, QByteArray("long-job\r\n"));
    // 另一个协议连接恢复受理结果，查询和精确启动重试都不能再次输入。
    Host retry; QVERIFY(retry.start(f.runtime(), f.token(), {}, false, version));
    auto query = f.identity(); query.insert("operationId", start.value("operationId"));
    const auto recovered = retry.call("novaterm_query_task", query);
    QCOMPARE(recovered.value("data").toObject().value("taskId").toString(), task);
    const auto replay = retry.call("novaterm_start_task", start);
    QCOMPARE(replay.value("data").toObject().value("taskId").toString(), task);
    QCOMPARE(f.local.written, QByteArray("long-job\r\n"));
    auto conflict = start; conflict.insert("timeoutMs", 600001);
    QCOMPARE(retry.call("novaterm_start_task", conflict).value("error").toObject().value("code").toString(), "INPUT_SEQUENCE_CONFLICT");
    query.remove("operationId"); query.insert("taskId", task);
    query.insert("sinceToken", admitted.value("data").toObject().value("baseline").toObject().value("nextToken"));
    const auto running = retry.call("novaterm_query_task", query).value("data").toObject();
    QCOMPARE(running.value("status").toString(), "running");
    QVERIFY(!running.value("completed").toBool()); QVERIFY(running.value("exitCode").isNull());
    QVERIFY(!running.value("terminationConfirmed").toBool());
    QVERIFY(running.value("output").toObject().value("source") == "log");
    // 人工接管后旧任务停止不能抢回人的控制，也不能把新命令当成旧任务。
    f.session.writeUserInput("human-command\r");
    const auto bytes = f.local.written;
    auto stop = f.identity(); stop.insert("taskId", task); stop.insert("operationId", newId());
    const auto stopped = retry.call("novaterm_stop_task", stop);
    QCOMPARE(stopped.value("error").toObject().value("code").toString(), "CONTROL_INVALID");
    QCOMPARE(f.local.written, bytes);
    QVERIFY(NovaTerm::Mcp::TestSupport::setGrant(f.service.access(), f.client, entry, false));
    QVERIFY(!retry.call("novaterm_query_task", query).value("ok").toBool());
    QCOMPARE(f.local.written, bytes);
}
void McpTests::clearTerminalIsExplicitIdempotentAndInvalidatesObservation()
{
    QFETCH(QString, version); QFETCH(bool, serial); QFETCH(bool, all);
    Fixture f;
    if (serial) {
        f.session.close(CloseMode::Abort); QVERIFY(f.session.resetForReuse());
        f.session.attach(&f.local, TerminalSession::Ownership::Borrowed, TransportKind::Serial);
        QVERIFY(f.session.start());
    } else f.makeSsh();
    QVERIFY(f.enable());
    f.core.resize(80, 2); QVERIFY(f.core.waitForIdle());
    QByteArray before;
    for (int i=0; i<80; ++i) before += "OLD_HISTORY_" + QByteArray::number(i) + "\r\n";
    QVERIFY(f.core.writeInput(before).fullyAccepted()); QVERIFY(f.core.waitForIdle());
    Host deniedHost; QVERIFY(deniedHost.start(f.runtime(), f.token(), {}, false, version));
    auto logArgs = f.identity(); logArgs.insert("source", "log"); logArgs.insert("start", "tail");
    auto baseline = deniedHost.call("novaterm_read_context", logArgs).value("data").toObject();
    auto args = f.identity(); args.insert("operationId", QUuid::createUuid().toString(QUuid::WithoutBraces));
    args.insert("scope", all ? "all" : "scrollback"); args.insert("expectedGeneration", baseline.value("cacheGeneration"));
    args.insert("clearToken", baseline.value("clearToken"));
    const auto generation = f.core.cacheGeneration();
    QVERIFY(!deniedHost.call("novaterm_clear_terminal", args).value("ok").toBool());
    QCOMPARE(f.core.cacheGeneration(), generation);
    const auto entry = f.service.directory().entries().first();
    QVERIFY(NovaTerm::Mcp::TestSupport::setTerminalGrant(f.service.access(), f.client, entry, true));
    QVERIFY(NovaTerm::Mcp::TestSupport::applyOne(f.service.access(), f.client, entry,
        PermissionKind::ClearTerminal, true));
    Host host; QVERIFY(host.start(f.runtime(), f.token(), {}, false, version));
    auto legacyArgs = f.identity();
    const auto legacy = host.call("novaterm_read_context", legacyArgs).value("data").toObject();
    auto compactArgs = f.identity(); compactArgs.insert("responseMode", "compact");
    const auto compact = host.call("novaterm_read_context", compactArgs).value("data").toObject();
    QVERIFY(!compact.value("inputToken").toString().isEmpty());
    auto smallBudget = f.identity(); smallBudget.insert("responseMode", "full"); smallBudget.insert("maxBytes", 24); smallBudget.insert("maxLines", 1);
    const auto expanded = host.call("novaterm_read_context", smallBudget).value("data").toObject();
    QVERIFY(!expanded.value("expandToken").toString().isEmpty());
    baseline = host.call("novaterm_read_context", logArgs).value("data").toObject();
    args.insert("expectedGeneration", baseline.value("cacheGeneration")); args.insert("clearToken", baseline.value("clearToken"));
    const auto cleared = host.call("novaterm_clear_terminal", args);
    QVERIFY2(cleared.value("ok").toBool(), qPrintable(QString::fromUtf8(QJsonDocument(cleared).toJson())));
    const auto data = cleared.value("data").toObject();
    QCOMPARE(data.value("status").toString(), QString("applied"));
    QVERIFY(data.value("cacheGeneration").toString().toULongLong() > generation);
    QCOMPARE(f.core.scrollbackLineCount(), 0);
    QCOMPARE(data.value("baseline").toObject().value("fragments").toArray().size(), 0);
    for (const auto& old : {legacy, compact}) {
        auto continuation = f.identity(); continuation.insert("sinceToken", old.value("nextToken"));
        if (old == compact) continuation.insert("responseMode", "compact");
        QVERIFY(!host.call("novaterm_read_context", continuation).value("ok").toBool());
        auto search = f.identity(); search.insert("captureId", old.value("captureId")); search.insert("query", "OLD");
        QVERIFY(!host.call("novaterm_search_context", search).value("ok").toBool());
    }
    auto expand = f.identity(); expand.insert("expandToken", expanded.value("expandToken"));
    QCOMPARE(host.call("novaterm_read_context", expand).value("error").toObject().value("code").toString(),
        QString("CAPTURE_NOT_AVAILABLE"));
    auto input = f.identity(); input.insert("inputToken", compact.value("inputToken"));
    input.insert("operationId", QUuid::createUuid().toString(QUuid::WithoutBraces));
    input.insert("actions", QJsonArray{QJsonObject{{"type", "key"}, {"key", "Tab"}}});
    input.insert("waitMs", 0);
    QVERIFY(!host.call("novaterm_interact_terminal", input).value("ok").toBool());
    auto oldLog = f.identity(); oldLog.insert("source", "log"); oldLog.insert("sinceToken", baseline.value("nextToken"));
    QCOMPARE(host.call("novaterm_read_context", oldLog).value("data").toObject().value("status").toString(), QString("invalidated"));
    QVERIFY(f.core.writeInput("NEW_AFTER_CLEAR\r\nNEW_AFTER_CLEAR\r\nNEW_AFTER_CLEAR\r\n").fullyAccepted()); QVERIFY(f.core.waitForIdle());
    const auto afterGeneration = f.core.cacheGeneration(); const auto lines = f.core.scrollbackLineCount(); QVERIFY(lines > 0);
    Host retry; QVERIFY(retry.start(f.runtime(), f.token(), {}, false, version));
    QCOMPARE(retry.call("novaterm_clear_terminal", args), cleared);
    QCOMPARE(f.core.cacheGeneration(), afterGeneration); QCOMPARE(f.core.scrollbackLineCount(), lines);
    auto conflict = args; conflict.insert("scope", all ? "scrollback" : "all");
    QCOMPARE(retry.call("novaterm_clear_terminal", conflict).value("error").toObject().value("code").toString(), QString("INPUT_SEQUENCE_CONFLICT"));
    const auto fresh = retry.call("novaterm_read_context", compactArgs);
    QVERIFY(fresh.value("ok").toBool());
    QVERIFY(!QJsonDocument(fresh).toJson().contains("OLD_HISTORY_0"));
    QVERIFY(NovaTerm::Mcp::TestSupport::applyOne(f.service.access(), f.client, entry,
        PermissionKind::ClearTerminal, false));
    QVERIFY(!retry.call("novaterm_clear_terminal", args).value("ok").toBool());
    QCOMPARE(f.core.scrollbackLineCount(), lines);
    QVERIFY(f.local.written.isEmpty());
}
void McpTests::localCacheMutationsInvalidateRetainedObservations_data()
{
    QTest::addColumn<int>("mutation");
    QTest::newRow("menu-clear-all") << 0;
    QTest::newRow("menu-clear-history") << 1;
    QTest::newRow("device-erase-history") << 2;
    QTest::newRow("resize-pop-history") << 3;
}
void McpTests::localCacheMutationsInvalidateRetainedObservations()
{
    QFETCH(int, mutation);
    Fixture f; QVERIFY(f.enable());
    f.core.resize(80, 2); QVERIFY(f.core.waitForIdle());
    QVERIFY(f.core.writeInput("BEFORE_CLEAR\r\nBEFORE_CLEAR\r\nBEFORE_CLEAR\r\nBEFORE_CLEAR\r\n").fullyAccepted());
    QVERIFY(f.core.waitForIdle());
    Host host; QVERIFY(host.start(f.runtime(), f.token()));
    auto legacyArgs = f.identity();
    auto compactArgs = f.identity(); compactArgs.insert("responseMode", "compact");
    const auto legacy = host.call("novaterm_read_context", legacyArgs).value("data").toObject();
    const auto compact = host.call("novaterm_read_context", compactArgs).value("data").toObject();
    QVERIFY(!legacy.value("nextToken").toString().isEmpty()); QVERIFY(!compact.value("nextToken").toString().isEmpty());
    auto boundedArgs = f.identity(); boundedArgs.insert("responseMode", "full");
    boundedArgs.insert("maxBytes", 24); boundedArgs.insert("maxLines", 1);
    const auto bounded = host.call("novaterm_read_context", boundedArgs).value("data").toObject();
    QVERIFY(!bounded.value("expandToken").toString().isEmpty());
    const auto generation = f.core.cacheGeneration();
    if (mutation == 0) QVERIFY(f.core.clearAll());
    else if (mutation == 1) QVERIFY(f.core.clearScrollback());
    else if (mutation == 2) QVERIFY(f.core.writeInput("\x1b[3J").fullyAccepted());
    else f.core.resize(80, 12);
    QVERIFY(f.core.waitForIdle()); // no GUI events are needed to publish the generation
    QVERIFY(f.core.cacheGeneration() != generation);
    auto expandArgs = f.identity(); expandArgs.insert("expandToken", bounded.value("expandToken"));
    QCOMPARE(host.call("novaterm_read_context", expandArgs).value("error").toObject().value("code").toString(),
        QString("CAPTURE_NOT_AVAILABLE"));
    for (const auto& capture : {legacy, compact}) {
        auto continuation = f.identity(); continuation.insert("sinceToken", capture.value("nextToken"));
        if (capture == compact) continuation.insert("responseMode", "compact");
        const auto response = host.call("novaterm_read_context", continuation);
        QCOMPARE(response.value("error").toObject().value("code").toString(), QString("CURSOR_STALE"));
        auto search = f.identity(); search.insert("captureId", capture.value("captureId")); search.insert("query", "BEFORE");
        QCOMPARE(host.call("novaterm_search_context", search).value("error").toObject().value("code").toString(), QString("CAPTURE_NOT_AVAILABLE"));
    }
    const auto fresh = host.call("novaterm_read_context", compactArgs);
    QVERIFY(fresh.value("ok").toBool());
    if (mutation == 0) QVERIFY(!QJsonDocument(fresh).toJson().contains("BEFORE_CLEAR"));
    QVERIFY(f.local.written.isEmpty());
}
void McpTests::clearAdapterTracksSessionObjectReuseAndDestruction()
{
    Fixture f;
    f.session.close(CloseMode::Abort);
    class FlowControlledLocal final : public ITransport {
    public:
        bool connectToHost() override { online = true; emit connected(); return true; }
        void disconnect() override { online = false; emit disconnected(); }
        void write(const QByteArray&) override {}
        void resizeTerminal(int, int) override {}
        bool isConnected() const override { return online; }
        QString errorString() const override { return {}; }
        bool setReadPaused(bool) override { return true; }
        bool online{false};
    } flow;
    auto session = std::make_unique<TerminalSession>(&f.core);
    session->attach(&flow, TerminalSession::Ownership::Borrowed, TransportKind::LocalShell);
    QVERIFY(session->start()); f.service.directory().add(session.get());
    QVERIFY(f.enableWithoutSessionPermissions());
    const auto authorize = [&] {
        const auto entry = f.service.directory().find(session->id().toString(QUuid::WithoutBraces));
        return entry && NovaTerm::Mcp::TestSupport::setGrant(f.service.access(), f.client, *entry, true)
            && NovaTerm::Mcp::TestSupport::applyOne(f.service.access(), f.client, *entry,
                PermissionKind::ClearTerminal, true);
    };
    const auto key = randomBytes();
    TerminalClearAdapter adapter(f.service.access(), f.service.directory(), "test", key, nullptr);
    const auto request = [&] {
        const auto entry = f.service.directory().find(session->id().toString(QUuid::WithoutBraces));
        ReadContextRequest read; read.session = NovaTerm::Mcp::SessionId{entry->id}; read.epoch = Epoch{entry->epoch};
        read.source = ContextSource::Log; read.start = LogInitialPosition::Tail;
        const auto baseline = readLogContext(f.service.access(), f.service.directory(), "test", f.client, key, read);
        if (isError(baseline)) return ClearRequest{};
        const auto data = std::get<QJsonObject>(baseline);
        return ClearRequest{read.session, read.epoch, OperationId{newId()}, true,
            data.value("cacheGeneration").toString().toULongLong(), data.value("clearToken").toString()};
    };
    QVERIFY(authorize()); QVERIFY(f.core.waitForIdle());
    auto first = request(); QVERIFY(!first.operation.isEmpty());
    std::optional<QJsonObject> result;
    adapter.call(f.client, "first", first, [&result](auto response) { result = response; });
    QTRY_VERIFY(result.has_value()); QVERIFY(result->value("ok").toBool());
    session->close(CloseMode::Abort); QVERIFY(session->resetForReuse());
    session->attach(&flow, TerminalSession::Ownership::Borrowed, TransportKind::LocalShell);
    QVERIFY(session->start()); QVERIFY(authorize()); QVERIFY(f.core.waitForIdle());
    auto second = request(); QVERIFY(!second.operation.isEmpty()); result.reset();
    const auto beforeEntry = f.service.directory().find(second.session.str()); QVERIFY(beforeEntry);
    QVERIFY(f.service.access().canClearTerminal(f.client, *beforeEntry));
    QVERIFY(f.core.writeInput(QByteArray(6 * 1024 * 1024, 'q')).fullyAccepted());
    adapter.call(f.client, "second", second, [&result](auto response) { result = response; });
    QVERIFY2(!result.has_value(), result ? qPrintable(QString::fromUtf8(QJsonDocument(*result).toJson())) : "");
    session->inputArbiter()->submitUserInput("human");
    QVERIFY(f.core.waitForIdle(30000));
    QTRY_VERIFY(result.has_value());
    const auto afterEntry = f.service.directory().find(second.session.str());
    QVERIFY(afterEntry); QCOMPARE(afterEntry->epoch, second.epoch.str());
    QVERIFY(f.service.access().canClearTerminal(f.client, *afterEntry));
    QCOMPARE(result->value("error").toObject().value("code").toString(), QString("CANCELLED"));
    auto third = request(); QVERIFY(!third.operation.isEmpty()); result.reset();
    QVERIFY(f.core.writeInput(QByteArray(6 * 1024 * 1024, 'q')).fullyAccepted());
    adapter.call(f.client, "third", third, [&result](auto response) { result = response; });
    session.reset();
    QVERIFY(result.has_value());
    QCOMPARE(result->value("error").toObject().value("code").toString(), QString("SESSION_NOT_AVAILABLE"));
    QVERIFY(f.core.waitForIdle(30000));
}
void McpTests::clearTicketRejectsHumanTakeoverBeforeAdmission()
{
    Fixture f; QVERIFY(f.enable());
    const auto entry = f.service.directory().entries().first();
    QVERIFY(NovaTerm::Mcp::TestSupport::applyOne(f.service.access(), f.client, entry,
        PermissionKind::ClearTerminal, true));
    const auto key = randomBytes();
    TerminalClearAdapter adapter(f.service.access(), f.service.directory(), "test", key, nullptr);
    QVERIFY(f.core.waitForIdle());
    ReadContextRequest read; read.session = NovaTerm::Mcp::SessionId{entry.id}; read.epoch = Epoch{entry.epoch};
    read.source = ContextSource::Log; read.start = LogInitialPosition::Tail;
    const auto baseline = readLogContext(f.service.access(), f.service.directory(), "test", f.client, key, read);
    QVERIFY(!isError(baseline)); const auto data = std::get<QJsonObject>(baseline);
    ClearRequest request{read.session, read.epoch, OperationId{newId()}, true,
        data.value("cacheGeneration").toString().toULongLong(), data.value("clearToken").toString()};
    f.session.writeUserInput("human");
    const auto generation = f.core.cacheGeneration();
    std::optional<QJsonObject> result;
    adapter.call(f.client, "clear", request, [&result](auto response) { result = response; });
    QTRY_VERIFY(result.has_value());
    QCOMPARE(result->value("error").toObject().value("code").toString(), QString("CONTROL_INVALID"));
    QCOMPARE(f.core.cacheGeneration(), generation);
    QCOMPARE(f.local.written, QByteArray("human"));
}
void McpTests::expandDistinguishesEvictionFromCacheInvalidation()
{
    Fixture f; QVERIFY(f.enable());
    f.core.resize(80, 2); QVERIFY(f.core.waitForIdle());
    QVERIFY(f.core.writeInput("one\r\ntwo\r\nthree\r\nfour\r\n").fullyAccepted());
    QVERIFY(f.core.waitForIdle());
    Host host; QVERIFY(host.start(f.runtime(), f.token()));
    auto read = f.identity(); read.insert("responseMode", "full"); read.insert("maxLines", 1);
    const auto first = host.call("novaterm_read_context", read).value("data").toObject();
    const auto token = first.value("expandToken").toString(); QVERIFY(!token.isEmpty());
    // Four later captures evict this bounded projection without changing the
    // cache generation. Its existing CAPTURE_EXPIRED behavior must stay.
    for (int i = 0; i < 4; ++i) QVERIFY(host.call("novaterm_read_context", read).value("ok").toBool());
    auto expand = f.identity(); expand.insert("expandToken", token);
    QCOMPARE(host.call("novaterm_read_context", expand).value("error").toObject().value("code").toString(),
        QString("CAPTURE_EXPIRED"));
    const auto generation = f.core.cacheGeneration();
    QVERIFY(f.core.clearScrollback()); QVERIFY(f.core.waitForIdle());
    QVERIFY(f.core.cacheGeneration() != generation);
    // The signed old generation still identifies invalidation even when the
    // projection itself has already been evicted.
    QCOMPARE(host.call("novaterm_read_context", expand).value("error").toObject().value("code").toString(),
        QString("CAPTURE_NOT_AVAILABLE"));
    QVERIFY(f.local.written.isEmpty());
}
#include "McpTests.moc"
