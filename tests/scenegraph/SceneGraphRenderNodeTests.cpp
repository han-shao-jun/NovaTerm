#include "renderer/RenderScheduler.h"
#include "core/terminal/TerminalCore.h"
#include "renderer/RhiBackend.h"
#include "ui/terminal/TerminalItem.h"

#include <QClipboard>
#include <QColor>
#include <QGuiApplication>
#include <QImage>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QTest>
#include <QTimer>
#include <QtQml/qqml.h>

namespace {

bool colorClose(const QColor& a, const QColor& b, int tolerance = 12)
{
    return std::abs(a.red() - b.red()) <= tolerance
        && std::abs(a.green() - b.green()) <= tolerance
        && std::abs(a.blue() - b.blue()) <= tolerance;
}

bool waitForNextFrame(QQuickWindow* window, int timeoutMs = 3000)
{
    QSignalSpy spy(window, &QQuickWindow::frameSwapped);
    window->requestUpdate();
    return spy.wait(timeoutMs);
}

QColor sampleLogicalPixel(const QImage& img, const QQuickWindow* window, int lx, int ly)
{
    const qreal dpr = window->effectiveDevicePixelRatio();
    const int px = std::clamp(qRound(lx * dpr), 0, std::max(0, img.width() - 1));
    const int py = std::clamp(qRound(ly * dpr), 0, std::max(0, img.height() - 1));
    return img.pixelColor(px, py);
}

std::unique_ptr<QObject> createLiveWindow(QQmlEngine& engine, TerminalItem** termOut)
{
    QQmlComponent component(&engine);
    component.setData(QByteArrayLiteral(R"QML(
        import QtQuick
        import NovaTerm.SgTest
        Window {
            width: 480
            height: 260
            visible: true
            color: "#111111"
            TerminalItem {
                objectName: "term"
                x: 0
                y: 0
                width: 480
                height: 260
                backgroundColor: "#161920"
            }
        }
    )QML"), QUrl(QStringLiteral("qrc:/sgtest/live.qml")));
    if (!component.isReady())
        return {};
    std::unique_ptr<QObject> root(component.create());
    auto* window = qobject_cast<QQuickWindow*>(root.get());
    *termOut = window ? window->findChild<TerminalItem*>(QStringLiteral("term")) : nullptr;
    return root;
}

void writeLines(TerminalCore& core, const QString& prefix, int first, int count)
{
    QByteArray bytes;
    for (int i = first; i < first + count; ++i)
        bytes += (prefix + QString::number(i) + QStringLiteral("\r\n")).toUtf8();
    QVERIFY(core.writeInput(bytes).fullyAccepted());
}

} // namespace

class SceneGraphRenderNodeTests : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase()
    {
        qmlRegisterType<TerminalItem>("NovaTerm.SgTest", 1, 0, "TerminalItem");
    }

    void rendersWithinBoundsWithoutClearingTarget()
    {
        QQmlEngine engine;
        QQmlComponent component(&engine);
        component.setData(QByteArrayLiteral(R"QML(
            import QtQuick
            import NovaTerm.SgTest
            Window {
                width: 600
                height: 360
                visible: true
                color: "#22cc44"
                TerminalItem {
                    id: term
                    objectName: "term"
                    x: 40
                    y: 40
                    width: 480
                    height: 240
                    backgroundColor: "#161920"
                }
            }
        )QML"), QUrl(QStringLiteral("qrc:/sgtest/bounds.qml")));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));

        std::unique_ptr<QObject> root(component.create());
        auto* window = qobject_cast<QQuickWindow*>(root.get());
        QVERIFY(window != nullptr);
        auto* term = window->findChild<TerminalItem*>(QStringLiteral("term"));
        QVERIFY(term != nullptr);

        QVERIFY(QTest::qWaitForWindowExposed(window, 3000));
        QVERIFY(waitForNextFrame(window));
        QVERIFY(term->framesRendered() >= 1);
        QVERIFY(term->lastInstanceCount() > 100);

        const QImage img = window->grabWindow();
        QVERIFY(!img.isNull());

        // 窗外绿色背景不能被 TerminalRenderNode 清除。
        const QColor outside = sampleLogicalPixel(img, window, 10, 10);
        QVERIFY2(colorClose(outside, QColor(0x22, 0xcc, 0x44)),
                 qPrintable(QStringLiteral("Expected green outside, got %1").arg(outside.name())));

        // 终端区域内右下空白处应为终端背景色 #161920。
        const QColor insideBg = sampleLogicalPixel(img, window, 490, 260);
        QVERIFY2(colorClose(insideBg, QColor(0x16, 0x19, 0x20)),
                 qPrintable(QStringLiteral("Expected terminal bg, got %1").arg(insideBg.name())));

        // 终端首行文字区域内必须存在非背景色字形像素。
        const qreal dpr = window->effectiveDevicePixelRatio();
        int nonBgPixels = 0;
        for (int y = qRound(52 * dpr); y < qRound(92 * dpr); ++y) {
            for (int x = qRound(52 * dpr); x < qRound(300 * dpr); ++x) {
                if (x < img.width() && y < img.height()
                    && !colorClose(img.pixelColor(x, y), QColor(0x16, 0x19, 0x20), 20)) {
                    ++nonBgPixels;
                }
            }
        }
        QVERIFY2(nonBgPixels > 50, qPrintable(QStringLiteral("Expected rendered glyph pixels, got %1").arg(nonBgPixels)));
    }

    void nestedClipAndOpacity()
    {
        QQmlEngine engine;
        QQmlComponent component(&engine);
        component.setData(QByteArrayLiteral(R"QML(
            import QtQuick
            import NovaTerm.SgTest
            Window {
                width: 500
                height: 300
                visible: true
                color: "#204080"
                Item {
                    x: 20
                    y: 20
                    width: 220
                    height: 120
                    clip: true
                    Item {
                        anchors.fill: parent
                        clip: true
                        TerminalItem {
                            objectName: "term"
                            x: 0
                            y: 0
                            width: 440
                            height: 240
                            opacity: 0.5
                            backgroundColor: "#e02020"
                        }
                    }
                }
            }
        )QML"), QUrl(QStringLiteral("qrc:/sgtest/clip_opacity.qml")));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));

        std::unique_ptr<QObject> root(component.create());
        auto* window = qobject_cast<QQuickWindow*>(root.get());
        QVERIFY(window != nullptr);
        QVERIFY(QTest::qWaitForWindowExposed(window, 3000));
        QVERIFY(waitForNextFrame(window));

        const QImage img = window->grabWindow();
        QVERIFY(!img.isNull());

        // 裁剪框右侧（但在 TerminalItem 440px 宽度内）必须保持纯蓝色，不得溢出。
        const QColor outsideClip = sampleLogicalPixel(img, window, 300, 80);
        QVERIFY2(colorClose(outsideClip, QColor(0x20, 0x40, 0x80)),
                 qPrintable(QStringLiteral("Clip leaked! got %1").arg(outsideClip.name())));

        // 裁剪框内半透明区域应为 #e02020 (alpha 0.5) 叠在 #204080 上：约 (128, 48, 80)。
        const QColor blended = sampleLogicalPixel(img, window, 210, 125);
        QVERIFY2(blended.red() > 80 && blended.red() < 180 && blended.blue() > 40 && blended.blue() < 110,
                 qPrintable(QStringLiteral("Expected 0.5 opacity blend, got %1").arg(blended.name())));
    }

    void popupOcclusionOnTopOfTerminal()
    {
        QQmlEngine engine;
        QQmlComponent component(&engine);
        component.setData(QByteArrayLiteral(R"QML(
            import QtQuick
            import NovaTerm.SgTest
            Window {
                width: 500
                height: 300
                visible: true
                color: "#111111"
                TerminalItem {
                    anchors.fill: parent
                    backgroundColor: "#161920"
                }
                Rectangle {
                    z: 10
                    x: 100
                    y: 60
                    width: 200
                    height: 120
                    color: "#f8f9fa"
                }
            }
        )QML"), QUrl(QStringLiteral("qrc:/sgtest/occlusion.qml")));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));

        std::unique_ptr<QObject> root(component.create());
        auto* window = qobject_cast<QQuickWindow*>(root.get());
        QVERIFY(window != nullptr);
        QVERIFY(QTest::qWaitForWindowExposed(window, 3000));
        QVERIFY(waitForNextFrame(window));

        const QImage img = window->grabWindow();
        QVERIFY(!img.isNull());
        const QColor occluded = sampleLogicalPixel(img, window, 200, 120);
        QVERIFY2(colorClose(occluded, QColor(0xf8, 0xf9, 0xfa)),
                 qPrintable(QStringLiteral("Overlay did not occlude TerminalItem, got %1").arg(occluded.name())));
    }

    void rapidResize50TimesAndResourceRebuild()
    {
        QQmlEngine engine;
        QQmlComponent component(&engine);
        component.setData(QByteArrayLiteral(R"QML(
            import QtQuick
            import NovaTerm.SgTest
            Window {
                width: 480
                height: 300
                visible: true
                color: "#111111"
                TerminalItem {
                    objectName: "term"
                    anchors.fill: parent
                    backgroundColor: "#161920"
                }
            }
        )QML"), QUrl(QStringLiteral("qrc:/sgtest/lifecycle.qml")));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));

        std::unique_ptr<QObject> root(component.create());
        auto* window = qobject_cast<QQuickWindow*>(root.get());
        QVERIFY(window != nullptr);
        auto* term = window->findChild<TerminalItem*>(QStringLiteral("term"));
        QVERIFY(term != nullptr);

        QVERIFY(QTest::qWaitForWindowExposed(window, 3000));
        QVERIFY(waitForNextFrame(window));

        // 50 次连续 resize，验证无 crash/悬挂。
        for (int i = 0; i < 50; ++i) {
            const int w = 420 + (i % 10) * 24;
            const int h = 260 + (i % 7) * 18;
            window->resize(w, h);
            QCoreApplication::processEvents();
        }
        QVERIFY(waitForNextFrame(window));

        // 触发 SG 资源释放与重建（关闭持久 SG 使 hide + releaseResources 真正销毁节点）。
        window->setPersistentSceneGraph(false);
        const quint64 releasesBefore = term->releaseCount();
        window->hide();
        window->releaseResources();
        QCoreApplication::processEvents();
        QTest::qWait(100);
        QVERIFY(term->releaseCount() > releasesBefore);

        const quint64 framesBefore = term->framesRendered();
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window, 3000));
        QVERIFY(waitForNextFrame(window));
        QVERIFY(term->framesRendered() > framesBefore);

        const QImage img = window->grabWindow();
        QVERIFY(!img.isNull());
        const QColor bg = sampleLogicalPixel(img, window, window->width() - 20, window->height() - 20);
        QVERIFY2(colorClose(bg, QColor(0x16, 0x19, 0x20)),
                 qPrintable(QStringLiteral("Post-rebuild bg mismatch, got %1").arg(bg.name())));
    }

    // 绑定真实 TerminalCore：尺寸归零再恢复（节点被删除并重建）后必须重绘真实内容，
    // 不得回落到 fixture，也不得因在途帧悬挂而停止刷新。
    void liveContentSurvivesNodeRecreation()
    {
        QQmlEngine engine;
        TerminalItem* term = nullptr;
        auto root = createLiveWindow(engine, &term);
        auto* window = qobject_cast<QQuickWindow*>(root.get());
        QVERIFY(window != nullptr && term != nullptr);
        TerminalCore core{80, 24};
        core.resize(term->gridColumns(), term->gridRows());
        term->setCore(&core);
        QVERIFY(QTest::qWaitForWindowExposed(window, 3000));

        writeLines(core, QStringLiteral("HELLO-"), 0, 1);
        QTRY_VERIFY_WITH_TIMEOUT(term->lastInstanceCount() > 3, 3000);
        // 真实内容远少于 fixture（>100 个实例）。
        QVERIFY(term->lastInstanceCount() < 60);

        term->setHeight(0);
        QVERIFY(waitForNextFrame(window));
        term->setHeight(260);
        QTRY_VERIFY_WITH_TIMEOUT(term->lastInstanceCount() > 3, 3000);
        QVERIFY(term->lastInstanceCount() < 60);

        // 重建后继续推进：新输出必须出现。
        const quint64 before = term->lastInstanceCount();
        writeLines(core, QStringLiteral("WORLD-"), 0, 3);
        QTRY_VERIFY_WITH_TIMEOUT(term->lastInstanceCount() > before, 3000);
        term->setCore(nullptr);
    }

    // 外观字号是缩放基准：Ctrl+0 回到配置字号，放大不超过配置上限 48pt。
    void zoomResetReturnsToConfiguredFont()
    {
        TerminalItem item;
        item.setSize(QSizeF(900, 500));
        QFont base(QStringLiteral("DejaVu Sans Mono"));
        base.setPointSize(16);
        item.setFont(base);
        const int columnsAtBase = item.gridColumns();
        item.zoomIn();
        QVERIFY(item.gridColumns() < columnsAtBase);
        item.zoomReset();
        QCOMPARE(item.gridColumns(), columnsAtBase);

        base.setPointSize(48);
        item.setFont(base);
        const int columnsAtMax = item.gridColumns();
        item.zoomIn();
        QCOMPARE(item.gridColumns(), columnsAtMax);
        item.zoomOut();
        QVERIFY(item.gridColumns() >= columnsAtMax);

        // 外观更新保留缩放步数。
        base.setPointSize(16);
        item.setFont(base);
        item.zoomOut();
        base.setBold(true);
        item.setFont(base);

        // 粗体可能改变字宽，使用同字重、累计缩小两步后的字号作为基准。
        TerminalItem reference;
        reference.setSize(item.size());
        base.setPointSize(14);
        reference.setFont(base);
        QCOMPARE(item.gridColumns(), reference.gridColumns());
        QCOMPARE(item.gridRows(), reference.gridRows());
    }

    // 回看历史时新输出不推动视口：偏移随历史增长，选区复制内容保持不变。
    void keyboardMenuUsesCursorLink()
    {
        TerminalCore core(80, 24);
        TerminalItem item;
        item.setSize(QSizeF(640, 400));
        item.setCore(&core);
        QVERIFY(core.writeInput("\x1b[3;5H\x1b]8;;https://example.org/\x1b\\label\x1b]8;;\x1b\\\x1b[3;5H").fullyAccepted());
        QVERIFY(core.waitForIdle());
        QSignalSpy menu(&item, &TerminalItem::contextMenuRequested);
        for (bool blocked : {false, true}) {
            item.setInputGate([blocked] { return blocked; });
            QKeyEvent key(QEvent::KeyPress, Qt::Key_Menu, Qt::NoModifier);
            QCoreApplication::sendEvent(&item, &key);
            QCOMPARE(menu.size(), 1);
            QCOMPARE(menu.takeFirst().at(2).toString(), QStringLiteral("https://example.org/"));
        }
    }

    void middleButtonReportsToMouseTrackingApp()
    {
        TerminalCore core(80, 24);
        TerminalItem item;
        item.setSize(QSizeF(640, 400));
        item.setCore(&core);
        QVERIFY(core.writeInput("\x1b[?1000h\x1b[?1006h").fullyAccepted());
        QVERIFY(core.waitForIdle());
        QSignalSpy output(&core, &TerminalCore::outputData);
        Qt::MouseButtons held;
        const auto send = [&](Qt::MouseButton button, bool pressed) {
            held.setFlag(button, pressed);
            QMouseEvent mouse(pressed ? QEvent::MouseButtonPress : QEvent::MouseButtonRelease,
                              QPointF(1, 1), QPointF(1, 1), button, held, Qt::NoModifier);
            QCoreApplication::sendEvent(&item, &mouse);
        };
        send(Qt::LeftButton, true);
        send(Qt::MiddleButton, true);
        send(Qt::LeftButton, false);
        send(Qt::MiddleButton, false);
        send(Qt::MiddleButton, true);
        send(Qt::MiddleButton, false);
        QVERIFY(core.waitForIdle());
        QCoreApplication::processEvents();
        QByteArray bytes;
        for (const auto& args : output)
            bytes += args.at(0).toByteArray();
        QCOMPARE(bytes, QByteArray("\x1b[<0;1;1M\x1b[<1;1;1M\x1b[<0;1;1m\x1b[<1;1;1m"
                                   "\x1b[<1;1;1M\x1b[<1;1;1m"));
    }

    void doubleClickCopyIsOptional()
    {
        TerminalCore core(80, 24);
        TerminalItem item;
        item.setSize(QSizeF(640, 400));
        item.setCore(&core);
        QVERIFY(core.writeInput("first second").fullyAccepted());
        QVERIFY(core.waitForIdle());
        auto* clipboard = QGuiApplication::clipboard();
        QSignalSpy writes(clipboard, &QClipboard::dataChanged);
        QVERIFY(item.setProperty("copyOnDoubleClick", false));
        QMouseEvent click(QEvent::MouseButtonDblClick, QPointF(1, 1), QPointF(1, 1),
                          Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(&item, &click);
        QVERIFY(writes.isEmpty());
        item.copySelection();
        QCOMPARE(clipboard->text(), QStringLiteral("first"));
    }

    void hoverReportsOnlyInAllMotionMode()
    {
        TerminalCore core(80, 24);
        TerminalItem item;
        item.setSize(QSizeF(640, 400));
        item.setCore(&core);
        QSignalSpy output(&core, &TerminalCore::outputData);
        QVERIFY(core.writeInput("\x1b[?1003h\x1b[?1006h").fullyAccepted());
        QVERIFY(core.waitForIdle());
        const QPointF pos(35, 35);
        QHoverEvent event(QEvent::HoverMove, pos, pos, QPointF(), Qt::NoModifier);
        QCoreApplication::sendEvent(&item, &event);
        QTRY_VERIFY(!output.isEmpty());
        output.clear();
        item.setInputGate([] { return true; });
        const QPointF moved(65, 65);
        QHoverEvent blocked(QEvent::HoverMove, moved, moved, pos, Qt::NoModifier);
        QCoreApplication::sendEvent(&item, &blocked);
        QVERIFY(core.waitForIdle());
        QCoreApplication::processEvents();
        QVERIFY(output.isEmpty());
    }

    void explicitLinkAndWrappedAddress()
    {
        TerminalItem item;
        item.setSize(QSizeF(480, 260));
        TerminalCore core(item.gridColumns(), item.gridRows());
        item.setCore(&core);
        QVERIFY(core.writeInput("\x1b]8;;https://example.org/\x1b\\label\x1b]8;;\x1b\\").fullyAccepted());
        QVERIFY(core.waitForIdle());
        QCOMPARE(item.linkAt(1, 1), QStringLiteral("https://example.org/"));
        const QByteArray address = "https://example.org/" + QByteArray(item.gridColumns(), 'a');
        QVERIFY(core.writeInput("\r\n" + address).fullyAccepted());
        QVERIFY(core.waitForIdle());
        QCOMPARE(item.linkAt(1, item.height() * 2.5 / item.gridRows()), QString::fromLatin1(address));
    }

    void reflowAndWholeDocumentCopy()
    {
        TerminalItem item;
        item.setSize(QSizeF(420, 210));
        const int cols = item.gridColumns();
        const int rows = item.gridRows();
        TerminalCore core(cols * 2, rows);
        const QByteArray line = QByteArray(cols, 'A') + "needle";
        QVERIFY(core.writeInput(line + QByteArray(rows, '\n') + "end").fullyAccepted());
        QVERIFY(core.waitForIdle());
        core.resize(cols, rows);
        QVERIFY(core.waitForIdle());
        item.setCore(&core);
        QTRY_COMPARE(item.maximumScrollOffset(), core.scrollbackLineCount() + 1);
        item.scrollToTop();
        item.selectAll();
        item.copySelection();
        const auto copied = QGuiApplication::clipboard()->text();
        QVERIFY(copied.contains(QString::fromLatin1(line)));
        QVERIFY(copied.contains(QStringLiteral("end")));
        item.findText(QStringLiteral("needle"), true);
        QTRY_COMPARE(item.searchMatchCount(), 1);
        item.scrollToBottom();
        item.copySelection();
        QCOMPARE(QGuiApplication::clipboard()->text(), QStringLiteral("needle"));
    }

    void scrolledViewStaysPinnedWhileOutputArrives()
    {
        QQmlEngine engine;
        TerminalItem* term = nullptr;
        auto root = createLiveWindow(engine, &term);
        auto* window = qobject_cast<QQuickWindow*>(root.get());
        QVERIFY(window != nullptr && term != nullptr);
        TerminalCore core{80, 24};
        core.resize(term->gridColumns(), term->gridRows());
        term->setCore(&core);
        QVERIFY(QTest::qWaitForWindowExposed(window, 3000));

        writeLines(core, QStringLiteral("line-"), 0, 200);
        QTRY_VERIFY_WITH_TIMEOUT(core.scrollbackLineCount() >= 180, 3000);
        QTRY_COMPARE_WITH_TIMEOUT(term->maximumScrollOffset(), core.scrollbackLineCount(), 3000);

        term->scrollToLine(100);
        QCOMPARE(term->scrollOffset(), 100);
        for (int i = 0; i < 3; ++i)
            QVERIFY(waitForNextFrame(window));
        term->selectAll();
        term->copySelection();
        const QString pinnedText = QGuiApplication::clipboard()->text();
        QVERIFY(pinnedText.contains(QStringLiteral("line-")));

        const int historyBefore = core.scrollbackLineCount();
        writeLines(core, QStringLiteral("more-"), 0, 40);
        QTRY_VERIFY_WITH_TIMEOUT(core.scrollbackLineCount() >= historyBefore + 40, 3000);
        QTRY_COMPARE_WITH_TIMEOUT(term->scrollOffset(), 100 + (core.scrollbackLineCount() - historyBefore), 3000);
        for (int i = 0; i < 2; ++i)
            QVERIFY(waitForNextFrame(window));
        term->copySelection();
        QCOMPARE(QGuiApplication::clipboard()->text(), pinnedText);
        term->setCore(nullptr);
    }

    // 查找不在 GUI 线程同步扫描历史：结果异步分批到达，历史与当前屏都计入。
    void searchFindsHistoryMatchesAsynchronously()
    {
        TerminalItem item;
        item.setSize(QSizeF(480, 260));
        TerminalCore core{80, 24};
        core.resize(item.gridColumns(), item.gridRows());
        item.setCore(&core);

        writeLines(core, QStringLiteral("needle-"), 0, 120);
        QTRY_VERIFY_WITH_TIMEOUT(core.scrollbackLineCount() >= 100, 3000);

        item.findText(QStringLiteral("NEEDLE"), /*caseSensitive=*/false);
        // 去抖期间尚未提交。
        QCOMPARE(item.searchMatchCount(), 0);
        QTRY_COMPARE_WITH_TIMEOUT(item.searchMatchCount(), 120, 5000);
        QVERIFY(item.searchCurrentIndex() >= 0);

        // 大小写敏感时无命中：等历史搜索真正完成再断言，避免仅因尚未完成而通过。
        bool historySearchDone = false;
        const auto doneConn = QObject::connect(&core, &TerminalCore::searchResultsReady, &item,
            [&historySearchDone](const NovaTerm::SearchBatch& batch) {
                if (batch.completed && !batch.cancelled)
                    historySearchDone = true;
            });
        item.findText(QStringLiteral("NEEDLE"), /*caseSensitive=*/true);
        historySearchDone = false;
        QTRY_VERIFY_WITH_TIMEOUT(historySearchDone, 5000);
        QObject::disconnect(doneConn);
        QCOMPARE(item.searchMatchCount(), 0);
        item.clearSearch();
        QCOMPARE(item.searchMatchCount(), 0);
        item.setCore(nullptr);
    }

    void windowVisibilityControlsScheduling()
    {
        QQuickWindow window;
        window.resize(320, 200);
        TerminalItem term(window.contentItem());
        term.setSize(window.size());
        auto* scheduler = term.findChild<NovaTerm::RenderScheduler*>();
        QVERIFY(scheduler);
        QSignalSpy frames(scheduler, &NovaTerm::RenderScheduler::frameRequested);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        QTRY_VERIFY(!frames.isEmpty());
        for (auto visibility : {QWindow::Minimized, QWindow::Hidden}) {
            window.setVisibility(visibility);
            QTRY_COMPARE(window.visibility(), visibility);
            frames.clear();
            scheduler->scheduleFullFrame();
            QVERIFY(!frames.wait(100));
            window.showNormal();
            QTRY_VERIFY(!frames.isEmpty());
        }
    }

    void cursorBlinkLifecycleAndPhaseReset()
    {
        QQmlEngine engine;
        QQmlComponent component(&engine);
        component.setData(QByteArrayLiteral(R"QML(
            import QtQuick
            import NovaTerm.SgTest
            Window {
                width: 480
                height: 260
                visible: true
                color: "#111111"
                Item {
                    objectName: "otherFocus"
                    focus: false
                    width: 10
                    height: 10
                }
                TerminalItem {
                    objectName: "term"
                    x: 0
                    y: 0
                    width: 480
                    height: 260
                    backgroundColor: "#161920"
                }
            }
        )QML"), QUrl(QStringLiteral("qrc:/sgtest/blink.qml")));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));

        std::unique_ptr<QObject> root(component.create());
        auto* window = qobject_cast<QQuickWindow*>(root.get());
        QVERIFY(window != nullptr);
        auto* term = window->findChild<TerminalItem*>(QStringLiteral("term"));
        auto* otherFocus = window->findChild<QQuickItem*>(QStringLiteral("otherFocus"));
        QVERIFY(term != nullptr && otherFocus != nullptr);

        QTimer* blinkTimer = nullptr;
        for (QTimer* t : term->findChildren<QTimer*>(QString(), Qt::FindDirectChildrenOnly)) {
            if (t->interval() == 530) {
                blinkTimer = t;
                break;
            }
        }
        QVERIFY(blinkTimer != nullptr);

        QVERIFY(QTest::qWaitForWindowExposed(window, 3000));
        window->requestActivate();
        QTRY_VERIFY_WITH_TIMEOUT(window->isActive(), 3000);
        term->forceActiveFocus();
        QTRY_VERIFY(term->hasActiveFocus());

        // 未绑定 TerminalCore 时不启动闪烁定时器。
        QVERIFY(!blinkTimer->isActive());

        TerminalCore core{80, 24};
        core.resize(term->gridColumns(), term->gridRows());
        QVERIFY(core.writeInput("\x1b[?25h\x1b[?12h").fullyAccepted());
        QVERIFY(core.waitForIdle());
        QTRY_VERIFY(core.cursorVisible() && core.cursorBlink());

        term->setCore(&core);
        QVERIFY(blinkTimer->isActive());
        QVERIFY(waitForNextFrame(window));

        // 稳态光标（\x1b[?12l）停闪；恢复闪烁（\x1b[?12h）重启。
        QVERIFY(core.writeInput("\x1b[?12l").fullyAccepted());
        QVERIFY(core.waitForIdle());
        QTRY_VERIFY(!core.cursorBlink());
        QTRY_VERIFY(!blinkTimer->isActive());

        QVERIFY(core.writeInput("\x1b[?12h").fullyAccepted());
        QVERIFY(core.waitForIdle());
        QTRY_VERIFY(core.cursorBlink());
        QTRY_VERIFY(blinkTimer->isActive());

        // 隐藏光标（\x1b[?25l）停闪；重新显示（\x1b[?25h）重启。
        QVERIFY(core.writeInput("\x1b[?25l").fullyAccepted());
        QVERIFY(core.waitForIdle());
        QTRY_VERIFY(!core.cursorVisible());
        QTRY_VERIFY(!blinkTimer->isActive());

        QVERIFY(core.writeInput("\x1b[?25h").fullyAccepted());
        QVERIFY(core.waitForIdle());
        QTRY_VERIFY(core.cursorVisible());
        QTRY_VERIFY(blinkTimer->isActive());

        // 回看历史时停闪，回到底部时重启。
        writeLines(core, QStringLiteral("blink-line-"), 0, 80);
        QTRY_VERIFY_WITH_TIMEOUT(term->maximumScrollOffset() > 0, 3000);
        term->scrollToTop();
        QVERIFY(term->scrollOffset() > 0);
        QVERIFY(!blinkTimer->isActive());
        term->scrollToBottom();
        QCOMPARE(term->scrollOffset(), 0);
        QVERIFY(blinkTimer->isActive());

        // 隐藏控件停闪，恢复可见后在仍持有焦点时重启。
        term->setVisible(false);
        QVERIFY(!blinkTimer->isActive());
        term->setVisible(true);
        QVERIFY(term->hasActiveFocus());
        QVERIFY(blinkTimer->isActive());

        // 失焦停闪，获焦后重启 530ms 周期。
        otherFocus->forceActiveFocus();
        QTRY_VERIFY(!term->hasActiveFocus());
        QVERIFY(!blinkTimer->isActive());
        term->forceActiveFocus();
        QTRY_VERIFY(term->hasActiveFocus());
        QVERIFY(blinkTimer->isActive());
        QVERIFY(blinkTimer->remainingTime() > 350);

        // 本地按键输入重置 530ms 闪烁周期。
        QTest::qWait(260);
        QVERIFY(blinkTimer->remainingTime() < 350);
        QKeyEvent key(QEvent::KeyPress, Qt::Key_A, Qt::NoModifier, QStringLiteral("a"));
        QCoreApplication::sendEvent(term, &key);
        QVERIFY(blinkTimer->isActive());
        QVERIFY(blinkTimer->remainingTime() > 380);

        // 远端持续输出不推迟周期定时器。
        QSignalSpy ticks(blinkTimer, &QTimer::timeout);
        for (int i = 0; i < 4; ++i) {
            QTest::qWait(180);
            QVERIFY(core.writeInput("x").fullyAccepted());
            QVERIFY(core.waitForIdle());
        }
        QVERIFY(!ticks.isEmpty());

        // 解绑会话停闪。
        term->setCore(nullptr);
        QVERIFY(!blinkTimer->isActive());
    }
};

int main(int argc, char* argv[])
{
    QQuickWindow::setGraphicsApi(NovaTerm::preferredQuickGraphicsApi());
    QGuiApplication app(argc, argv);
    SceneGraphRenderNodeTests tc;
    return QTest::qExec(&tc, argc, argv);
}

#include "SceneGraphRenderNodeTests.moc"
