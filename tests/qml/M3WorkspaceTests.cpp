/**
 * @file M3WorkspaceTests.cpp
 * @brief M3 工作台回归测试（NTQ-301 / NTQ-302 / NTQ-303）：
 *   1. 配置 JSON 往返 + UI 主题与终端配色/字体严格隔离；
 *   2. SSH keepAliveSeconds 缺省/显式 0/非零自定义值语义往返 + 不落盘明文密码；
 *   3. SessionHistoryModel 搜索过滤、删除与宽松权限默认 false/切换持久化；
 *   4. WorkspaceController 多标签创建/切换/关闭、`:2`/`:3` 去重与热更新外观不重建 Session；
 *   5. 输入边界校验失败不启动、不写历史；关闭标签期间 activeIndex 始终有效；
 *   6. 删除已保存会话需确认；MCP 宽松权限按来源历史记录读写；
 *   7. AppController 重载配置只发实际变化的通知，删除当前配色刷新终端外观。
 */

#include "profile/ProfileStore.h"
#include "renderer/TerminalColorScheme.h"
#include "session/RuntimeConfigCodec.h"
#include "session/SessionDirectory.h"
#include "session/SessionTypes.h"
#include "session/TerminalSession.h"
#include "service/ConfigManager.h"
#include "service/TerminalSchemeStore.h"
#include "service/UiThemeStore.h"
#include "ui/controllers/AppController.h"
#include "ui/controllers/PromptService.h"
#include "ui/controllers/TerminalPaneController.h"
#include "ui/controllers/WorkspaceController.h"
#include "ui/models/SessionHistoryModel.h"

#include "husapp.h"
#include "credential/CredentialStore.h"
#include "transport/SshTransport.h"
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQuickItem>
#include <QQuickWindow>
#include <QtQml/qqmlextensionplugin.h>
#include <QFile>
#include <QAbstractItemModelTester>
#include <QFont>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtTest>

Q_IMPORT_QML_PLUGIN(HuskarUI_ImplPlugin)
Q_IMPORT_QML_PLUGIN(HuskarUI_BasicPlugin)

using namespace NovaTerm::Ui;

namespace {

/** @brief 等待当前标签真正连上后断开，直到会话可重连；isConnected() 在异步关闭完成前就已为 false。 */
bool disconnectActivePane(WorkspaceController& workspace)
{
    auto* session = workspace.activePane()->session();
    if (!QTest::qWaitFor([&] { return session->state() == SessionState::Running; }))
        return false;
    workspace.disconnectPane(workspace.activePaneId());
    return QTest::qWaitFor([&] { return session->state() == SessionState::Failed; }, 10000);
}

} // namespace

class M3WorkspaceTests : public QObject
{
    Q_OBJECT

    // HuskarUI 的 QML 单例归首个引擎所有并随其销毁，各用例必须共用同一引擎。
    std::unique_ptr<QQmlApplicationEngine> _engine;

private slots:
    void initTestCase()
    {
        const auto reason = QStringLiteral("由应用提供");
        qmlRegisterUncreatableType<AppController>("NovaTerm.App", 1, 0, "AppController", reason);
        qmlRegisterUncreatableType<SessionHistoryModel>("NovaTerm.App", 1, 0, "SessionHistoryModel", reason);
        qmlRegisterUncreatableType<WorkspaceController>("NovaTerm.App", 1, 0, "WorkspaceController", reason);
        qmlRegisterSingletonType(QUrl::fromLocalFile(QStringLiteral(NOVATERM_TOKENS_PATH)), "NovaTerm.App", 1, 0, "Tokens");
        _engine = std::make_unique<QQmlApplicationEngine>();
        HusApp::initialize(_engine.get());
        _engine->addImportPath(QStringLiteral(HUSKARUI_IMPORT_PATH));
    }

    void cleanupTestCase() { _engine.reset(); }

    void defaultStorePathMatchesLegacyWidgets()
    {
        QStandardPaths::setTestModeEnabled(true);
        const auto resetTestMode = qScopeGuard([] { QStandardPaths::setTestModeEnabled(false); });
        const QString expectedDir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
        QVERIFY(QDir().mkpath(expectedDir));
        const QString legacyFile = QDir(expectedDir).filePath(QStringLiteral("session-history.json"));
        QFile::remove(legacyFile);
        const auto cleanupFile = qScopeGuard([legacyFile] { QFile::remove(legacyFile); });

        SshConfig cfg;
        cfg.host = QStringLiteral("legacy.example.invalid");
        cfg.username = QStringLiteral("alice");
        SessionRestoreMetadata meta;
        meta.sessionId = QUuid::createUuid();
        meta.runtimeSnapshot = NovaTerm::RuntimeConfigCodec::fromSsh(cfg);
        SessionStore legacyStore(legacyFile);
        QVERIFY(legacyStore.save({meta}));

        SessionHistoryModel model;
        QVERIFY(model.findById(meta.sessionId.toString(QUuid::WithoutBraces)).has_value());
    }

    void failedCredentialReplacementKeepsHistory()
    {
        QTemporaryDir dir;
        struct FailingStore final : CredentialStore {
            MemoryCredentialStore store;
            bool fail{false};
            bool put(const QString& ref, const QByteArray& secret) override { return !fail && store.put(ref, secret); }
            std::optional<QByteArray> get(const QString& ref) const override { return store.get(ref); }
            bool remove(const QString& ref) override { return store.remove(ref); }
        } store;
        SessionHistoryModel model(dir.filePath(QStringLiteral("sessions.json")));
        model.setCredentialStore(&store);
        SshConfig cfg;
        cfg.host = QStringLiteral("test.invalid");
        cfg.username = QStringLiteral("alice");
        const auto runtime = NovaTerm::RuntimeConfigCodec::fromSsh(cfg);
        const auto id = model.recordSession(runtime, {}, QStringLiteral("first"));
        QVERIFY(!id.isEmpty());
        store.fail = true;
        QVERIFY(model.recordSession(runtime, {}, QStringLiteral("second")).isEmpty());
        model.reload();
        QCOMPARE(model.sshSecret(model.findById(id)->runtimeSnapshot), QStringLiteral("first"));
    }

    void sshPromptBindsOnlyTheOriginalTarget()
    {
        QTemporaryDir dir;
        SessionHistoryModel model(dir.filePath(QStringLiteral("sessions.json")));
        WorkspaceController workspace(nullptr, nullptr, {}, &model);
        SshConfig cfg;
        cfg.host = QStringLiteral("127.0.0.1");
        cfg.port = 1;
        cfg.username = QStringLiteral("test");
        cfg.interactiveShellKind = QStringLiteral("posix");
        const auto id = model.recordSession(NovaTerm::RuntimeConfigCodec::fromSsh(cfg));
        QVERIFY(workspace.openSavedSession(id).isEmpty());
        SessionHistoryModel other(dir.filePath(QStringLiteral("sessions.json")));
        cfg.username = QStringLiteral("changed");
        QVERIFY(other.updateSession(id, NovaTerm::RuntimeConfigCodec::fromSsh(cfg)));
        QVERIFY(other.setRelaxedPermissions(id, true));
        QVERIFY(workspace.reconnectSavedSsh(id, QStringLiteral("test")).isEmpty());
        QCOMPARE(workspace.rowCount(), 0);
        QVERIFY(workspace.openSavedSession(id).isEmpty());
        QVERIFY(!workspace.reconnectSavedSsh(id, QStringLiteral("test")).isEmpty());
        auto* ssh = qobject_cast<SshTransport*>(workspace.activePane()->transport());
        QVERIFY(ssh && workspace.relaxedPreference(ssh));
        QCOMPARE(ssh->sessionConfig().username, cfg.username);
        QCOMPARE(ssh->sessionConfig().interactiveShellKind, cfg.interactiveShellKind);
        QVERIFY(ssh->sessionConfig().environment.contains(QStringLiteral("PROMPT_COMMAND")));
        QVERIFY(workspace.reconnectSavedSsh(id, QStringLiteral("test")).isEmpty());
        workspace.closeAllPanes();
    }

    void invalidPortMustNotOpenOrSave()
    {
        QTemporaryDir dir;
        SessionHistoryModel model(dir.filePath(QStringLiteral("sessions.json")));
        WorkspaceController workspace(nullptr, nullptr, {}, &model);
        TelnetConfig cfg;
        cfg.host = QStringLiteral("127.0.0.1");
        auto rt = NovaTerm::RuntimeConfigCodec::fromTelnet(cfg);
        rt.transport[QStringLiteral("port")] = 70000;
        const auto id = model.recordSession(rt);
        QVERIFY(!id.isEmpty());
        QVERIFY(workspace.openSavedSession(id).isEmpty());
        QVERIFY(workspace.createSshTab(cfg.host, 0, QStringLiteral("alice"), QStringLiteral("pw"), {}, 0, {}).isEmpty());
        QCOMPARE(workspace.rowCount(), 0);
    }

    void credentialsStayOutsideHistory()
    {
        QTemporaryDir dir;
        MemoryCredentialStore credentials;
        const QString path = dir.filePath(QStringLiteral("sessions.json"));
        SessionHistoryModel model(path);
        model.setCredentialStore(&credentials);
        PromptService prompts;
        WorkspaceController workspace(&prompts, nullptr, {}, &model);
        QSignalSpy required(&workspace, &WorkspaceController::sshAuthenticationRequired);
        SshConfig cfg;
        cfg.host = QStringLiteral("test.invalid");
        cfg.username = QStringLiteral("test");
        for (const auto& method : {QStringLiteral("password"), QStringLiteral("publickey")}) {
            cfg.authMethod = method;
            cfg.privateKeyPath = method == QStringLiteral("password") ? QString{} : QStringLiteral("test.key");
            const auto runtime = NovaTerm::RuntimeConfigCodec::fromSsh(cfg);
            const auto id = model.recordSession(runtime, {}, QStringLiteral("test-secret"));
            model.reload();
            const auto restored = model.findById(id);
            QVERIFY(restored);
            auto snapshot = restored->runtimeSnapshot;
            QCOMPARE(model.sshSecret(snapshot), QStringLiteral("test-secret"));
            QVERIFY(model.updateSession(id, runtime, QStringLiteral("second-secret")));
            QVERIFY(model.updateSession(id, runtime));
            snapshot = model.findById(id)->runtimeSnapshot;
            QCOMPARE(model.sshSecret(snapshot), QStringLiteral("second-secret"));
            QFile file(path);
            QVERIFY(file.open(QIODevice::ReadOnly));
            QVERIFY(!file.readAll().contains("secret"));
            file.close();
            QVERIFY(credentials.remove(snapshot.credentialRef));
            QVERIFY(workspace.openSavedSession(id).isEmpty());
            QCOMPARE(required.count(), 1);
            QCOMPARE(required.takeFirst().at(0).toString(), id);
            QCOMPARE(workspace.rowCount(), 0);
            QVERIFY(model.updateSession(id, runtime, QStringLiteral("test-secret")));
            const auto ref = model.findById(id)->runtimeSnapshot.credentialRef;
            QVERIFY(credentials.get(ref));
            QVERIFY(model.removeSession(id));
            QVERIFY(!credentials.get(ref));
        }
    }

    void targetChangeDropsSavedAuthority()
    {
        QTemporaryDir dir;
        SessionHistoryModel model(dir.filePath(QStringLiteral("sessions.json")));
        SshConfig cfg;
        cfg.host = QStringLiteral("a.invalid");
        cfg.username = QStringLiteral("test");
        const auto id = model.recordSession(NovaTerm::RuntimeConfigCodec::fromSsh(cfg),
                                            QStringLiteral("old-ref"));
        QVERIFY(model.setRelaxedPermissions(id, true));
        cfg.host = QStringLiteral("b.invalid");
        QVERIFY(model.updateSession(id, NovaTerm::RuntimeConfigCodec::fromSsh(cfg)));
        auto updated = model.findById(id);
        QVERIFY(updated->runtimeSnapshot.credentialRef.isEmpty());
        QVERIFY(!updated->mcpRelaxedPermissions);
    }

    void editDialogPreservesParameters()
    {
        QTemporaryDir dir;
        SessionHistoryModel model(dir.filePath(QStringLiteral("sessions.json")));
        PromptService prompts;
        WorkspaceController workspace(&prompts, nullptr, {}, &model);
        QQmlComponent component(_engine.get(), QUrl::fromLocalFile(QStringLiteral(NOVATERM_DIALOG_PATH)));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QQuickWindow window;
        window.resize(1280, 800);
        std::unique_ptr<QObject> dialog(component.createWithInitialProperties({
            {QStringLiteral("workspaceController"), QVariant::fromValue<QObject*>(&workspace)},
            {QStringLiteral("historyModel"), QVariant::fromValue<QObject*>(&model)}
        }));
        QVERIFY2(dialog, qPrintable(component.errorString()));
        auto* overlay = qobject_cast<QQuickItem*>(dialog.get());
        QVERIFY(overlay);
        overlay->setParentItem(window.contentItem());
        window.show();
        auto* message = overlay->findChild<QQuickItem*>(QStringLiteral("connectionValidationError"));
        QVERIFY(message);
        const auto messageFullyVisible = [message, overlay]() {
            if (!message->isVisible() || message->property("text").toString().isEmpty()
                || message->width() <= 0 || message->height() <= 0
                || !overlay->boundingRect().contains(message->mapRectToItem(overlay, message->boundingRect())))
                return false;
            for (auto* parent = message->parentItem(); parent; parent = parent->parentItem()) {
                if (parent->clip() && !parent->boundingRect().contains(
                        message->mapRectToItem(parent, message->boundingRect())))
                    return false;
            }
            return true;
        };

        auto* serialPicker = overlay->findChild<QObject*>(QStringLiteral("serialMultiPicker"));
        QVERIFY(serialPicker);
        auto* form = overlay->findChild<QObject*>(QStringLiteral("serialConnectionForm"));
        auto* multi = overlay->findChild<QObject*>(QStringLiteral("serialBatchMode"));
        QVERIFY(form && multi);
        QVERIFY(QMetaObject::invokeMethod(dialog.get(), "openNew", Q_ARG(QVariant, QVariant(2))));
        form->setProperty("serialPorts", QStringList{QStringLiteral("testA"), QStringLiteral("testB")});
        multi->setProperty("checked", true);
        auto picker = _engine->newQObject(serialPicker);
        for (const auto& port : {QStringLiteral("testA"), QStringLiteral("testB"), QStringLiteral("testA")})
            picker.property(QStringLiteral("appendTag")).callWithInstance(picker, {QJSValue(port)});
        // 用脚本替身捕获提交参数，不启动真实串口。
        const auto mock = _engine->evaluate(QStringLiteral(
            "({ calls: [], createSerialTab: function() { this.calls.push(Array.from(arguments)); return 'tab'; } })"));
        auto jsForm = _engine->newQObject(form);
        const auto result = jsForm.property(QStringLiteral("submit")).callWithInstance(
            jsForm, {mock, QJSValue(QString{}), QJSValue(QString{})});
        QCOMPARE(result.toString(), QString{});
        const auto calls = mock.property(QStringLiteral("calls")).toVariant().toList();
        QCOMPARE(calls.size(), 2);
        QCOMPARE(calls[0].toList().first().toString(), QStringLiteral("testA"));
        QCOMPARE(calls[1].toList().first().toString(), QStringLiteral("testB"));
        QCOMPARE(calls[0].toList().mid(1), calls[1].toList().mid(1));
        SerialConfig serial;
        serial.portName = QStringLiteral("ttyTest");
        serial.baudRate = 1500000;
        serial.dataBits = QSerialPort::Data7;
        serial.parity = QSerialPort::EvenParity;
        serial.stopBits = QSerialPort::TwoStop;
        serial.flowControl = QSerialPort::HardwareControl;
        serial.interactiveLineEnding = QStringLiteral("crlf");
        SshConfig ssh;
        ssh.host = QStringLiteral("test.invalid");
        ssh.username = QStringLiteral("tester");
        ssh.terminalType = QStringLiteral("vt100");
        TelnetConfig telnet;
        telnet.host = ssh.host;
        telnet.terminalType = QStringLiteral("xterm");
        for (const auto& runtime : {NovaTerm::RuntimeConfigCodec::fromSerial(serial),
                                    NovaTerm::RuntimeConfigCodec::fromSsh(ssh),
                                    NovaTerm::RuntimeConfigCodec::fromTelnet(telnet)}) {
            const QString id = model.recordSession(runtime);
            const QVariant data = model.sessionDataForEdit(id);
            QVERIFY(QMetaObject::invokeMethod(dialog.get(), "openEdit", Q_ARG(QVariant, data)));
            QVERIFY(!form->property("batchMode").toBool());
            QVERIFY(QMetaObject::invokeMethod(dialog.get(), "submitForm"));
            QVERIFY(!dialog->property("open").toBool());
            QCOMPARE(model.findById(id)->runtimeSnapshot.transport, runtime.transport);
            if (runtime.transportKind == TransportKind::Ssh) {
                QVERIFY(workspace.openSavedSession(id).isEmpty());
                QVERIFY(dialog->property("open").toBool());
                QVERIFY(dialog->property("reconnecting").toBool());
                QCOMPARE(dialog->property("editingSessionId").toString(), id);
                QTRY_VERIFY_WITH_TIMEOUT(messageFullyVisible(), 1000);
                QVERIFY(QMetaObject::invokeMethod(dialog.get(), "submitForm"));
                QVERIFY(dialog->property("open").toBool());
                QCOMPARE(workspace.rowCount(), 0);
                window.resize(860, 480);
                // 分数缩放时实际逻辑高度可能因物理像素对齐而有偏差。
                QTRY_VERIFY(qAbs(overlay->height() - 480.0) <= 1.0);
                QTRY_VERIFY_WITH_TIMEOUT(messageFullyVisible(), 1000);
            }
        }
        // 右键编辑未保存的后台标签，不切换当前页，也不写入历史。
        const int savedCount = model.totalCount();
        const auto target = workspace.createLocalShellTab(QStringLiteral("Build"), dir.path(), false);
        const auto other = workspace.createLocalShellTab(QStringLiteral("Other"), {}, false);
        QVariantMap data = workspace.paneDataForEdit(target);
        QCOMPARE(data.value(QStringLiteral("label")).toString(), QStringLiteral("Build"));
        QCOMPARE(data.value(QStringLiteral("workingDirectory")).toString(), dir.path());
        QVERIFY(QMetaObject::invokeMethod(dialog.get(), "openEdit", Q_ARG(QVariant, QVariant(data))));
        QCOMPARE(dialog->property("editingPaneId").toString(), target);
        dialog->setProperty("open", false);
        QCOMPARE(workspace.index(0, 0).data(WorkspaceController::PaneIdRole).toString(), target);
        data.insert(QStringLiteral("label"), QStringLiteral("Updated"));
        QVERIFY(QMetaObject::invokeMethod(dialog.get(), "openEdit", Q_ARG(QVariant, QVariant(data))));
        QVERIFY(QMetaObject::invokeMethod(dialog.get(), "submitForm"));
        QVERIFY(!dialog->property("open").toBool());
        QCOMPARE(workspace.rowCount(), 2);
        QCOMPARE(workspace.activePaneId(), other);
        QCOMPARE(workspace.index(0, 0).data(WorkspaceController::TitleRole).toString(), QStringLiteral("Updated"));
        QCOMPARE(model.totalCount(), savedCount);

        // 提交前目标被关闭时，不得新建标签或覆盖另一个会话。
        const QVariant stale = workspace.paneDataForEdit(other);
        QVERIFY(QMetaObject::invokeMethod(dialog.get(), "openEdit", Q_ARG(QVariant, stale)));
        workspace.closePane(other);
        const auto remaining = workspace.activePaneId();
        QVERIFY(QMetaObject::invokeMethod(dialog.get(), "submitForm"));
        QVERIFY(dialog->property("open").toBool());
        QVERIFY(!dialog->property("validationError").toString().isEmpty());
        QCOMPARE(workspace.rowCount(), 1);
        QCOMPARE(workspace.activePaneId(), remaining);
        QCOMPARE(model.totalCount(), savedCount);
    }

    void closeOthersRequiresExistingTarget()
    {
        PromptService prompts;
        WorkspaceController workspace(&prompts);
        const auto closed = workspace.createLocalShellTab(QStringLiteral("A"), {}, false);
        const auto keep = workspace.createLocalShellTab(QStringLiteral("B"), {}, false);
        const auto active = workspace.createLocalShellTab(QStringLiteral("C"), {}, false);
        workspace.closePane(closed);
        workspace.closeOtherPanes(closed);
        QCOMPARE(workspace.rowCount(), 2);
        QCOMPARE(workspace.activePaneId(), active);
        workspace.closeOtherPanes(keep);
        QCOMPARE(workspace.rowCount(), 1);
        QCOMPARE(workspace.activePaneId(), keep);
    }

    void invalidConfigDoesNotStartOrRecord()
    {
        QTemporaryDir dir;
        SessionHistoryModel model(dir.filePath(QStringLiteral("sessions.json")));
        PromptService prompts;
        WorkspaceController workspace(&prompts, nullptr, {}, &model);
        QAbstractItemModelTester tester(&workspace, QAbstractItemModelTester::FailureReportingMode::QtTest);

        // SSH 缺少用户名。
        QVERIFY(workspace.createSshTab(QStringLiteral("host.invalid"), 22, QString{},
                                       QStringLiteral("pw"), QString{}, 30, QString{}).isEmpty());
        QVERIFY(!workspace.lastCreateError().isEmpty());
        // Telnet 缺少主机。
        QVERIFY(workspace.createTelnetTab(QStringLiteral("  "), 23, 0, QString{}).isEmpty());
        QVERIFY(!workspace.lastCreateError().isEmpty());
        // 串口提示符正则无效。
        QVERIFY(workspace.createSerialTab(QStringLiteral("ttyTest"), 115200, 8, 0, 1, 0, false, 0,
                                          QString{}, true, QStringLiteral("(")).isEmpty());
        QVERIFY(workspace.lastCreateError().contains(QStringLiteral("regular expression")));
        QCOMPARE(workspace.rowCount(), 0);
        QCOMPARE(model.totalCount(), 0);

        // 保存的编辑同样在边界校验。
        TelnetConfig telnet;
        telnet.host = QStringLiteral("10.0.0.1");
        const QString id = model.recordSession(NovaTerm::RuntimeConfigCodec::fromTelnet(telnet));
        QVERIFY(!workspace.updateSavedSerial(id, QStringLiteral("ttyTest"), 115200, 8, 0, 1, 0,
                                             false, 0, QString{}, QStringLiteral("("), QString{}, true));
        QVERIFY(!workspace.updateSavedTelnet(id, QString{}, 23, 0, QString{}, QString{}, true, false));
        QCOMPARE(model.findById(id)->runtimeSnapshot.transport.value(QStringLiteral("host")).toString(),
                 QStringLiteral("10.0.0.1"));
    }

    void closeKeepsActiveIndexValidDuringRemoval()
    {
        PromptService prompts;
        SessionDirectory directory;
        WorkspaceController workspace(&prompts, &directory);
        QAbstractItemModelTester tester(&workspace, QAbstractItemModelTester::FailureReportingMode::QtTest);
        workspace.createLocalShellTab(QStringLiteral("A"), {}, false);
        workspace.createLocalShellTab(QStringLiteral("B"), {}, false);
        workspace.createLocalShellTab(QStringLiteral("C"), {}, false);
        QCOMPARE(workspace.activeIndex(), 2);

        bool checked = false;
        connect(&workspace, &QAbstractItemModel::rowsRemoved, this, [&]() {
            checked = true;
            QVERIFY(workspace.activeIndex() < workspace.rowCount());
            QVERIFY(workspace.activePane() != nullptr);
        });
        workspace.closeIndex(2);
        QVERIFY(checked);
        QCOMPARE(workspace.activeIndex(), 1);
        workspace.closeAllPanes();
    }

    void removeSavedSessionRequiresConfirmation()
    {
        QTemporaryDir dir;
        MemoryCredentialStore credentials;
        SessionHistoryModel model(dir.filePath(QStringLiteral("sessions.json")));
        model.setCredentialStore(&credentials);
        PromptService prompts;
        WorkspaceController workspace(&prompts, nullptr, {}, &model);
        SshConfig cfg;
        cfg.host = QStringLiteral("test.invalid");
        cfg.username = QStringLiteral("test");
        const QString id = model.recordSession(NovaTerm::RuntimeConfigCodec::fromSsh(cfg), {},
                                               QStringLiteral("secret"));
        const QString ref = model.findById(id)->runtimeSnapshot.credentialRef;
        QVERIFY(credentials.get(ref));

        workspace.requestRemoveSavedSession(id);
        QVERIFY(prompts.hasActivePrompt());
        QVERIFY(prompts.activeDanger());
        prompts.respond(prompts.activeRequestId(), false);
        QVERIFY(model.findById(id));
        QVERIFY(credentials.get(ref));

        workspace.requestRemoveSavedSession(id);
        prompts.respond(prompts.activeRequestId(), true);
        QVERIFY(!model.findById(id));
        QVERIFY(!credentials.get(ref));
    }

    void relaxedPreferenceAvailableOnFirstReady()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        SessionHistoryModel model(dir.filePath(QStringLiteral("sessions.json")));
        const auto id = model.recordSession(NovaTerm::RuntimeConfigCodec::fromLocalShell(0, {}, {}, {}));
        QVERIFY(model.setRelaxedPermissions(id, true));
        model.reload();
        PromptService prompts;
        SessionDirectory directory;
        // 同步就绪的传输要求在 attach 时就能读到来源偏好。
        std::optional<bool> firstAttached;
        std::optional<bool> firstReady;
        WorkspaceController workspace(&prompts, &directory, {}, &model);
        connect(&directory, &SessionDirectory::changed, &workspace, [&] {
            for (const auto& entry : directory.entries()) {
                if (!firstAttached && entry.transport)
                    firstAttached = workspace.relaxedPreference(entry.transport);
                if (!firstReady && entry.state == SessionState::Running && entry.transport)
                    firstReady = workspace.relaxedPreference(entry.transport);
            }
        });
        QVERIFY(!workspace.openSavedSession(id).isEmpty());
        QTRY_VERIFY(firstReady.has_value());
        QVERIFY(firstAttached.value_or(false));
        QVERIFY(*firstReady);
        workspace.closeAllPanes();
    }

    void defaultLocalDoesNotOverwriteUnreadableHistory()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QFile file(dir.filePath(QStringLiteral("sessions.json")));
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write("[{"), 2);
        file.close();
        SessionHistoryModel model(file.fileName());
        QVERIFY(model.recordSession(NovaTerm::RuntimeConfigCodec::fromLocalShell(0, {}, {}, {})).isEmpty());
        WorkspaceController workspace(nullptr, nullptr, {}, &model);
        QVERIFY(!workspace.createLocalShellTab().isEmpty());
        QVERIFY(!workspace.relaxedPreference(workspace.activePane()->transport()));
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), QByteArray("[{"));
    }

    void defaultLocalRelaxedPreferenceSurvivesRestart()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto path = dir.filePath(QStringLiteral("sessions.json"));
        PromptService prompts;
        {
            SessionHistoryModel model(path);
            WorkspaceController workspace(&prompts, nullptr, {}, &model);
            QVERIFY(!workspace.createLocalShellTab().isEmpty());
            workspace.setRelaxedPreference(workspace.activePane()->transport(), true);
            QVERIFY(!workspace.createLocalShellTab(QStringLiteral("Dev"), dir.path()).isEmpty());
            QVERIFY(!workspace.relaxedPreference(workspace.activePane()->transport()));
        }
        SessionHistoryModel model(path);
        WorkspaceController workspace(&prompts, nullptr, {}, &model);
        QVERIFY(!workspace.createLocalShellTab().isEmpty());
        auto* transport = workspace.activePane()->transport();
        QVERIFY(workspace.relaxedPreference(transport));
        QCOMPARE(model.totalCount(), 2);
        workspace.setRelaxedPreference(transport, false);
        model.reload();
        QVERIFY(!workspace.relaxedPreference(transport));
    }

    void savedConnectionsReloadHistoryBeforeOpeningAndReconnecting()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto path = dir.filePath(QStringLiteral("sessions.json"));
        PromptService prompts;
        SessionHistoryModel model(path);
        WorkspaceController workspace(&prompts, nullptr, {}, &model);
        const auto id = model.recordSession(NovaTerm::RuntimeConfigCodec::fromLocalShell(0, {}, {}, {}));
        SessionHistoryModel other(path);
        QVERIFY(other.setRelaxedPermissions(id, true));
        const auto paneId = workspace.openSavedSession(id);
        QVERIFY(!paneId.isEmpty());
        QVERIFY(workspace.relaxedPreference(workspace.activePane()->transport()));

        // 断连后外部关闭宽松权限，手动重连应先重读并恢复连接。
        QVERIFY(disconnectActivePane(workspace));
        QVERIFY(other.setRelaxedPermissions(id, false));
        workspace.reconnectPane(paneId);
        QTRY_VERIFY(workspace.activePane()->isConnected());
        QVERIFY(!workspace.relaxedPreference(workspace.activePane()->transport()));

        // 外部修改连接参数后，原标签仍按自身参数重连，但不沿用新记录的授权。
        QVERIFY(disconnectActivePane(workspace));
        QVERIFY(other.updateSession(id, NovaTerm::RuntimeConfigCodec::fromLocalShell(0, {}, QStringLiteral("Changed"), {})));
        QVERIFY(other.setRelaxedPermissions(id, true));
        workspace.reconnectPane(paneId);
        QTRY_VERIFY(workspace.activePane()->isConnected());
        QVERIFY(!prompts.hasActivePrompt());
        QVERIFY(!workspace.relaxedPreference(workspace.activePane()->transport()));

        // 外部删除记录后，不能再从历史打开，原标签仍可重连。
        QVERIFY(disconnectActivePane(workspace));
        QVERIFY(other.removeSession(id));
        QVERIFY(workspace.openSavedSession(id).isEmpty());
        QVERIFY(prompts.hasActivePrompt());
        prompts.respond(prompts.activeRequestId(), true);
        workspace.reconnectPane(paneId);
        QTRY_VERIFY(workspace.activePane()->isConnected());
        QVERIFY(!prompts.hasActivePrompt());
        QCOMPARE(workspace.rowCount(), 1);
    }

    void reconnectRightAfterDisconnectRestartsShell()
    {
        PromptService prompts;
        WorkspaceController workspace(&prompts, nullptr, {}, nullptr);
        const auto paneId = workspace.createLocalShellTab({}, {}, false);
        QVERIFY(!paneId.isEmpty());
        auto* session = workspace.activePane()->session();
        QTRY_COMPARE(session->state(), SessionState::Running);
        const auto generation = session->statistics().generation;

        // 旧 Shell 异步关闭期间立即点击重连，关闭完成后应自动启动新 Shell。
        workspace.disconnectPane(paneId);
        QVERIFY(!workspace.activePane()->isConnected());
        workspace.reconnectPane(paneId);
        QTRY_VERIFY_WITH_TIMEOUT(session->statistics().generation > generation
                                 && session->state() == SessionState::Running, 10000);
        QVERIFY(workspace.activePane()->isConnected());
        workspace.closeAllPanes();
    }

    void overwrittenHistoryKeepsOriginalTabUsable()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        PromptService prompts;
        SessionHistoryModel model(dir.filePath(QStringLiteral("sessions.json")));
        WorkspaceController workspace(&prompts, nullptr, {}, &model);
        const auto first = workspace.createLocalShellTab(QStringLiteral("Dev"), dir.path());
        QVERIFY(!first.isEmpty());
        // 同类本地终端共用一条历史，后开的标签会改写先开标签关联的记录。
        QVERIFY(!workspace.createLocalShellTab(QStringLiteral("Ops"), dir.path()).isEmpty());
        QCOMPARE(model.totalCount(), 1);
        auto* opsTransport = workspace.activePane()->transport();
        workspace.setRelaxedPreference(opsTransport, true);
        QVERIFY(workspace.relaxedPreference(opsTransport));

        workspace.activatePane(first);
        QVERIFY(disconnectActivePane(workspace));
        workspace.reconnectPane(first);
        QTRY_VERIFY(workspace.activePane()->isConnected());
        QVERIFY(!prompts.hasActivePrompt());
        QVERIFY(!workspace.relaxedPreference(workspace.activePane()->transport()));

        // 编辑先开的标签只替换自身，不改写也不继承后开标签的记录。
        const auto edited = workspace.createLocalShellTab(
            QStringLiteral("Dev2"), dir.path(), false, 0, {}, first);
        QVERIFY2(!edited.isEmpty(), qPrintable(workspace.lastCreateError()));
        QCOMPARE(workspace.activePaneId(), edited);
        QVERIFY(!workspace.relaxedPreference(workspace.activePane()->transport()));
        QCOMPARE(model.totalCount(), 1);
        QCOMPARE(model.data(model.index(1), SessionHistoryModel::TitleRole).toString(), QStringLiteral("Ops"));
        QVERIFY(workspace.relaxedPreference(opsTransport));
        workspace.closeAllPanes();
    }

    void editingDefaultLocalTabKeepsDefaultRecord()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        PromptService prompts;
        SessionHistoryModel model(dir.filePath(QStringLiteral("sessions.json")));
        WorkspaceController workspace(&prompts, nullptr, {}, &model);
        const auto first = workspace.createLocalShellTab();
        QVERIFY(!first.isEmpty());
        QVERIFY(!workspace.createLocalShellTab().isEmpty());
        QCOMPARE(model.totalCount(), 1);
        auto* defaultTransport = workspace.activePane()->transport();
        workspace.setRelaxedPreference(defaultTransport, true);

        // 默认终端记录由所有默认标签共用，编辑其中一个应另存，不改写默认记录。
        const auto edited = workspace.createLocalShellTab(QStringLiteral("build"), {}, false, 0, {}, first);
        QVERIFY(!edited.isEmpty());
        QCOMPARE(model.totalCount(), 2);
        workspace.activatePane(edited);
        QVERIFY(!workspace.relaxedPreference(workspace.activePane()->transport()));
        QVERIFY(workspace.relaxedPreference(defaultTransport));

        // 改回默认参数时复用原默认记录，不产生遮蔽它的重复条目。
        QVERIFY(!workspace.createLocalShellTab({}, {}, false, 0, {}, edited).isEmpty());
        QCOMPARE(model.totalCount(), 2);
        QVERIFY(!workspace.createLocalShellTab().isEmpty());
        QCOMPARE(model.totalCount(), 2);
        QVERIFY(workspace.relaxedPreference(workspace.activePane()->transport()));
        workspace.closeAllPanes();
    }

    void brokenHistoryDoesNotReuseCachedPermission()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto path = dir.filePath(QStringLiteral("sessions.json"));
        PromptService prompts;
        SessionHistoryModel model(path);
        WorkspaceController workspace(&prompts, nullptr, {}, &model);
        const auto id = model.recordSession(NovaTerm::RuntimeConfigCodec::fromLocalShell(0, {}, {}, {}));
        QVERIFY(model.setRelaxedPermissions(id, true));
        const auto paneId = workspace.openSavedSession(id);
        QVERIFY(!paneId.isEmpty());
        QVERIFY(disconnectActivePane(workspace));

        QSignalSpy loadFailedSpy(&model, &SessionHistoryModel::loadFailedChanged);
        QVERIFY(!model.loadFailed());
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write("[{"), 2);
        file.close();
        QVERIFY(workspace.openSavedSession(id).isEmpty());
        QVERIFY(model.loadFailed());
        QCOMPARE(loadFailedSpy.size(), 1);
        QVERIFY(prompts.hasActivePrompt());
        prompts.respond(prompts.activeRequestId(), true);
        workspace.reconnectPane(paneId);
        QVERIFY(!workspace.activePane()->isConnected());
        QVERIFY(prompts.hasActivePrompt());
        prompts.respond(prompts.activeRequestId(), true);
        QCOMPARE(workspace.rowCount(), 1);

        // 修复文件后重读应解除 loadFailed 并恢复保存能力。
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QCOMPARE(file.write("[]"), 2);
        file.close();
        QVERIFY(model.reload());
        QVERIFY(!model.loadFailed());
        QCOMPARE(loadFailedSpy.size(), 2);
        QVERIFY(!model.recordSession(NovaTerm::RuntimeConfigCodec::fromLocalShell(0, {}, {}, {})).isEmpty());
    }

    void tabEditUpdatesSavedSessionInPlace()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("sessions.json"));
        SessionHistoryModel model(path);
        PromptService prompts;
        SessionDirectory directory;
        WorkspaceController workspace(&prompts, &directory, {}, &model);
        TelnetConfig cfg;
        cfg.host = QStringLiteral("127.0.0.1");
        cfg.port = 1;
        const QString id = model.recordSession(NovaTerm::RuntimeConfigCodec::fromTelnet(cfg));
        QString pane = workspace.openSavedSession(id);
        QVERIFY(!pane.isEmpty());
        QVERIFY(model.setRelaxedPermissions(id, true));
        for (int port : {2, 3}) {
            pane = workspace.createTelnetTab(cfg.host, port, 0, {}, false, {}, true, false, pane);
            QVERIFY(!pane.isEmpty());
            SessionHistoryModel restored(path);
            QCOMPARE(restored.totalCount(), 1);
            const auto saved = restored.findById(id);
            QVERIFY(saved);
            QCOMPARE(saved->runtimeSnapshot.transport.value(QStringLiteral("port")).toInt(), port);
            QVERIFY(!saved->mcpRelaxedPermissions);
            workspace.disconnectPane(pane);
            QTRY_VERIFY(!workspace.activePane()->isConnected());
        }

        SessionHistoryModel other(path);
        cfg.port = 4;
        QVERIFY(other.updateSession(id, NovaTerm::RuntimeConfigCodec::fromTelnet(cfg)));
        // 记录已被改为其他目标：标签照常替换，但不覆盖该记录。
        pane = workspace.createTelnetTab(cfg.host, 5, 0, {}, false, {}, true, false, pane);
        QVERIFY(!pane.isEmpty());
        QCOMPARE(workspace.activePaneId(), pane);
        QVERIFY(other.reload());
        QVERIFY(other.findById(id));
        QCOMPARE(other.findById(id)->runtimeSnapshot.transport.value(QStringLiteral("port")).toInt(), 4);

        // 重载历史期间标签被同步关闭时，不得改写历史也不得创建新标签。
        pane = workspace.openSavedSession(id);
        QVERIFY(!pane.isEmpty());
        QMetaObject::Connection closeOnReload;
        closeOnReload = QObject::connect(&model, &QAbstractItemModel::modelReset, &workspace, [&] {
            QObject::disconnect(closeOnReload);
            workspace.closePane(pane);
        });
        QVERIFY(workspace.createTelnetTab(cfg.host, 9, 0, {}, false, {}, true, false, pane).isEmpty());
        QCOMPARE(model.findById(id)->runtimeSnapshot.transport.value(QStringLiteral("port")).toInt(), 4);

        // 历史文件损坏时编辑关联标签只返回内联错误，不叠加弹窗。
        pane = workspace.openSavedSession(id);
        QVERIFY(!pane.isEmpty());
        QFile broken(path);
        QVERIFY(broken.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QCOMPARE(broken.write("[{"), 2);
        broken.close();
        QVERIFY(workspace.createTelnetTab(cfg.host, 6, 0, {}, false, {}, true, false, pane).isEmpty());
        QVERIFY(!workspace.lastCreateError().isEmpty());
        QVERIFY(!prompts.hasActivePrompt());
    }

    void sshTabEditKeepsBlankSecretUnlessCleared()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("sessions.json"));
        MemoryCredentialStore credentials;
        SessionHistoryModel model(path);
        model.setCredentialStore(&credentials);
        PromptService prompts;
        WorkspaceController workspace(&prompts, nullptr, {}, &model);

        SshConfig cfg;
        cfg.host = QStringLiteral("127.0.0.1");
        cfg.port = 1;
        cfg.username = QStringLiteral("alice");
        cfg.authMethod = QStringLiteral("publickey");
        cfg.privateKeyPath = QStringLiteral("/tmp/id_ed25519");
        cfg.interactiveShellKind = QStringLiteral("posix");
        const QString id = model.recordSession(
            NovaTerm::RuntimeConfigCodec::fromSsh(cfg), {}, QStringLiteral("old-pass"));
        QVERIFY(!id.isEmpty());
        const QString oldRef = model.findById(id)->runtimeSnapshot.credentialRef;
        QVERIFY(!oldRef.isEmpty());
        QVERIFY(model.setRelaxedPermissions(id, true));

        QString pane = workspace.openSavedSession(id);
        QVERIFY(!pane.isEmpty());
        // 不改参数重新提交（带新口令）：保留 interactiveShellKind 与 relaxedPermissions。
        pane = workspace.createSshTab(
            cfg.host, cfg.port, cfg.username, {}, cfg.privateKeyPath,
            cfg.keepAliveSeconds, cfg.label, false, cfg.authMethod,
            QStringLiteral("new-pass"), cfg.terminalType, pane);
        QVERIFY(!pane.isEmpty());
        auto saved = model.findById(id);
        QVERIFY(saved);
        QCOMPARE(NovaTerm::RuntimeConfigCodec::toSsh(saved->runtimeSnapshot).interactiveShellKind,
                 QStringLiteral("posix"));
        QVERIFY(saved->mcpRelaxedPermissions);
        QCOMPARE(model.sshSecret(saved->runtimeSnapshot), QStringLiteral("new-pass"));
        QVERIFY(!credentials.get(oldRef));
        const QString secondRef = saved->runtimeSnapshot.credentialRef;

        // 只改标签名、口令留空：历史凭据不变，新连接仍带原口令。
        const auto passphrase = [&workspace] {
            return qobject_cast<SshTransport*>(workspace.activePane()->transport())->sessionConfig().keyPassphrase;
        };
        QVERIFY(workspace.paneDataForEdit(pane).value(QStringLiteral("hasSecret")).toBool());
        pane = workspace.createSshTab(
            cfg.host, cfg.port, cfg.username, {}, cfg.privateKeyPath,
            cfg.keepAliveSeconds, QStringLiteral("renamed"), false, cfg.authMethod,
            {}, cfg.terminalType, pane);
        QVERIFY(!pane.isEmpty());
        QCOMPARE(passphrase(), QStringLiteral("new-pass"));
        QCOMPARE(model.findById(id)->runtimeSnapshot.credentialRef, secondRef);
        QCOMPARE(model.sshSecret(model.findById(id)->runtimeSnapshot), QStringLiteral("new-pass"));

        // 明确清除：即使调用方同时带入非空口令，仍按清除处理并保留 interactiveShellKind。
        pane = workspace.createSshTab(
            cfg.host, cfg.port, cfg.username, {}, cfg.privateKeyPath,
            cfg.keepAliveSeconds, cfg.label, false, cfg.authMethod,
            QStringLiteral("ignored-pass"), cfg.terminalType, pane, /*clearSecret=*/true);
        QVERIFY(!pane.isEmpty());
        QVERIFY(passphrase().isEmpty());
        QVERIFY(!workspace.paneDataForEdit(pane).value(QStringLiteral("hasSecret")).toBool());
        saved = model.findById(id);
        QVERIFY(saved);
        QCOMPARE(NovaTerm::RuntimeConfigCodec::toSsh(saved->runtimeSnapshot).interactiveShellKind,
                 QStringLiteral("posix"));
        QVERIFY(saved->runtimeSnapshot.credentialRef.isEmpty());
        QVERIFY(!credentials.get(secondRef));

        // 侧栏更新同样以 clearSecret 为准，忽略同时传入的残留文本。
        QVERIFY(workspace.updateSavedSsh(
            id, cfg.host, cfg.port, cfg.username, cfg.privateKeyPath,
            cfg.keepAliveSeconds, cfg.label, cfg.authMethod, cfg.terminalType,
            QStringLiteral("restored-pass")));
        QCOMPARE(model.sshSecret(model.findById(id)->runtimeSnapshot), QStringLiteral("restored-pass"));
        QVERIFY(workspace.updateSavedSsh(
            id, cfg.host, cfg.port, cfg.username, cfg.privateKeyPath,
            cfg.keepAliveSeconds, cfg.label, cfg.authMethod, cfg.terminalType,
            QStringLiteral("ignored-pass"), /*clearSecret=*/true));
        QVERIFY(model.findById(id)->runtimeSnapshot.credentialRef.isEmpty());
    }

    void sshTabEditNeverSendsKeptPasswordToAnotherTarget()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        MemoryCredentialStore credentials;
        SessionHistoryModel model(dir.filePath(QStringLiteral("sessions.json")));
        model.setCredentialStore(&credentials);
        PromptService prompts;
        WorkspaceController workspace(&prompts, nullptr, {}, &model);
        const auto open = [&workspace](const QString& host, const QString& password, const QString& replace) {
            return workspace.createSshTab(host, 1, QStringLiteral("alice"), password, {}, 0, {},
                                          replace.isEmpty(), QStringLiteral("password"), {}, {}, replace);
        };
        const auto first = open(QStringLiteral("127.0.0.1"), QStringLiteral("pw"), {});
        QVERIFY(!first.isEmpty());
        const auto kept = open(QStringLiteral("127.0.0.1"), {}, first);
        QVERIFY(!kept.isEmpty());
        QCOMPARE(qobject_cast<SshTransport*>(workspace.activePane()->transport())->sessionConfig().password,
                 QStringLiteral("pw"));

        // 换主机必须重新输入密码；拒绝后原标签与已存凭据不变。
        QVERIFY(open(QStringLiteral("127.0.0.2"), {}, kept).isEmpty());
        QVERIFY(!workspace.lastCreateError().isEmpty());
        QCOMPARE(workspace.activePaneId(), kept);
        const auto id = model.data(model.index(1), SessionHistoryModel::SessionIdRole).toString();
        QCOMPARE(model.sshSecret(model.findById(id)->runtimeSnapshot), QStringLiteral("pw"));
    }

    void sshEditDialogKeepsOrClearsPassphrase()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        MemoryCredentialStore credentials;
        SessionHistoryModel model(dir.filePath(QStringLiteral("sessions.json")));
        model.setCredentialStore(&credentials);
        PromptService prompts;
        WorkspaceController workspace(&prompts, nullptr, {}, &model);
        QQmlComponent component(_engine.get(), QUrl::fromLocalFile(QStringLiteral(NOVATERM_DIALOG_PATH)));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QQuickWindow window;
        window.resize(1280, 800);
        std::unique_ptr<QObject> dialog(component.createWithInitialProperties({
            {QStringLiteral("workspaceController"), QVariant::fromValue<QObject*>(&workspace)},
            {QStringLiteral("historyModel"), QVariant::fromValue<QObject*>(&model)}
        }));
        auto* overlay = qobject_cast<QQuickItem*>(dialog.get());
        QVERIFY(overlay);
        overlay->setParentItem(window.contentItem());
        window.show();
        auto* clear = overlay->findChild<QQuickItem*>(QStringLiteral("sshClearPassphraseCheck"));
        auto* host = overlay->findChild<QQuickItem*>(QStringLiteral("sshHostInput"));
        auto* input = overlay->findChild<QQuickItem*>(QStringLiteral("sshPassphraseInput"));
        QVERIFY(clear && host && input);

        SshConfig cfg;
        cfg.host = QStringLiteral("127.0.0.1");
        cfg.port = 1;
        cfg.username = QStringLiteral("alice");
        cfg.authMethod = QStringLiteral("publickey");
        cfg.privateKeyPath = QStringLiteral("/tmp/id_ed25519");
        const auto runtime = NovaTerm::RuntimeConfigCodec::fromSsh(cfg);
        // 标签与历史侧栏两个编辑入口的含义一致。
        for (const bool fromTab : {true, false}) {
            const auto id = model.recordSession(runtime, {}, QStringLiteral("key-pass"));
            QVERIFY(!id.isEmpty());
            QString pane = fromTab ? workspace.openSavedSession(id) : QString{};
            const auto edit = [&](const QString& label) {
                if (fromTab)
                    pane = workspace.activePaneId();
                QVariantMap data = fromTab ? workspace.paneDataForEdit(pane) : model.sessionDataForEdit(id);
                data.insert(QStringLiteral("label"), label);
                return QMetaObject::invokeMethod(dialog.get(), "openEdit", Q_ARG(QVariant, QVariant(data)));
            };
            QVERIFY(edit(QStringLiteral("renamed")));
            QVERIFY(clear->isVisible());
            QVERIFY(!clear->property("checked").toBool());
            // 改主机后不能沿用，提示与清除选项随之消失，改回后恢复。
            const auto keepHint = input->property("placeholderText").toString();
            host->setProperty("text", QStringLiteral("127.0.0.2"));
            QVERIFY(!clear->isVisible());
            QVERIFY(input->property("placeholderText").toString() != keepHint);
            host->setProperty("text", cfg.host);
            QVERIFY(clear->isVisible());
            QVERIFY(QMetaObject::invokeMethod(dialog.get(), "submitForm"));
            QVERIFY(!dialog->property("open").toBool());
            QCOMPARE(model.findById(id)->runtimeSnapshot.title, QStringLiteral("renamed"));
            QCOMPARE(model.sshSecret(model.findById(id)->runtimeSnapshot), QStringLiteral("key-pass"));

            QVERIFY(edit(QStringLiteral("cleared")));
            // 勾选清除后改主机应自动取消勾选，再输入文本并改回原主机后勾选清除，须清空残留文本。
            clear->setProperty("checked", true);
            host->setProperty("text", QStringLiteral("127.0.0.2"));
            QVERIFY(!clear->isVisible());
            QVERIFY(!clear->property("checked").toBool());
            input->setProperty("text", QStringLiteral("temp-pass"));
            host->setProperty("text", cfg.host);
            QVERIFY(clear->isVisible());
            QVERIFY(!clear->property("checked").toBool());
            clear->setProperty("checked", true);
            QVERIFY(input->property("text").toString().isEmpty());
            QVERIFY(QMetaObject::invokeMethod(dialog.get(), "submitForm"));
            QVERIFY(!dialog->property("open").toBool());
            QVERIFY(model.findById(id)->runtimeSnapshot.credentialRef.isEmpty());
            QVERIFY(edit(QStringLiteral("cleared")));
            QVERIFY(!clear->isVisible());
            dialog->setProperty("open", false);
        }
        workspace.closeAllPanes();
    }

    void relaxedPreferenceFollowsSourceHistory()
    {
        QTemporaryDir dir;
        SessionHistoryModel model(dir.filePath(QStringLiteral("sessions.json")));
        PromptService prompts;
        SessionDirectory directory;
        WorkspaceController workspace(&prompts, &directory, {}, &model);
        TelnetConfig telnet;
        telnet.host = QStringLiteral("127.0.0.1");
        telnet.port = 1;
        const QString id = model.recordSession(NovaTerm::RuntimeConfigCodec::fromTelnet(telnet));
        QVERIFY(!workspace.openSavedSession(id).isEmpty());
        ITransport* transport = workspace.activePane()->transport();
        QVERIFY(transport);

        QVERIFY(!workspace.relaxedPreference(transport));
        QVERIFY(model.setRelaxedPermissions(id, true));
        QVERIFY(workspace.relaxedPreference(transport));
        workspace.setRelaxedPreference(transport, false);
        QVERIFY(!model.findById(id)->mcpRelaxedPermissions);
        workspace.setRelaxedPreference(transport, true);
        QVERIFY(model.findById(id)->mcpRelaxedPermissions);

        // 记录被编辑为其他目标后，原窗格不再沿用或回写其偏好。
        telnet.host = QStringLiteral("127.0.0.2");
        QVERIFY(model.updateSession(id, NovaTerm::RuntimeConfigCodec::fromTelnet(telnet)));
        QVERIFY(model.setRelaxedPermissions(id, true));
        QVERIFY(!workspace.relaxedPreference(transport));
        workspace.setRelaxedPreference(transport, false);
        QVERIFY(model.findById(id)->mcpRelaxedPermissions);
        QVERIFY(!workspace.relaxedPreference(nullptr));
        workspace.closeAllPanes();
    }

    void reloadEmitsOnlyChangedNotifications()
    {
        AppController app;
        app.initialize(_configDir.filePath(QStringLiteral("config.json")));
        QSignalSpy language(&app, &AppController::languageChanged);
        QSignalSpy applied(&app, &AppController::terminalConfigApplied);
        QSignalSpy theme(&app, &AppController::uiThemeChanged);

        const QString original = app.terminalSchemeName();
        const QString copy = app.duplicateScheme(original, QStringLiteral("M3 Test Copy"));
        QCOMPARE(copy, QStringLiteral("M3 Test Copy"));
        QCOMPARE(language.size(), 0);
        QCOMPARE(theme.size(), 0);
        QCOMPARE(applied.size(), 0);

        QVERIFY(app.applyTerminalAppearance(app.terminalAppearance(), copy,
                                            app.terminalFontFamily(), app.terminalFontSize()));
        QCOMPARE(app.terminalSchemeName(), copy);
        applied.clear();

        // 删除当前配色必须刷新终端外观，但不得触发整引擎重新翻译。
        QVERIFY(app.deleteScheme(copy));
        QCOMPARE(applied.size(), 1);
        QVERIFY(app.terminalSchemeName() != copy);
        QCOMPARE(language.size(), 0);
        QCOMPARE(theme.size(), 0);
    }

    void configRoundTripAndThemeSchemeIsolation();
    void netcattyUiThemesAndAccentIsolation();
    void sshKeepAliveSecondsRoundTripAndNoPlaintextPassword();
    void sessionHistoryModelFilterRemoveAndRelaxedPermissions();
    void workspaceTabsDedupAndHotAppearance();
    void terminalTitleUpdatesOnlyTabText();
    void backgroundTabOutputMarksAndClearsActivity();
    void legacyCompatibilityRegressions();

private:
    // ConfigManager 是进程级单例且只加载一次，AppController 相关用例必须共用同一配置路径。
    QTemporaryDir _configDir;
};

void M3WorkspaceTests::configRoundTripAndThemeSchemeIsolation()
{
    QVERIFY(_configDir.isValid());
    const QString cfgPath = _configDir.filePath(QStringLiteral("config.json"));

    AppController app;
    app.initialize(cfgPath);

    const QString initialScheme = app.terminalSchemeName();
    const QString initialAppearance = app.terminalAppearance();
    const QString initialFont = app.terminalFontFamily();
    const int initialFontSize = app.terminalFontSize();

    // 切换应用深浅主题不得覆盖终端配色与字体。
    app.setUiTheme(QStringLiteral("light"));
    QCOMPARE(app.uiTheme(), QStringLiteral("light"));
    QCOMPARE(app.uiDark(), false);
    QCOMPARE(app.terminalSchemeName(), initialScheme);
    QCOMPARE(app.terminalAppearance(), initialAppearance);
    QCOMPARE(app.terminalFontFamily(), initialFont);
    QCOMPARE(app.terminalFontSize(), initialFontSize);

    app.toggleUiTheme();
    QCOMPARE(app.uiTheme(), QStringLiteral("dark"));
    QCOMPARE(app.uiDark(), true);
    QCOMPARE(app.terminalSchemeName(), initialScheme);

    // 修改终端外观与字体，不影响 ui.theme，并能持久往返。
    const QStringList schemes = app.availableSchemeNames();
    QVERIFY(!schemes.isEmpty());
    const QString targetScheme = schemes.size() > 1 ? schemes.at(1) : schemes.at(0);

    QSignalSpy appliedSpy(&app, &AppController::terminalConfigApplied);
    QVERIFY(app.applyTerminalAppearance(
        QStringLiteral("light"), targetScheme, QStringLiteral("Monospace"), 14));
    QCOMPARE(appliedSpy.count(), 1);
    QCOMPARE(app.uiTheme(), QStringLiteral("dark"));
    QCOMPARE(app.terminalSchemeName(), targetScheme);
    QCOMPARE(app.terminalFontFamily(), QStringLiteral("Monospace"));
    QCOMPARE(app.terminalFontSize(), 14);

    // 重新初始化验证 JSON 落盘完整性。
    AppController reloaded;
    reloaded.initialize(cfgPath);
    QCOMPARE(reloaded.uiTheme(), QStringLiteral("dark"));
    QCOMPARE(reloaded.terminalSchemeName(), targetScheme);
    QCOMPARE(reloaded.terminalFontFamily(), QStringLiteral("Monospace"));
    QCOMPARE(reloaded.terminalFontSize(), 14);
}

void M3WorkspaceTests::netcattyUiThemesAndAccentIsolation()
{
    using NovaTerm::UiThemeStore;
    QCOMPARE(UiThemeStore::lightThemes().size(), 62);
    QCOMPARE(UiThemeStore::darkThemes().size(), 62);
    QCOMPARE(UiThemeStore::accentPresets().size(), 18);

    // 校验核心默认主题与 WCAG 对比度
    const NovaTerm::UiThemePreset lightDef = UiThemeStore::resolvePreset(false, QStringLiteral("missing-id"));
    const NovaTerm::UiThemePreset darkDef = UiThemeStore::resolvePreset(true, QStringLiteral("missing-id"));
    QCOMPARE(lightDef.id, QStringLiteral("snow"));
    QCOMPARE(darkDef.id, QStringLiteral("midnight"));
    QCOMPARE(UiThemeStore::readableForeground(QColor(QStringLiteral("#000000"))), QColor(255, 255, 255));
    QCOMPARE(UiThemeStore::readableForeground(QColor(QStringLiteral("#facc15"))), QColor(0, 0, 0));

    // HSL 往返解析与校验
    const QColor sky = UiThemeStore::parseHslToken(QStringLiteral("199 89% 48%"));
    QVERIFY(sky.isValid());
    QVERIFY(UiThemeStore::isValidHslToken(UiThemeStore::toHslToken(sky)));
    QVERIFY(!UiThemeStore::isValidHslToken(QStringLiteral("not-an-hsl")));

    // 持久化与终端配色隔离
    const QString cfgPath = _configDir.filePath(QStringLiteral("config.json"));
    AppController app;
    app.initialize(cfgPath);
    const QString termSchemeBefore = app.terminalSchemeName();
    QSignalSpy termAppliedSpy(&app, &AppController::terminalConfigApplied);

    // 切换程序 UI 主题/强调色应统一驱动有效终端背景、前景与光标，同时保留已保存的 ANSI 方案名与字体。
    app.setUiTheme(QStringLiteral("dark"));
    app.setDarkUiThemeId(QStringLiteral("obsidian"));
    app.setLightUiThemeId(QStringLiteral("ivory"));
    app.setAccentMode(QStringLiteral("custom"));
    app.setCustomAccent(QStringLiteral("160 84% 39%")); // Emerald
    QVERIFY(termAppliedSpy.count() > 0);
    QCOMPARE(app.terminalSchemeName(), termSchemeBefore);
    QCOMPARE(app.activeUiThemeId(), QStringLiteral("obsidian"));
    QCOMPARE(app.activeUiThemeName(), QStringLiteral("Obsidian"));
    const QVariantMap pal = app.uiPalette();
    const TerminalColorScheme effectiveObsidian = app.effectiveTerminalScheme();
    QCOMPARE(app.terminalBackgroundColor().name(), pal.value(QStringLiteral("background")).toString());
    QCOMPARE(app.terminalForegroundColor().name(), pal.value(QStringLiteral("foreground")).toString());
    QCOMPARE(effectiveObsidian.background.name(), pal.value(QStringLiteral("background")).toString());
    QCOMPARE(effectiveObsidian.foreground.name(), pal.value(QStringLiteral("foreground")).toString());
    QCOMPARE(effectiveObsidian.cursorColor.name(),
             UiThemeStore::parseHslToken(QStringLiteral("160 84% 39%")).name());
    QCOMPARE(pal.value(QStringLiteral("primary")).toString(),
             UiThemeStore::parseHslToken(QStringLiteral("160 84% 39%")).name());
    QCOMPARE(pal.value(QStringLiteral("background")).toString(),
             UiThemeStore::resolvePreset(true, QStringLiteral("obsidian")).tokens.background.name());

    // 切至浅色 Ivory 时终端背景同步为浅色且前景/ANSI 均保持可读对比度
    termAppliedSpy.clear();
    app.setUiTheme(QStringLiteral("light"));
    QCOMPARE(termAppliedSpy.count(), 1);
    const TerminalColorScheme effectiveIvory = app.effectiveTerminalScheme();
    QCOMPARE(effectiveIvory.background.name(),
             UiThemeStore::resolvePreset(false, QStringLiteral("ivory")).tokens.background.name());
    QVERIFY(TerminalColorScheme::contrastRatio(effectiveIvory.foreground, effectiveIvory.background) >= 4.5);
    app.setUiTheme(QStringLiteral("dark"));

    // 十六进制色值同样可写入 customAccent 并同步到有效光标色
    termAppliedSpy.clear();
    app.setCustomAccent(QStringLiteral("#f43f5e"));
    QVERIFY(UiThemeStore::isValidHslToken(app.customAccent()));
    QCOMPARE(termAppliedSpy.count(), 1);

    // 交替生成 HuskarUI Index JSON 文件，确认格式合法且路径交替
    const QString p1 = app.writeHusThemeFile();
    const QString p2 = app.writeHusThemeFile();
    QVERIFY(!p1.isEmpty() && !p2.isEmpty() && p1 != p2);
    QFile f1(p1);
    QVERIFY(f1.open(QIODevice::ReadOnly));
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(f1.readAll(), &err);
    QCOMPARE(err.error, QJsonParseError::NoError);
    const QJsonObject style = doc.object().value(QStringLiteral("__style__")).toObject();
    const QJsonObject components = doc.object().value(QStringLiteral("__component__")).toObject();
    QVERIFY2(components.size() >= 50,
             qPrintable(QStringLiteral("Missing HuskarUI component map: %1").arg(components.size())));
    QCOMPARE(style.value(QStringLiteral("colorBgContainer")).toString(),
             pal.value(QStringLiteral("background")).toString());
    QCOMPARE(style.value(QStringLiteral("colorBgElevated")).toString(),
             pal.value(QStringLiteral("card")).toString());
    // 深色浮层（菜单、下拉框）底色跟随主题，而不是 HuskarUI 的固定灰。
    QCOMPARE(style.value(QStringLiteral("colorMain-11")).toString(),
             pal.value(QStringLiteral("popover")).toString());
    QCOMPARE(style.value(QStringLiteral("colorFillQuaternary")).toString(),
             pal.value(QStringLiteral("secondary")).toString());
    QCOMPARE(style.value(QStringLiteral("colorPrimary")).toString(),
             app.uiPalette().value(QStringLiteral("primary")).toString());

    // 重载验证配置完整落盘
    AppController reloaded;
    reloaded.initialize(cfgPath);
    QCOMPARE(reloaded.darkUiThemeId(), QStringLiteral("obsidian"));
    QCOMPARE(reloaded.lightUiThemeId(), QStringLiteral("ivory"));
    QCOMPARE(reloaded.accentMode(), QStringLiteral("custom"));
    QCOMPARE(reloaded.customAccent(), app.customAccent());
    QCOMPARE(reloaded.terminalSchemeName(), termSchemeBefore);
}

void M3WorkspaceTests::sshKeepAliveSecondsRoundTripAndNoPlaintextPassword()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString sessionsPath = dir.filePath(QStringLiteral("sessions.json"));

    // 1. 缺省字段 → 默认值 30
    RuntimeConfig missingKeepAlive;
    missingKeepAlive.transportKind = TransportKind::Ssh;
    missingKeepAlive.title = QStringLiteral("default-ka");
    missingKeepAlive.transport.insert(QStringLiteral("host"), QStringLiteral("10.0.0.1"));
    missingKeepAlive.transport.insert(QStringLiteral("port"), 22);
    missingKeepAlive.transport.insert(QStringLiteral("username"), QStringLiteral("root"));
    const SshConfig decodedDefault = NovaTerm::RuntimeConfigCodec::toSsh(missingKeepAlive);
    QCOMPARE(decodedDefault.keepAliveSeconds, 30);

    // 2. 显式 0 → 禁用（不回退默认值）
    SshConfig zeroKa;
    zeroKa.host = QStringLiteral("10.0.0.2");
    zeroKa.port = 2222;
    zeroKa.username = QStringLiteral("ops");
    zeroKa.password = QStringLiteral("TOP_SECRET_DO_NOT_WRITE");
    zeroKa.keepAliveSeconds = 0;
    zeroKa.label = QStringLiteral("zero-ka");
    const RuntimeConfig zeroRt = NovaTerm::RuntimeConfigCodec::fromSsh(zeroKa);

    // 3. 显式非零自定义值 → 保留
    SshConfig customKa;
    customKa.host = QStringLiteral("10.0.0.3");
    customKa.port = 22;
    customKa.username = QStringLiteral("admin");
    customKa.keepAliveSeconds = 45;
    customKa.label = QStringLiteral("custom-ka");
    const RuntimeConfig customRt = NovaTerm::RuntimeConfigCodec::fromSsh(customKa);

    SessionHistoryModel model(sessionsPath);
    const QString idZero = model.recordSession(zeroRt, QStringLiteral("cred-ref-1"));
    const QString idCustom = model.recordSession(customRt);
    QVERIFY(!idZero.isEmpty());
    QVERIFY(!idCustom.isEmpty());

    // 核验持久化文件内容绝不包含明文密码，但保留 credentialRef。
    QFile f(sessionsPath);
    QVERIFY(f.open(QIODevice::ReadOnly));
    const QByteArray raw = f.readAll();
    QVERIFY(!raw.contains("TOP_SECRET_DO_NOT_WRITE"));
    QVERIFY(raw.contains("cred-ref-1"));

    // 重载并验证 keepAliveSeconds 精确往返。
    SessionHistoryModel reloaded(sessionsPath);
    const auto foundZero = reloaded.findById(idZero);
    const auto foundCustom = reloaded.findById(idCustom);
    QVERIFY(foundZero.has_value());
    QVERIFY(foundCustom.has_value());
    QCOMPARE(NovaTerm::RuntimeConfigCodec::toSsh(foundZero->runtimeSnapshot).keepAliveSeconds, 0);
    QCOMPARE(NovaTerm::RuntimeConfigCodec::toSsh(foundCustom->runtimeSnapshot).keepAliveSeconds, 45);
}

void M3WorkspaceTests::sessionHistoryModelFilterRemoveAndRelaxedPermissions()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString sessionsPath = dir.filePath(QStringLiteral("sessions.json"));

    SessionHistoryModel model(sessionsPath);
    QAbstractItemModelTester tester(&model, QAbstractItemModelTester::FailureReportingMode::QtTest);
    QCOMPARE(model.totalCount(), 0);

    SshConfig sshCfg;
    sshCfg.host = QStringLiteral("prod-gateway.internal");
    sshCfg.port = 22;
    sshCfg.username = QStringLiteral("deploy");
    sshCfg.label = QStringLiteral("ProdGateway");
    const QString sshId = model.recordSession(NovaTerm::RuntimeConfigCodec::fromSsh(sshCfg));

    TelnetConfig telnetCfg;
    telnetCfg.host = QStringLiteral("192.168.10.50");
    telnetCfg.port = 23;
    telnetCfg.label = QStringLiteral("LabSwitch");
    const QString telnetId = model.recordSession(NovaTerm::RuntimeConfigCodec::fromTelnet(telnetCfg));

    QCOMPARE(model.totalCount(), 2);

    // 默认宽松权限必须为 false。
    const auto metaBefore = model.findById(sshId);
    QVERIFY(metaBefore.has_value());
    QCOMPARE(metaBefore->mcpRelaxedPermissions, false);

    // 切换宽松权限并跨 reload 持久化。
    QVERIFY(model.setRelaxedPermissions(sshId, true));
    model.reload();
    const auto metaAfter = model.findById(sshId);
    QVERIFY(metaAfter.has_value());
    QCOMPARE(metaAfter->mcpRelaxedPermissions, true);

    // 忽略大小写过滤。
    // 模型行为“组头 + 会话行”，过滤后第 0 行为组头、第 1 行为匹配会话。
    model.setFilterText(QStringLiteral("PRODGATE"));
    QCOMPARE(model.rowCount(), 2);
    QVERIFY(model.data(model.index(0, 0), SessionHistoryModel::IsGroupRole).toBool());
    QCOMPARE(model.data(model.index(1, 0), SessionHistoryModel::SessionIdRole).toString(), sshId);

    model.setFilterText(QStringLiteral("192.168.10.50"));
    QCOMPARE(model.rowCount(), 2);
    QCOMPARE(model.data(model.index(1, 0), SessionHistoryModel::SessionIdRole).toString(), telnetId);

    model.setFilterText(QString());
    QCOMPARE(model.rowCount(), 4);

    // 删除条目并跨 reload 验证。
    QVERIFY(model.removeSession(telnetId));
    QCOMPARE(model.totalCount(), 1);
    model.reload();
    QCOMPARE(model.totalCount(), 1);
    QVERIFY(!model.findById(telnetId).has_value());
}

void M3WorkspaceTests::workspaceTabsDedupAndHotAppearance()
{
    PromptService prompts;
    SessionDirectory directory;
    WorkspaceController workspace(&prompts, &directory);

    const QString id1 = workspace.createLocalShellTab(QStringLiteral("Dev"));
    const QString id2 = workspace.createLocalShellTab(QStringLiteral("Dev"));
    const QString id3 = workspace.createLocalShellTab(QStringLiteral("Dev"));

    // 同名标签的后缀和目录里登记的名称应在 OSC 更新后保持一致。
    auto* third = workspace.activePane()->session();
    emit third->titleChanged(QStringLiteral("user@host:/tmp"));
    const auto entry = directory.find(third->id().toString(QUuid::WithoutBraces));
    QVERIFY(entry.has_value());
    QCOMPARE(entry->title, QStringLiteral("Dev:3"));
    QCOMPARE(workspace.rowCount(), 3);
    QCOMPARE(workspace.data(workspace.index(0, 0), WorkspaceController::TitleRole).toString(),
             QStringLiteral("Dev"));
    QCOMPARE(workspace.data(workspace.index(1, 0), WorkspaceController::TitleRole).toString(),
             QStringLiteral("Dev:2"));
    QCOMPARE(workspace.data(workspace.index(2, 0), WorkspaceController::TitleRole).toString(),
             QStringLiteral("Dev:3"));

    // 切换活动标签并验证热更新外观不会重建 Session。
    workspace.activatePane(id1);
    QCOMPARE(workspace.activePaneId(), id1);
    TerminalPaneController* pane1 = workspace.activePane();
    QVERIFY(pane1 != nullptr);
    const SessionId sessionIdBefore = pane1->session()->id();
    QVERIFY(!sessionIdBefore.isNull());

    QFont newFont(QStringLiteral("Monospace"), 13);
    workspace.applyAppearance(TerminalColorScheme::defaultLight(), newFont);
    QCOMPARE(workspace.activePane(), pane1);
    QCOMPARE(pane1->session()->id(), sessionIdBefore);

    // 关闭中间标签后剩余标签及活动焦点合法。
    workspace.closePane(id2);
    QCOMPARE(workspace.rowCount(), 2);
    QVERIFY(!workspace.activePaneId().isEmpty());

    workspace.closeAllPanes();
    QCOMPARE(workspace.rowCount(), 0);
    QVERIFY(workspace.activePane() == nullptr);
}

void M3WorkspaceTests::terminalTitleUpdatesOnlyTabText()
{
    PromptService prompts;
    WorkspaceController workspace(&prompts);
    const auto first = workspace.createLocalShellTab(QStringLiteral("First"), {}, false);
    // 显式命名的会话锁定标签，OSC 标题只更新未命名会话的标签文字。
    const auto second = workspace.createLocalShellTab({}, {}, false);
    auto* pane = workspace.activePane();
    QVERIFY(pane && pane->session());
    const QString sessionLabel = pane->title();
    QSignalSpy changes(&workspace, &QAbstractItemModel::dataChanged);
    int panelUpdates = 0;
    QObject receiver;
    connect(&workspace, &WorkspaceController::activeSshContextChanged, &receiver, [&] { ++panelUpdates; });
    connect(&workspace, &WorkspaceController::activeSerialContextChanged, &receiver, [&] { ++panelUpdates; });
    QSignalSpy recording(&workspace, &WorkspaceController::activeRecordingTargetChanged);
    emit pane->session()->titleChanged(QStringLiteral("\u280b build"));
    emit pane->session()->titleChanged(QStringLiteral("\u2819 build"));
    emit pane->session()->titleChanged(QStringLiteral("\u2819 build"));
    QCOMPARE(changes.size(), 2);
    for (const auto& change : changes) {
        QCOMPARE(change.at(0).toModelIndex(), workspace.index(1, 0));
        QCOMPARE(change.at(2).value<QList<int>>(), QList<int>{WorkspaceController::TitleRole});
    }
    QCOMPARE(workspace.index(1, 0).data(WorkspaceController::TitleRole).toString(),
             QStringLiteral("\u2819 build"));
    QCOMPARE(panelUpdates, 0);
    QCOMPARE(pane->sessionLabel(), sessionLabel);
    QCOMPARE(workspace.deduplicateDisplayTitle(sessionLabel), sessionLabel + QStringLiteral(":2"));
    QCOMPARE(recording.size(), 0);
    workspace.activatePane(first);
    workspace.activatePane(second);
    QCOMPARE(recording.size(), 2);
    QCOMPARE(recording.last().at(1).toString(), sessionLabel);
}

void M3WorkspaceTests::backgroundTabOutputMarksAndClearsActivity()
{
    PromptService prompts;
    WorkspaceController workspace(&prompts);
    const QString tab1 = workspace.createLocalShellTab(QStringLiteral("Tab1"), {}, false);
    const QString tab2 = workspace.createLocalShellTab(QStringLiteral("Tab2"), {}, false);
    QVERIFY(!tab1.isEmpty() && !tab2.isEmpty());
    QCOMPARE(workspace.activePaneId(), tab2);

    auto* pane1 = workspace.data(workspace.index(0, 0), WorkspaceController::PaneObjectRole)
        .value<TerminalPaneController*>();
    auto* pane2 = workspace.data(workspace.index(1, 0), WorkspaceController::PaneObjectRole)
        .value<TerminalPaneController*>();
    QVERIFY(pane1 && pane1->core() && pane2 && pane2->core());

    // 先等待初始化屏幕变化完成并重置状态，避免受初始提示符干扰
    QVERIFY(pane1->core()->waitForIdle());
    QVERIFY(pane2->core()->waitForIdle());
    QCoreApplication::processEvents();
    workspace.activatePane(tab1);
    workspace.activatePane(tab2);
    QCOMPARE(workspace.data(workspace.index(0, 0), WorkspaceController::HasActivityRole).toBool(), false);
    QCOMPARE(workspace.data(workspace.index(1, 0), WorkspaceController::HasActivityRole).toBool(), false);

    // 活动标签输出不触发闪烁标记
    QVERIFY(pane2->core()->writeInput(QByteArrayLiteral("active output\r\n")).fullyAccepted());
    QVERIFY(pane2->core()->waitForIdle());
    QCoreApplication::processEvents();
    QCOMPARE(workspace.data(workspace.index(1, 0), WorkspaceController::HasActivityRole).toBool(), false);

    // 后台标签输出触发 HasActivityRole dataChanged 并在切换过去后清除
    QSignalSpy dataSpy(&workspace, &QAbstractItemModel::dataChanged);
    QVERIFY(pane1->core()->writeInput(QByteArrayLiteral("bg output\r\n")).fullyAccepted());
    QVERIFY(pane1->core()->waitForIdle());
    QTRY_COMPARE(workspace.data(workspace.index(0, 0), WorkspaceController::HasActivityRole).toBool(), true);
    bool notifiedActivityRole = false;
    for (const auto& args : dataSpy) {
        if (args.size() >= 3) {
            const auto roles = args.at(2).value<QList<int>>();
            if (roles.contains(WorkspaceController::HasActivityRole))
                notifiedActivityRole = true;
        }
    }
    QVERIFY(notifiedActivityRole);

    // 切回后台标签立即清除闪烁状态
    workspace.activatePane(tab1);
    QCOMPARE(workspace.data(workspace.index(0, 0), WorkspaceController::HasActivityRole).toBool(), false);

    // 关闭当前标签导致另一后台有输出标签被提为活动标签时，同样立即清除闪烁状态
    QVERIFY(pane2->core()->writeInput(QByteArrayLiteral("bg output 2\r\n")).fullyAccepted());
    QVERIFY(pane2->core()->waitForIdle());
    QTRY_COMPARE(workspace.data(workspace.index(1, 0), WorkspaceController::HasActivityRole).toBool(), true);
    workspace.closePane(tab1);
    QCOMPARE(workspace.activePaneId(), tab2);
    QCOMPARE(workspace.data(workspace.index(0, 0), WorkspaceController::HasActivityRole).toBool(), false);

    workspace.closeAllPanes();
}

void M3WorkspaceTests::legacyCompatibilityRegressions()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    // 1. SessionHistoryModel::recordSession 按连接键去重并原位更新（与旧 SessionPanel::upsert 一致）。
    {
        MemoryCredentialStore creds;
        SessionHistoryModel model(dir.filePath(QStringLiteral("upsert-history.json")));
        model.setCredentialStore(&creds);
        SshConfig ssh;
        ssh.host = QStringLiteral("10.1.2.3");
        ssh.port = 22;
        ssh.username = QStringLiteral("ops");
        ssh.label = QStringLiteral("First");
        const QString id1 = model.recordSession(
            NovaTerm::RuntimeConfigCodec::fromSsh(ssh), {}, QStringLiteral("pw-1"));
        QVERIFY(!id1.isEmpty());
        QCOMPARE(model.totalCount(), 1);

        ssh.label = QStringLiteral("Updated");
        const QString id2 = model.recordSession(
            NovaTerm::RuntimeConfigCodec::fromSsh(ssh), {}, QStringLiteral("pw-2"));
        QCOMPARE(id2, id1);
        QCOMPARE(model.totalCount(), 1);
        const auto found = model.findById(id1);
        QVERIFY(found.has_value());
        QCOMPARE(found->runtimeSnapshot.title, QStringLiteral("Updated"));
        QCOMPARE(model.sshSecret(found->runtimeSnapshot), QStringLiteral("pw-2"));
    }

    // 2. AppController 保留旧版 terminal.colorScheme {light, dark} 配色对，
    //    并将 sftpPanelCollapsed 与 sftpPanelVisible 语义分离。
    {
        QVERIFY(_configDir.isValid());
        const QString cfgPath = _configDir.filePath(QStringLiteral("config.json"));
        ConfigManager::instance().load(cfgPath);
        QVERIFY(ConfigManager::setValues({
            {QStringLiteral("terminal.appearance"), QStringLiteral("dark")},
            {QStringLiteral("terminal.colorScheme"), QVariantMap{
                {QStringLiteral("dark"), QStringLiteral("Campbell")},
                {QStringLiteral("light"), QStringLiteral("One Half Light")},
            }},
            {QStringLiteral("terminal.fontSize"), 64},
            {QStringLiteral("window.sftpPanelVisible"), true},
            {QStringLiteral("window.sftpPanelCollapsed"), true},
            {QStringLiteral("window.systemMonitorPanelVisible"), true},
            {QStringLiteral("window.systemMonitorPanelCollapsed"), true},
            {QStringLiteral("window.sessionPanelExpandedWidth"), 320},
            {QStringLiteral("window.maximized"), true},
        }));

        AppController app;
        app.initialize(cfgPath);
        QCOMPARE(app.terminalFontSize(), 64);
        QCOMPARE(app.sftpPanelVisible(), true);
        QCOMPARE(app.sftpPanelCollapsed(), true);
        QCOMPARE(app.systemMonitorPanelVisible(), true);
        QCOMPARE(app.systemMonitorPanelCollapsed(), true);
        QCOMPARE(app.sidebarExpandedWidth(), 320);
        QCOMPARE(app.windowMaximized(), true);

        QVERIFY(app.applyTerminalAppearance(
            QStringLiteral("dark"), QStringLiteral("One Half Dark"), QStringLiteral("Cascadia Code"), 72));
        const QJsonObject termObj = ConfigManager::instance().root().value(QStringLiteral("terminal")).toObject();
        const QJsonObject pair = termObj.value(QStringLiteral("colorScheme")).toObject();
        QCOMPARE(pair.value(QStringLiteral("dark")).toString(), QStringLiteral("One Half Dark"));
        QCOMPARE(pair.value(QStringLiteral("light")).toString(), QStringLiteral("One Half Light"));
        QCOMPARE(app.terminalFontSize(), 72);

        app.setSftpDockArea(QStringLiteral("right"));
        app.setSftpPanelCollapsed(false);
        app.setLeftDockExpandedWidth(340);
        app.setRightDockExpandedWidth(999);
        app.setTopDockExpandedHeight(50);
        app.setBottomDockExpandedHeight(280);
        QCOMPARE(ConfigManager::get<QString>(QStringLiteral("window.sftpDockArea")), QStringLiteral("right"));
        QCOMPARE(ConfigManager::get<bool>(QStringLiteral("window.sftpPanelCollapsed")), false);
        QCOMPARE(ConfigManager::get<bool>(QStringLiteral("window.sftpPanelVisible")), true);
        QCOMPARE(app.leftDockExpandedWidth(), 340);
        QCOMPARE(app.rightDockExpandedWidth(), 560);
        QCOMPARE(app.topDockExpandedHeight(), 140);
        QCOMPARE(app.bottomDockExpandedHeight(), 280);
        QCOMPARE(ConfigManager::get<int>(QStringLiteral("window.leftDockExpandedWidth")), 340);
        QCOMPARE(ConfigManager::get<int>(QStringLiteral("window.rightDockExpandedWidth")), 560);
        QCOMPARE(ConfigManager::get<int>(QStringLiteral("window.topDockExpandedHeight")), 140);
        QCOMPARE(ConfigManager::get<int>(QStringLiteral("window.bottomDockExpandedHeight")), 280);

        AppController reloadedDockSizes;
        reloadedDockSizes.initialize(cfgPath);
        QCOMPARE(reloadedDockSizes.leftDockExpandedWidth(), 340);
        QCOMPARE(reloadedDockSizes.rightDockExpandedWidth(), 560);
        QCOMPARE(reloadedDockSizes.topDockExpandedHeight(), 140);
        QCOMPARE(reloadedDockSizes.bottomDockExpandedHeight(), 280);

        // 恢复标准默认值，避免污染共享配置目录。
        QVERIFY(ConfigManager::setValues({
            {QStringLiteral("terminal.colorScheme"), QStringLiteral("Campbell")},
            {QStringLiteral("terminal.fontSize"), 12},
            {QStringLiteral("window.sftpDockArea"), QStringLiteral("left")},
            {QStringLiteral("window.systemMonitorPanelCollapsed"), false},
            {QStringLiteral("window.sessionPanelExpandedWidth"), 260},
            {QStringLiteral("window.leftDockExpandedWidth"), 260},
            {QStringLiteral("window.rightDockExpandedWidth"), 290},
            {QStringLiteral("window.topDockExpandedHeight"), 220},
            {QStringLiteral("window.bottomDockExpandedHeight"), 220},
            {QStringLiteral("window.maximized"), false},
        }));
    }

    // 3. 本地 Shell 保存/编辑保留 shellType 与 wslDistribution，且启动时填充 MCP 传输元数据。
    {
        SessionHistoryModel model(dir.filePath(QStringLiteral("local-shell.json")));
        PromptService prompts;
        auto historyRuntime = std::make_shared<NovaTerm::HistoryCompressionService>();
        WorkspaceController workspace(&prompts, nullptr, historyRuntime, &model);
        const QString id = model.recordSession(
            NovaTerm::RuntimeConfigCodec::fromLocalShell(2, QStringLiteral("Ubuntu-24.04"), QStringLiteral("WSL"), dir.path()));
        QVERIFY(workspace.updateSavedLocalShell(id, QStringLiteral("WSL Renamed"), dir.path(), 2, QStringLiteral("Ubuntu-24.04")));
        const auto updated = model.findById(id);
        QVERIFY(updated.has_value());
        QCOMPARE(updated->runtimeSnapshot.transport.value(QStringLiteral("shellType")).toInt(), 2);
        QCOMPARE(updated->runtimeSnapshot.transport.value(QStringLiteral("wslDistribution")).toString(), QStringLiteral("Ubuntu-24.04"));

        const QString paneId = workspace.openSavedSession(id);
        QVERIFY(!paneId.isEmpty());
        auto* pane = workspace.activePane();
        QVERIFY(pane && pane->session());
        const auto rt = pane->session()->runtimeConfig();
        QCOMPARE(rt.transportKind, TransportKind::LocalShell);
        QVERIFY(!rt.transport.value(QStringLiteral("executable")).toString().isEmpty());
        QVERIFY(!rt.transport.value(QStringLiteral("workingDirectory")).toString().isEmpty());

        // 历史压缩策略热更新可应用到活动终端。
        workspace.applyHistoryCompression(true);
        workspace.applyHistoryCompression(false);
        workspace.closeAllPanes();
    }

    // 4. 显式设置的自定义会话标签不被 Shell OSC 标题覆盖；未命名标签仍响应 OSC 标题。
    {
        SessionHistoryModel model(dir.filePath(QStringLiteral("custom-title.json")));
        PromptService prompts;
        auto historyRuntime = std::make_shared<NovaTerm::HistoryCompressionService>();
        WorkspaceController workspace(&prompts, nullptr, historyRuntime, &model);

        const QString namedId = workspace.createLocalShellTab(
            QStringLiteral("自定义标签_测试"), dir.path(), /*saveHistory=*/false);
        QVERIFY(!namedId.isEmpty());
        auto* namedPane = workspace.activePane();
        QVERIFY(namedPane && namedPane->session());
        QCOMPARE(namedPane->title(), QStringLiteral("自定义标签_测试"));
        emit namedPane->session()->titleChanged(QStringLiteral("user@host:/tmp"));
        QCOMPARE(namedPane->title(), QStringLiteral("自定义标签_测试"));

        const QString unnamedId = workspace.createLocalShellTab(
            QString(), dir.path(), /*saveHistory=*/false);
        QVERIFY(!unnamedId.isEmpty());
        auto* unnamedPane = workspace.activePane();
        QVERIFY(unnamedPane && unnamedPane->session());
        emit unnamedPane->session()->titleChanged(QStringLiteral("osc-dynamic-title"));
        QCOMPARE(unnamedPane->title(), QStringLiteral("osc-dynamic-title"));

        workspace.closeAllPanes();
    }
}

QTEST_MAIN(M3WorkspaceTests)
#include "M3WorkspaceTests.moc"
