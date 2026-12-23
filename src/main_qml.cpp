/**
 * @file main_qml.cpp
 * @brief NovaTerm Qt Quick / QML + HuskarUI 主程序入口（完整业务版）。
 *
 * 在创建首个 QQuickWindow 前依据 NOVATERM_RHI_API 设置 Qt Quick 图形后端，
 * 静态导入 HuskarUI 插件，初始化 ConfigManager / TerminalSchemeStore /
 * LanguageManager / HistoryCompressionService / HistoryService / Mcp::Service，
 * 并以 1:1 布局装配全部控制器（App / SessionHistory / Workspace / SFTP /
 * SystemMonitor / SerialTransfer / HistoryRecording / McpAccess / PromptService）。
 */

#include "credential/CredentialStore.h"
#include "history/HistoryCompressionService.h"
#include "mcp/McpService.h"
#include "recording/HistoryService.h"
#include "renderer/RhiBackend.h"
#include "resources/RecordingHistoryReadAdapter.h"
#include "resources/ResourceSharingService.h"
#include "service/ConfigManager.h"
#include "service/HistoryRecordingBinding.h"
#include "session/SftpSession.h"
#include "session/TerminalSession.h"
#include "transport/SshTransport.h"
#include "ui/controllers/AppController.h"
#include "ui/controllers/HistoryRecordingController.h"
#include "ui/controllers/McpAccessController.h"
#include "ui/controllers/PromptService.h"
#include "ui/controllers/SerialTransferBridge.h"
#include "ui/controllers/SftpPanelController.h"
#include "ui/controllers/SystemMonitorController.h"
#include "ui/controllers/TerminalPaneController.h"
#include "ui/controllers/WorkspaceController.h"
#include "ui/models/SessionHistoryModel.h"
#include "ui/terminal/TerminalItem.h"

#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QIcon>
#include <QImage>
#include <QPointer>
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimer>
#include <QtQml/qqmlextensionplugin.h>
#include <cstdio>
#include <memory>

#include "husapp.h"

#ifdef BUILD_HUSKARUI_STATIC_LIBRARY
Q_IMPORT_QML_PLUGIN(HuskarUI_ImplPlugin)
Q_IMPORT_QML_PLUGIN(HuskarUI_BasicPlugin)
#endif

namespace {

/** @brief 协调单次 MCP SFTP 文件传输在 QML 控制器下的异步生命周期（与 MainWindow.cpp 一致）。 */
class PendingMcpQmlSftpTransfer final : public QObject
{
public:
    PendingMcpQmlSftpTransfer(NovaTerm::Mcp::Service* owner,
                              NovaTerm::Ui::SftpPanelController* sftpController,
                              SshTransport* transport,
                              TerminalSession* session,
                              SftpSession* backend,
                              NovaTerm::Mcp::SessionBinding expected,
                              SftpFileUploadRequest request,
                              NovaTerm::Mcp::FileTransfers::Delivery delivery)
        : QObject(owner)
        , _owner(owner)
        , _sftp(sftpController)
        , _transport(transport)
        , _session(session)
        , _expected(std::move(expected))
        , _request(std::move(request))
        , _delivery(std::move(delivery))
    {
        _connections.append(connect(backend, &SftpSession::authorizedFileProgress, this,
            [this](quint64 current, quint64 bytes, quint64 total) {
                if (_request.requestId == current && _delivery.progress)
                    _delivery.progress(bytes, total);
            }));
        _connections.append(connect(backend, &SftpSession::authorizedFilePublicationReady, this,
            [this](quint64 current) {
                if (_request.requestId == current && _delivery.publicationReady)
                    _delivery.publicationReady();
            }));
        _connections.append(connect(backend, &SftpSession::authorizedFileFinished, this,
            [this](const SftpFileUploadResult& result) {
                if (_request.requestId == result.requestId)
                    finish(result);
            }));
        _connections.append(connect(backend, &SftpSession::connected, this, [this] { attempt(); }));
        _connections.append(connect(backend, &SftpSession::commandQueueIdle, this, [this] { attempt(); }));
        _connections.append(connect(sftpController, &NovaTerm::Ui::SftpPanelController::fileTransferReadinessChanged,
                                    this, [this](SshTransport*) { attempt(); }));
        _connections.append(connect(&owner->directory(), &SessionDirectory::changed, this, [this] { attempt(); }));
        _connections.append(connect(&owner->directory(), &SessionDirectory::invalidated, this, [this] { attempt(); }));
        _connections.append(connect(backend, &QObject::destroyed, this, [this] { fail(QStringLiteral("SESSION_NOT_AVAILABLE")); }));
        _connections.append(connect(session, &QObject::destroyed, this, [this] { fail(QStringLiteral("SESSION_NOT_AVAILABLE")); }));
        _connections.append(connect(backend, &SftpSession::disconnected, this, [this] {
            if (!_started)
                fail(QStringLiteral("SESSION_NOT_AVAILABLE"));
        }));
        if (_request.control) {
            QPointer<PendingMcpQmlSftpTransfer> guard(this);
            _request.control->setCancelCallback([guard] {
                if (guard)
                    QMetaObject::invokeMethod(guard.data(), &PendingMcpQmlSftpTransfer::attempt, Qt::QueuedConnection);
            });
        }
    }

    ~PendingMcpQmlSftpTransfer() override
    {
        if (_request.control)
            _request.control->clearCancelCallback();
    }

    void start() { attempt(); }

private:
    void attempt()
    {
        if (_settled || _started)
            return;
        if (_request.control && _request.control->state.load() == SftpFileUploadControl::State::Cancelled) {
            fail(QStringLiteral("CANCELLED"));
            return;
        }
        if (!_owner || !_sftp || !_transport || !_session || _session->transport() != _transport) {
            fail(QStringLiteral("SESSION_NOT_AVAILABLE"));
            return;
        }
        const auto current = NovaTerm::Mcp::FileTransfers::liveBinding(
            _owner->directory(), _expected.session.str());
        if (!current || !NovaTerm::Mcp::sameTransferBinding(*current, _expected)) {
            fail(QStringLiteral("SESSION_NOT_AVAILABLE"));
            return;
        }
        if (!_sftp->fileTransferSession(_transport))
            return;
        _started = true;
        if (_request.control)
            _request.control->clearCancelCallback();
        if (!_sftp->uploadAuthorizedFile(_transport, _request))
            fail(QStringLiteral("FILE_TRANSFER_BUSY"));
    }

    void fail(const QString& error)
    {
        SftpFileUploadResult result;
        result.requestId = _request.requestId;
        result.publication = (_request.control
            && _request.control->state.load() == SftpFileUploadControl::State::Publishing)
            ? QStringLiteral("unknown")
            : QStringLiteral("not_started");
        result.temporary = _started ? QStringLiteral("unknown") : QStringLiteral("none");
        result.errorCode = error;
        finish(result);
    }

    void finish(const SftpFileUploadResult& result)
    {
        if (_settled)
            return;
        _settled = true;
        if (_request.control)
            _request.control->clearCancelCallback();
        for (const auto& c : _connections)
            QObject::disconnect(c);
        _connections.clear();
        auto done = std::move(_delivery.finished);
        deleteLater();
        if (done)
            done(result);
    }

    QPointer<NovaTerm::Mcp::Service> _owner;
    QPointer<NovaTerm::Ui::SftpPanelController> _sftp;
    QPointer<SshTransport> _transport;
    QPointer<TerminalSession> _session;
    NovaTerm::Mcp::SessionBinding _expected;
    SftpFileUploadRequest _request;
    NovaTerm::Mcp::FileTransfers::Delivery _delivery;
    QList<QMetaObject::Connection> _connections;
    bool _started{false};
    bool _settled{false};
};

} // namespace

int main(int argc, char* argv[])
{
    const auto requestedApi = NovaTerm::preferredQuickGraphicsApi();
    QQuickWindow::setGraphicsApi(requestedApi);
    QQuickWindow::setDefaultAlphaBuffer(true);

    QGuiApplication app(argc, argv);
    app.setOrganizationName(QStringLiteral("NovaTerm"));
    app.setApplicationName(QStringLiteral("NovaTerm"));
    app.setApplicationVersion(QStringLiteral(NOVATERM_VERSION));
    app.setWindowIcon(QIcon(QStringLiteral(":/icons/app_logo.svg")));

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("NovaTerm QML + HuskarUI Terminal"));
    parser.addHelpOption();
    parser.addVersionOption();
    QCommandLineOption smokeExitOption(
        QStringLiteral("smoke-exit-ms"),
        QStringLiteral("Exit cleanly after N milliseconds once the first frame swaps."),
        QStringLiteral("ms"));
    QCommandLineOption capturePngOption(
        QStringLiteral("capture-png"),
        QStringLiteral("Grab window PNG to <path> after rendering settles."),
        QStringLiteral("path"));
    QCommandLineOption darkOption(QStringLiteral("dark"), QStringLiteral("Override UI theme to dark."));
    QCommandLineOption lightOption(QStringLiteral("light"), QStringLiteral("Override UI theme to light."));
    QCommandLineOption openPopupOption(QStringLiteral("open-popup"), QStringLiteral("Open context menu popup."));
    QCommandLineOption openDialogOption(
        QStringLiteral("open-dialog"),
        QStringLiteral("Open a dialog: connection | settings | about | mcp | history."),
        QStringLiteral("name"));
    QCommandLineOption sendCmdOption(
        QStringLiteral("send-cmd"),
        QStringLiteral("Send a command to the initial local shell after startup."),
        QStringLiteral("cmd"));
    QCommandLineOption configFileOption(
        QStringLiteral("config"),
        QStringLiteral("Use an isolated config JSON file (preview/test mode)."),
        QStringLiteral("path"));
    QCommandLineOption sessionsFileOption(
        QStringLiteral("sessions-file"),
        QStringLiteral("Use an isolated sessions JSON file (preview/test mode)."),
        QStringLiteral("path"));
    QCommandLineOption noMcpOption(
        QStringLiteral("no-mcp"),
        QStringLiteral("Disable MCP access and use temporary preview storage."));
    parser.addOption(smokeExitOption);
    parser.addOption(capturePngOption);
    parser.addOption(darkOption);
    parser.addOption(lightOption);
    parser.addOption(openPopupOption);
    parser.addOption(openDialogOption);
    parser.addOption(sendCmdOption);
    parser.addOption(configFileOption);
    parser.addOption(sessionsFileOption);
    parser.addOption(noMcpOption);
    parser.process(app);

    int smokeExitMs = -1;
    if (parser.isSet(smokeExitOption)) {
        bool ok = false;
        const int parsed = parser.value(smokeExitOption).toInt(&ok);
        if (ok && parsed >= 0)
            smokeExitMs = parsed;
    }
    const QString capturePngPath = parser.value(capturePngOption);
    const bool autoOpenPopup = parser.isSet(openPopupOption);
    const QString initialDialog = parser.value(openDialogOption);
    const QString initialCmd = parser.value(sendCmdOption);
    const bool isolatedPreview = parser.isSet(noMcpOption)
        || parser.isSet(configFileOption)
        || parser.isSet(sessionsFileOption)
        || !capturePngPath.isEmpty()
        || smokeExitMs >= 0;

    // 预览目录的生命周期覆盖控制器、录制工作线程和 MCP 服务。创建失败时不能回退到正式目录。
    std::unique_ptr<QTemporaryDir> preview;
    if (isolatedPreview) {
        preview = std::make_unique<QTemporaryDir>();
        if (!preview->isValid()) {
            qCritical("Cannot create isolated preview directory");
            return 1;
        }
    }
    const auto previewPath = [&preview](const QString& path) {
        return preview ? preview->filePath(path) : QString{};
    };
    NovaTerm::Ui::AppController appController;
    appController.initialize(parser.isSet(configFileOption) ? parser.value(configFileOption)
                                                            : previewPath(QStringLiteral("config.json")));
    if (parser.isSet(darkOption))
        appController.setUiTheme(QStringLiteral("dark"));
    else if (parser.isSet(lightOption))
        appController.setUiTheme(QStringLiteral("light"));

    // ── 核心后台服务（与原 Application.cpp 保持完全一致）────────
    const QString portSetting = qEnvironmentVariable("NOVATERM_MCP_HTTP_PORT");
    bool validPort = false;
    const uint configuredPort = portSetting.toUInt(&validPort);
    const quint16 mcpPort = isolatedPreview
        ? quint16(0)
        : (validPort && configuredPort > 0 && configuredPort <= 65535 ? quint16(configuredPort) : quint16(38973));
    const bool mcpLanAccess = !isolatedPreview && ConfigManager::get<bool>(QStringLiteral("mcp.lanAccess"), false);
    QString mcpListenAddress = ConfigManager::get<QString>(
        QStringLiteral("mcp.listenAddress"), QStringLiteral("127.0.0.1")).trimmed();
    if (!mcpLanAccess || !NovaTerm::Mcp::Service::availableLanAddresses().contains(mcpListenAddress))
        mcpListenAddress = QStringLiteral("127.0.0.1");

    std::unique_ptr<CredentialStore> mcpCreds = isolatedPreview
        ? std::make_unique<MemoryCredentialStore>() : nullptr;
    auto mcpService = std::make_unique<NovaTerm::Mcp::Service>(
        previewPath(QStringLiteral("mcp")), previewPath(QStringLiteral("instances")),
        std::move(mcpCreds), nullptr, mcpPort, mcpListenAddress);
    auto resourceSharing = mcpService->resources();
    auto historyRuntime = std::make_shared<NovaTerm::HistoryCompressionService>();
    auto historyRecording = std::make_unique<NovaTerm::Recording::HistoryService>(
        preview ? previewPath(QStringLiteral("history"))
                : QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + QStringLiteral("/history"));
    if (resourceSharing)
        resourceSharing->setHistorySource(NovaTerm::Recording::recordingReadPort(historyRecording.get()));

    // ── QML 业务控制器 ────────────────────────────────────────
    std::unique_ptr<CredentialStore> historyCredentials = isolatedPreview
        ? std::make_unique<MemoryCredentialStore>() : createCredentialStore();
    NovaTerm::Ui::SessionHistoryModel historyModel(parser.isSet(sessionsFileOption)
        ? parser.value(sessionsFileOption) : previewPath(QStringLiteral("sessions.json")));
    historyModel.setCredentialStore(historyCredentials.get());
    NovaTerm::Ui::PromptService promptService;
    appController.setPromptService(&promptService);
    NovaTerm::Ui::SftpPanelController sftpController(&promptService);
    NovaTerm::Ui::SystemMonitorController monitorController;
    NovaTerm::Ui::SerialTransferBridge serialTransferBridge;
    NovaTerm::Ui::HistoryRecordingController historyRecordingController(
        historyRecording.get(), mcpService.get(), &promptService);
    NovaTerm::Ui::McpAccessController mcpAccessController(parser.isSet(noMcpOption) ? nullptr : mcpService.get());
    NovaTerm::Ui::WorkspaceController workspaceController(
        &promptService, &mcpService->directory(), historyRuntime, &historyModel);

    workspaceController.applyAppearance(
        appController.effectiveTerminalScheme(),
        appController.currentTerminalFont());
    workspaceController.applyHistoryCompression(appController.historyCompressionEnabled());
    QObject::connect(
        &appController, &NovaTerm::Ui::AppController::terminalConfigApplied,
        &workspaceController,
        [&workspaceController](const TerminalColorScheme& scheme, const QFont& font) {
            workspaceController.applyAppearance(scheme, font);
        });
    QObject::connect(
        &appController, &NovaTerm::Ui::AppController::historyCompressionChanged,
        &workspaceController,
        [&workspaceController, &appController]() {
            workspaceController.applyHistoryCompression(appController.historyCompressionEnabled());
        });

    // MCP 宽松权限按历史会话持久化（与 MainWindow 的 SessionPanel 接线一致）：
    // 读取时按 transport 找到来源历史记录，授权变化写回该记录，保存失败由控制器回滚并提示。
    mcpService->access().setRelaxedPreferenceReader(
        [workspace = QPointer<NovaTerm::Ui::WorkspaceController>(&workspaceController)](ITransport* transport) {
            return workspace && workspace->relaxedPreference(transport);
        });
    QObject::connect(
        &mcpService->access(), &NovaTerm::Mcp::AccessStore::relaxedPreferenceChanged,
        &workspaceController, &NovaTerm::Ui::WorkspaceController::setRelaxedPreference);

    // 会话录制、SFTP、系统资源监视、串口文件传输联动
    QObject::connect(
        &workspaceController, &NovaTerm::Ui::WorkspaceController::sessionCreated,
        &app,
        [rec = historyRecording.get()](TerminalSession* session) {
            bindHistoryRecording(session, rec);
        });
    QObject::connect(
        &workspaceController, &NovaTerm::Ui::WorkspaceController::activeSshContextChanged,
        &sftpController,
        [&sftpController, &monitorController](const QString& label, SshTransport* ssh) {
            sftpController.setSessionContext(label, ssh);
            monitorController.setSessionContext(label, ssh);
        });
    QObject::connect(
        &workspaceController, &NovaTerm::Ui::WorkspaceController::activeSerialContextChanged,
        &serialTransferBridge, &NovaTerm::Ui::SerialTransferBridge::setSessionContext);
    QObject::connect(
        &workspaceController, &NovaTerm::Ui::WorkspaceController::activeRecordingTargetChanged,
        &historyRecordingController, &NovaTerm::Ui::HistoryRecordingController::setActiveTarget);

    // SFTP ↔ SSH 终端路径同步
    QObject::connect(
        &sftpController, &NovaTerm::Ui::SftpPanelController::pastePathToTerminalRequested,
        &workspaceController, &NovaTerm::Ui::WorkspaceController::pastePathToActiveSsh);
    QObject::connect(
        &sftpController, &NovaTerm::Ui::SftpPanelController::syncTerminalPathRequested,
        &workspaceController, &NovaTerm::Ui::WorkspaceController::syncActiveSshPath);
    QObject::connect(
        &sftpController, &NovaTerm::Ui::SftpPanelController::syncSftpFromTerminalRequested,
        &workspaceController, &NovaTerm::Ui::WorkspaceController::requestActiveSshWorkingDirectory);
    QObject::connect(
        &workspaceController, &NovaTerm::Ui::WorkspaceController::sshWorkingDirectoryResolved,
        &sftpController, &NovaTerm::Ui::SftpPanelController::onTerminalPathResolved);
    QObject::connect(
        &workspaceController, &NovaTerm::Ui::WorkspaceController::sshWorkingDirectoryFailed,
        &sftpController, &NovaTerm::Ui::SftpPanelController::onTerminalPathLookupFailed);

    // MCP 文件传输上传入口（复用 SftpPanelController 与统一主机密钥/连接代际门禁）
    mcpService->setFileUploadStarter(
        [owner = QPointer<NovaTerm::Mcp::Service>(mcpService.get()),
         sftp = QPointer<NovaTerm::Ui::SftpPanelController>(&sftpController)]
        (TerminalSession& session, const SftpFileUploadRequest& request,
         NovaTerm::Mcp::FileTransfers::Delivery delivery) {
            if (!owner || !sftp)
                return false;
            auto* ssh = qobject_cast<SshTransport*>(session.transport());
            const auto id = session.id().toString(QUuid::WithoutBraces);
            const auto entry = owner->directory().find(id);
            const auto binding = NovaTerm::Mcp::FileTransfers::liveBinding(owner->directory(), id);
            if (!ssh || !entry || !binding || entry->transport != ssh)
                return false;
            SftpSession* backend = sftp->prepareFileTransferSession(ssh, entry->title);
            if (!backend)
                return false;
            auto* transfer = new PendingMcpQmlSftpTransfer(
                owner, sftp, ssh, &session, backend, *binding, request, std::move(delivery));
            transfer->start();
            return true;
        });

    // 普通启动复用默认本地会话；带启动命令的临时终端不继承历史授权。
    workspaceController.createLocalShellTab(QString{}, QString{}, /*saveHistory=*/!isolatedPreview && initialCmd.isEmpty());

    if (!initialCmd.isEmpty()) {
        auto* pane = workspaceController.activePane();
        QTimer::singleShot(350, pane, [pane, initialCmd]() {
            if (auto* view = pane->boundView())
                view->submitText(initialCmd);
        });
    }

    std::fprintf(stdout,
                 "[NovaTermQml] Qt=%s HuskarUI=%s RequestedAPI=%s UiDark=%d Scheme=%s\n",
                 qVersion(),
                 qPrintable(HusApp::libVersion()),
                 NovaTerm::quickGraphicsApiName(requestedApi),
                 appController.uiDark() ? 1 : 0,
                 qPrintable(appController.terminalSchemeName()));
    std::fflush(stdout);

    QQmlApplicationEngine engine;
    HusApp::initialize(&engine);
    engine.addImportPath(QStringLiteral(HUSKARUI_IMPORT_PATH));
    QObject::connect(
        &appController, &NovaTerm::Ui::AppController::languageChanged,
        &engine, [&engine, &historyModel, &sftpController, &monitorController,
                  &serialTransferBridge, &historyRecordingController, &mcpAccessController]() {
            engine.retranslate();
            historyModel.retranslate();
            sftpController.retranslate();
            monitorController.retranslate();
            serialTransferBridge.retranslate();
            historyRecordingController.retranslate();
            mcpAccessController.refresh();
        });
    engine.setInitialProperties({
        {QStringLiteral("initialDark"), appController.uiDark()},
        {QStringLiteral("autoOpenPopup"), autoOpenPopup},
        {QStringLiteral("initialDialog"), initialDialog},
        {QStringLiteral("appController"), QVariant::fromValue<QObject*>(&appController)},
        {QStringLiteral("historyModel"), QVariant::fromValue<QObject*>(&historyModel)},
        {QStringLiteral("workspaceController"), QVariant::fromValue<QObject*>(&workspaceController)},
        {QStringLiteral("promptService"), QVariant::fromValue<QObject*>(&promptService)},
        {QStringLiteral("sftpController"), QVariant::fromValue<QObject*>(&sftpController)},
        {QStringLiteral("monitorController"), QVariant::fromValue<QObject*>(&monitorController)},
        {QStringLiteral("serialTransferBridge"), QVariant::fromValue<QObject*>(&serialTransferBridge)},
        {QStringLiteral("historyRecordingController"), QVariant::fromValue<QObject*>(&historyRecordingController)},
        {QStringLiteral("mcpController"), QVariant::fromValue<QObject*>(&mcpAccessController)},
    });

    const QUrl url(QStringLiteral("qrc:/NovaTerm/App/AppShell.qml"));
    QObject::connect(
        &engine, &QQmlApplicationEngine::objectCreationFailed,
        &app, []() { QCoreApplication::exit(1); }, Qt::QueuedConnection);

    QObject::connect(
        &engine, &QQmlApplicationEngine::objectCreated,
        &app,
        [&app, url, smokeExitMs, capturePngPath](QObject* obj, const QUrl& objUrl) {
            if (!obj && url == objUrl) {
                QCoreApplication::exit(1);
                return;
            }
            auto* window = qobject_cast<QQuickWindow*>(obj);
            if (!window)
                return;
            QObject::connect(
                window, &QQuickWindow::sceneGraphInitialized, window,
                [window]() {
                    const auto* rif = window->rendererInterface();
                    const auto activeApi = rif ? rif->graphicsApi() : QSGRendererInterface::Unknown;
                    std::fprintf(stdout,
                                 "[NovaTermQml] SceneGraphInitialized ActiveAPI=%s\n",
                                 NovaTerm::quickGraphicsApiName(activeApi));
                    std::fflush(stdout);
                },
                Qt::DirectConnection);
            if (smokeExitMs >= 0 || !capturePngPath.isEmpty()) {
                auto handled = std::make_shared<bool>(false);
                const int delayMs = smokeExitMs >= 0 ? smokeExitMs : 800;
                QObject::connect(
                    window, &QQuickWindow::frameSwapped, &app,
                    [&app, window, delayMs, capturePngPath, handled]() {
                        if (*handled)
                            return;
                        *handled = true;
                        std::fprintf(stdout, "[NovaTermQml] FirstFrameSwapped\n");
                        std::fflush(stdout);
                        QTimer::singleShot(delayMs, &app, [window, capturePngPath]() {
                            if (!capturePngPath.isEmpty()) {
                                const QFileInfo fi(capturePngPath);
                                QDir().mkpath(fi.absolutePath());
                                const QImage img = window->grabWindow();
                                const bool saved = !img.isNull() && img.save(capturePngPath);
                                std::fprintf(stdout,
                                             "[NovaTermQml] CapturePNG path=%s size=%dx%d saved=%d\n",
                                             qPrintable(capturePngPath),
                                             img.width(),
                                             img.height(),
                                             saved ? 1 : 0);
                                std::fflush(stdout);
                                if (!saved) {
                                    QCoreApplication::exit(2);
                                    return;
                                }
                            }
                            window->setProperty("forceCloseApproved", true);
                            QCoreApplication::quit();
                        });
                    });
            }
        },
        Qt::QueuedConnection);

    engine.load(url);
    const int rc = app.exec();

    // 按与原 Application::shutdown() 相同的逆序安全收尾
    if (mcpService)
        mcpService->stop();
    workspaceController.closeAllPanes();
    if (mcpService)
        mcpService->setHistorySource(nullptr);
    historyRecording.reset();
    mcpService.reset();
    resourceSharing.reset();
    if (historyRuntime)
        historyRuntime->stop();
    historyRuntime.reset();
    return rc;
}
