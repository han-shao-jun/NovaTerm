/**
 * @file M4ControllersTests.cpp
 * @brief M4 业务控制器回归测试（NTQ-401 / NTQ-402 / NTQ-405）：
 *   1. SerialTransferBridge：§2.1 “在设备上执行 rz”默认关闭，切换会话强制重置，
 *      仅 ZMODEM 发送且显式勾选时允许 startRemoteRz（接收/XMODEM/YMODEM 一律 false）；
 *   2. SystemMonitorController：1024 进制 M/G 格式化与远端 Linux 系统信息解析；
 *   3. SftpFileListModel：目录优先与按名称/大小升降序切换；
 *   4. SessionHistoryModel：按协议分组树、折叠切换与编辑回填更新；
 *   5. PromptService::requestConfirm：确认/拒绝与无 UI 宿主 fail-closed；
 *   6. 录制目录与 MCP 会话列表按不可变 ID 操作，模型重置/重排后仍作用于正确对象；
 *   7. SFTP 上传：busy 拒绝、符号链接/不安全名跳过、批内同名去重与一次覆盖确认。
 */

#include "session/RuntimeConfigCodec.h"
#include "session/TerminalSession.h"
#include "mcp/McpService.h"
#include "credential/CredentialStore.h"
#include "session/SftpSession.h"
#include "transport/SshTransport.h"
#include "session/SftpDirectoryListing.h"
#include "ui/controllers/PromptService.h"
#include "ui/controllers/SerialTransferBridge.h"
#include "ui/controllers/SftpPanelController.h"
#include "ui/controllers/SystemMonitorController.h"
#include "recording/HistoryService.h"
#include "ui/controllers/HistoryRecordingController.h"
#include "ui/controllers/McpAccessController.h"
#include "ui/models/SessionHistoryModel.h"

#include <QAbstractItemModelTester>
#include <QTemporaryDir>
#include <QTemporaryFile>
#include <QtTest>

using namespace NovaTerm::Ui;

class M4ControllersTests : public QObject
{
    Q_OBJECT

private slots:
    void directoryLinkIsNotARecursiveDeleteTarget()
    {
        SftpFileListModel model;
        SftpFileInfo link;
        link.name = QStringLiteral("shortcut");
        link.symbolicLink = true;
        link.linkTargetDirectory = true;
        model.setEntries({link});
        QVERIFY(!model.data(model.index(0, 0), SftpFileListModel::IsDirectoryRole).toBool());
        QVERIFY(!model.entryAt(0).value(QStringLiteral("isDirectory")).toBool());
        QVERIFY(model.data(model.index(0, 0), SftpFileListModel::CanEnterRole).toBool());
        QVERIFY(model.entryAt(0).value(QStringLiteral("canEnter")).toBool());
    }

    void importRefusesChangedIdentity()
    {
        QTemporaryDir dir;
        NovaTerm::Mcp::Service mcp(dir.filePath("state"), dir.filePath("runtime"),
                                   std::make_unique<MemoryCredentialStore>());
        HistoryRecordingController controller(nullptr, &mcp);
        QVERIFY(!controller.beginLogImport());
        QVERIFY(mcp.access().setEnabled(true));
        QVERIFY(controller.beginLogImport());
        QVERIFY(mcp.access().rotateToken());
        controller.importLocalLogUrl(QUrl::fromLocalFile(dir.filePath("sample.txt")));
        QCOMPARE(controller.shareStatus(), QStringLiteral("MCP access changed. Select the file again."));
    }

    void recordingRequiresLiveSession()
    {
        QTemporaryDir dir;
        NovaTerm::Recording::HistoryService service(dir.path());
        HistoryRecordingController controller(&service);
        TerminalSession session(RuntimeConfig{});
        controller.setActiveTarget(&session, {}, {});
        QTRY_VERIFY(service.ready());
        QVERIFY(!controller.canStart());
        controller.startForCurrentTerminal();
        QVERIFY(!controller.busy());
    }

    void pendingFileActionExpiresWithSession()
    {
        PromptService prompts;
        prompts.setUiPresenterAvailable(true);
        SftpPanelController panel(&prompts);
        SshConfig cfg;
        cfg.host = QStringLiteral("localhost");
        auto ssh = std::make_unique<SshTransport>(cfg);
        panel.setSessionContext(QStringLiteral("A"), ssh.get());
        auto* backend = panel.findChild<SftpSession*>();
        QVERIFY(backend);
        // 模拟 SFTP 就绪，不启动网络连接。
        emit backend->connected(QStringLiteral("/"));
        panel.removeEntry(QStringLiteral("/test"), false);
        QVERIFY(prompts.hasActivePrompt());
        panel.setSessionContext({}, nullptr);
        QVERIFY(!prompts.hasActivePrompt());

        panel.setSessionContext(QStringLiteral("A"), ssh.get());
        QTemporaryDir dir;
        QFile target(dir.filePath(QStringLiteral("test")));
        QVERIFY(target.open(QIODevice::WriteOnly));
        target.close();
        panel.downloadRemoteEntry(QStringLiteral("/test"), false, dir.path());
        QVERIFY(prompts.hasActivePrompt());
        ssh.reset();
        QVERIFY(!prompts.hasActivePrompt());
    }

    void recordingActionsFollowCaptureIdAcrossReset()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        NovaTerm::Recording::HistoryService service(dir.path());
        PromptService prompts;
        prompts.setUiPresenterAvailable(true);
        HistoryRecordingController controller(&service, nullptr, &prompts);
        auto* proxy = qobject_cast<QAbstractItemModel*>(controller.capturesModelObject());
        QVERIFY(proxy);
        QAbstractItemModelTester tester(proxy, QAbstractItemModelTester::FailureReportingMode::QtTest);
        QTRY_VERIFY(service.ready());

        const NovaTerm::Recording::RecordingIntent first{QUuid::createUuid(), 1};
        const NovaTerm::Recording::RecordingIntent second{QUuid::createUuid(), 1};
        QVERIFY(service.start(first));
        QTRY_COMPARE(service.captures().size(), size_t(1));
        QVERIFY(service.start(second));
        QTRY_COMPARE(service.captures().size(), size_t(2));
        service.stop(first);
        service.stop(second);
        QTRY_VERIFY(!service.captures().at(0).active && !service.captures().at(1).active);
        QTRY_COMPARE(proxy->rowCount(), 2);

        QString targetId;
        QString otherId;
        for (const auto& cap : service.captures()) {
            if (cap.sessionId == first.sessionId)
                targetId = cap.id.text();
            else
                otherId = cap.id.text();
        }
        QVERIFY(controller.hasCapture(targetId));

        // 删除必须先经危险确认；拒绝后不删除。
        controller.deleteCapture(targetId);
        QVERIFY(prompts.hasActivePrompt());
        QVERIFY(prompts.activeDanger());
        prompts.respond(prompts.activeRequestId(), false);
        QVERIFY(controller.hasCapture(targetId));

        // 确认期间新增录制导致模型重置与重排，确认后仍删除原 captureId。
        controller.deleteCapture(targetId);
        QVERIFY(prompts.hasActivePrompt());
        const NovaTerm::Recording::RecordingIntent third{QUuid::createUuid(), 1};
        QVERIFY(service.start(third));
        QTRY_COMPARE(proxy->rowCount(), 3);
        prompts.respond(prompts.activeRequestId(), true);
        QTRY_VERIFY(!controller.hasCapture(targetId));
        QVERIFY(controller.hasCapture(otherId));
        QCOMPARE(proxy->rowCount(), 2);

        // 已不存在的 id 一律忽略。
        controller.deleteCapture(targetId);
        QVERIFY(!prompts.hasActivePrompt());
        controller.stopCapture(targetId);
        controller.toggleKeepCapture(targetId);
        QCOMPARE(proxy->rowCount(), 2);
    }

    void mcpSessionRowsResolvedBySessionId()
    {
        McpSessionsListModel model;
        QAbstractItemModelTester tester(&model, QAbstractItemModelTester::FailureReportingMode::QtTest);
        SessionPermissionRow a;
        a.key.sessionId = QStringLiteral("session-a");
        SessionPermissionRow b;
        b.key.sessionId = QStringLiteral("session-b");
        b.terminalOwner = QStringLiteral("agent");
        model.setRows({a, b});
        QCOMPARE(model.rowForSession(QStringLiteral("session-b"))->terminalOwner, QStringLiteral("agent"));
        // 刷新后重排：按 ID 仍定位到同一会话，而旧行号 1 已指向其他会话。
        model.setRows({b, a});
        QCOMPARE(model.rowAt(1)->key.sessionId, QStringLiteral("session-a"));
        QCOMPARE(model.rowForSession(QStringLiteral("session-b"))->terminalOwner, QStringLiteral("agent"));
        model.setRows({a});
        QVERIFY(!model.rowForSession(QStringLiteral("session-b")));
        QVERIFY(!model.rowForSession(QString{}));

        McpAccessController controller(nullptr);
        QVERIFY(!controller.hasSession(QStringLiteral("session-a")));
        controller.takeOverSession(QStringLiteral("session-a"));
    }

    void sftpBatchDownloads()
    {
        PromptService prompts;
        prompts.setUiPresenterAvailable(true);
        SftpPanelController panel(&prompts);
        SshConfig cfg;
        cfg.host = QStringLiteral("localhost");
        SshTransport ssh(cfg);
        panel.setSessionContext(QStringLiteral("A"), &ssh);
        auto* backend = panel.findChild<SftpSession*>();
        QVERIFY(backend);
        SftpFileInfo a, b;
        a.name = QStringLiteral("a");
        a.path = QStringLiteral("/a");
        b.name = QStringLiteral("b");
        b.path = QStringLiteral("/b");
        emit backend->connected(QStringLiteral("/"));
        emit backend->directoryListed(QStringLiteral("/"), {a, b});
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QStringList paths{a.path, b.path};
        const auto url = QUrl::fromLocalFile(dir.path());
        QFile existing(dir.filePath(a.name));
        QVERIFY(existing.open(QIODevice::WriteOnly));
        existing.close();
        panel.downloadEntries(paths, url);
        QVERIFY(prompts.hasActivePrompt());
        prompts.respond(prompts.activeRequestId(), false);
        QVERIFY(!panel.transferActive());
        QVERIFY(existing.remove());
        panel.downloadEntries(paths, url);
        QVERIFY(panel.transferActive());
        emit backend->operationFinished(QStringLiteral("download"), a.path);
        QVERIFY(panel.transferActive());
        emit backend->operationFinished(QStringLiteral("download"), b.path);
        QVERIFY(!panel.transferActive());
        emit backend->directoryListed(QStringLiteral("/"), {a, b});
        panel.downloadEntries(paths, url);
        QFile late(dir.filePath(b.name));
        QVERIFY(late.open(QIODevice::WriteOnly));
        late.close();
        emit backend->operationFinished(QStringLiteral("download"), a.path);
        QVERIFY(!panel.transferActive());
        QVERIFY(panel.statusMessage().contains(b.name));
    }

    void sftpUploadGuards()
    {
        PromptService prompts;
        prompts.setUiPresenterAvailable(true);
        SftpPanelController panel(&prompts);
        SshConfig cfg;
        cfg.host = QStringLiteral("localhost");
        auto ssh = std::make_unique<SshTransport>(cfg);
        panel.setSessionContext(QStringLiteral("A"), ssh.get());
        auto* backend = panel.findChild<SftpSession*>();
        QVERIFY(backend);
        emit backend->connected(QStringLiteral("/"));

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QVERIFY(QDir(dir.path()).mkpath(QStringLiteral("a")));
        QVERIFY(QDir(dir.path()).mkpath(QStringLiteral("b")));
        const QString fileA = dir.filePath(QStringLiteral("a/test"));
        const QString fileB = dir.filePath(QStringLiteral("b/test"));
        const QString fresh = dir.filePath(QStringLiteral("a/fresh"));
        for (const QString& path : {fileA, fileB, fresh}) {
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("x");
        }

        // 目录列表仍在加载（busy）时拒绝上传。
        panel.uploadLocalPaths({fileA});
        QVERIFY(!prompts.hasActivePrompt());
        QCOMPARE(panel.statusMessage(), QStringLiteral("Another SFTP operation is in progress."));

        SftpFileInfo existing;
        existing.name = QStringLiteral("test");
        existing.path = QStringLiteral("/test");
        emit backend->directoryListed(QStringLiteral("/"), {existing});

#ifdef Q_OS_UNIX
        // 顶层符号链接被跳过；全部跳过时不发起确认也不上传。
        const QString link = dir.filePath(QStringLiteral("link"));
        QVERIFY(QFile::link(fileA, link));
        panel.uploadLocalPaths({link});
        QVERIFY(!prompts.hasActivePrompt());
        QCOMPARE(panel.statusMessage(), QStringLiteral("No local files or folders were available to upload."));
#endif

        // 两个同名本地文件只保留首个，与远端重名计为 1 项，仅一次覆盖确认。
        panel.uploadLocalPaths({fileA, fileB, fresh});
        QVERIFY(prompts.hasActivePrompt());
        QVERIFY(prompts.activeMessage().startsWith(QStringLiteral("1 remote item(s)")));
        prompts.respond(prompts.activeRequestId(), false);
        QVERIFY(!prompts.hasActivePrompt());
        QVERIFY(!panel.transferActive());

        // 同步模拟批次回调，避开模拟后端无连接产生的排队错误。
        emit backend->directoryListed(QStringLiteral("/"), {});
        panel.uploadLocalPaths({fileA, fresh});
        emit backend->operationFinished(QStringLiteral("upload"), QStringLiteral("/test"));
        QVERIFY(panel.busy());
        QVERIFY(panel.transferActive());
        emit backend->errorOccurred(QStringLiteral("second upload failed"));
        emit backend->directoryListed(QStringLiteral("/"), {});
        QVERIFY(!panel.busy());
        QVERIFY(!panel.transferActive());
        QVERIFY(panel.statusMessage().contains(QStringLiteral("second upload failed")));
    }

    void serialTransferTitleChangeKeepsForm()
    {
        SerialTransferBridge bridge;
        QTemporaryFile tempFile;
        QVERIFY(tempFile.open());
        bridge.setSessionContext(true, QStringLiteral("COM4"), nullptr);
        bridge.setSelectedFiles({tempFile.fileName()});
        bridge.setStartRemoteRz(true);
        QVERIFY(bridge.startRemoteRz());

        // 仅标题变化（同一会话身份）不得重置表单与 startRemoteRz。
        bridge.setSessionContext(true, QStringLiteral("COM4 renamed"), nullptr);
        QVERIFY(bridge.startRemoteRz());
        SerialTransferRequest req;
        QCOMPARE(bridge.buildCurrentRequest(&req), QString());
        QCOMPARE(req.files.size(), 1);

        // 切换会话类型视为切换会话，强制重置。
        bridge.setSessionContext(false, QString{}, nullptr);
        bridge.setSessionContext(true, QStringLiteral("COM4"), nullptr);
        QVERIFY(!bridge.startRemoteRz());
    }

    void sessionHistorySaveFailureRollsBackRelaxed()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString sub = dir.filePath(QStringLiteral("store"));
        QVERIFY(QDir().mkpath(sub));
        SessionHistoryModel model(QDir(sub).filePath(QStringLiteral("sessions.json")));
        TelnetConfig telnet;
        telnet.host = QStringLiteral("10.0.0.9");
        const QString id = model.recordSession(NovaTerm::RuntimeConfigCodec::fromTelnet(telnet));
        QVERIFY(!id.isEmpty());
        // 删除存储目录使保存失败。
        QVERIFY(QDir(sub).removeRecursively());
        QVERIFY(!model.setRelaxedPermissions(id, true));
        QCOMPARE(model.findById(id)->mcpRelaxedPermissions, false);
        QCOMPARE(model.data(model.index(1, 0), SessionHistoryModel::RelaxedPermissionsRole).toBool(), false);
    }

    void serialTransferStartRemoteRzDefaultsOffAndRespectsProtocol();
    void systemMonitorMemoryFormattingAndInfoParsing();
    void sftpFileListModelDirectoriesFirstAndSorting();
    void sessionHistoryGroupedTreeAndEditUpdate();
    void promptServiceConfirmFailClosed();
};

void M4ControllersTests::serialTransferStartRemoteRzDefaultsOffAndRespectsProtocol()
{
    SerialTransferBridge bridge;
    // 默认协议为 ZMODEM、方向为 Send、startRemoteRz 严格为 false。
    QCOMPARE(bridge.protocolIndex(), 4);
    QCOMPARE(bridge.isSend(), true);
    QCOMPARE(bridge.canStartRemoteRz(), true);
    QCOMPARE(bridge.startRemoteRz(), false);

    QTemporaryFile tempFile;
    QVERIFY(tempFile.open());
    tempFile.write("hello");
    tempFile.flush();
    bridge.setSelectedFiles({tempFile.fileName()});

    SerialTransferRequest req;
    QCOMPARE(bridge.buildCurrentRequest(&req), QString());
    QCOMPARE(req.protocol, SerialTransferProtocol::Zmodem);
    QCOMPARE(req.startRemoteRz, false);

    // 显式开启后仅 ZMODEM 发送为 true。
    bridge.setStartRemoteRz(true);
    QCOMPARE(bridge.startRemoteRz(), true);
    QCOMPARE(bridge.buildCurrentRequest(&req), QString());
    QCOMPARE(req.startRemoteRz, true);

    // 切到 YMODEM（索引 3）或 XMODEM（索引 0）自动关闭 startRemoteRz。
    bridge.setProtocolIndex(3);
    QCOMPARE(bridge.canStartRemoteRz(), false);
    QCOMPARE(bridge.startRemoteRz(), false);
    bridge.setStartRemoteRz(true);
    QCOMPARE(bridge.startRemoteRz(), false);
    QCOMPARE(bridge.buildCurrentRequest(&req), QString());
    QCOMPARE(req.startRemoteRz, false);

    // 切回 ZMODEM 后切换方向为 Receive，同样禁止 startRemoteRz。
    bridge.setProtocolIndex(4);
    bridge.setStartRemoteRz(true);
    QCOMPARE(bridge.startRemoteRz(), true);
    bridge.setIsSend(false);
    QCOMPARE(bridge.canStartRemoteRz(), false);
    QCOMPARE(bridge.startRemoteRz(), false);

    // 切换会话上下文时强制重置 startRemoteRz 为 false。
    bridge.setIsSend(true);
    bridge.setStartRemoteRz(true);
    QCOMPARE(bridge.startRemoteRz(), true);
    bridge.setSessionContext(true, QStringLiteral("COM4"), nullptr);
    QCOMPARE(bridge.startRemoteRz(), false);
}

void M4ControllersTests::systemMonitorMemoryFormattingAndInfoParsing()
{
    QCOMPARE(SystemMonitorController::formatMemoryDetail(0, 0), QStringLiteral("0/0M"));
    QCOMPARE(SystemMonitorController::formatMemoryDetail(512 * 1024, 768 * 1024),
             QStringLiteral("512/768M"));
    QCOMPARE(SystemMonitorController::formatMemoryDetail(512 * 1024, 1024 * 1024),
             QStringLiteral("512M/1.00G"));
    QCOMPARE(SystemMonitorController::formatMemoryDetail(2ULL * 1024 * 1024, 16ULL * 1024 * 1024),
             QStringLiteral("2.00/16.00G"));

    const QByteArray sample =
        "OV\tUbuntu 24.04\t6.8.0\tdevbox\t10.0.0.5\t0.15 0.10 0.05\tx86_64\t90061\tssh\n"
        "CPU\tIntel Core\t16\t3500.0\t16384 KB\tGenuineIntel\t7000\n"
        "MEM\t16777216\t4194304\t12582912\t25.0\t2097152\n"
        "SWAP\t2097152\t0\t2097152\t0.0\n"
        "FS\t/dev/nvme0n1p2\t104857600\t40%\t62914560\t/\n";
    const QVariantMap parsed = SystemMonitorController::parseSystemInformation(sample);
    const QVariantMap ov = parsed.value(QStringLiteral("overview")).toMap();
    QCOMPARE(ov.value(QStringLiteral("os")).toString(), QStringLiteral("Ubuntu 24.04"));
    QCOMPARE(ov.value(QStringLiteral("host")).toString(), QStringLiteral("devbox"));
    QCOMPARE(ov.value(QStringLiteral("uptime")).toString(), QStringLiteral("1 d 1 h 1 min"));

    const QVariantList mem = parsed.value(QStringLiteral("memory")).toList();
    QCOMPARE(mem.size(), 1);
    QCOMPARE(mem.first().toMap().value(QStringLiteral("total")).toString(), QStringLiteral("16.00G"));
    QCOMPARE(mem.first().toMap().value(QStringLiteral("used")).toString(), QStringLiteral("4.00G"));

    const QVariantList fs = parsed.value(QStringLiteral("fileSystems")).toList();
    QCOMPARE(fs.size(), 1);
    QCOMPARE(fs.first().toMap().value(QStringLiteral("mount")).toString(), QStringLiteral("/"));
    QCOMPARE(fs.first().toMap().value(QStringLiteral("size")).toString(), QStringLiteral("100.00G"));
}

void M4ControllersTests::sftpFileListModelDirectoriesFirstAndSorting()
{
    SftpFileListModel model;
    SftpFileInfo f1;
    f1.name = QStringLiteral("zeta.txt");
    f1.path = QStringLiteral("/zeta.txt");
    f1.size = 500;
    SftpFileInfo f2;
    f2.name = QStringLiteral("alpha.log");
    f2.path = QStringLiteral("/alpha.log");
    f2.size = 2048;
    SftpFileInfo d1;
    d1.name = QStringLiteral("src");
    d1.path = QStringLiteral("/src");
    d1.directory = true;

    model.setEntries({f1, f2, d1});
    QCOMPARE(model.rowCount(), 3);
    // 目录始终置顶。
    QCOMPARE(model.data(model.index(0, 0), SftpFileListModel::NameRole).toString(), QStringLiteral("src"));
    QCOMPARE(model.data(model.index(1, 0), SftpFileListModel::NameRole).toString(), QStringLiteral("alpha.log"));
    QCOMPARE(model.data(model.index(2, 0), SftpFileListModel::NameRole).toString(), QStringLiteral("zeta.txt"));

    // 切换按大小排序：目录依然置顶，文件按大小升序（500 < 2048）。
    model.toggleSort(1);
    QCOMPARE(model.data(model.index(0, 0), SftpFileListModel::NameRole).toString(), QStringLiteral("src"));
    QCOMPARE(model.data(model.index(1, 0), SftpFileListModel::NameRole).toString(), QStringLiteral("zeta.txt"));
    QCOMPARE(model.data(model.index(2, 0), SftpFileListModel::NameRole).toString(), QStringLiteral("alpha.log"));
}

void M4ControllersTests::sessionHistoryGroupedTreeAndEditUpdate()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    SessionHistoryModel model(dir.filePath(QStringLiteral("sessions.json")));
    QAbstractItemModelTester tester(&model, QAbstractItemModelTester::FailureReportingMode::QtTest);

    SshConfig ssh;
    ssh.host = QStringLiteral("10.1.2.3");
    ssh.port = 22;
    ssh.username = QStringLiteral("ops");
    ssh.label = QStringLiteral("AppServer");
    const QString sshId = model.recordSession(NovaTerm::RuntimeConfigCodec::fromSsh(ssh));

    TelnetConfig telnet;
    telnet.host = QStringLiteral("10.1.2.9");
    telnet.port = 23;
    telnet.label = QStringLiteral("SwitchA");
    model.recordSession(NovaTerm::RuntimeConfigCodec::fromTelnet(telnet));

    // 分组行：SSH 组头 + 1 叶 + Telnet 组头 + 1 叶 = 4 行。
    QCOMPARE(model.rowCount(), 4);
    QCOMPARE(model.data(model.index(0, 0), SessionHistoryModel::IsGroupRole).toBool(), true);
    QCOMPARE(model.data(model.index(0, 0), SessionHistoryModel::GroupCountRole).toInt(), 1);
    QCOMPARE(model.data(model.index(1, 0), SessionHistoryModel::SessionIdRole).toString(), sshId);
    QCOMPARE(model.data(model.index(1, 0), SessionHistoryModel::TitleRole).toString(), QStringLiteral("AppServer"));

    // 折叠 SSH 分组后隐藏该组叶节点（剩 3 行）。
    model.toggleGroup(static_cast<int>(TransportKind::Ssh));
    QCOMPARE(model.rowCount(), 3);
    QCOMPARE(model.data(model.index(0, 0), SessionHistoryModel::ExpandedRole).toBool(), false);
    model.toggleGroup(static_cast<int>(TransportKind::Ssh));
    QCOMPARE(model.rowCount(), 4);

    // 搜索时分组强制展开。
    model.toggleGroup(static_cast<int>(TransportKind::Ssh));
    model.setFilterText(QStringLiteral("appserver"));
    QCOMPARE(model.rowCount(), 2);
    QCOMPARE(model.data(model.index(1, 0), SessionHistoryModel::SessionIdRole).toString(), sshId);
    model.setFilterText(QString{});
    QCOMPARE(model.rowCount(), 3);
    model.toggleGroup(static_cast<int>(TransportKind::Ssh));

    // 编辑回填与更新持久化；标题缓存随更新刷新。
    const QVariantMap editData = model.sessionDataForEdit(sshId);
    QCOMPARE(editData.value(QStringLiteral("host")).toString(), QStringLiteral("10.1.2.3"));
    ssh.label = QStringLiteral("AppServerRenamed");
    ssh.port = 2222;
    QVERIFY(model.updateSession(sshId, NovaTerm::RuntimeConfigCodec::fromSsh(ssh)));
    const QVariantMap updated = model.sessionDataForEdit(sshId);
    QCOMPARE(updated.value(QStringLiteral("port")).toInt(), 2222);
    QCOMPARE(updated.value(QStringLiteral("label")).toString(), QStringLiteral("AppServerRenamed"));
    QCOMPARE(model.data(model.index(1, 0), SessionHistoryModel::TitleRole).toString(),
             QStringLiteral("AppServerRenamed"));
}

void M4ControllersTests::promptServiceConfirmFailClosed()
{
    PromptService service;
    service.setUiPresenterAvailable(false);
    bool called = false;
    bool result = true;
    service.requestConfirm(
        QStringLiteral("Delete"), QStringLiteral("Delete file?"),
        QStringLiteral("Delete"), QStringLiteral("Cancel"), true,
        [&called, &result](bool accepted) {
            called = true;
            result = accepted;
        });
    QVERIFY(called);
    QCOMPARE(result, false);

    service.setUiPresenterAvailable(true);
    called = false;
    const quint64 id = service.requestConfirm(
        QStringLiteral("Overwrite"), QStringLiteral("Overwrite file?"),
        QStringLiteral("Overwrite"), QStringLiteral("Cancel"), true,
        [&called, &result](bool accepted) {
            called = true;
            result = accepted;
        });
    QCOMPARE(service.hasActivePrompt(), true);
    QCOMPARE(service.activeAcceptLabel(), QStringLiteral("Overwrite"));
    QCOMPARE(service.activeDanger(), true);
    service.respond(id, true);
    QVERIFY(called);
    QCOMPARE(result, true);
    QCOMPARE(service.hasActivePrompt(), false);
}

QTEST_MAIN(M4ControllersTests)
#include "M4ControllersTests.moc"
