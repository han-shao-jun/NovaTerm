#include "core/terminal/TerminalCore.h"
#include "session/SessionDirectory.h"
#include "session/TerminalSession.h"
#include "transport/SshTransport.h"
#include "ui/controllers/PromptService.h"
#include "ui/controllers/TerminalPaneController.h"

#include "ui/terminal/TerminalItem.h"
#include <QClipboard>
#include <QFontMetricsF>
#include <QGuiApplication>
#include <QHoverEvent>
#include <QKeyEvent>
#include <QKeySequence>
#include <QQuickWindow>
#include <QScreen>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QWheelEvent>
#include "session/LocalShellProfile.h"
#include <QTest>
#include <memory>
#include <utility>

using namespace NovaTerm::Ui;

class PaneControllerAndPromptTests : public QObject
{
    Q_OBJECT

private slots:
    void resizeAndZoomKeepLastCellReachable()
    {
        TerminalItem item;
        item.setSize(QSizeF(1240, 860));
        TerminalPaneController pane;
        pane.bindView(&item);
        auto* core = pane.core();
        const auto grid = [&]() { return std::make_pair(item.gridColumns(), item.gridRows()); };
        const auto initial = grid();
        item.setWidth(900);
        QVERIFY(item.gridColumns() < initial.first);
        QCOMPARE(item.gridRows(), initial.second);
        QTRY_COMPARE(core->screenSize(), grid());
        const int narrowColumns = item.gridColumns();
        item.setHeight(530);
        QCOMPARE(item.gridColumns(), narrowColumns);
        QVERIFY(item.gridRows() < initial.second);
        QTRY_COMPARE(core->screenSize(), grid());

        for (int i = 0; i < 50; ++i)
            item.setSize(QSizeF(900 + i * 9, 530 + i * 6));
        QTRY_COMPARE(core->screenSize(), grid());
        const auto normal = grid();
        QKeyEvent plus(QEvent::KeyPress, Qt::Key_Plus, Qt::ControlModifier | Qt::ShiftModifier);
        QCoreApplication::sendEvent(&item, &plus);
        QVERIFY(item.gridColumns() < normal.first);
        QKeyEvent minus(QEvent::KeyPress, Qt::Key_Minus, Qt::ControlModifier);
        QCoreApplication::sendEvent(&item, &minus);
        QCOMPARE(grid(), normal);
        const auto wheel = [&](int delta) {
            QWheelEvent event({}, {}, {}, QPoint(0, delta), Qt::NoButton,
                              Qt::ControlModifier, Qt::NoScrollPhase, false);
            QCoreApplication::sendEvent(&item, &event);
        };
        wheel(240);
        QVERIFY(item.gridColumns() < normal.first && item.gridRows() < normal.second);
        QTRY_COMPARE(core->screenSize(), grid());
        wheel(-480);
        QVERIFY(item.gridColumns() > normal.first && item.gridRows() > normal.second);
        QTRY_COMPARE(core->screenSize(), grid());
        QKeyEvent reset(QEvent::KeyPress, Qt::Key_0, Qt::ControlModifier);
        QCoreApplication::sendEvent(&item, &reset);
        QCOMPARE(grid(), normal);
        QTRY_COMPARE(core->screenSize(), normal);

        const QByteArray lastCell = "\x1b[" + QByteArray::number(item.gridRows()) + ';'
            + QByteArray::number(item.gridColumns()) + "HX";
        QVERIFY(core->writeInput(lastCell).fullyAccepted());
        QVERIFY(core->waitForIdle());
        NovaTerm::Cell cell;
        QVERIFY(core->getCell(item.gridRows() - 1, item.gridColumns() - 1, cell));
        QCOMPARE(cell.chars[0], uint32_t('X'));
    }

    void largeViewportUsesAvailableCells()
    {
        TerminalItem item;
        QFont font(QStringLiteral("DejaVu Sans Mono"), 8);
        item.setFont(font);
        const QFontMetricsF metrics(font);
        const qreal cellWidth = metrics.horizontalAdvance(QChar(u'M'));
        const int cellHeight = qCeil(metrics.height());
        // 横屏和竖屏分别超过原来的单轴上限，但没有超过总单元格预算。
        item.setSize(QSizeF(540 * cellWidth, 140 * cellHeight));
        QCOMPARE(item.gridColumns(), 540);
        QCOMPARE(item.gridRows(), 140);
        item.setSize(QSizeF(240 * cellWidth, 280 * cellHeight));
        QCOMPARE(item.gridColumns(), 240);
        QCOMPARE(item.gridRows(), 280);
        item.setSize(QSizeF(1200 * cellWidth, 600 * cellHeight));
        QVERIFY(item.gridColumns() * item.gridRows() <= 512 * 256);
    }

    void gridFollowsWindowScreen()
    {
        QQuickWindow window;
        TerminalItem item(window.contentItem());
        item.setSize(QSizeF(1200, 720));
        QFont font(QStringLiteral("DejaVu Sans Mono"), 12);
        item.setFont(font);
        TerminalPaneController pane;
        pane.bindView(&item);

        // 保持视口逻辑尺寸不变，跨屏再回到原屏，避免把 DPR 重复计入字号。
        auto screens = QGuiApplication::screens();
        screens.append(window.screen());
        for (QScreen* screen : std::as_const(screens)) {
            window.setScreen(screen);
            QCOMPARE(window.screen(), screen);
            font.setPixelSize(qRound(12 * screen->logicalDotsPerInchY() / 72));
            const QFontMetricsF metrics(font);
            const int columns = qFloor(item.width() / metrics.horizontalAdvance(QChar(u'M')));
            const int rows = qFloor(item.height() / qCeil(metrics.height()));
            QCOMPARE(item.gridColumns(), columns);
            QCOMPARE(item.gridRows(), rows);
            QTRY_COMPARE(pane.core()->screenSize(), std::make_pair(columns, rows));
        }
    }

    void viewportResizeKeepsParserGridInSync()
    {
        TerminalItem item;
        item.setSize(QSizeF(1800, 1060));
        TerminalPaneController pane;
        pane.bindView(&item);
        auto* core = pane.core();
        QVERIFY(item.gridRows() > 30);
        QTRY_COMPARE(core->screenSize(), std::make_pair(item.gridColumns(), item.gridRows()));

        // 大窗口第 31 行仍在可见区域，不能按初始 24 行提前滚屏。
        QVERIFY(core->writeInput(QByteArray("line\r\n").repeated(30)).fullyAccepted());
        QVERIFY(core->waitForIdle());
        QCOMPARE(core->cursorState().position.row, 30);
        QCOMPARE(core->scrollbackLineCount(), 0);

        // 切回标签发生在布局恢复之前，恢复相同的网格时也要重新同步。
        item.setSize(QSizeF(980, 820));
        QTRY_COMPARE(core->screenSize(), std::make_pair(item.gridColumns(), item.gridRows()));
        TerminalPaneController other;
        other.bindView(&item);
        item.setSize(QSizeF(1500, 980));
        QTRY_COMPARE(other.core()->screenSize(), std::make_pair(item.gridColumns(), item.gridRows()));
        item.setHeight(0);
        pane.bindView(&item);
        item.setHeight(980);
        QTRY_COMPARE_WITH_TIMEOUT(core->screenSize(), std::make_pair(item.gridColumns(), item.gridRows()), 1000);
    }

#ifdef Q_OS_UNIX
    void directoryProbeUsesInteractiveShell()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QVERIFY(QDir(dir.path()).mkdir(QStringLiteral("new path")));
        LocalShellConfig config;
        config.profile.name = QStringLiteral("sh");
        config.profile.executable = QStringLiteral("/bin/sh");
        config.workingDirectory = dir.path();
        TerminalItem item;
        TerminalPaneController pane;
        pane.bindView(&item);
        QVERIFY(pane.startLocalShell(config));
        QTRY_VERIFY(pane.isConnected());
        QSignalSpy result(&pane, &TerminalPaneController::workingDirectoryReported);
        item.submitText(QStringLiteral("cd 'new path'"));
        QVERIFY(pane.requestWorkingDirectory());
        QTRY_COMPARE(result.size(), 1);
        QCOMPARE(result.first().first().toString(), dir.filePath(QStringLiteral("new path")));
        QVERIFY(!pane.title().startsWith(QStringLiteral("NOVATERM_CWD_")));
    }
#endif

    void sharedViewportFollowsActivePane()
    {
        PromptService prompts;
        SessionDirectory directory;
        TerminalItem item;
        TerminalPaneController a(nullptr, &prompts, &directory);
        {
            TerminalPaneController b(nullptr, &prompts, &directory);
            a.bindView(&item);
            b.bindView(&item);
            QCOMPARE(item.core(), b.core());
            a.bindView(&item);
            QCOMPARE(item.core(), a.core());
            QVERIFY(!b.boundView());
        }
        QCOMPARE(item.core(), a.core());
    }

    void scrollPositionSurvivesPaneSwitch()
    {
        TerminalItem item;
        item.setSize(QSizeF(800, 400));
        TerminalPaneController a, b;
        a.bindView(&item);
        QVERIFY(a.core()->writeInput(QByteArray("row\r\n").repeated(100)).fullyAccepted());
        QVERIFY(a.core()->waitForIdle());
        QTRY_VERIFY(item.maximumScrollOffset() > 10);
        item.scrollToLine(10);
        b.bindView(&item);
        QCOMPARE(item.scrollOffset(), 0);
        a.bindView(&item);
        QTRY_COMPARE_WITH_TIMEOUT(item.scrollOffset(), 10, 1500);
    }

    void doubleClickCopiesWord()
    {
        TerminalItem item;
        item.setSize(QSizeF(800, 400));
        TerminalPaneController pane;
        pane.bindView(&item);
        QVERIFY(pane.core()->writeInput("hello world").fullyAccepted());
        QVERIFY(pane.core()->waitForIdle());
        QGuiApplication::clipboard()->clear();
        QMouseEvent click(QEvent::MouseButtonDblClick, QPointF(2, 2), QPointF(2, 2),
                          Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(&item, &click);
        QTRY_COMPARE_WITH_TIMEOUT(QGuiApplication::clipboard()->text(), QStringLiteral("hello"), 1000);
    }

    void ownedSessionClosedOnceAndUnregistered()
    {
        SessionDirectory dir;
        PromptService prompts;
        QPointer<TerminalSession> sessionGuard;
        {
            TerminalPaneController pane(nullptr, &prompts, &dir);
            QVERIFY(pane.ownsSession());
            QVERIFY(pane.session() != nullptr);
            sessionGuard = pane.session();
            QCOMPARE(dir.entries().size(), 1);
            pane.closeSession();
            QCOMPARE(dir.entries().size(), 0);
            // 重复关闭应为幂等，无崩溃。
            pane.closeSession();
        }
        QVERIFY(sessionGuard.isNull());
        QCOMPARE(dir.entries().size(), 0);
    }

    void borrowedSessionSurvivesControllerDestroy()
    {
        RuntimeConfig cfg;
        auto session = std::make_unique<TerminalSession>(cfg);
        PromptService prompts;
        {
            TerminalPaneController pane(session.get(), nullptr, &prompts, nullptr);
            QVERIFY(!pane.ownsSession());
            QCOMPARE(pane.session(), session.get());
            // closeSession() 不得关闭借用的会话。
            pane.closeSession();
            QVERIFY(session->state() != SessionState::Closed);
        }
        QVERIFY(session->core() != nullptr);
        QVERIFY(session->state() != SessionState::Closed);
    }

    void promptServiceApproveRejectDuplicateAndNoUi()
    {
        PromptService prompts;
        SshConfig cfg;
        cfg.host = QStringLiteral("127.0.0.1");
        cfg.port = 2222;
        SshTransport ssh(cfg);

        SshHostKeyInfo info;
        info.host = cfg.host;
        info.port = cfg.port;
        info.keyType = QStringLiteral("ssh-ed25519");
        info.fingerprint = QStringLiteral("SHA256:test-approve");
        info.status = SshHostKeyStatus::New;

        int callbackCount = 0;
        bool lastAccepted = false;
        const quint64 reqId = prompts.requestHostKeyDecision(
            QStringLiteral("pane-1"), nullptr, &ssh, info, 60000,
            [&](bool accepted) {
                ++callbackCount;
                lastAccepted = accepted;
            });

        QVERIFY(reqId != 0);
        QVERIFY(prompts.hasActivePrompt());
        QCOMPARE(prompts.activeRequestId(), reqId);
        QVERIFY(ssh.property("novatermHostKeyDecisionPending").toBool());

        // 批准一次；重复响应必须被忽略。
        prompts.respond(reqId, true);
        prompts.respond(reqId, false);
        QCOMPARE(callbackCount, 1);
        QVERIFY(lastAccepted);
        QVERIFY(!prompts.hasActivePrompt());
        QVERIFY(!ssh.property("novatermHostKeyDecisionPending").toBool());

        // 显式拒绝。
        callbackCount = 0;
        const quint64 req2 = prompts.requestHostKeyDecision(
            QStringLiteral("pane-1"), nullptr, &ssh, info, 60000,
            [&](bool accepted) {
                ++callbackCount;
                lastAccepted = accepted;
            });
        QVERIFY(ssh.property("novatermHostKeyDecisionPending").toBool());
        prompts.respond(req2, false);
        QCOMPARE(callbackCount, 1);
        QVERIFY(!lastAccepted);
        QVERIFY(!ssh.property("novatermHostKeyDecisionPending").toBool());

        // 无可用 UI 宿主时立即 fail-closed 拒绝，不残留 pending 标记。
        prompts.setUiPresenterAvailable(false);
        callbackCount = 0;
        lastAccepted = true;
        prompts.requestHostKeyDecision(
            QStringLiteral("pane-1"), nullptr, &ssh, info, 60000,
            [&](bool accepted) {
                ++callbackCount;
                lastAccepted = accepted;
            });
        QCOMPARE(callbackCount, 1);
        QVERIFY(!lastAccepted);
        QVERIFY(!ssh.property("novatermHostKeyDecisionPending").toBool());
    }

    void promptServiceTimeoutAndReconnectIsolation()
    {
        PromptService prompts;
        SshConfig cfg;
        cfg.host = QStringLiteral("127.0.0.1");
        cfg.port = 2222;
        SshTransport ssh(cfg);

        SshHostKeyInfo info;
        info.host = cfg.host;
        info.port = cfg.port;
        info.keyType = QStringLiteral("ssh-ed25519");
        info.fingerprint = QStringLiteral("SHA256:timeout-test");
        info.status = SshHostKeyStatus::Changed;

        // 1. 超时自动 fail-closed。
        int cbCount = 0;
        bool acceptedResult = true;
        prompts.requestHostKeyDecision(
            QStringLiteral("pane-timeout"), nullptr, &ssh, info, 50,
            [&](bool accepted) {
                ++cbCount;
                acceptedResult = accepted;
            });
        QVERIFY(ssh.property("novatermHostKeyDecisionPending").toBool());
        QTRY_COMPARE_WITH_TIMEOUT(cbCount, 1, 1000);
        QVERIFY(!acceptedResult);
        QVERIFY(!ssh.property("novatermHostKeyDecisionPending").toBool());

        // 2. 同一 transport 重连（generation 变化）：旧请求批准必须被拒绝，且新请求 pending 标记不受旧请求影响。
        int oldCb = 0;
        bool oldAccepted = true;
        const quint64 oldReq = prompts.requestHostKeyDecision(
            QStringLiteral("pane-reconn"), nullptr, &ssh, info, 60000,
            [&](bool accepted) {
                ++oldCb;
                oldAccepted = accepted;
            });
        QVERIFY(ssh.property("novatermHostKeyDecisionPending").toBool());

        // 模拟显式断开推进 connectionGeneration()，并紧接着发起新请求。
        ssh.disconnect();
        int newCb = 0;
        bool newAccepted = false;
        const quint64 newReq = prompts.requestHostKeyDecision(
            QStringLiteral("pane-reconn"), nullptr, &ssh, info, 60000,
            [&](bool accepted) {
                ++newCb;
                newAccepted = accepted;
            });
        QCOMPARE(oldCb, 1);
        QVERIFY(!oldAccepted);
        // 新请求必须仍处于等待状态，旧响应不得清除其 pending 标记或唤醒新握手。
        QVERIFY(ssh.property("novatermHostKeyDecisionPending").toBool());
        prompts.respond(oldReq, true);
        QCOMPARE(newCb, 0);
        QVERIFY(ssh.property("novatermHostKeyDecisionPending").toBool());

        prompts.respond(newReq, true);
        QCOMPARE(newCb, 1);
        QVERIFY(newAccepted);
        QVERIFY(!ssh.property("novatermHostKeyDecisionPending").toBool());

        // 3. 更换 transport 对象：pane 取消旧 transport 请求不影响新 transport。
        SshTransport ssh2(cfg);
        int t1Cb = 0;
        int t2Cb = 0;
        const quint64 r1 = prompts.requestHostKeyDecision(
            QStringLiteral("pane-a"), nullptr, &ssh, info, 60000,
            [&](bool) { ++t1Cb; });
        const quint64 r2 = prompts.requestHostKeyDecision(
            QStringLiteral("pane-b"), nullptr, &ssh2, info, 60000,
            [&](bool) { ++t2Cb; });
        prompts.cancelForTransport(&ssh);
        QCOMPARE(t1Cb, 1);
        QCOMPARE(t2Cb, 0);
        QVERIFY(!ssh.property("novatermHostKeyDecisionPending").toBool());
        QVERIFY(ssh2.property("novatermHostKeyDecisionPending").toBool());
        prompts.respond(r1, true);
        QCOMPARE(t2Cb, 0);
        prompts.respond(r2, false);
        QCOMPARE(t2Cb, 1);
        QVERIFY(!ssh2.property("novatermHostKeyDecisionPending").toBool());
    }

    void promptServiceHostKeyConnectionsDoNotAccumulate()
    {
        PromptService prompts;
        SshConfig cfg;
        cfg.host = QStringLiteral("127.0.0.1");
        cfg.port = 2222;
        SshTransport ssh(cfg);
        SshHostKeyInfo info;
        info.host = cfg.host;
        info.port = cfg.port;
        info.status = SshHostKeyStatus::New;

        // 多轮请求-结算后，transport 上不应残留指向 PromptService 的监听连接。
        for (int round = 0; round < 3; ++round) {
            const quint64 id = prompts.requestHostKeyDecision(
                QStringLiteral("pane-leak"), nullptr, &ssh, info, 60000, [](bool) {});
            prompts.respond(id, false);
        }
        QVERIFY(!QObject::disconnect(&ssh, &ITransport::disconnected, &prompts, nullptr));
        QVERIFY(!QObject::disconnect(&ssh, &QObject::destroyed, &prompts, nullptr));

        // 未结算请求仍保留监听，超时/断开路径可正常 fail-closed。
        int callbacks = 0;
        prompts.requestHostKeyDecision(
            QStringLiteral("pane-leak"), nullptr, &ssh, info, 60000, [&](bool) { ++callbacks; });
        prompts.cancelForTransport(&ssh);
        QCOMPARE(callbacks, 1);
        QVERIFY(!QObject::disconnect(&ssh, &ITransport::disconnected, &prompts, nullptr));
    }

    void restoredLegacyShortcutsAndGates()
    {
        TerminalItem item;
        item.setSize(QSizeF(800, 480));
        TerminalCore core(80, 24);
        core.resize(item.gridColumns(), item.gridRows());
        item.setCore(&core);

        QByteArray history;
        for (int i = 0; i < 90; ++i)
            history += (i == 10 || i == 30 || i == 50) ? "needle\r\n" : "other\r\n";
        QVERIFY(core.writeInput(history).fullyAccepted());
        QVERIFY(core.waitForIdle());
        QTRY_VERIFY(core.scrollbackLineCount() > 0);

        // 1. Ctrl+F (QKeySequence::Find) 触发搜索，Ctrl+Shift+F 不再误触发。
        QSignalSpy findSpy(&item, &TerminalItem::findRequested);
        QKeyEvent ctrlF(QEvent::KeyPress, Qt::Key_F, Qt::ControlModifier);
        QCoreApplication::sendEvent(&item, &ctrlF);
        QCOMPARE(findSpy.count(), 1);
        QKeyEvent ctrlShiftF(QEvent::KeyPress, Qt::Key_F, Qt::ControlModifier | Qt::ShiftModifier);
        QCoreApplication::sendEvent(&item, &ctrlShiftF);
        QCOMPARE(findSpy.count(), 1);

        // 2. 去抖期间 findNext 定位首条命中，findPrevious 定位末条命中。
        item.findText(QStringLiteral("needle"), false);
        QCOMPARE(item.searchMatchCount(), 0);
        item.findNext();
        QTRY_COMPARE(item.searchMatchCount(), 3);
        QTRY_COMPARE(item.searchCurrentIndex(), 0);

        item.findText(QStringLiteral("needle"), false);
        QCOMPARE(item.searchMatchCount(), 0);
        item.findPrevious();
        QTRY_COMPARE(item.searchMatchCount(), 3);
        QTRY_COMPARE(item.searchCurrentIndex(), 2);

        // 3. searchActive=true 时 F3/Shift+F3（含 KeypadModifier）导航且不发给终端。
        QSignalSpy outputSpy(&core, &TerminalCore::outputData);
        item.setSearchActive(true);
        QKeyEvent f3(QEvent::KeyPress, Qt::Key_F3, Qt::NoModifier);
        QCoreApplication::sendEvent(&item, &f3);
        QCOMPARE(item.searchCurrentIndex(), 0);
        QKeyEvent shiftF3Keypad(QEvent::KeyPress, Qt::Key_F3, Qt::ShiftModifier | Qt::KeypadModifier);
        QCoreApplication::sendEvent(&item, &shiftF3Keypad);
        QCOMPARE(item.searchCurrentIndex(), 2);
        QVERIFY(core.waitForIdle());
        QCoreApplication::processEvents();
        QCOMPARE(outputSpy.count(), 0);

        // 搜索栏关闭后 F3 恢复透传终端。
        item.setSearchActive(false);
        QKeyEvent f3Pass(QEvent::KeyPress, Qt::Key_F3, Qt::NoModifier);
        QCoreApplication::sendEvent(&item, &f3Pass);
        QTRY_VERIFY(outputSpy.count() > 0);

        // 4. 文件传输激活期间：保留 Find / Menu / Shift+F10 / Copy / Shift+PageUp/Down，阻断远端写入。
        bool blocked = true;
        item.setInputGate([&]() { return blocked; });
        item.scrollToLine(0);
        item.selectAll();
        QGuiApplication::clipboard()->setText(QStringLiteral("stale"));
        findSpy.clear();
        outputSpy.clear();
        QSignalSpy menuSpy(&item, &TerminalItem::contextMenuRequested);

        QKeyEvent blockedFind(QEvent::KeyPress, Qt::Key_F, Qt::ControlModifier);
        QCoreApplication::sendEvent(&item, &blockedFind);
        QCOMPARE(findSpy.count(), 1);

        QKeyEvent menuKey(QEvent::KeyPress, Qt::Key_Menu, Qt::NoModifier);
        QCoreApplication::sendEvent(&item, &menuKey);
        QKeyEvent shiftF10(QEvent::KeyPress, Qt::Key_F10, Qt::ShiftModifier);
        QCoreApplication::sendEvent(&item, &shiftF10);
        QCOMPARE(menuSpy.count(), 2);

        QKeyEvent copyKey(QEvent::KeyPress, Qt::Key_C, Qt::ControlModifier);
        QCoreApplication::sendEvent(&item, &copyKey);
        QVERIFY(QGuiApplication::clipboard()->text() != QStringLiteral("stale"));

        QKeyEvent shiftPageUp(QEvent::KeyPress, Qt::Key_PageUp, Qt::ShiftModifier);
        QCoreApplication::sendEvent(&item, &shiftPageUp);
        QCOMPARE(item.scrollOffset(), item.gridRows());
        QKeyEvent shiftPageDown(QEvent::KeyPress, Qt::Key_PageDown, Qt::ShiftModifier);
        QCoreApplication::sendEvent(&item, &shiftPageDown);
        QCOMPARE(item.scrollOffset(), 0);

        QKeyEvent normalKey(QEvent::KeyPress, Qt::Key_A, Qt::NoModifier, QStringLiteral("a"));
        QVERIFY(QCoreApplication::sendEvent(&item, &normalKey));
        QVERIFY(normalKey.isAccepted());
        QVERIFY(core.waitForIdle());
        QCoreApplication::processEvents();
        QCOMPARE(outputSpy.count(), 0);
        blocked = false;

        // 5. Shift+滚轮在备用屏下强制本地回看，普通滚轮发送 Alternate Scroll。
        QVERIFY(core.writeInput(QByteArrayLiteral("\x1b[?1049h\r\nalt")).fullyAccepted());
        QVERIFY(core.waitForIdle());
        QVERIFY(core.isAlternateScreen());
        outputSpy.clear();
        QWheelEvent shiftWheel({}, {}, {}, QPoint(0, 120), Qt::NoButton,
                               Qt::ShiftModifier, Qt::NoScrollPhase, false);
        QCoreApplication::sendEvent(&item, &shiftWheel);
        QVERIFY(core.waitForIdle());
        QCoreApplication::processEvents();
        QCOMPARE(outputSpy.count(), 0);
        QWheelEvent plainWheel({}, {}, {}, QPoint(0, 120), Qt::NoButton,
                               Qt::NoModifier, Qt::NoScrollPhase, false);
        QCoreApplication::sendEvent(&item, &plainWheel);
        QTRY_VERIFY(outputSpy.count() > 0);
        QVERIFY(core.writeInput(QByteArrayLiteral("\x1b[?1049l")).fullyAccepted());
        QVERIFY(core.waitForIdle());

        // 6. 扩展纯修饰键/锁定键不丢回看位置。
        item.scrollToLine(5);
        for (const int key : {int(Qt::Key_Super_L), int(Qt::Key_NumLock), int(Qt::Key_ScrollLock)}) {
            QKeyEvent modKey(QEvent::KeyPress, key, Qt::NoModifier);
            QCoreApplication::sendEvent(&item, &modKey);
            QCOMPARE(item.scrollOffset(), 5);
        }

        // 7. 保留的 Ctrl+Shift+C/V 严格排除 Alt/Meta 组合。
        outputSpy.clear();
        QKeyEvent ctrlAltShiftC(QEvent::KeyPress, Qt::Key_C,
                                Qt::ControlModifier | Qt::ShiftModifier | Qt::AltModifier);
        QCoreApplication::sendEvent(&item, &ctrlAltShiftC);
        QTRY_VERIFY(outputSpy.count() > 0);

        // 7b. 正常终端模式下放开 Key_Menu 与 Shift+PageUp/PageDown/Home/End 本地操作且不发给终端。
        outputSpy.clear();
        menuSpy.clear();
        item.scrollToBottom();
        QKeyEvent plainMenuKey(QEvent::KeyPress, Qt::Key_Menu, Qt::NoModifier);
        QCoreApplication::sendEvent(&item, &plainMenuKey);
        QCOMPARE(menuSpy.count(), 1);
        QKeyEvent plainShiftPgUp(QEvent::KeyPress, Qt::Key_PageUp, Qt::ShiftModifier);
        QCoreApplication::sendEvent(&item, &plainShiftPgUp);
        QCOMPARE(item.scrollOffset(), item.gridRows());
        QKeyEvent plainShiftHome(QEvent::KeyPress, Qt::Key_Home, Qt::ShiftModifier);
        QCoreApplication::sendEvent(&item, &plainShiftHome);
        QCOMPARE(item.scrollOffset(), item.maximumScrollOffset());
        QKeyEvent plainShiftEnd(QEvent::KeyPress, Qt::Key_End, Qt::ShiftModifier);
        QCoreApplication::sendEvent(&item, &plainShiftEnd);
        QCOMPARE(item.scrollOffset(), 0);
        QVERIFY(core.waitForIdle());
        QCoreApplication::processEvents();
        QCOMPARE(outputSpy.count(), 0);

        // 8. 鼠标静止在链接上时，按下/松开 Ctrl、Shift 实时刷新悬停链接。
        item.scrollToBottom();
        QVERIFY(core.writeInput(QByteArrayLiteral("\x1b[2J\x1b[1;1Hhttps://example.com ")).fullyAccepted());
        QVERIFY(core.waitForIdle());
        QHoverEvent hover(QEvent::HoverMove, QPointF(18.0, 6.0), QPointF(18.0, 6.0), QPointF(18.0, 6.0), Qt::NoModifier);
        QCoreApplication::sendEvent(&item, &hover);
        QVERIFY(item.hoveredLink().isEmpty());
        QKeyEvent ctrlPress(QEvent::KeyPress, Qt::Key_Control, Qt::ControlModifier);
        QCoreApplication::sendEvent(&item, &ctrlPress);
        QCOMPARE(item.hoveredLink(), QStringLiteral("https://example.com"));
        QKeyEvent shiftPress(QEvent::KeyPress, Qt::Key_Shift, Qt::ControlModifier | Qt::ShiftModifier);
        QCoreApplication::sendEvent(&item, &shiftPress);
        QVERIFY(item.hoveredLink().isEmpty());
        QKeyEvent shiftRelease(QEvent::KeyRelease, Qt::Key_Shift, Qt::ControlModifier);
        QCoreApplication::sendEvent(&item, &shiftRelease);
        QCOMPARE(item.hoveredLink(), QStringLiteral("https://example.com"));
        QKeyEvent ctrlRelease(QEvent::KeyRelease, Qt::Key_Control, Qt::NoModifier);
        QCoreApplication::sendEvent(&item, &ctrlRelease);
        QVERIFY(item.hoveredLink().isEmpty());

        item.setCore(nullptr);
    }

#ifdef Q_OS_LINUX
    void liveLocalShellPtyEchoRoundTrip()
    {
        SessionDirectory dir;
        PromptService prompts;
        TerminalItem item;
        item.setSize(QSizeF(1200, 720));
        TerminalPaneController pane(nullptr, &prompts, &dir);
        pane.bindView(&item);
        QVERIFY(pane.startLocalShell());
        QTRY_VERIFY_WITH_TIMEOUT(pane.isConnected(), 3000);

        // 验证 Shell 实际展开的值，不能仅凭输入回显判定成功。
        item.submitText(QStringLiteral("echo NOVATERM_M2_PTY_OK_$TERM"));
        const std::string marker = "NOVATERM_M2_PTY_OK_xterm-256color";
        QTRY_VERIFY_WITH_TIMEOUT([&]() {
            if (!pane.core())
                return false;
            const auto state = pane.core()->terminalState();
            for (const auto& line : state.viewport) {
                if (line.text.find(marker) != std::string::npos)
                    return true;
            }
            for (const auto& line : state.recentOutput) {
                if (line.text.find(marker) != std::string::npos)
                    return true;
            }
            return false;
        }(), 5000);

        // 解绑视图不应关闭会话。
        pane.unbindView();
        QVERIFY(pane.isConnected());
        pane.closeSession();
    }
#endif
};

QTEST_MAIN(PaneControllerAndPromptTests)
#include "PaneControllerAndPromptTests.moc"
