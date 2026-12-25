/**
 * @file DockDragTests.cpp
 * @brief 验证 QML 主窗口中 SFTP（SSH 文件传输）面板与系统资源监视面板的拖拽交互：
 *   1. 拖拽标题栏抓手可激活四边 DockDropOverlay 并将面板重新停靠至左/右/上/下；
 *   2. 两个面板停靠至同一边时可自动拆分布局（左右垂直堆叠、上下水平并排）；
 *   3. 拖拽 SplitView 分隔条可真实调整 Sessions 侧栏、SFTP 面板、系统资源面板宽/高；
 *   4. 折叠/展开按钮正常收窄为 40px（或 34px）并恢复用户拖拽后的宽/高，且点击按钮不误触发拖动。
 */

#include "credential/CredentialStore.h"
#include "husapp.h"
#include "profile/ProfileStore.h"
#include "session/RuntimeConfigCodec.h"
#include "session/SessionTypes.h"
#include "session/TerminalSession.h"
#include "session/SftpSession.h"
#include "session/SftpDirectoryListing.h"
#include "service/UiThemeStore.h"
#include "transport/SshTransport.h"
#include <QMimeData>
#include <QDragEnterEvent>
#include "core/terminal/TerminalCore.h"
#include "ui/controllers/AppController.h"
#include "ui/controllers/PromptService.h"
#include "ui/controllers/SftpPanelController.h"
#include "ui/controllers/SystemMonitorController.h"
#include "ui/controllers/TerminalPaneController.h"
#include "ui/controllers/WorkspaceController.h"
#include "ui/models/SessionHistoryModel.h"
#include "ui/terminal/TerminalItem.h"

#include <QDir>
#include <QFileInfo>
#include <QImage>
#include <QInputMethodEvent>
#include <QMouseEvent>
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QtQml/qqmlextensionplugin.h>
#include <QtTest>

Q_IMPORT_QML_PLUGIN(HuskarUI_ImplPlugin)
Q_IMPORT_QML_PLUGIN(HuskarUI_BasicPlugin)

using namespace NovaTerm::Ui;

class SshTransportTestAccess
{
public:
    static void connected(SshTransport& transport) { transport._state->connected = true; }
};

class SftpSessionSafetyTestAccess
{
public:
    static void enableQueue(SftpSession& session)
    {
        session._control->running = true;
        session._control->connected = true;
    }

    static void verifyPermissions(SftpSession& session, const QString& path, quint32 permissions)
    {
        auto& control = *session._control;
        control.running = false;
        control.connected = false;
        QCOMPARE(control.commands.size(), 1);
        const auto command = control.commands.dequeue();
        QCOMPARE(command.type, SftpSession::CommandType::ChangePermissions);
        QCOMPARE(command.source, path);
        QCOMPARE(command.permissions, permissions);
    }
};

namespace {

QPoint itemCenterInWindow(QQuickItem* item)
{
    const QPointF pt = item->mapToScene(QPointF(item->width() * 0.5, item->height() * 0.5));
    return QPoint(qRound(pt.x()), qRound(pt.y()));
}

void sendDragMove(QQuickWindow* window, const QPoint& from, const QPoint& to, int steps = 8)
{
    for (int i = 1; i <= steps; ++i) {
        const qreal t = static_cast<qreal>(i) / static_cast<qreal>(steps);
        const QPointF pos(from.x() + (to.x() - from.x()) * t,
                          from.y() + (to.y() - from.y()) * t);
        QMouseEvent moveEv(QEvent::MouseMove, pos, window->mapToGlobal(pos),
                           Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(window, &moveEv);
        QCoreApplication::processEvents();
    }
}

void dragWindowPoints(QQuickWindow* window,
                      const QPoint& from,
                      const QPoint& to,
                      const std::function<void()>& midDragCheck = {})
{
    QMouseEvent pressEv(QEvent::MouseButtonPress, QPointF(from), window->mapToGlobal(QPointF(from)),
                        Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(window, &pressEv);
    QCoreApplication::processEvents();

    sendDragMove(window, from, to, 10);

    if (midDragCheck)
        midDragCheck();

    QMouseEvent releaseEv(QEvent::MouseButtonRelease, QPointF(to), window->mapToGlobal(QPointF(to)),
                          Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QCoreApplication::sendEvent(window, &releaseEv);
    QCoreApplication::processEvents();
}

} // namespace

class DockDragTests : public QObject
{
    Q_OBJECT

private:
    std::unique_ptr<QQmlApplicationEngine> _engine;
    // ConfigManager 是进程级单例且只加载一次，AppController 相关用例必须共用同一配置路径。
    QTemporaryDir _configDir;

private slots:
    void initTestCase()
    {
        const auto reason = QStringLiteral("由应用提供");
        qmlRegisterUncreatableType<AppController>("NovaTerm.App", 1, 0, "AppController", reason);
        qmlRegisterUncreatableType<SessionHistoryModel>("NovaTerm.App", 1, 0, "SessionHistoryModel", reason);
        qmlRegisterUncreatableType<WorkspaceController>("NovaTerm.App", 1, 0, "WorkspaceController", reason);
        qmlRegisterUncreatableType<SftpPanelController>("NovaTerm.App", 1, 0, "SftpPanelController", reason);
        qmlRegisterUncreatableType<TerminalPaneController>("NovaTerm.App", 1, 0, "TerminalPaneController", reason);
        qmlRegisterType<TerminalItem>("NovaTerm.App", 1, 0, "TerminalItem");
        qmlRegisterSingletonType(QUrl::fromLocalFile(QStringLiteral(NOVATERM_TOKENS_PATH)), "NovaTerm.App", 1, 0, "Tokens");

        _engine = std::make_unique<QQmlApplicationEngine>();
        HusApp::initialize(_engine.get());
        _engine->addImportPath(QStringLiteral(HUSKARUI_IMPORT_PATH));
    }

    void cleanupTestCase()
    {
        _engine.reset();
    }

    void dragDockPanelsAndResizeSplitters()
    {
        QVERIFY(_configDir.isValid());
        QTemporaryDir tempDir;  // 会话历史等其余文件按用例隔离
        QVERIFY(tempDir.isValid());

        AppController appController;
        appController.initialize(_configDir.filePath(QStringLiteral("config.json")));
        // 配置单例跨用例保留上个用例拖拽后的停靠状态，这里恢复默认布局，使用例与顺序无关。
        appController.setSftpDockArea(QStringLiteral("left"));
        appController.setSystemMonitorDockArea(QStringLiteral("right"));
        appController.setSftpPanelCollapsed(false);
        appController.setSystemMonitorPanelCollapsed(false);
        appController.setConfirmExit(false);
        appController.setSftpPanelVisible(true);
        appController.setSystemMonitorPanelVisible(true);

        MemoryCredentialStore credentials;
        SessionHistoryModel historyModel(tempDir.filePath(QStringLiteral("sessions.json")));
        historyModel.setCredentialStore(&credentials);
        PromptService promptService;
        WorkspaceController workspace(&promptService, nullptr, {}, &historyModel);
        SftpPanelController sftpController(&promptService);
        SystemMonitorController monitorController;

        QQmlComponent component(_engine.get(), QUrl::fromLocalFile(QStringLiteral(NOVATERM_APPSHELL_PATH)));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));

        std::unique_ptr<QObject> rootObj(component.createWithInitialProperties({
            {QStringLiteral("initialDark"), true},
            {QStringLiteral("appController"), QVariant::fromValue<QObject*>(&appController)},
            {QStringLiteral("historyModel"), QVariant::fromValue<QObject*>(&historyModel)},
            {QStringLiteral("workspaceController"), QVariant::fromValue<QObject*>(&workspace)},
            {QStringLiteral("promptService"), QVariant::fromValue<QObject*>(&promptService)},
            {QStringLiteral("sftpController"), QVariant::fromValue<QObject*>(&sftpController)},
            {QStringLiteral("monitorController"), QVariant::fromValue<QObject*>(&monitorController)},
        }));
        QVERIFY2(rootObj, qPrintable(component.errorString()));

        auto* window = qobject_cast<QQuickWindow*>(rootObj.get());
        QVERIFY(window);
        window->resize(1280, 800);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window, 3000));
        QTest::qWait(120);

        auto* leftDockSlot = window->findChild<QQuickItem*>(QStringLiteral("leftDockSlot"));
        auto* rightDockSlot = window->findChild<QQuickItem*>(QStringLiteral("rightDockSlot"));
        auto* bottomDockSlot = window->findChild<QQuickItem*>(QStringLiteral("bottomDockSlot"));
        auto* topDockSlot = window->findChild<QQuickItem*>(QStringLiteral("topDockSlot"));
        auto* sessionsBtn = window->findChild<QQuickItem*>(QStringLiteral("titleBarSessionsButton"));
        auto* sessionsOverlay = window->findChild<QQuickItem*>(QStringLiteral("sessionsPanelOverlay"));
        auto* sessionSidebar = window->findChild<QQuickItem*>(QStringLiteral("sessionSidebar"));
        auto* sftpDragHandle = window->findChild<QQuickItem*>(QStringLiteral("sftpDragHandle"));
        auto* monitorDragHandle = window->findChild<QQuickItem*>(QStringLiteral("monitorDragHandle"));
        auto* sftpCollapseButton = window->findChild<QQuickItem*>(QStringLiteral("sftpCollapseButton"));
        auto* monitorCollapseButton = window->findChild<QQuickItem*>(QStringLiteral("monitorCollapseButton"));
        auto* dropOverlay = window->findChild<QQuickItem*>(QStringLiteral("dockDropOverlay"));

        QVERIFY(leftDockSlot);
        QVERIFY(rightDockSlot);
        QVERIFY(bottomDockSlot);
        QVERIFY(topDockSlot);
        QVERIFY(sessionsBtn);
        QVERIFY(sessionsOverlay);
        QVERIFY(sessionSidebar);
        QVERIFY(!sessionsOverlay->isVisible());
        QVERIFY(leftDockSlot->mapToScene(QPointF(0, 0)).x() <= 2.0);
        QVERIFY(sftpDragHandle);
        QVERIFY(monitorDragHandle);
        QVERIFY(sftpCollapseButton);
        QVERIFY(monitorCollapseButton);
        QVERIFY(dropOverlay);

        QTRY_VERIFY(leftDockSlot->isVisible());
        QTRY_VERIFY(rightDockSlot->isVisible());
        QVERIFY(!topDockSlot->isVisible());
        QVERIFY(!bottomDockSlot->isVisible());

        const QString evidenceDir = qEnvironmentVariable("NOVATERM_DOCK_EVIDENCE_DIR");
        const auto maybeCapture = [&](const QString& name) {
            if (evidenceDir.isEmpty())
                return;
            QDir().mkpath(evidenceDir);
            QTest::qWait(80);
            const QImage img = window->grabWindow();
            if (!img.isNull())
                img.save(evidenceDir + QLatin1Char('/') + name);
        };

        // ── 1. 拖拽分隔条调整 SFTP 面板和系统资源面板宽度 ──
        const qreal initialLeftW = leftDockSlot->width();
        const qreal initialRightW = rightDockSlot->width();
        QVERIFY(initialLeftW >= 220.0);
        QVERIFY(initialRightW >= 220.0);

        const QPointF leftRightEdge = leftDockSlot->mapToScene(
            QPointF(leftDockSlot->width() + 2.5, leftDockSlot->height() * 0.5));
        dragWindowPoints(window,
                         QPoint(qRound(leftRightEdge.x()), qRound(leftRightEdge.y())),
                         QPoint(qRound(leftRightEdge.x()) + 60, qRound(leftRightEdge.y())));
        QTRY_VERIFY2(leftDockSlot->width() >= initialLeftW + 45.0,
                     qPrintable(QStringLiteral("Expected leftDockSlot to grow from %1, got %2")
                                    .arg(initialLeftW).arg(leftDockSlot->width())));
        const qreal resizedLeftW = leftDockSlot->width();

        const QPointF rightLeftEdge = rightDockSlot->mapToScene(
            QPointF(-2.5, rightDockSlot->height() * 0.5));
        dragWindowPoints(window,
                         QPoint(qRound(rightLeftEdge.x()), qRound(rightLeftEdge.y())),
                         QPoint(qRound(rightLeftEdge.x()) - 55, qRound(rightLeftEdge.y())));
        QTRY_VERIFY2(rightDockSlot->width() >= initialRightW + 40.0,
                     qPrintable(QStringLiteral("Expected rightDockSlot to grow from %1, got %2")
                                    .arg(initialRightW).arg(rightDockSlot->width())));

        // ── 2. 折叠并展开 SFTP 面板，验证恢复到用户拖拽后的宽度 ──
        const QPoint collapsePt = itemCenterInWindow(sftpCollapseButton);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, collapsePt);
        QTRY_VERIFY(window->property("sftpDockCollapsed").toBool());
        QTRY_VERIFY(qAbs(leftDockSlot->width() - 40.0) <= 2.0);
        QVERIFY(!dropOverlay->isVisible());
        maybeCapture(QStringLiteral("dock_02_sftp_collapsed.png"));

        const QPoint expandPt = itemCenterInWindow(sftpCollapseButton);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, expandPt);
        QTRY_VERIFY(!window->property("sftpDockCollapsed").toBool());
        QTRY_VERIFY2(qAbs(leftDockSlot->width() - resizedLeftW) <= 6.0,
                     qPrintable(QStringLiteral("Expected restored width ~%1, got %2")
                                    .arg(resizedLeftW).arg(leftDockSlot->width())));

        // ── 3. 拖动 SFTP 面板标题栏到右侧停靠区（与系统资源面板垂直堆叠）──
        const QPoint sftpStart = itemCenterInWindow(sftpDragHandle);
        const QPoint rightDropPt(window->width() - 90, window->height() / 2);
        bool sawOverlayRight = false;
        dragWindowPoints(window, sftpStart, rightDropPt, [&]() {
            sawOverlayRight = dropOverlay->isVisible()
                && dropOverlay->property("activeArea").toString() == QStringLiteral("right");
            maybeCapture(QStringLiteral("dock_03_drag_overlay_right.png"));
        });
        QVERIFY2(sawOverlayRight, "DockDropOverlay did not activate right drop zone during SFTP drag");
        QVERIFY(!dropOverlay->isVisible());
        QCOMPARE(window->property("sftpDockArea").toString(), QStringLiteral("right"));
        QTRY_VERIFY(!leftDockSlot->isVisible());
        QTRY_VERIFY(rightDockSlot->isVisible());
        QTRY_VERIFY(itemCenterInWindow(sftpDragHandle).x() > window->width() / 2);
        QTRY_VERIFY(monitorDragHandle->width() > 40.0 && itemCenterInWindow(monitorDragHandle).y() > 200);
        QTest::qWait(50);
        maybeCapture(QStringLiteral("dock_04_sftp_and_monitor_right.png"));

        // ── 4. 拖动系统资源面板标题栏到底部停靠区，并拖动分隔条调整其高度 ──
        const QPoint monStart = itemCenterInWindow(monitorDragHandle);
        const QPoint bottomDropPt(window->width() / 2, window->height() - 60);
        bool sawOverlayBottom = false;
        dragWindowPoints(window, monStart, bottomDropPt, [&]() {
            sawOverlayBottom = dropOverlay->isVisible()
                && dropOverlay->property("activeArea").toString() == QStringLiteral("bottom");
        });
        QVERIFY2(sawOverlayBottom, "DockDropOverlay did not activate bottom drop zone during monitor drag");
        QVERIFY(!dropOverlay->isVisible());
        QCOMPARE(window->property("monitorDockArea").toString(), QStringLiteral("bottom"));
        QTRY_VERIFY(bottomDockSlot->isVisible());
        QTRY_VERIFY(itemCenterInWindow(monitorDragHandle).y() > window->height() / 2);
        QTRY_VERIFY(itemCenterInWindow(sftpDragHandle).y() < 120);
        maybeCapture(QStringLiteral("dock_05_monitor_bottom.png"));

        const qreal initialBottomH = bottomDockSlot->height();
        const QPointF bottomTopEdge = bottomDockSlot->mapToScene(
            QPointF(bottomDockSlot->width() * 0.5, -2.5));
        dragWindowPoints(window,
                         QPoint(qRound(bottomTopEdge.x()), qRound(bottomTopEdge.y())),
                         QPoint(qRound(bottomTopEdge.x()), qRound(bottomTopEdge.y()) - 60));
        QTRY_VERIFY2(bottomDockSlot->height() >= initialBottomH + 35.0,
                     qPrintable(QStringLiteral("Expected bottomDockSlot height to grow from %1, got %2")
                                    .arg(initialBottomH).arg(bottomDockSlot->height())));

        // ── 5. 拖动 SFTP 面板回左侧，拖动系统资源面板回右侧 ──
        const QPoint sftpFromRight = itemCenterInWindow(sftpDragHandle);
        const QPoint leftDropPt(80, window->height() / 2);
        dragWindowPoints(window, sftpFromRight, leftDropPt);
        QCOMPARE(window->property("sftpDockArea").toString(), QStringLiteral("left"));
        QTRY_VERIFY(leftDockSlot->isVisible());

        const QPoint monFromBottom = itemCenterInWindow(monitorDragHandle);
        dragWindowPoints(window, monFromBottom, rightDropPt);
        QCOMPARE(window->property("monitorDockArea").toString(), QStringLiteral("right"));
        QTRY_VERIFY(!bottomDockSlot->isVisible());
        QTRY_VERIFY(rightDockSlot->isVisible());

        window->close();
    }

    void terminalOverlayPlacement()
    {
        TerminalCore core{80, 24};
        QQuickWindow window;
        window.resize(780, 400);
        const auto url = QUrl::fromLocalFile(QStringLiteral(NOVATERM_APPSHELL_PATH))
                             .resolved(QUrl(QStringLiteral("workspace/TerminalPane.qml")));
        QQmlComponent component(_engine.get(), url);
        std::unique_ptr<QObject> root(component.create());
        auto* pane = qobject_cast<QQuickItem*>(root.get());
        QVERIFY2(pane, qPrintable(component.errorString()));
        pane->setParentItem(window.contentItem());
        pane->setSize(window.size());
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        auto* term = pane->findChild<TerminalItem*>(QStringLiteral("terminalViewport"));
        auto* overlay = pane->findChild<QQuickItem*>(QStringLiteral("imePreeditOverlay"));
        QVERIFY(term && overlay);
        term->setCore(&core);
        core.resize(term->gridColumns(), term->gridRows());
        term->forceActiveFocus();
        QTRY_VERIFY(term->hasActiveFocus());
        auto cursor = [term]() {
            QInputMethodQueryEvent query(Qt::ImCursorRectangle);
            QCoreApplication::sendEvent(term, &query);
            return query.value(Qt::ImCursorRectangle).toRectF();
        };
        const auto bottomLeft = [term, overlay]() {
            return overlay->mapToItem(term, QPointF(0, overlay->height()));
        };
        QVERIFY(core.writeInput("\x1b[4;16H").fullyAccepted());
        QVERIFY(core.waitForIdle());
        QVERIFY(cursor().x() > 0);
        QInputMethodEvent typing(QStringLiteral("yin'shu"), {});
        QCoreApplication::sendEvent(term, &typing);
        QTRY_VERIFY(overlay->isVisible());
        QTRY_COMPARE(bottomLeft(), cursor().bottomLeft());
        term->zoomIn();
        QTRY_COMPARE(bottomLeft(), cursor().bottomLeft());

        core.resize(term->gridColumns(), term->gridRows());
        QVERIFY(core.writeInput("\x1b[6;9999H").fullyAccepted());
        QVERIFY(core.waitForIdle());
        QTRY_COMPARE(bottomLeft().y(), cursor().bottom());
        QTRY_COMPARE(bottomLeft().x() + overlay->width(), term->width());
        QInputMethodEvent cancel;
        QCoreApplication::sendEvent(term, &cancel);
        QVERIFY(!overlay->isVisible());

        // 同一链接出现在首尾两行，移到末行时提示不能盖住链接。
        auto* hint = pane->findChild<QQuickItem*>(QStringLiteral("linkHintBar"));
        QVERIFY(hint);
        const QByteArray link = "\x1b]8;;https://example.org/\x1b\\label\x1b]8;;\x1b\\";
        QVERIFY(core.writeInput("\x1b[H" + link + "\x1b[999;1H" + link).fullyAccepted());
        QVERIFY(core.waitForIdle());
        const QPointF top(2, 2);
        const QPointF bottom(2, cursor().center().y());
        QHoverEvent first(QEvent::HoverMove, top, top, QPointF(), Qt::ControlModifier);
        QCoreApplication::sendEvent(term, &first);
        QVERIFY(hint->isVisible());
        QVERIFY(hint->y() > pane->height() / 2);
        QHoverEvent last(QEvent::HoverMove, bottom, bottom, top, Qt::ControlModifier);
        QCoreApplication::sendEvent(term, &last);
        QVERIFY(hint->isVisible());
        QVERIFY(hint->y() < pane->height() / 2);
    }

    void clickingActiveTabRestoresTerminalFocus()
    {
        PromptService prompts;
        WorkspaceController workspace(&prompts);
        const QString paneId = workspace.createLocalShellTab({}, {}, false);
        QQmlComponent component(_engine.get(), QUrl::fromLocalFile(QStringLiteral(NOVATERM_APPSHELL_PATH)));
        std::unique_ptr<QObject> root(component.createWithInitialProperties({
            {QStringLiteral("workspaceController"), QVariant::fromValue<QObject*>(&workspace)},
        }));
        auto* window = qobject_cast<QQuickWindow*>(root.get());
        QVERIFY2(window, qPrintable(component.errorString()));
        QVERIFY(QTest::qWaitForWindowExposed(window));
        auto* sessionsBtn = window->findChild<QQuickItem*>(QStringLiteral("titleBarSessionsButton"));
        auto* sessionsOverlay = window->findChild<QQuickItem*>(QStringLiteral("sessionsPanelOverlay"));
        auto* search = window->findChild<QQuickItem*>(QStringLiteral("sidebarSearchInput"));
        auto* tabs = window->findChild<QQuickItem*>(QStringLiteral("workspaceTabBar"));
        auto* terminal = window->findChild<TerminalItem*>(QStringLiteral("terminalViewport"));
        QVERIFY(sessionsBtn && sessionsOverlay && search && tabs && terminal);
        auto* tab = tabs->property("currentItem").value<QQuickItem*>();
        QVERIFY(tab);

        // 先通过标题栏右侧图标打开历史会话面板，再点击当前标签应收起浮层并将焦点还给终端。
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, itemCenterInWindow(sessionsBtn));
        QTRY_VERIFY(sessionsOverlay->isVisible());
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, itemCenterInWindow(search));
        QTest::keyClick(window, Qt::Key_L);
        QCOMPARE(search->property("text").toString(), QStringLiteral("l"));
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, itemCenterInWindow(tab));
        QTRY_VERIFY(!sessionsOverlay->isVisible());
        QCOMPARE(workspace.activePaneId(), paneId);
        QVERIFY(terminal->hasActiveFocus());

        // 查找栏仍可见，但焦点已转入会话侧栏。点击当前标签仍应聚焦终端。
        auto* inlineSearch = window->findChild<QQuickItem*>(QStringLiteral("terminalSearchInput"));
        QVERIFY(inlineSearch);
        QTest::keyClick(window, Qt::Key_F, Qt::ControlModifier);
        QTRY_VERIFY(inlineSearch->hasActiveFocus());
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, itemCenterInWindow(sessionsBtn));
        QTRY_VERIFY(search->hasActiveFocus());
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, itemCenterInWindow(tab));
        QTRY_VERIFY(!sessionsOverlay->isVisible());
        QVERIFY(inlineSearch->isVisible());
        QVERIFY(terminal->hasActiveFocus());

#ifdef Q_OS_LINUX
        // 验证补齐 WindowMaximizeButtonHint 后，标题栏空白区双击可在普通/最大化之间切换。
        QVERIFY(window->flags().testFlag(Qt::WindowMaximizeButtonHint));
        const QPoint blankTitlePt(window->width() / 2, 18);
        QTest::mouseDClick(window, Qt::LeftButton, Qt::NoModifier, blankTitlePt);
        QTRY_COMPARE(window->visibility(), QWindow::Maximized);
        QTest::mouseDClick(window, Qt::LeftButton, Qt::NoModifier, QPoint(window->width() / 2, 18));
        QTRY_COMPARE(window->visibility(), QWindow::Windowed);
#endif
    }

    void menuCloseRespectsFocus()
    {
        PromptService prompts;
        WorkspaceController workspace(&prompts);
        QVERIFY(!workspace.createLocalShellTab({}, {}, false).isEmpty());
        QQmlComponent component(_engine.get(), QUrl::fromLocalFile(QStringLiteral(NOVATERM_APPSHELL_PATH)));
        std::unique_ptr<QObject> root(component.createWithInitialProperties({
            {QStringLiteral("workspaceController"), QVariant::fromValue<QObject*>(&workspace)},
        }));
        auto* window = qobject_cast<QQuickWindow*>(root.get());
        QVERIFY2(window, qPrintable(component.errorString()));
        QVERIFY(QTest::qWaitForWindowExposed(window));
        auto* add = window->findChild<QQuickItem*>(QStringLiteral("titleBarNewSessionButton"));
        auto* menu = window->findChild<QObject*>(QStringLiteral("newSessionDropdownMenu"));
        auto* path = window->findChild<QQuickItem*>(QStringLiteral("sftpPathInput"));
        auto* terminal = window->findChild<TerminalItem*>(QStringLiteral("terminalViewport"));
        QVERIFY(add && menu && path && terminal);
        // 仅模拟 SFTP 已连接时的输入框可用状态，无需访问远端。
        path->setVisible(true);
        path->setEnabled(true);
        QTRY_VERIFY(path->isVisible() && path->isEnabled());
        QSignalSpy closed(menu, SIGNAL(closed()));
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, itemCenterInWindow(add));
        QTRY_VERIFY(menu->property("opened").toBool());
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, itemCenterInWindow(path));
        QTRY_COMPARE(closed.count(), 1);
        QCoreApplication::processEvents(); // 等待关闭回调中的 Qt.callLater
        QVERIFY(path->hasActiveFocus());

        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, itemCenterInWindow(add));
        QTRY_VERIFY(menu->property("opened").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_COMPARE(closed.count(), 2);
        QTRY_VERIFY(terminal->hasActiveFocus());

        // 右键菜单按 Esc 回到终端；选择查找时则必须保留新打开的输入框焦点。
        auto* context = window->findChild<QObject*>(QStringLiteral("terminalContextMenu"));
        auto* search = window->findChild<QQuickItem*>(QStringLiteral("terminalSearchInput"));
        QVERIFY(context && search);
        QSignalSpy dismissed(context, SIGNAL(closed()));
        QTest::mouseClick(window, Qt::RightButton, Qt::NoModifier, itemCenterInWindow(terminal));
        QTRY_VERIFY(context->property("opened").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_COMPARE(dismissed.count(), 1);
        QTRY_VERIFY(terminal->hasActiveFocus());

        QTest::mouseClick(window, Qt::RightButton, Qt::NoModifier, itemCenterInWindow(terminal));
        QTRY_VERIFY(context->property("opened").toBool());
        QVERIFY(QMetaObject::invokeMethod(context, "clickMenu", Q_ARG(int, 0),
            Q_ARG(QString, QStringLiteral("find")), Q_ARG(QVariant, QVariantList{}),
            Q_ARG(QVariant, QVariantMap{})));
        QVERIFY(QMetaObject::invokeMethod(context, "close"));
        QTRY_COMPARE(dismissed.count(), 2);
        QCoreApplication::processEvents();
        QVERIFY(search->hasActiveFocus());
    }

    void uiAuditRegressions()
    {
        QVERIFY(_configDir.isValid());
        QTemporaryDir tempDir;  // 会话历史等其余文件按用例隔离
        QVERIFY(tempDir.isValid());

        AppController appController;
        appController.initialize(_configDir.filePath(QStringLiteral("config.json")));
        // 配置单例跨用例保留上个用例拖拽后的停靠状态，这里恢复默认布局，使用例与顺序无关。
        appController.setSftpDockArea(QStringLiteral("left"));
        appController.setSystemMonitorDockArea(QStringLiteral("right"));
        appController.setSftpPanelCollapsed(false);
        appController.setSystemMonitorPanelCollapsed(false);
        appController.setUiTheme(QStringLiteral("dark"));
        appController.setLanguage(QStringLiteral("en"));
        appController.setConfirmExit(false);
        appController.setSftpPanelVisible(true);
        appController.setSystemMonitorPanelVisible(true);

        MemoryCredentialStore credentials;
        SessionHistoryModel historyModel(tempDir.filePath(QStringLiteral("sessions.json")));
        historyModel.setCredentialStore(&credentials);
        PromptService promptService;
        WorkspaceController workspace(&promptService, nullptr, {}, &historyModel);
        SftpPanelController sftpController(&promptService);
        SystemMonitorController monitorController;

        const auto retranslateConn = QObject::connect(
            &appController, &AppController::languageChanged,
            _engine.get(), [this, &historyModel, &sftpController, &monitorController]() {
                _engine->retranslate();
                historyModel.retranslate();
                sftpController.retranslate();
                monitorController.retranslate();
            });

        QQmlComponent component(_engine.get(), QUrl::fromLocalFile(QStringLiteral(NOVATERM_APPSHELL_PATH)));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));

        std::unique_ptr<QObject> rootObj(component.createWithInitialProperties({
            {QStringLiteral("initialDark"), true},
            {QStringLiteral("appController"), QVariant::fromValue<QObject*>(&appController)},
            {QStringLiteral("historyModel"), QVariant::fromValue<QObject*>(&historyModel)},
            {QStringLiteral("workspaceController"), QVariant::fromValue<QObject*>(&workspace)},
            {QStringLiteral("promptService"), QVariant::fromValue<QObject*>(&promptService)},
            {QStringLiteral("sftpController"), QVariant::fromValue<QObject*>(&sftpController)},
            {QStringLiteral("monitorController"), QVariant::fromValue<QObject*>(&monitorController)},
        }));
        QVERIFY2(rootObj, qPrintable(component.errorString()));

        auto* window = qobject_cast<QQuickWindow*>(rootObj.get());
        QVERIFY(window);
        // 1. 最小窗口尺寸 800x520：移除左侧常驻会话栏后双停靠面板全开不发生水平溢出
        window->resize(800, 520);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window, 3000));
        QTest::qWait(100);

        auto* leftDockSlot = window->findChild<QQuickItem*>(QStringLiteral("leftDockSlot"));
        auto* rightDockSlot = window->findChild<QQuickItem*>(QStringLiteral("rightDockSlot"));
        auto* sftpCollapseButton = window->findChild<QQuickItem*>(QStringLiteral("sftpCollapseButton"));
        auto* sessionsBtn = window->findChild<QQuickItem*>(QStringLiteral("titleBarSessionsButton"));
        auto* sessionsOverlay = window->findChild<QQuickItem*>(QStringLiteral("sessionsPanelOverlay"));
        QVERIFY(leftDockSlot && rightDockSlot && sftpCollapseButton && sessionsBtn && sessionsOverlay);
        QVERIFY(!sessionsOverlay->isVisible());
        const QPointF rightBottomRight = rightDockSlot->mapToScene(
            QPointF(rightDockSlot->width(), rightDockSlot->height()));
        QVERIFY2(rightBottomRight.x() <= window->width() + 2.0,
                 qPrintable(QStringLiteral("Right dock overflowed minimum window width: %1 > %2")
                                .arg(rightBottomRight.x()).arg(window->width())));

        // 2. 窄折叠态下，展开按钮必须在 40px 竖条中水平居中
        window->setProperty("sftpDockCollapsed", true);
        QTRY_VERIFY(qAbs(leftDockSlot->width() - 40.0) <= 2.0);
        const qreal slotCenterX = leftDockSlot->mapToScene(QPointF(leftDockSlot->width() * 0.5, 0)).x();
        const qreal btnCenterX = sftpCollapseButton->mapToScene(QPointF(sftpCollapseButton->width() * 0.5, 0)).x();
        QVERIFY2(qAbs(slotCenterX - btnCenterX) <= 2.5,
                 qPrintable(QStringLiteral("Collapsed expand button not centered: slot=%1 btn=%2")
                                .arg(slotCenterX).arg(btnCenterX)));

        // 2b. 双面板同边堆叠且仅折叠其中一个时，该面板标题抓手仍应可见（不退化成空白窄条）
        auto* sftpDragHandle = window->findChild<QQuickItem*>(QStringLiteral("sftpDragHandle"));
        QVERIFY(sftpDragHandle);
        window->setProperty("sftpDockArea", QStringLiteral("right"));
        QTRY_VERIFY(rightDockSlot->width() >= 200.0);
        QTRY_VERIFY2(sftpDragHandle->isVisible(),
                     "Single collapsed panel in wide stacked dock must keep title/drag handle visible");
        window->setProperty("sftpDockArea", QStringLiteral("left"));
        window->setProperty("sftpDockCollapsed", false);
        QTRY_VERIFY(leftDockSlot->width() >= 200.0);

        // 2c. 标题栏右侧图标打开历史会话浮层，不改变主工作区宽度，按 Esc 可收起
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, itemCenterInWindow(sessionsBtn));
        QTRY_VERIFY(sessionsOverlay->isVisible());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!sessionsOverlay->isVisible());

        // 3. 弹窗位于 32px 标题栏下方（不遮挡/裁剪），且常规弹窗互斥
        auto* settingsDlg = window->findChild<QQuickItem*>(QStringLiteral("settingsDialog"));
        auto* aboutDlg = window->findChild<QQuickItem*>(QStringLiteral("aboutDialog"));
        auto* exitDlg = window->findChild<QQuickItem*>(QStringLiteral("exitConfirmDialog"));
        auto* settingsBtn = window->findChild<QQuickItem*>(QStringLiteral("titleBarSettingsButton"));
        QVERIFY(settingsDlg && aboutDlg && exitDlg && settingsBtn);

        QVERIFY(QMetaObject::invokeMethod(window, "openSettingsModal"));
        QTRY_VERIFY(settingsDlg->property("open").toBool());
        QVERIFY2(settingsDlg->mapToScene(QPointF(0, 0)).y() >= 31.0,
                 "Settings modal overlay should start below 32px caption bar");

        auto* copySwitch = settingsDlg->findChild<QQuickItem*>(QStringLiteral("settingsCopyOnDoubleClickSwitch"));
        auto* viewport = window->findChild<TerminalItem*>(QStringLiteral("terminalViewport"));
        QVERIFY(copySwitch && viewport);
        appController.setCopyOnDoubleClick(false);
        QVERIFY(!copySwitch->property("checked").toBool());
        QVERIFY(!viewport->property("copyOnDoubleClick").toBool());
        appController.setCopyOnDoubleClick(true);
        QVERIFY(copySwitch->property("checked").toBool());
        QVERIFY(viewport->property("copyOnDoubleClick").toBool());

        // 4. SettingsDialog 切换语言后：真实中英文译文生效、C++ 控制器文案同步刷新、Theme Mode 下拉框仍保持 Dark(index=1)
        auto* themeSelect = settingsDlg->findChild<QQuickItem*>(QStringLiteral("settingsThemeSelect"));
        auto* fontSizeSpin = settingsDlg->findChild<QQuickItem*>(QStringLiteral("settingsFontSizeSpin"));
        auto* applyBtn = settingsDlg->findChild<QQuickItem*>(QStringLiteral("applyTerminalAppearanceButton"));
        QVERIFY(themeSelect && fontSizeSpin && applyBtn);
        QCOMPARE(themeSelect->property("currentIndex").toInt(), 1);
        QCOMPARE(fontSizeSpin->property("max").toInt(), 96);
        QCOMPARE(applyBtn->property("text").toString(), QStringLiteral("Save & Apply"));
        const QString schemeBefore = appController.terminalSchemeName();
        appController.setLanguage(QStringLiteral("zh_CN"));
        QCoreApplication::processEvents();
        QCOMPARE(themeSelect->property("currentIndex").toInt(), 1);
        QCOMPARE(appController.terminalSchemeName(), schemeBefore);
        QCOMPARE(applyBtn->property("text").toString(), QStringLiteral("保存并应用"));
        QCOMPARE(sftpController.statusMessage(), QStringLiteral("请选择 SSH 会话以浏览文件。"));
        QCOMPARE(monitorController.statusMessage(), QStringLiteral("请选择 SSH 会话以监视系统资源。"));
        appController.setLanguage(QStringLiteral("en"));
        QCoreApplication::processEvents();
        QCOMPARE(themeSelect->property("currentIndex").toInt(), 1);
        QCOMPARE(applyBtn->property("text").toString(), QStringLiteral("Save & Apply"));
        QCOMPARE(sftpController.statusMessage(), QStringLiteral("Select an SSH session to browse files."));

        // 打开 AboutDialog 时自动关闭 SettingsDialog（互斥）
        QVERIFY(QMetaObject::invokeMethod(window, "openRegularModal",
                                          Q_ARG(QVariant, QVariant::fromValue<QObject*>(aboutDlg))));
        QTRY_VERIFY(!settingsDlg->property("open").toBool());
        QTRY_VERIFY(aboutDlg->property("open").toBool());

        // 5. 阻塞提示弹窗（ExitConfirmDialog）打开时，标题栏按钮禁用，且按 Esc 逐层关闭无歧义
        exitDlg->setProperty("open", true);
        QTRY_VERIFY(exitDlg->property("open").toBool());
        QVERIFY(window->property("blockingPromptOpen").toBool());
        QVERIFY(!settingsBtn->isEnabled());

        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!exitDlg->property("open").toBool());
        QVERIFY(aboutDlg->property("open").toBool());

        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!aboutDlg->property("open").toBool());
        QVERIFY(settingsBtn->isEnabled());

        // 6. SessionChoice 编辑自定义波特率后，再打开新建会话不得残留旧自定义选项
        auto* connDlg = window->findChild<QQuickItem*>(QStringLiteral("connectionDialog"));
        QVERIFY(connDlg);
        SerialConfig customSerial;
        customSerial.portName = QStringLiteral("ttyCustom0");
        customSerial.baudRate = 500000;
        const QString serialId = historyModel.recordSession(
            NovaTerm::RuntimeConfigCodec::fromSerial(customSerial));
        const QVariant editData = historyModel.sessionDataForEdit(serialId);
        QVERIFY(QMetaObject::invokeMethod(window, "openConnectionEdit", Q_ARG(QVariant, editData)));
        QTRY_VERIFY(connDlg->property("open").toBool());
        QCOMPARE(connDlg->property("protocolIndex").toInt(), 2);

        auto* baudChoice = window->findChild<QQuickItem*>(QStringLiteral("serialBaudChoice"));
        QVERIFY(baudChoice);
        QCOMPARE(baudChoice->property("selectedValue").toInt(), 500000);
        QVERIFY(!baudChoice->property("customOption").isNull());

        QVERIFY(QMetaObject::invokeMethod(window, "openConnectionNew", Q_ARG(QVariant, 2)));
        QTRY_VERIFY(connDlg->property("open").toBool());
        QTRY_VERIFY(baudChoice->property("customOption").isNull());
        QCOMPARE(baudChoice->property("selectedValue").toInt(), 115200);
        QCOMPARE(baudChoice->property("model").toList().size(),
                 baudChoice->property("presetModel").toList().size());
        // 关闭并确认无异常
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!connDlg->property("open").toBool());

        // 两个缺少凭据的 SSH 会话依序提示，取消第一个也不能丢失第二个。
        SshConfig ssh;
        ssh.host = QStringLiteral("one.invalid");
        ssh.username = QStringLiteral("alice");
        const auto first = historyModel.recordSession(NovaTerm::RuntimeConfigCodec::fromSsh(ssh));
        ssh.host = QStringLiteral("two.invalid");
        const auto second = historyModel.recordSession(NovaTerm::RuntimeConfigCodec::fromSsh(ssh));
        auto* sidebar = window->findChild<QQuickItem*>(QStringLiteral("sessionSidebar"));
        QVERIFY(sidebar);
        const QVariant ids = QStringList{first, second};
        QVERIFY(QMetaObject::invokeMethod(sidebar, "openSessionsRequested", Q_ARG(QVariant, ids)));
        QCOMPARE(connDlg->property("editingSessionId").toString(), first);
        auto* host = connDlg->findChild<QQuickItem*>(QStringLiteral("sshHostInput"));
        QVERIFY(host && !host->isEnabled());
        connDlg->setProperty("open", false);
        QTRY_COMPARE(connDlg->property("editingSessionId").toString(), second);
        QVERIFY(connDlg->property("open").toBool());
        connDlg->setProperty("open", false);
        QObject::disconnect(retranslateConn);
        window->close();
    }

    void qmlShortcutsMatchLegacyBehavior()
    {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        SessionHistoryModel historyModel(tempDir.filePath(QStringLiteral("sessions.json")));
        PromptService prompts;
        WorkspaceController workspace(&prompts, nullptr, {}, &historyModel);
        SftpPanelController sftpController(&prompts);
        const QString paneId = workspace.createLocalShellTab({}, {}, false);
        QVERIFY(!paneId.isEmpty());
        auto* pane = workspace.activePane();
        QVERIFY(pane && pane->core());

        // 测试输入由本用例提供，避免真实 Shell 的启动输出重绘或清除已注入的文本。
        QTRY_COMPARE(pane->sessionState(), SessionState::Running);
        pane->detachTransport();
        QTRY_COMPARE(pane->sessionState(), SessionState::Closed);

        const QString savedId = historyModel.recordSession(
            NovaTerm::RuntimeConfigCodec::fromLocalShell(0, {}, tempDir.path(), {}));
        QVERIFY(!savedId.isEmpty());

        QQmlComponent component(_engine.get(), QUrl::fromLocalFile(QStringLiteral(NOVATERM_APPSHELL_PATH)));
        std::unique_ptr<QObject> root(component.createWithInitialProperties({
            {QStringLiteral("historyModel"), QVariant::fromValue<QObject*>(&historyModel)},
            {QStringLiteral("workspaceController"), QVariant::fromValue<QObject*>(&workspace)},
            {QStringLiteral("sftpController"), QVariant::fromValue<QObject*>(&sftpController)},
            {QStringLiteral("promptService"), QVariant::fromValue<QObject*>(&prompts)},
        }));
        auto* window = qobject_cast<QQuickWindow*>(root.get());
        QVERIFY2(window, qPrintable(component.errorString()));
        QVERIFY(QTest::qWaitForWindowExposed(window));

        auto* terminal = window->findChild<TerminalItem*>(QStringLiteral("terminalViewport"));
        auto* searchBar = window->findChild<QQuickItem*>(QStringLiteral("terminalInlineSearchBar"));
        auto* searchInput = window->findChild<QQuickItem*>(QStringLiteral("terminalSearchInput"));
        auto* sidebar = window->findChild<QQuickItem*>(QStringLiteral("sessionSidebar"));
        auto* sidebarList = window->findChild<QQuickItem*>(QStringLiteral("sidebarSessionList"));
        auto* sftpPane = window->findChild<QQuickItem*>(QStringLiteral("sftpPane"));
        auto* sftpList = window->findChild<QQuickItem*>(QStringLiteral("sftpFileList"));
        QVERIFY(terminal && searchBar && searchInput && sidebar && sidebarList && sftpPane && sftpList);
        auto* upload = sftpPane->findChild<QObject*>(QStringLiteral("sftpUploadMenu"));
        auto* drop = sftpPane->findChild<QQuickItem*>(QStringLiteral("sftpUploadDropArea"));
        QVERIFY(upload && drop);
        QCOMPARE(upload->property("initModel").toList().size(), 2);
        QVERIFY(!drop->isEnabled());

        // 先完成视口换绑和初始尺寸同步，避免启动时的重排改变测试输入。
        QTRY_COMPARE(pane->core()->screenSize(), std::make_pair(terminal->gridColumns(), terminal->gridRows()));
        QByteArray input;
        for (int i = 0; i < 80; ++i)
            input += (i == 10 || i == 30 || i == 50) ? "needle\r\n" : "other\r\n";
        QVERIFY(pane->core()->writeInput(input).fullyAccepted());
        QVERIFY(pane->core()->waitForIdle());

        // 1. 终端内 Ctrl+F 打开搜索栏，Ctrl+Shift+F 不再打开搜索栏；右键菜单文案含快捷键提示。
        terminal->forceActiveFocus();
        QTRY_VERIFY(terminal->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_F, Qt::ControlModifier | Qt::ShiftModifier);
        QVERIFY(!searchBar->isVisible());
        QTest::keyClick(window, Qt::Key_F, Qt::ControlModifier);
        QTRY_VERIFY(searchBar->isVisible());
        QTRY_VERIFY(searchInput->hasActiveFocus());

        auto* contextMenu = window->findChild<QObject*>(QStringLiteral("terminalContextMenu"));
        QVERIFY(contextMenu);
        const QVariantList menuItems = contextMenu->property("initModel").toList();
        QStringList keys;
        for (const auto& item : menuItems)
            keys << item.toMap().value(QStringLiteral("key")).toString();
        QVERIFY(keys.contains(QStringLiteral("scrollTop")));
        QVERIFY(keys.contains(QStringLiteral("scrollBottom")));
        QString actualFindLabel;
        for (const QVariant& item : menuItems) {
            const auto map = item.toMap();
            if (map.value(QStringLiteral("key")).toString() == QStringLiteral("find"))
                actualFindLabel = map.value(QStringLiteral("label")).toString();
        }
        QCOMPARE(actualFindLabel, QStringLiteral("Find (Ctrl+F)"));

        // 2. 搜索框内 Enter / Shift+Enter（含小键盘）/ F3 / Shift+F3 导航，Ctrl+Shift+Return 不误触发。
        searchInput->setProperty("text", QStringLiteral("needle"));
        QTRY_COMPARE(terminal->searchMatchCount(), 3);
        QCOMPARE(terminal->searchCurrentIndex(), 0);
        QTest::keyClick(window, Qt::Key_Return);
        QCOMPARE(terminal->searchCurrentIndex(), 1);
        QTest::keyClick(window, Qt::Key_Return, Qt::ShiftModifier);
        QCOMPARE(terminal->searchCurrentIndex(), 0);
        QTest::keyClick(window, Qt::Key_Enter, Qt::KeypadModifier);
        QCOMPARE(terminal->searchCurrentIndex(), 1);
        QTest::keyClick(window, Qt::Key_Enter, Qt::ShiftModifier | Qt::KeypadModifier);
        QCOMPARE(terminal->searchCurrentIndex(), 0);
        QTest::keyClick(window, Qt::Key_Return, Qt::ControlModifier | Qt::ShiftModifier);
        QCOMPARE(terminal->searchCurrentIndex(), 0);
        QTest::keyClick(window, Qt::Key_F3, Qt::ShiftModifier);
        QCOMPARE(terminal->searchCurrentIndex(), 2);

        // 3. 焦点回到终端后，搜索栏打开期间 F3 仍导航搜索结果且不发送给终端。
        QSignalSpy outputSpy(pane->core(), &TerminalCore::outputData);
        terminal->forceActiveFocus();
        QTRY_VERIFY(terminal->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_F3);
        QCOMPARE(terminal->searchCurrentIndex(), 0);
        QVERIFY(pane->core()->waitForIdle());
        QCoreApplication::processEvents();
        QCOMPARE(outputSpy.count(), 0);

        // 4. 搜索框内 Esc 关闭搜索栏并恢复终端焦点；关闭后 F3 恢复透传；再按 Ctrl+F 立即重搜。
        searchInput->forceActiveFocus();
        QTRY_VERIFY(searchInput->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!searchBar->isVisible());
        QTRY_VERIFY(terminal->hasActiveFocus());
        QCOMPARE(terminal->searchMatchCount(), 0);
        QTest::keyClick(window, Qt::Key_F3);
        QTRY_VERIFY(outputSpy.count() > 0);
        QTest::keyClick(window, Qt::Key_F, Qt::ControlModifier);
        QTRY_VERIFY(searchBar->isVisible());
        QTRY_COMPARE(terminal->searchMatchCount(), 3);
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!searchBar->isVisible());

        // 5. 打开标题栏历史会话浮层后，验证搜索框 Down 进入列表、Shift 连选、Ctrl+A 全选、
        //    左右键折叠/展开、Return/Delete 批量操作与忽略 autoRepeat。
        const QString savedId2 = historyModel.recordSession(
            NovaTerm::RuntimeConfigCodec::fromLocalShell(1, {}, QStringLiteral("Second Local"), tempDir.path()));
        SerialConfig serialCfg;
        serialCfg.portName = QStringLiteral("/dev/ttyUSB0");
        serialCfg.baudRate = 115200;
        serialCfg.label = QStringLiteral("Board UART");
        const QString savedId3 = historyModel.recordSession(
            NovaTerm::RuntimeConfigCodec::fromSerial(serialCfg));
        QVERIFY(!savedId2.isEmpty() && !savedId3.isEmpty());
        const QStringList visibleIds = historyModel.visibleSessionIds();
        QCOMPARE(visibleIds.size(), 3);

        auto* sessionsBtn = window->findChild<QQuickItem*>(QStringLiteral("titleBarSessionsButton"));
        auto* sessionsOverlay = window->findChild<QQuickItem*>(QStringLiteral("sessionsPanelOverlay"));
        auto* sidebarSearch = window->findChild<QQuickItem*>(QStringLiteral("sidebarSearchInput"));
        QVERIFY(sessionsBtn && sessionsOverlay && sidebarSearch);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, itemCenterInWindow(sessionsBtn));
        QTRY_VERIFY(sessionsOverlay->isVisible());
        QTRY_VERIFY(sidebarSearch->hasActiveFocus());

        // 搜索框按 Down 进入会话列表并选中第一条可见会话。
        QTest::keyClick(window, Qt::Key_Down);
        QTRY_VERIFY(sidebarList->hasActiveFocus());
        QCOMPARE(sidebar->property("selectedSessionIds").toStringList(), QStringList{visibleIds.at(0)});

        // Shift+Down 连续选择（含跨分组）与 Shift+Up 收缩选区。
        QTest::keyClick(window, Qt::Key_Down, Qt::ShiftModifier);
        QCOMPARE(sidebar->property("selectedSessionIds").toStringList(),
                 (QStringList{visibleIds.at(0), visibleIds.at(1)}));
        QTest::keyClick(window, Qt::Key_Down, Qt::ShiftModifier);
        QCOMPARE(sidebar->property("selectedSessionIds").toStringList(), visibleIds);
        QTest::keyClick(window, Qt::Key_Up, Qt::ShiftModifier);
        QCOMPARE(sidebar->property("selectedSessionIds").toStringList(),
                 (QStringList{visibleIds.at(0), visibleIds.at(1)}));

        // Ctrl+A 全选全部可见会话，再 Delete 发出批量删除确认。
        QSignalSpy openBatchSpy(sidebar, SIGNAL(openSessionsRequested(QVariant)));
        QSignalSpy deleteBatchSpy(sidebar, SIGNAL(deleteSessionsRequested(QVariant)));
        QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
        QCOMPARE(sidebar->property("selectedSessionIds").toStringList(), visibleIds);

        QKeyEvent repeatDelete(QEvent::KeyPress, Qt::Key_Delete, Qt::NoModifier, QString(), /*autorep=*/true);
        QCoreApplication::sendEvent(window, &repeatDelete);
        QCOMPARE(deleteBatchSpy.count(), 0);
        QTest::keyClick(window, Qt::Key_Delete);
        QCOMPARE(deleteBatchSpy.count(), 1);
        QCOMPARE(deleteBatchSpy.at(0).at(0).toStringList(), visibleIds);
        QVERIFY(prompts.hasActivePrompt());
        QVERIFY(prompts.activeMessage().contains(QStringLiteral("3")));
        prompts.respond(prompts.activeRequestId(), false);

        // 重新打开浮层，验证 Home/End + Shift+Down 连选后 Return 批量打开，且忽略 autoRepeat。
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, itemCenterInWindow(sessionsBtn));
        QTRY_VERIFY(sessionsOverlay->isVisible());
        sidebarList->forceActiveFocus();
        QTRY_VERIFY(sidebarList->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Home);
        QTest::keyClick(window, Qt::Key_Down);
        QTest::keyClick(window, Qt::Key_Down, Qt::ShiftModifier);
        const QStringList firstTwo{visibleIds.at(0), visibleIds.at(1)};
        QCOMPARE(sidebar->property("selectedSessionIds").toStringList(), firstTwo);
        QKeyEvent repeatReturn(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier, QString(), /*autorep=*/true);
        QCoreApplication::sendEvent(window, &repeatReturn);
        QCOMPARE(openBatchSpy.count(), 0);
        const int panesBefore = workspace.rowCount();
        QTest::keyClick(window, Qt::Key_Return);
        QCOMPARE(openBatchSpy.count(), 1);
        QCOMPARE(openBatchSpy.at(0).at(0).toStringList(), firstTwo);
        QCOMPARE(workspace.rowCount(), panesBefore + 2);
        QTRY_VERIFY(!sessionsOverlay->isVisible());

        // Left 跳回所属组头并折叠，Right 展开；折叠后选中会话清空不误删隐藏项。
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, itemCenterInWindow(sessionsBtn));
        QTRY_VERIFY(sessionsOverlay->isVisible());
        sidebarList->forceActiveFocus();
        QTRY_VERIFY(sidebarList->hasActiveFocus());
        sidebar->setProperty("selectedSessionId", visibleIds.at(0));
        QTest::keyClick(window, Qt::Key_Left);
        QTRY_VERIFY(sidebar->property("selectedSessionIds").toStringList().isEmpty());
        QTest::keyClick(window, Qt::Key_Left);
        QTRY_COMPARE(historyModel.visibleSessionIds().size(), 1);
        QTest::keyClick(window, Qt::Key_Right);
        QTRY_COMPARE(historyModel.visibleSessionIds().size(), 3);
        sidebar->setProperty("selectedSessionId", visibleIds.at(0));
        historyModel.toggleGroup(static_cast<int>(TransportKind::LocalShell));
        QTRY_VERIFY(sidebar->property("selectedSessionId").toString().isEmpty());
        QTest::keyClick(window, Qt::Key_Delete);
        QCOMPARE(deleteBatchSpy.count(), 1);
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!sessionsOverlay->isVisible());

        // 6. SftpPane 文件列表焦点下 Delete 仅在非行内编辑且无修饰键时被消费。
        sftpPane->setProperty("selectedPath", QStringLiteral("/tmp/demo.txt"));
        sftpPane->setProperty("selectedIsDir", false);
        sftpPane->setProperty("inlinePromptMode", QStringLiteral("rename"));
        sftpList->forceActiveFocus();
        QTRY_VERIFY(sftpList->hasActiveFocus());
        QKeyEvent deleteWhileEditing(QEvent::KeyPress, Qt::Key_Delete, Qt::NoModifier);
        deleteWhileEditing.setAccepted(false);
        QCoreApplication::sendEvent(sftpList, &deleteWhileEditing);
        QVERIFY(!deleteWhileEditing.isAccepted());

        sftpPane->setProperty("inlinePromptMode", QString());
        QKeyEvent shiftDelete(QEvent::KeyPress, Qt::Key_Delete, Qt::ShiftModifier);
        shiftDelete.setAccepted(false);
        QCoreApplication::sendEvent(sftpList, &shiftDelete);
        QVERIFY(!shiftDelete.isAccepted());

        QKeyEvent plainDelete(QEvent::KeyPress, Qt::Key_Delete, Qt::NoModifier);
        plainDelete.setAccepted(false);
        QCoreApplication::sendEvent(sftpList, &plainDelete);
        QVERIFY(plainDelete.isAccepted());

        // 7. 新建会话弹窗：Esc 映射到取消，Enter/Return（含小键盘）映射到确认；
        //    焦点在 Cancel 按钮上时 Return 触发取消而非提交。
        auto* connDlg = window->findChild<QQuickItem*>(QStringLiteral("connectionDialog"));
        auto* connCancelBtn = window->findChild<QQuickItem*>(QStringLiteral("connectionCancelButton"));
        auto* connError = window->findChild<QQuickItem*>(QStringLiteral("connectionValidationError"));
        QVERIFY(connDlg && connCancelBtn && connError);

        // Esc 取消
        QVERIFY(!connCancelBtn->isEnabled());
        QVERIFY(QMetaObject::invokeMethod(window, "openConnectionNew", Q_ARG(QVariant, 0)));
        QTRY_VERIFY(connDlg->property("open").toBool());
        QVERIFY(connCancelBtn->isEnabled());
        const int beforeCancel = workspace.rowCount();
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!connDlg->property("open").toBool());
        QVERIFY(!connCancelBtn->isEnabled());
        QCOMPARE(workspace.rowCount(), beforeCancel);
        QTRY_VERIFY(terminal->hasActiveFocus());

        // 焦点在 Cancel 按钮时 Enter 取消
        QVERIFY(QMetaObject::invokeMethod(window, "openConnectionNew", Q_ARG(QVariant, 0)));
        QTRY_VERIFY(connDlg->property("open").toBool());
        connCancelBtn->forceActiveFocus();
        QTRY_VERIFY(connCancelBtn->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(!connDlg->property("open").toBool());
        QCOMPARE(workspace.rowCount(), beforeCancel);

        // SSH 表单空主机按 Enter 触发确认校验并保持打开，再按 Esc 关闭
        QVERIFY(QMetaObject::invokeMethod(window, "openConnectionNew", Q_ARG(QVariant, 1)));
        QTRY_VERIFY(connDlg->property("open").toBool());
        QTest::keyClick(window, Qt::Key_Enter, Qt::KeypadModifier);
        QTRY_VERIFY(!connError->property("text").toString().isEmpty());
        QVERIFY(connDlg->property("open").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!connDlg->property("open").toBool());

        // Local Shell 表单打开后直接按 Return 确认创建会话并关闭弹窗
        QVERIFY(QMetaObject::invokeMethod(window, "openConnectionNew", Q_ARG(QVariant, 0)));
        QTRY_VERIFY(connDlg->property("open").toBool());
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(!connDlg->property("open").toBool());
        QCOMPARE(workspace.rowCount(), beforeCancel + 1);

        // 8. HostKeyConfirmation：危险/变更密钥确认时 Enter fail-closed 拒绝；普通确认时 Enter 接受。
        auto* hostKeyDlg = window->findChild<QQuickItem*>(QStringLiteral("hostKeyConfirmationOverlay"));
        auto* promptRejectBtn = window->findChild<QQuickItem*>(QStringLiteral("promptRejectButton"));
        auto* promptAcceptBtn = window->findChild<QQuickItem*>(QStringLiteral("promptAcceptButton"));
        QVERIFY(hostKeyDlg && promptRejectBtn && promptAcceptBtn);
        bool dangerAccepted = true;
        prompts.requestConfirm(
            QStringLiteral("Danger"), QStringLiteral("Proceed?"),
            QStringLiteral("Yes"), QStringLiteral("No"), /*danger=*/true,
            [&](bool ok) { dangerAccepted = ok; });
        QTRY_VERIFY(hostKeyDlg->isVisible());
        QTRY_VERIFY(promptRejectBtn->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(!hostKeyDlg->isVisible());
        QCOMPARE(dangerAccepted, false);

        bool normalAccepted = false;
        prompts.requestConfirm(
            QStringLiteral("Confirm"), QStringLiteral("Proceed?"),
            QStringLiteral("Yes"), QStringLiteral("No"), /*danger=*/false,
            [&](bool ok) { normalAccepted = ok; });
        QTRY_VERIFY(hostKeyDlg->isVisible());
        QTRY_VERIFY(promptAcceptBtn->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(!hostKeyDlg->isVisible());
        QCOMPARE(normalAccepted, true);

        // 9. Esc 分层关闭：SettingsDialog 下拉框展开时先关下拉框再关弹窗；右键菜单打开时先关菜单。
        auto* settingsDlg = window->findChild<QQuickItem*>(QStringLiteral("settingsDialog"));
        auto* langSelect = window->findChild<QQuickItem*>(QStringLiteral("settingsLanguageSelect"));
        QVERIFY(settingsDlg && langSelect);
        QVERIFY(QMetaObject::invokeMethod(window, "openSettingsModal"));
        QTRY_VERIFY(settingsDlg->property("open").toBool());
        settingsDlg->setProperty("activeCategory", QStringLiteral("general"));
        auto* langPopup = langSelect->property("popup").value<QObject*>();
        QVERIFY(langPopup);
        QVERIFY(QMetaObject::invokeMethod(langPopup, "open"));
        QTRY_VERIFY(langPopup->property("opened").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!langPopup->property("opened").toBool());
        QVERIFY(settingsDlg->property("open").toBool());
        QTRY_VERIFY(!langPopup->property("visible").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!settingsDlg->property("open").toBool());

        QVERIFY(QMetaObject::invokeMethod(contextMenu, "open"));
        QTRY_VERIFY(contextMenu->property("opened").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!contextMenu->property("opened").toBool());

        // 10. SftpPane 键盘操作：未连接 SFTP 时 F2 / Ctrl+Shift+N 不误弹。
        sftpPane->setProperty("selectedPath", QStringLiteral("/tmp/demo.txt"));
        sftpPane->setProperty("selectedName", QStringLiteral("demo.txt"));
        sftpPane->setProperty("selectedIsDir", false);
        sftpList->forceActiveFocus();
        QTRY_VERIFY(sftpList->hasActiveFocus());
        QKeyEvent f2Event(QEvent::KeyPress, Qt::Key_F2, Qt::NoModifier);
        f2Event.setAccepted(false);
        QCoreApplication::sendEvent(sftpList, &f2Event);
        QCOMPARE(sftpPane->property("inlinePromptMode").toString(), QString());
        QKeyEvent mkdirEvent(QEvent::KeyPress, Qt::Key_N, Qt::ControlModifier | Qt::ShiftModifier);
        mkdirEvent.setAccepted(false);
        QCoreApplication::sendEvent(sftpList, &mkdirEvent);
        QCOMPARE(sftpPane->property("inlinePromptMode").toString(), QString());

        // 11. ExitConfirmDialog（置于末尾，避免 confirmExit 调用 root.close() 后影响后续窗口级 Shortcut）：
        //     Cancel 聚焦时 Return 取消，Esc 取消，默认焦点时 Return 确认退出。
        auto* exitDlg = window->findChild<QQuickItem*>(QStringLiteral("exitConfirmDialog"));
        auto* exitCancelBtn = window->findChild<QQuickItem*>(QStringLiteral("exitCancelButton"));
        QVERIFY(exitDlg && exitCancelBtn);
        QSignalSpy exitSpy(exitDlg, SIGNAL(exitConfirmed(bool)));
        exitDlg->setProperty("open", true);
        QTRY_VERIFY(exitDlg->property("open").toBool());
        exitCancelBtn->forceActiveFocus();
        QTRY_VERIFY(exitCancelBtn->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(!exitDlg->property("open").toBool());
        QCOMPARE(exitSpy.count(), 0);

        exitDlg->setProperty("open", true);
        QTRY_VERIFY(exitDlg->property("open").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!exitDlg->property("open").toBool());
        QCOMPARE(exitSpy.count(), 0);

        exitDlg->setProperty("open", true);
        QTRY_VERIFY(exitDlg->property("open").toBool());
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(!exitDlg->property("open").toBool());
        QCOMPARE(exitSpy.count(), 1);

        window->close();
    }

    void sftpPermissionsDialog()
    {
        PromptService prompts;
        prompts.setUiPresenterAvailable(true);
        SshConfig config;
        config.host = QStringLiteral("localhost");
        SshTransport ssh(config);
        SftpPanelController panel(&prompts);
        panel.setSessionContext(QStringLiteral("test"), &ssh);
        QQmlComponent component(_engine.get(), QUrl::fromLocalFile(QStringLiteral(NOVATERM_APPSHELL_PATH)));
        std::unique_ptr<QObject> root(component.createWithInitialProperties({
            {QStringLiteral("sftpController"), QVariant::fromValue<QObject*>(&panel)}
        }));
        auto* window = qobject_cast<QQuickWindow*>(root.get());
        QVERIFY2(window, qPrintable(component.errorString()));
        QVERIFY(QTest::qWaitForWindowExposed(window));
        auto* backend = panel.findChild<SftpSession*>();
        auto* pane = window->findChild<QQuickItem*>(QStringLiteral("sftpPane"));
        auto* menu = window->findChild<QObject*>(QStringLiteral("sftpContextMenu"));
        QVERIFY(backend && pane && menu);
        SftpFileInfo entry;
        entry.name = QStringLiteral("demo.txt");
        entry.path = QStringLiteral("/demo.txt");
        entry.permissions = 0104644;
        SshTransportTestAccess::connected(ssh);
        emit backend->connected(QStringLiteral("/"));
        emit backend->directoryListed(QStringLiteral("/"), {entry});
        auto* list = window->findChild<QQuickItem*>(QStringLiteral("sftpFileList"));
        QVERIFY(list);
        QTRY_COMPARE(list->property("count").toInt(), 1);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, list->mapToScene(QPointF(20, 13)).toPoint());
        QCOMPARE(pane->property("selectedPath").toString(), entry.path);
        const auto openDialog = [menu] {
            return QMetaObject::invokeMethod(menu, "clickMenu", Q_ARG(int, 0), Q_ARG(QString, QStringLiteral("chmod")),
                                             Q_ARG(QVariant, QVariantList{}), Q_ARG(QVariant, QVariantMap{}));
        };
        QVERIFY(openDialog());
        QVERIFY(pane->property("inlinePromptMode").toString().isEmpty());
        auto* octal = window->findChild<QQuickItem*>(QStringLiteral("sftpPermissionsOctal"));
        auto* confirm = window->findChild<QQuickItem*>(QStringLiteral("sftpPermissionsConfirm"));
        QVERIFY(octal && confirm);
        QTRY_VERIFY(octal->hasActiveFocus());
        auto* exitDialog = window->findChild<QQuickItem*>(QStringLiteral("exitConfirmDialog"));
        QVERIFY(exitDialog);
        exitDialog->setProperty("open", true);
        QTRY_VERIFY(!octal->hasActiveFocus());
        QVERIFY(!octal->isEnabled());
        QVERIFY(!confirm->isEnabled());
        QTest::keyClick(window, Qt::Key_O, Qt::AltModifier);
        QVERIFY(!octal->hasActiveFocus());
        exitDialog->setProperty("open", false);
        QTest::keyClick(window, Qt::Key_O, Qt::AltModifier);
        QTRY_VERIFY(octal->hasActiveFocus());
        QCOMPARE(octal->property("text").toString(), QStringLiteral("4644"));
        QVERIFY(window->property("anyModalOpen").toBool());
        // Repeater 的委托在可视树中，不一定是 QObject 子对象。
        const auto findExecute = [](auto&& self, QQuickItem* item) -> QQuickItem* {
            if (item->objectName() == QStringLiteral("sftpPermissionBit64"))
                return item;
            for (auto* child : item->childItems()) {
                if (auto* match = self(self, child))
                    return match;
            }
            return nullptr;
        };
        auto* execute = findExecute(findExecute, window->contentItem());
        QVERIFY(execute);
        QVERIFY(!execute->property("checked").toBool());
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, itemCenterInWindow(execute));
        QCOMPARE(octal->property("text").toString(), QStringLiteral("4744"));
        octal->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
        QTest::keyClick(window, Qt::Key_6);
        QVERIFY(!confirm->isEnabled());
        QTest::keyClick(window, Qt::Key_5);
        QTest::keyClick(window, Qt::Key_5);
        QVERIFY(confirm->isEnabled());
        QVERIFY(!execute->property("checked").toBool());
        SftpSessionSafetyTestAccess::enableQueue(*backend);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, itemCenterInWindow(confirm));
        SftpSessionSafetyTestAccess::verifyPermissions(*backend, entry.path, 0655);
        QVERIFY(!window->property("anyModalOpen").toBool());
        emit backend->directoryListed(QStringLiteral("/"), {entry});
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, list->mapToScene(QPointF(20, 13)).toPoint());
        QVERIFY(openDialog());
        QVERIFY(window->property("anyModalOpen").toBool());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!window->property("anyModalOpen").toBool());
        QVERIFY(!panel.busy());
        QVERIFY(openDialog());
        QVERIFY(window->property("anyModalOpen").toBool());
        window->setProperty("sftpController", QVariant::fromValue<SftpPanelController*>(nullptr));
        QTRY_VERIFY(!window->property("anyModalOpen").toBool());
        QVERIFY(pane->property("selectedPath").toString().isEmpty());
        window->setProperty("sftpController", QVariant::fromValue(&panel));
        QTRY_COMPARE(list->property("count").toInt(), 1);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, list->mapToScene(QPointF(20, 13)).toPoint());
        QVERIFY(openDialog());
        QVERIFY(window->property("anyModalOpen").toBool());
        panel.setSessionContext({}, nullptr);
        QTRY_VERIFY(!window->property("anyModalOpen").toBool());
    }

    void sftpFolderDropUsesOverwriteConfirmation()
    {
        PromptService prompts;
        prompts.setUiPresenterAvailable(true);
        SshConfig config;
        config.host = QStringLiteral("localhost");
        SshTransport ssh(config);
        SftpPanelController panel(&prompts);
        panel.setSessionContext(QStringLiteral("test"), &ssh);
        QQmlComponent component(_engine.get(), QUrl::fromLocalFile(QStringLiteral(NOVATERM_APPSHELL_PATH)));
        std::unique_ptr<QObject> root(component.createWithInitialProperties({
            {QStringLiteral("sftpController"), QVariant::fromValue<QObject*>(&panel)}
        }));
        auto* window = qobject_cast<QQuickWindow*>(root.get());
        QVERIFY2(window, qPrintable(component.errorString()));
        QVERIFY(QTest::qWaitForWindowExposed(window));
        auto* area = window->findChild<QQuickItem*>(QStringLiteral("sftpUploadDropArea"));
        auto* backend = panel.findChild<SftpSession*>();
        QVERIFY(area && backend);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        SftpFileInfo entry;
        entry.name = QFileInfo(dir.path()).fileName();
        entry.path = QStringLiteral("/") + entry.name;
        SshTransportTestAccess::connected(ssh);
        emit backend->connected(QStringLiteral("/"));
        emit backend->directoryListed(QStringLiteral("/"), {entry});
        QVERIFY(area->isEnabled() && area->isVisible());
        const auto pos = itemCenterInWindow(area);
        QMimeData data;
        data.setUrls({QUrl::fromLocalFile(dir.path())});
        QDragEnterEvent enter(pos, Qt::CopyAction, &data, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(window, &enter);
        QVERIFY(enter.isAccepted());
        QDropEvent drop(pos, Qt::CopyAction, &data, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(window, &drop);
        QVERIFY(drop.isAccepted());
        QVERIFY(prompts.hasActivePrompt());
        prompts.respond(prompts.activeRequestId(), false);
        QVERIFY(!panel.transferActive());

        auto* pane = window->findChild<QQuickItem*>(QStringLiteral("sftpPane"));
        auto* list = window->findChild<QQuickItem*>(QStringLiteral("sftpFileList"));
        QVERIFY(pane && list);
        SftpFileInfo b, c;
        b.name = QStringLiteral("b");
        b.path = QStringLiteral("/b");
        b.modifiedSeconds = 1700000000;
        c.name = QStringLiteral("c");
        c.path = QStringLiteral("/c");
        emit backend->directoryListed(QStringLiteral("/"), {entry, b, c});
        QTRY_COMPARE(list->property("count").toInt(), 3);
        QTRY_VERIFY(list->property("contentHeight").toReal() > 70);
        const auto rowCenter = [list](int row) {
            return list->mapToScene(QPointF(20, 13 + row * 27)).toPoint();
        };
        QTRY_VERIFY(list->height() > 80);
        // 列表只应存在单个共享修改时间提示，不随文件行数量增长。
        QCOMPARE(list->findChildren<QObject*>(QStringLiteral("sftpRowModifiedTip")).size(), 1);
        // 不支持按住左键拖动连选，跨行拖动不应产生多选。
        dragWindowPoints(window, rowCenter(2), rowCenter(0));
        QCOMPARE(pane->property("selectionCount").toInt(), 0);
        auto* model = panel.fileModel();
        const int modifiedRole = model->roleNames().key("modifiedSeconds", -1);
        QVERIFY(modifiedRole >= Qt::UserRole);
        QCOMPARE(model->data(model->index(model->rowForPath(b.path), 0), modifiedRole).toLongLong(), b.modifiedSeconds);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, rowCenter(0));
        QCOMPARE(pane->property("selectionCount").toInt(), 1);
        QTest::mouseClick(window, Qt::LeftButton, Qt::ControlModifier, rowCenter(1));
        QCOMPARE(pane->property("selectionCount").toInt(), 2);
        QTest::mouseClick(window, Qt::LeftButton, Qt::ControlModifier, rowCenter(1));
        QCOMPARE(pane->property("selectionCount").toInt(), 1);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, rowCenter(0));
        QTest::mouseClick(window, Qt::LeftButton, Qt::ShiftModifier, rowCenter(2));
        QCOMPARE(pane->property("selectionCount").toInt(), 3);
        QTest::keyClick(window, Qt::Key_Home);
        QCOMPARE(pane->property("selectionCount").toInt(), 1);
        QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
        QCOMPARE(pane->property("selectionCount").toInt(), 3);
        QTest::keyClick(window, Qt::Key_Delete);
        QVERIFY(!prompts.hasActivePrompt());
        emit backend->directoryListed(QStringLiteral("/new"), {});
        QCOMPARE(pane->property("selectionCount").toInt(), 0);
    }

    void paneZoomAndSearchAreIndependent()
    {
        PromptService prompts;
        WorkspaceController workspace(&prompts);
        const auto first = workspace.createLocalShellTab(QStringLiteral("A"), {}, false);
        QQmlComponent component(_engine.get(), QUrl::fromLocalFile(QStringLiteral(NOVATERM_APPSHELL_PATH)));
        std::unique_ptr<QObject> root(component.createWithInitialProperties({
            {QStringLiteral("workspaceController"), QVariant::fromValue<QObject*>(&workspace)}
        }));
        auto* window = qobject_cast<QQuickWindow*>(root.get());
        QVERIFY2(window, qPrintable(component.errorString()));
        QVERIFY(QTest::qWaitForWindowExposed(window));
        auto* item = window->findChild<TerminalItem*>(QStringLiteral("terminalViewport"));
        auto* bar = window->findChild<QQuickItem*>(QStringLiteral("terminalInlineSearchBar"));
        auto* input = window->findChild<QQuickItem*>(QStringLiteral("terminalSearchInput"));
        QVERIFY(item && bar && input);
        const auto columns = item->gridColumns();
        item->zoomIn();
        item->zoomIn();
        const auto zoomed = item->gridColumns();
        QVERIFY(zoomed < columns);
        item->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_F, Qt::ControlModifier);
        QTRY_VERIFY(bar->isVisible());
        auto* pane = workspace.activePane();
        QTRY_COMPARE(pane->sessionState(), SessionState::Running);
        pane->detachTransport();
        QTRY_COMPARE(pane->sessionState(), SessionState::Closed);
        QVERIFY(pane->core()->writeInput("\r\nuniqueQuery uniqueQuery\r\n").fullyAccepted());
        QVERIFY(pane->core()->waitForIdle());
        input->setProperty("text", QStringLiteral("uniqueQuery"));
        QTRY_COMPARE(item->searchMatchCount(), 2);
        QTRY_COMPARE(item->searchCurrentIndex(), 0);
        item->findNext();
        QCOMPARE(item->searchCurrentIndex(), 1);
        const auto second = workspace.createLocalShellTab(QStringLiteral("B"), {}, false);
        QCOMPARE(item->gridColumns(), columns);
        QVERIFY(!bar->isVisible());
        QCOMPARE(input->property("text").toString(), QString{});
        workspace.activatePane(first);
        QCOMPARE(item->gridColumns(), zoomed);
        QVERIFY(bar->isVisible());
        QCOMPARE(input->property("text").toString(), QStringLiteral("uniqueQuery"));
        QTRY_COMPARE(item->searchCurrentIndex(), 1);
        workspace.activatePane(second);
        QVERIFY(!bar->isVisible());
    }

    void serialHighlightFollowsActivePane()
    {
        RuntimeConfig config;
        config.transportKind = TransportKind::Serial;
        TerminalSession session(config);
        TerminalPaneController serial(&session), shell;
        QQuickWindow window;
        window.resize(480, 180);
        TerminalItem item(window.contentItem());
        item.setSize(window.size());
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        const auto hasErrorColor = [&] {
            const auto image = window.grabWindow();
            for (int y = 0; y < image.height(); ++y) {
                for (int x = 0; x < image.width(); ++x) {
                    const auto color = image.pixelColor(x, y);
                    if (color.red() > 180 && color.red() > color.green() + 65)
                        return true;
                }
            }
            return false;
        };
        serial.bindView(&item);
        QVERIFY(serial.core()->writeInput("ERROR").fullyAccepted());
        QVERIFY(serial.core()->waitForIdle());
        QTRY_VERIFY_WITH_TIMEOUT(hasErrorColor(), 2000);
        shell.bindView(&item);
        QVERIFY(shell.core()->writeInput("ERROR").fullyAccepted());
        QVERIFY(shell.core()->waitForIdle());
        QTRY_VERIFY_WITH_TIMEOUT(!hasErrorColor(), 2000);
    }

    void multiTabTitleBarLayout()
    {
        PromptService prompts;
        WorkspaceController workspace(&prompts);
        const QString firstId = workspace.createLocalShellTab(
            QStringLiteral("检查QML终端主界面Bug | 远程调试与分析"), {}, false);
        const QString secondId = workspace.createLocalShellTab(QStringLiteral("Bash"), {}, false);
        const QString thirdId = workspace.createLocalShellTab(QStringLiteral("Bash"), {}, false);
        QVERIFY(!firstId.isEmpty() && !secondId.isEmpty() && !thirdId.isEmpty());
        QCOMPARE(workspace.data(workspace.index(0, 0), WorkspaceController::TransportKindRole).toInt(),
                 static_cast<int>(TransportKind::LocalShell));
        QCOMPARE(workspace.activePaneId(), thirdId);

        QQmlComponent component(_engine.get(), QUrl::fromLocalFile(QStringLiteral(NOVATERM_APPSHELL_PATH)));
        std::unique_ptr<QObject> root(component.createWithInitialProperties({
            {QStringLiteral("initialDark"), true},
            {QStringLiteral("workspaceController"), QVariant::fromValue<QObject*>(&workspace)},
        }));
        auto* window = qobject_cast<QQuickWindow*>(root.get());
        QVERIFY2(window, qPrintable(component.errorString()));
        window->resize(1280, 720);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window, 3000));
        QTest::qWait(80);

        auto* tabList = window->findChild<QQuickItem*>(QStringLiteral("workspaceTabBar"));
        auto* newBtn = window->findChild<QQuickItem*>(QStringLiteral("titleBarNewSessionButton"));
        auto* captionBar = window->findChild<QQuickItem*>(QStringLiteral("__HusCaptionBar__"));
        QVERIFY(tabList && newBtn && captionBar);
        QCOMPARE(qRound(captionBar->height()), 36);
        QVERIFY(tabList->property("contentWidth").toReal() > 400.0);

        // “+”按钮紧随最后一个标签末尾（非溢出状态下不贴到右侧工具栏）
        const qreal newBtnLeft = newBtn->mapToScene(QPointF(0, 0)).x();
        const qreal stripRight = tabList->mapToScene(QPointF(tabList->property("contentWidth").toReal(), 0)).x();
        QVERIFY2(qAbs(newBtnLeft - (stripRight + 4.0)) <= 2.0,
                 qPrintable(QStringLiteral("New button left=%1 stripRight=%2").arg(newBtnLeft).arg(stripRight)));

        // 标签底边与标题栏底边平齐（无底边间隙/指示条），顶部保留 8px 拖拽区
        const qreal tabBottom = newBtn->mapToScene(QPointF(0, newBtn->height())).y();
        const qreal tabTop = newBtn->mapToScene(QPointF(0, 0)).y();
        QVERIFY(qAbs(tabBottom - captionBar->height()) <= 1.0);
        QVERIFY(qAbs(tabTop - 8.0) <= 1.0);

        const QString previewPath = qEnvironmentVariable("NOVATERM_TITLEBAR_PREVIEW_PNG");
        if (!previewPath.isEmpty()) {
            const QImage img = window->grabWindow();
            QVERIFY(!img.isNull() && img.save(previewPath));
        }

        // 右键后台标签，编辑目标必须是该标签而非当前页。
        auto* menu = window->findChild<QObject*>(QStringLiteral("tabContextMenu"));
        QVERIFY(menu);
        QTest::mouseClick(window, Qt::RightButton, Qt::NoModifier,
                          tabList->mapToScene(QPointF(40, 14)).toPoint());
        QTRY_VERIFY(menu->property("opened").toBool());
        QCOMPARE(window->property("contextMenuTabPaneId").toString(), firstId);
        const auto menuKeys = [menu] {
            QStringList keys;
            for (const auto& item : menu->property("initModel").toList()) {
                const auto entry = item.toMap();
                keys << entry.value(QStringLiteral("key"), entry.value(QStringLiteral("type"))).toString();
            }
            return keys;
        };
        const QStringList common{QStringLiteral("edit"), QStringLiteral("divider"),
                                 QStringLiteral("close"), QStringLiteral("closeOthers")};
        window->setProperty("contextMenuTabConnected", true);
        window->setProperty("contextMenuTabCanReconnect", false);
        QCOMPARE(menuKeys(), common);
        window->setProperty("contextMenuTabCanReconnect", true);
        QCOMPARE(menuKeys(), QStringList{QStringLiteral("disconnect")} + common);
        window->setProperty("contextMenuTabConnected", false);
        QCOMPARE(menuKeys(), QStringList{QStringLiteral("reconnect")} + common);
        for (const auto& item : menu->property("initModel").toList()) {
            const auto entry = item.toMap();
            if (entry.contains(QStringLiteral("key")))
                QVERIFY(entry.value(QStringLiteral("iconSource")).toInt() > 0);
        }
        QVERIFY(QMetaObject::invokeMethod(menu, "clickMenu", Q_ARG(int, 0), Q_ARG(QString, QStringLiteral("edit")),
                                          Q_ARG(QVariant, QVariant{}), Q_ARG(QVariant, QVariant{})));
        auto* submit = window->findChild<QQuickItem*>(QStringLiteral("connectionSubmitButton"));
        QVERIFY(submit);
        QTRY_VERIFY(submit->isVisible());
        QCOMPARE(workspace.activePaneId(), thirdId);
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!submit->isVisible());

        // 切换至第 1 个标签并验证 activeIndex 更新
        workspace.activatePane(firstId);
        QTRY_COMPARE(workspace.activeIndex(), 0);
        QTRY_COMPARE(tabList->property("currentIndex").toInt(), 0);

        // 800px 窄窗下标签条裁剪宽度不得盖住右侧工具按钮
        window->resize(800, 520);
        QTest::qWait(80);
        auto* sftpToggle = window->findChild<QQuickItem*>(QStringLiteral("titleBarSftpToggle"));
        QVERIFY(sftpToggle);
        const qreal newBtnRight = newBtn->mapToScene(QPointF(newBtn->width(), 0)).x();
        const qreal sftpLeft = sftpToggle->mapToScene(QPointF(0, 0)).x();
        QVERIFY2(newBtnRight <= sftpLeft + 1.0,
                 qPrintable(QStringLiteral("New button overlapped right toolbar: %1 > %2")
                                .arg(newBtnRight).arg(sftpLeft)));

        const QPoint start = tabList->mapToScene(QPointF(30, 14)).toPoint();
        auto* dragged = tabList->property("currentItem").value<QQuickItem*>();
        QVERIFY(dragged);
        const QPoint before = itemCenterInWindow(dragged);
        auto* neighbor = dragged->parentItem()->childAt(dragged->x() + dragged->width() + 20, 14);
        QVERIFY(neighbor);
        const QPoint neighborBefore = itemCenterInWindow(neighbor);
        dragWindowPoints(window, start, start + QPoint(235, 20), [&] {
            QCOMPARE(workspace.activeIndex(), 0);
            QVERIFY(itemCenterInWindow(dragged).x() > before.x() + 100);
            QTRY_VERIFY(itemCenterInWindow(neighbor).x() < neighborBefore.x() - 50);
        });
        QTRY_VERIFY_WITH_TIMEOUT(workspace.activeIndex() > 0, 1500);
        QCOMPARE(workspace.activePaneId(), firstId);
        const int movedIndex = workspace.activeIndex();
        QTRY_VERIFY(qAbs(dragged->mapToItem(dragged->parentItem(), QPointF()).x() - dragged->x()) < 1);

        // 拖出纵向容差外时，相邻标签应恢复原位预览，松手后取消重排。
        const QPoint movedStart = itemCenterInWindow(dragged);
        dragWindowPoints(window, movedStart, movedStart + QPoint(-200, 90), [&] {
            QCOMPARE(workspace.activeIndex(), movedIndex);
            QTRY_COMPARE(tabList->property("dropIndex").toInt(), movedIndex);
        });
        QCOMPARE(workspace.activeIndex(), movedIndex);
        QCOMPARE(workspace.activePaneId(), firstId);

        // 当前页原位重连后，复用的终端视口必须绑定新会话。
        const auto replacement = workspace.createLocalShellTab(QStringLiteral("Edited"), {}, false, 0, {}, firstId);
        QVERIFY(!replacement.isEmpty());
        QCOMPARE(workspace.activeIndex(), movedIndex);
        QCOMPARE(workspace.activePaneId(), replacement);
        QCOMPARE(workspace.rowCount(), 3);
        auto* viewport = window->findChild<TerminalItem*>(QStringLiteral("terminalViewport"));
        QVERIFY(viewport);
        QTRY_COMPARE(viewport->core(), workspace.activePane()->core());
        workspace.closeOtherPanes(replacement);
        QCOMPARE(workspace.rowCount(), 1);
        QVERIFY(!menuKeys().contains(QStringLiteral("closeOthers")));

        window->close();
    }

    void statusColorsPopupThemeAndEmptyPanes()
    {
        QVERIFY(_configDir.isValid());
        AppController appController;
        appController.initialize(_configDir.filePath(QStringLiteral("config.json")));
        appController.setUiTheme(QStringLiteral("dark"));
        appController.setConfirmExit(false);
        appController.setSftpPanelVisible(true);
        appController.setSystemMonitorPanelVisible(true);
        appController.setSftpPanelCollapsed(false);
        appController.setSystemMonitorPanelCollapsed(false);
        PromptService prompts;
        WorkspaceController workspace(&prompts);
        SftpPanelController sftpController(&prompts);
        SystemMonitorController monitorController;

        QQmlComponent component(_engine.get(), QUrl::fromLocalFile(QStringLiteral(NOVATERM_APPSHELL_PATH)));
        std::unique_ptr<QObject> root(component.createWithInitialProperties({
            {QStringLiteral("appController"), QVariant::fromValue<QObject*>(&appController)},
            {QStringLiteral("workspaceController"), QVariant::fromValue<QObject*>(&workspace)},
            {QStringLiteral("sftpController"), QVariant::fromValue<QObject*>(&sftpController)},
            {QStringLiteral("monitorController"), QVariant::fromValue<QObject*>(&monitorController)},
        }));
        auto* window = qobject_cast<QQuickWindow*>(root.get());
        QVERIFY2(window, qPrintable(component.errorString()));
        QVERIFY(QTest::qWaitForWindowExposed(window, 3000));

        // 没有 SSH 会话时两个面板只显示空状态，不铺开不可用的控件。
        for (const auto* name : {"sftpEmptyState", "monitorEmptyState"}) {
            auto* item = window->findChild<QQuickItem*>(QLatin1String(name));
            QVERIFY2(item && item->isVisible(), name);
        }
        for (const auto* name : {"sftpPathInput", "sftpUpButton", "systemInfoButton"}) {
            auto* item = window->findChild<QQuickItem*>(QLatin1String(name));
            QVERIFY2(item && !item->isVisible(), name);
        }

        // 深色菜单底色取主题 popover，阴影为黑色而非文字色光晕；重装主题后覆盖仍有效。
        auto* menu = window->findChild<QObject*>(QStringLiteral("newSessionDropdownMenu"));
        QVERIFY(menu);
        for (const auto* id : {"obsidian", "midnight"}) {
            appController.setDarkUiThemeId(QLatin1String(id));
            const QColor popover = NovaTerm::UiThemeStore::resolvePreset(true, QLatin1String(id)).tokens.popover;
            QTRY_COMPARE(menu->property("colorBg").value<QColor>().name(), popover.name());
            QCOMPARE(menu->property("colorShadow").value<QColor>(), QColor(Qt::black));
        }

        auto* tabList = window->findChild<QQuickItem*>(QStringLiteral("workspaceTabBar"));
        auto* tabs = window->findChild<QQuickItem*>(QStringLiteral("titleBarTabs"));
        QVERIFY(tabList && tabs);
        const std::function<QQuickItem*(QQuickItem*)> findDot = [&](QQuickItem* item) -> QQuickItem* {
            if (!item || item->objectName() == QLatin1String("tabStatusDot"))
                return item;
            for (auto* child : item->childItems()) {
                if (auto* dot = findDot(child))
                    return dot;
            }
            return nullptr;
        };
        const auto dotColor = [&] {
            auto* dot = findDot(tabList->property("currentItem").value<QQuickItem*>());
            return dot ? dot->property("color").value<QColor>() : QColor();
        };
        const auto roleColor = [tabs](const char* name) { return tabs->property(name).value<QColor>(); };

        // 监听端口接受连接但不发送 SSH banner：确定停在连接中（黄色），对端断开后进入失败态（红色）。
        QTcpServer holdServer;
        QVERIFY(holdServer.listen(QHostAddress::LocalHost));
        QVERIFY(!workspace.createSshTab(
            QStringLiteral("127.0.0.1"), holdServer.serverPort(), QStringLiteral("u"),
            QStringLiteral("p"), {}, 0, QStringLiteral("ssh-connecting"), false).isEmpty());
        QVERIFY(workspace.activePane());
        QTRY_VERIFY(holdServer.hasPendingConnections());
        QCOMPARE(workspace.activePane()->sessionState(), SessionState::Connecting);
        QVERIFY(workspace.activePane()->isConnecting());
        QTRY_COMPARE(dotColor(), roleColor("connectingColor"));
        if (auto* peer = holdServer.nextPendingConnection()) {
            peer->abort();
            peer->deleteLater();
        }
        holdServer.close();
        QTRY_VERIFY_WITH_TIMEOUT(!workspace.activePane()->lastError().isEmpty(), 10000);
        QTRY_COMPARE(dotColor(), roleColor("failedColor"));

        // 已连接为绿色；即使运行期出现过非致命错误，主动断开仍应清空错误并显示中性灰。
        const QString shellId = workspace.createLocalShellTab({}, {}, false);
        workspace.closeOtherPanes(shellId);
        QTRY_COMPARE(workspace.activePane()->sessionState(), SessionState::Running);
        QTRY_COMPARE(dotColor(), roleColor("connectedActiveColor"));
        QVERIFY(workspace.activePane()->transport());
        emit workspace.activePane()->transport()->errorOccurred(QStringLiteral("transient io error"));
        QTRY_COMPARE(workspace.activePane()->lastError(), QStringLiteral("transient io error"));
        workspace.disconnectPane(shellId);
        QTRY_VERIFY(!workspace.activePane()->isConnected());
        QVERIFY(workspace.activePane()->lastError().isEmpty());
        QTRY_COMPARE(dotColor(), roleColor("idleColor"));
        window->close();
    }

    void monitorPaneUsageLevels()
    {
        // 模拟已连接的 SSH 指标，核对 SystemMonitorPane 内实际占用条分级与空态隐藏。
        QQmlComponent component(_engine.get());
        component.setData(R"(
import QtQuick
import HuskarUI.Basic
import NovaTerm.App
import "panels"
Window {
    id: win
    width: 290; height: 340; visible: true
    property color normal: HusTheme.Primary.colorPrimary
    property color warning: Tokens.colorWarning
    property color danger: Tokens.colorDanger
    property color trafficDown: Tokens.colorTrafficDown
    property color trafficUp: Tokens.colorTrafficUp
    property alias cpu: source.cpuPercent
    QtObject {
        id: source
        signal metricsChanged()
        property bool connected: true
        property string sessionLabel: "demo"
        property string statusMessage: "Live Linux metrics"
        property int cpuPercent: 74
        property string cpuText: cpuPercent + "%"
        property int memoryPercent: 81
        property string memoryText: "81%"
        property string memoryDetail: "6.5/8.0 GiB"
        property int swapPercent: 93
        property string swapText: "93%"
        property string swapDetail: "1.9/2.0 GiB"
        property var interfaces: ["eth0"]
        property string selectedInterface: "eth0"
        property string rxRateText: "1.2 MiB/s"
        property string txRateText: "640 KiB/s"
        property var trafficSamples: Array.from({ length: 64 }, (_, i) => ({
            rx: 6e5 * (1 + Math.sin(i / 5)), tx: 4e5 * (1 + Math.cos(i / 7)) }))
    }
    SystemMonitorPane { objectName: "pane"; anchors.fill: parent; controller: source }
}
)", QUrl::fromLocalFile(QFileInfo(QStringLiteral(NOVATERM_APPSHELL_PATH)).absolutePath() + QStringLiteral("/Preview.qml")));
        std::unique_ptr<QObject> root(component.create());
        auto* window = qobject_cast<QQuickWindow*>(root.get());
        QVERIFY2(window, qPrintable(component.errorString()));
        QVERIFY(QTest::qWaitForWindowExposed(window, 3000));
        auto* cpuBar = window->findChild<QQuickItem*>(QStringLiteral("cpuUsageBar"));
        QVERIFY(cpuBar);
        auto* cpuFill = cpuBar->findChild<QQuickItem*>(QStringLiteral("usageBarFill"));
        QVERIFY(cpuFill);
        const auto color = [window](const char* name) { return window->property(name).value<QColor>(); };
        const auto verifyLevel = [&](const char* expectedName) {
            const QColor expected = color(expectedName);
            QCOMPARE(cpuBar->property("level").value<QColor>(), expected);
            const QColor fillColor = cpuFill->property("color").value<QColor>();
            QCOMPARE(fillColor.rgb(), expected.rgb());
            QVERIFY(fillColor.alpha() > 0);
        };
        verifyLevel("normal");
        window->setProperty("cpu", 75);
        verifyLevel("warning");
        window->setProperty("cpu", 90);
        verifyLevel("danger");
        QVERIFY(color("trafficDown") != color("trafficUp"));
        auto* empty = window->findChild<QQuickItem*>(QStringLiteral("monitorEmptyState"));
        QVERIFY(empty && !empty->isVisible());
        window->close();
    }

    void historySidebarReloadsAndRecoversFromLoadFailure()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto path = dir.filePath(QStringLiteral("sessions.json"));
        SessionHistoryModel history(path);
        const auto id = history.recordSession(NovaTerm::RuntimeConfigCodec::fromLocalShell(0, {}, {}, {}));
        QVERIFY(!id.isEmpty());
        QFile backup(path);
        QVERIFY(backup.open(QIODevice::ReadOnly));
        const QByteArray validJson = backup.readAll();
        backup.close();

        WorkspaceController workspace(nullptr, nullptr, {}, &history);
        QQmlComponent component(_engine.get(), QUrl::fromLocalFile(QStringLiteral(NOVATERM_APPSHELL_PATH)));
        std::unique_ptr<QObject> root(component.createWithInitialProperties({
            {QStringLiteral("workspaceController"), QVariant::fromValue<QObject*>(&workspace)},
            {QStringLiteral("historyModel"), QVariant::fromValue<QObject*>(&history)},
        }));
        auto* window = qobject_cast<QQuickWindow*>(root.get());
        QVERIFY2(window, qPrintable(component.errorString()));
        QVERIFY(QTest::qWaitForWindowExposed(window));

        // 破坏文件后打开侧栏，应触发 reload 并展示加载失败与“重新加载”入口。
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QCOMPARE(file.write("[{"), 2);
        file.close();
        QVERIFY(QMetaObject::invokeMethod(window, "toggleSessionsPanel"));
        QVERIFY(history.loadFailed());
        auto* emptyState = window->findChild<QQuickItem*>(QStringLiteral("sidebarEmptyState"));
        QVERIFY(emptyState);
        QVERIFY(emptyState->property("loadFailed").toBool());
        QCOMPARE(emptyState->property("actionText").toString(), QStringLiteral("Reload"));

        // 修复文件后点击空态“重新加载”应直接恢复会话列表。
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QCOMPARE(file.write(validJson), validJson.size());
        file.close();
        QVERIFY(QMetaObject::invokeMethod(emptyState, "actionTriggered"));
        QVERIFY(!history.loadFailed());
        QCOMPARE(history.totalCount(), 1);
        QVERIFY(!emptyState->property("visible").toBool());

        // 再次破坏并关闭侧栏，修复后重新打开侧栏应自动 reload 恢复。
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QCOMPARE(file.write("[{"), 2);
        file.close();
        QVERIFY(!history.reload());
        QVERIFY(history.loadFailed());
        QVERIFY(QMetaObject::invokeMethod(window, "toggleSessionsPanel")); // 关闭
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QCOMPARE(file.write(validJson), validJson.size());
        file.close();
        QVERIFY(QMetaObject::invokeMethod(window, "toggleSessionsPanel")); // 重新打开
        QVERIFY(!history.loadFailed());
        QCOMPARE(history.totalCount(), 1);

        window->close();
    }

    void reviewRegressionsClearAllDockSizesModalStackAndTabDrag()
    {
        QVERIFY(_configDir.isValid());
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());

        // 1. 停靠尺寸持久化恢复、clearAllFailed 通知、HostKeyConfirmation 高于历史侧栏、拖拽期模型变更取消
        AppController appController;
        appController.initialize(_configDir.filePath(QStringLiteral("config.json")));
        appController.setSftpDockArea(QStringLiteral("left"));
        appController.setSystemMonitorDockArea(QStringLiteral("right"));
        appController.setSftpPanelCollapsed(false);
        appController.setSystemMonitorPanelCollapsed(false);
        appController.setSftpPanelVisible(true);
        appController.setSystemMonitorPanelVisible(true);
        appController.setConfirmExit(false);
        appController.setLeftDockExpandedWidth(340);
        appController.setRightDockExpandedWidth(360);
        appController.setTopDockExpandedHeight(240);
        appController.setBottomDockExpandedHeight(250);

        MemoryCredentialStore credentials;
        SessionHistoryModel historyModel(tempDir.filePath(QStringLiteral("sessions.json")));
        historyModel.setCredentialStore(&credentials);
        PromptService promptService;
        WorkspaceController workspace(&promptService, nullptr, {}, &historyModel);
        SftpPanelController sftpController(&promptService);
        SystemMonitorController monitorController;

        QQmlComponent component(_engine.get(), QUrl::fromLocalFile(QStringLiteral(NOVATERM_APPSHELL_PATH)));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        std::unique_ptr<QObject> rootObj(component.createWithInitialProperties({
            {QStringLiteral("initialDark"), true},
            {QStringLiteral("appController"), QVariant::fromValue<QObject*>(&appController)},
            {QStringLiteral("historyModel"), QVariant::fromValue<QObject*>(&historyModel)},
            {QStringLiteral("workspaceController"), QVariant::fromValue<QObject*>(&workspace)},
            {QStringLiteral("promptService"), QVariant::fromValue<QObject*>(&promptService)},
            {QStringLiteral("sftpController"), QVariant::fromValue<QObject*>(&sftpController)},
            {QStringLiteral("monitorController"), QVariant::fromValue<QObject*>(&monitorController)},
        }));
        QVERIFY2(rootObj, qPrintable(component.errorString()));
        auto* window = qobject_cast<QQuickWindow*>(rootObj.get());
        QVERIFY(window);
        window->resize(1280, 800);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window, 3000));
        QTest::qWait(80);

        // 停靠面板尺寸应从配置恢复，且修改后写回 AppController。
        QCOMPARE(qRound(window->property("leftDockExpandedWidth").toReal()), 340);
        QCOMPARE(qRound(window->property("rightDockExpandedWidth").toReal()), 360);
        QCOMPARE(qRound(window->property("topDockExpandedHeight").toReal()), 240);
        QCOMPARE(qRound(window->property("bottomDockExpandedHeight").toReal()), 250);
        window->setProperty("leftDockExpandedWidth", 380);
        QCOMPARE(appController.leftDockExpandedWidth(), 380);

        // clearAllFailed 信号应经 PromptService::notify 向用户弹出错误提示。
        QVERIFY(!workspace.createLocalShellTab(QStringLiteral("Tab1"), {}, false).isEmpty());
        QVERIFY(!workspace.createLocalShellTab(QStringLiteral("Tab2"), {}, false).isEmpty());
        QVERIFY(!workspace.createLocalShellTab(QStringLiteral("Tab3"), {}, false).isEmpty());
        QTest::qWait(80);
        auto* terminalItem = window->findChild<TerminalItem*>(QStringLiteral("terminalViewport"));
        QVERIFY(terminalItem);
        QVERIFY(!promptService.hasActivePrompt());
        emit terminalItem->clearAllFailed();
        QVERIFY(promptService.hasActivePrompt());
        QVERIFY(promptService.activeIsNotice());
        QCOMPARE(promptService.activeTitle(),
                 QCoreApplication::translate("TerminalView", "Clear All Failed"));
        QCOMPARE(promptService.activeMessage(),
                 QCoreApplication::translate("TerminalView",
                                             "The terminal is busy. Please try clearing it again shortly."));
        promptService.respond(promptService.activeRequestId(), true);
        QVERIFY(!promptService.hasActivePrompt());

        // 历史侧栏展开期间弹出 HostKeyConfirmation 通知时，弹窗宿主 z(1100) 高于 sessionsPanelOverlay z(1050)，
        // 点击与侧栏重叠的遮罩区域应由弹窗消费，而不穿透关闭或操作侧栏。
        QVERIFY(QMetaObject::invokeMethod(window, "toggleSessionsPanel"));
        QVERIFY(window->property("sessionsPanelOpen").toBool());
        auto* sessionsOverlay = window->findChild<QQuickItem*>(QStringLiteral("sessionsPanelOverlay"));
        auto* sessionSidebar = window->findChild<QQuickItem*>(QStringLiteral("sessionSidebar"));
        auto* hostKeyOverlay = window->findChild<QQuickItem*>(QStringLiteral("hostKeyConfirmationOverlay"));
        QVERIFY(sessionsOverlay && sessionSidebar && hostKeyOverlay);
        QVERIFY(hostKeyOverlay->parentItem());
        QVERIFY(hostKeyOverlay->parentItem()->z() > sessionsOverlay->z());
        promptService.notify(QStringLiteral("Overlap Test"), QStringLiteral("Modal above sidebar"));
        QTest::qWait(40);
        QVERIFY(sessionsOverlay->isVisible());
        QVERIFY(hostKeyOverlay->isVisible());
        // 取侧栏右上角与弹窗卡片不重合的遮罩点点击：若弹窗在上方，点击遮罩关闭通知且侧栏仍保持打开。
        const QPointF sidebarTopRight = sessionSidebar->mapToScene(QPointF(sessionSidebar->width() - 12, 12));
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                          QPoint(qRound(sidebarTopRight.x()), qRound(sidebarTopRight.y())));
        QTest::qWait(40);
        QVERIFY(!promptService.hasActivePrompt());
        QVERIFY(window->property("sessionsPanelOpen").toBool());
        QVERIFY(QMetaObject::invokeMethod(window, "toggleSessionsPanel"));

        // 拖拽标签期间发生不改变 count 的 movePane 或关闭被拖标签本身时，应立刻重置 dragSource 与 dropIndex。
        auto* tabListView = window->findChild<QQuickItem*>(QStringLiteral("workspaceTabBar"));
        QVERIFY(tabListView);
        QQuickItem* firstTab = nullptr;
        QVERIFY(QMetaObject::invokeMethod(tabListView, "itemAtIndex", Qt::DirectConnection,
                                          Q_RETURN_ARG(QQuickItem*, firstTab), Q_ARG(int, 0)));
        QVERIFY(firstTab);
        QVERIFY(QMetaObject::invokeMethod(tabListView, "preview", Qt::DirectConnection,
                                          Q_ARG(QQuickItem*, firstTab),
                                          Q_ARG(qreal, firstTab->x() + firstTab->width()),
                                          Q_ARG(bool, true)));
        QVERIFY(tabListView->property("dragSource").value<QQuickItem*>() == firstTab);
        QVERIFY(tabListView->property("dropIndex").toInt() >= 0);

        // 场景 A：外部 movePane（count 不变）取消拖拽。
        workspace.movePane(1, 2);
        QTest::qWait(20);
        QVERIFY(tabListView->property("dragSource").value<QQuickItem*>() == nullptr);
        QCOMPARE(tabListView->property("dropIndex").toInt(), -1);

        // 场景 B：关闭正在拖拽的标签本身，在委托销毁前即取消拖拽并清理 dropIndex。
        firstTab = nullptr;
        QVERIFY(QMetaObject::invokeMethod(tabListView, "itemAtIndex", Qt::DirectConnection,
                                          Q_RETURN_ARG(QQuickItem*, firstTab), Q_ARG(int, 0)));
        QVERIFY(firstTab);
        QVERIFY(QMetaObject::invokeMethod(tabListView, "preview", Qt::DirectConnection,
                                          Q_ARG(QQuickItem*, firstTab),
                                          Q_ARG(qreal, firstTab->x() + firstTab->width()),
                                          Q_ARG(bool, true)));
        QVERIFY(tabListView->property("dragSource").value<QQuickItem*>() == firstTab);
        workspace.closeIndex(0);
        QTest::qWait(20);
        QVERIFY(tabListView->property("dragSource").value<QQuickItem*>() == nullptr);
        QCOMPARE(tabListView->property("dropIndex").toInt(), -1);

        workspace.closeAllPanes();
        window->close();

        // 恢复默认停靠尺寸。
        appController.setLeftDockExpandedWidth(260);
        appController.setRightDockExpandedWidth(290);
        appController.setTopDockExpandedHeight(220);
        appController.setBottomDockExpandedHeight(220);

        // 2. ModalFrame 在任意嵌套深度与 Loader 混用下均按实际视觉叠放顺序判定顶层模态。
        QQmlComponent modalComp(_engine.get());
        modalComp.setData(R"(
import QtQuick
import "dialogs"
Window {
    width: 640; height: 480; visible: true
    property bool showLower: true
    property bool showHigher: true
    property bool showLoader: false
    Item {
        anchors.fill: parent
        Item {
            anchors.fill: parent
            z: 10
            visible: showLower
            Item {
                anchors.fill: parent
                Item {
                    anchors.fill: parent
                    ModalFrame { id: deepLower; objectName: "deepLower" }
                }
            }
        }
        Item {
            anchors.fill: parent
            z: 20
            visible: showHigher
            ModalFrame { id: shallowHigher; objectName: "shallowHigher" }
        }
        Loader {
            anchors.fill: parent
            z: 30
            active: showLoader
            visible: showLoader
            sourceComponent: ModalFrame { objectName: "loaderTop" }
        }
    }
}
)", QUrl::fromLocalFile(QFileInfo(QStringLiteral(NOVATERM_APPSHELL_PATH)).absolutePath() + QStringLiteral("/ModalStackTest.qml")));
        QVERIFY2(modalComp.isReady(), qPrintable(modalComp.errorString()));
        std::unique_ptr<QObject> modalRoot(modalComp.create());
        auto* modalWin = qobject_cast<QQuickWindow*>(modalRoot.get());
        QVERIFY(modalWin);
        QVERIFY(QTest::qWaitForWindowExposed(modalWin, 3000));

        const auto isTop = [](QQuickItem* modal) {
            bool top = false;
            QMetaObject::invokeMethod(modal, "_isTopVisibleModal", Qt::DirectConnection, Q_RETURN_ARG(bool, top));
            return top;
        };
        auto* deepLower = modalWin->findChild<QQuickItem*>(QStringLiteral("deepLower"));
        auto* shallowHigher = modalWin->findChild<QQuickItem*>(QStringLiteral("shallowHigher"));
        QVERIFY(deepLower && shallowHigher);
        QVERIFY(!isTop(deepLower));
        QVERIFY(isTop(shallowHigher));

        modalWin->setProperty("showLoader", true);
        QTest::qWait(20);
        auto* loaderTop = modalWin->findChild<QQuickItem*>(QStringLiteral("loaderTop"));
        QVERIFY(loaderTop);
        QVERIFY(!isTop(deepLower));
        QVERIFY(!isTop(shallowHigher));
        QVERIFY(isTop(loaderTop));

        modalWin->setProperty("showLoader", false);
        modalWin->setProperty("showHigher", false);
        QTest::qWait(20);
        QVERIFY(isTop(deepLower));

        modalWin->close();
    }

    void sftpModifiedTooltipStaysAnchoredOnScrollAndDismiss()
    {
        PromptService prompts;
        SshConfig config;
        config.host = QStringLiteral("localhost");
        SshTransport ssh(config);
        SftpPanelController panel(&prompts);
        panel.setSessionContext(QStringLiteral("test"), &ssh);
        QQmlComponent component(_engine.get(), QUrl::fromLocalFile(QStringLiteral(NOVATERM_APPSHELL_PATH)));
        std::unique_ptr<QObject> root(component.createWithInitialProperties({
            {QStringLiteral("sftpController"), QVariant::fromValue<QObject*>(&panel)},
        }));
        auto* window = qobject_cast<QQuickWindow*>(root.get());
        QVERIFY2(window, qPrintable(component.errorString()));
        QVERIFY(QTest::qWaitForWindowExposed(window));

        auto* backend = panel.findChild<SftpSession*>();
        auto* list = window->findChild<QQuickItem*>(QStringLiteral("sftpFileList"));
        QVERIFY(backend && list);

        QVector<SftpFileInfo> entries;
        entries.reserve(40);
        for (int i = 0; i < 40; ++i) {
            SftpFileInfo info;
            info.name = QStringLiteral("file_%1.txt").arg(i, 2, 10, QLatin1Char('0'));
            info.path = QStringLiteral("/") + info.name;
            info.modifiedSeconds = 1700000000 + i * 3600;
            entries.push_back(info);
        }
        SshTransportTestAccess::connected(ssh);
        emit backend->connected(QStringLiteral("/"));
        emit backend->directoryListed(QStringLiteral("/"), entries);
        QTRY_COMPARE(list->property("count").toInt(), entries.size());
        QTRY_VERIFY(list->height() > 160.0);
        QTRY_VERIFY(list->property("contentHeight").toReal() > list->height() + 100.0);

        const auto tips = list->findChildren<QObject*>(QStringLiteral("sftpRowModifiedTip"));
        QCOMPARE(tips.size(), 1);
        QObject* tip = tips.first();
        auto* tipBg = tip->property("background").value<QQuickItem*>();
        auto* popupItem = tipBg ? tipBg->parentItem() : nullptr;
        QVERIFY(popupItem);

        const auto rowViewportPoint = [list](qreal viewportY) {
            return list->mapToScene(QPointF(40, viewportY)).toPoint();
        };
        const qreal row4TopViewportY = 4.0 * 27.0;

        // 等待连接后工具栏/状态区布局稳定，再采样列表顶部坐标。
        QTest::qWait(50);
        const qreal listTopSceneY = list->mapToScene(QPointF(0, 0)).y();
        const qreal row4TopSceneY = listTopSceneY + row4TopViewportY;

        // 1. 未滚动时悬停第 4 行：提示紧贴该行上方，移出淡出期间不得跳回顶部或清空文本。
        QTest::mouseMove(window, rowViewportPoint(row4TopViewportY + 13.0));
        QTRY_VERIFY_WITH_TIMEOUT(tip->property("opened").toBool(), 2500);
        QTRY_VERIFY(popupItem->isVisible() && popupItem->height() > 10.0);
        const QString row4Text = tip->property("text").toString();
        QVERIFY(!row4Text.isEmpty());
        const qreal openPopupSceneY = popupItem->mapToScene(QPointF(0, 0)).y();
        const qreal expectedOpenY = row4TopSceneY - popupItem->height() - 4.0;
        QVERIFY2(qAbs(openPopupSceneY - expectedOpenY) <= 4.0,
                 qPrintable(QStringLiteral("Unscrolled popup Y=%1 expected=%2 (listTop=%3)")
                                .arg(openPopupSceneY).arg(expectedOpenY).arg(listTopSceneY)));

        // 移出列表：淡出期间位置与文本应保持在原行附近，不闪现到面板顶部。
        QTest::mouseMove(window, QPoint(5, 5));
        QCoreApplication::processEvents();
        if (popupItem->isVisible()) {
            const qreal closingPopupSceneY = popupItem->mapToScene(QPointF(0, 0)).y();
            QVERIFY2(qAbs(closingPopupSceneY - openPopupSceneY) <= 4.0,
                     qPrintable(QStringLiteral("Dismissing popup jumped from %1 to %2 (listTop=%3)")
                                    .arg(openPopupSceneY).arg(closingPopupSceneY).arg(listTopSceneY)));
            QCOMPARE(tip->property("text").toString(), row4Text);
        }
        QTRY_VERIFY_WITH_TIMEOUT(!tip->property("opened").toBool() && !popupItem->isVisible(), 2000);

        // 2. 点击已弹出提示的行：按压收起与抬起期间不得跳回列表顶部。
        QTest::mouseMove(window, rowViewportPoint(row4TopViewportY + 13.0));
        QTRY_VERIFY_WITH_TIMEOUT(tip->property("opened").toBool(), 2500);
        QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, rowViewportPoint(row4TopViewportY + 13.0));
        QCoreApplication::processEvents();
        if (popupItem->isVisible()) {
            const qreal pressPopupSceneY = popupItem->mapToScene(QPointF(0, 0)).y();
            QVERIFY2(qAbs(pressPopupSceneY - openPopupSceneY) <= 4.0,
                     qPrintable(QStringLiteral("Press-dismiss popup jumped from %1 to %2")
                                    .arg(openPopupSceneY).arg(pressPopupSceneY)));
        }
        QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, rowViewportPoint(row4TopViewportY + 13.0));
        QTest::mouseMove(window, QPoint(5, 5));
        QTRY_VERIFY_WITH_TIMEOUT(!tip->property("opened").toBool() && !popupItem->isVisible(), 2000);

        // 3. 向下滚动后悬停可视区域第 4 行（实际第 10 行）：位置与修改时间均应对应当前可视行。
        const qreal scrollY = 6.0 * 27.0;
        list->setProperty("contentY", scrollY);
        QCoreApplication::processEvents();
        QTest::mouseMove(window, rowViewportPoint(row4TopViewportY + 13.0));
        QTRY_VERIFY_WITH_TIMEOUT(tip->property("opened").toBool(), 2500);
        QTRY_VERIFY(popupItem->isVisible() && popupItem->height() > 10.0);
        const QString row10Text = tip->property("text").toString();
        QVERIFY(!row10Text.isEmpty() && row10Text != row4Text);
        const qreal scrolledPopupSceneY = popupItem->mapToScene(QPointF(0, 0)).y();
        QVERIFY2(qAbs(scrolledPopupSceneY - openPopupSceneY) <= 4.0,
                 qPrintable(QStringLiteral("Scrolled popup Y=%1 expected=%2 (listTop=%3, scrollY=%4)")
                                .arg(scrolledPopupSceneY).arg(openPopupSceneY).arg(listTopSceneY).arg(scrollY)));

        // 滚动列表使新行（实际第 12 行）滑到光标下：提示不得跳回顶部，且内容切到新行修改时间。
        list->setProperty("contentY", scrollY + 54.0);
        QCoreApplication::processEvents();
        if (popupItem->isVisible()) {
            const qreal afterScrollY = popupItem->mapToScene(QPointF(0, 0)).y();
            QVERIFY2(qAbs(afterScrollY - scrolledPopupSceneY) <= 4.0,
                     qPrintable(QStringLiteral("Scroll popup jumped from %1 to %2")
                                    .arg(scrolledPopupSceneY).arg(afterScrollY)));
        }
        QTRY_VERIFY_WITH_TIMEOUT(tip->property("opened").toBool(), 2500);
        const QString row12Text = tip->property("text").toString();
        QVERIFY2(!row12Text.isEmpty() && row12Text != row10Text,
                 qPrintable(QStringLiteral("Expected scrolled row text to update from '%1', got '%2'")
                                .arg(row10Text, row12Text)));
        QVERIFY2(qAbs(popupItem->mapToScene(QPointF(0, 0)).y() - scrolledPopupSceneY) <= 4.0,
                 qPrintable(QStringLiteral("Post-scroll popup Y=%1 expected=%2")
                                .arg(popupItem->mapToScene(QPointF(0, 0)).y()).arg(scrolledPopupSceneY)));

        // 移出列表：再次确认淡出过程就地收起且最终关闭。
        QTest::mouseMove(window, QPoint(5, 5));
        QCoreApplication::processEvents();
        if (popupItem->isVisible()) {
            const qreal finalClosingY = popupItem->mapToScene(QPointF(0, 0)).y();
            QVERIFY2(qAbs(finalClosingY - scrolledPopupSceneY) <= 4.0,
                     qPrintable(QStringLiteral("Final dismiss popup jumped from %1 to %2")
                                    .arg(scrolledPopupSceneY).arg(finalClosingY)));
        }
        QTRY_VERIFY_WITH_TIMEOUT(!tip->property("opened").toBool() && !popupItem->isVisible(), 2000);

        window->close();
    }
};

QTEST_MAIN(DockDragTests)
#include "DockDragTests.moc"
