/**
 * @file   QWidgetUiRefactorTests.cpp
 * @brief  QML 重构 UI 迁移至 QWidget 版本的回归测试：
 *         1. UiThemeApplier（124 套预设、强调色、ElaTheme/QPalette 同步、不覆盖终端配色）；
 *         2. TitleBarTabStrip（36px 标题栏底对齐标签、命中测试、唯一标题、活动状态与关闭）；
 *         3. SettingsPage（双栏分类导航、关键词搜索、字体持久化与 UI 主题独立性）；
 *         4. SessionPanel 浮层模式与空状态；
 *         5. DockDropOverlay 四边命中与拖拽标题状态。
 */
#include "ui/app/UiThemeApplier.h"
#include "ui/pages/SettingsPage.h"
#include "ui/widgets/DraggableDockWidget.h"
#include "ui/widgets/SessionPanel.h"
#include "ui/widgets/TitleBarTabStrip.h"
#include "service/ConfigManager.h"
#include "service/LanguageManager.h"
#include "service/UiThemeStore.h"

#include "ElaApplication.h"
#include "ElaColorDialog.h"
#include "ElaComboBox.h"
#include "ElaIconButton.h"
#include "ElaLineEdit.h"
#include "ElaPushButton.h"
#include "ElaSpinBox.h"
#include "ElaText.h"
#include "ElaTheme.h"

#include <QAbstractButton>
#include <QApplication>
#include <QPaintEvent>
#include <QStackedWidget>
#include <QTemporaryDir>
#include <QtTest>

class QWidgetUiRefactorTests final : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void uiThemeApplierLoadsPresetsAndKeepsTerminalSchemeSeparate();
    void titleBarTabStripLayoutHitTestAndLifecycle();
    void titleBarActivityPaint();
    void settingsPageTwoColumnSearchAndPersistence();
    void sessionPanelPopoverModeAndEmptyState();
    void dockDropOverlayHitsAllFourEdges();
    void qwidgetTranslationsAndDynamicSwitch();
    void elaSpinBoxUpdatesTextColorOnLiveThemeSwitch();
    void disabledSpinBoxPaintDoesNotRestyleEditor();

private:
    QTemporaryDir _configDir;
};

void QWidgetUiRefactorTests::initTestCase()
{
    QVERIFY(_configDir.isValid());
    ConfigManager::instance().load(_configDir.filePath(QStringLiteral("novaterm.json")));
    eApp->init();
}

void QWidgetUiRefactorTests::uiThemeApplierLoadsPresetsAndKeepsTerminalSchemeSeparate()
{
    QCOMPARE(NovaTerm::UiThemeStore::lightThemes().size(), 62);
    QCOMPARE(NovaTerm::UiThemeStore::darkThemes().size(), 62);
    QCOMPARE(NovaTerm::UiThemeStore::accentPresets().size(), 18);

    // 预设终端配色方案，验证切换程序 UI 主题绝不修改终端配色配置。
    ConfigManager::set(QStringLiteral("terminal.appearance"), QStringLiteral("dark"));
    ConfigManager::set(QStringLiteral("terminal.colorScheme"), QStringLiteral("Campbell"));

    auto& applier = NovaTerm::Ui::UiThemeApplier::instance();
    applier.applyTheme(QStringLiteral("dark"),
                       QStringLiteral("snow"),
                       QStringLiteral("obsidian"),
                       QStringLiteral("custom"),
                       QStringLiteral("160 84% 39%"),
                       true);

    QCOMPARE(eTheme->getThemeMode(), ElaThemeType::Dark);
    QCOMPARE(applier.current().presetId, QStringLiteral("obsidian"));
    QCOMPARE(ElaThemeColor(ElaThemeType::Dark, WindowBase), applier.current().background);
    QCOMPARE(ElaThemeColor(ElaThemeType::Dark, PrimaryNormal), applier.current().accent);
    QCOMPARE(qApp->palette().color(QPalette::Window), applier.current().background);

    // 切到浅色预设，核对 ElaTheme 与 QPalette 同步且终端配置未变。
    applier.applyTheme(QStringLiteral("light"),
                       QStringLiteral("mint"),
                       QStringLiteral("obsidian"),
                       QStringLiteral("theme"),
                       QStringLiteral("221.2 83.2% 53.3%"),
                       true);
    QCOMPARE(eTheme->getThemeMode(), ElaThemeType::Light);
    QCOMPARE(applier.current().presetId, QStringLiteral("mint"));
    QCOMPARE(ElaThemeColor(ElaThemeType::Light, WindowBase), applier.current().background);
    QCOMPARE(ConfigManager::get<QString>(QStringLiteral("terminal.appearance")), QStringLiteral("dark"));
    QCOMPARE(ConfigManager::get<QString>(QStringLiteral("terminal.colorScheme")), QStringLiteral("Campbell"));
}

void QWidgetUiRefactorTests::titleBarTabStripLayoutHitTestAndLifecycle()
{
    TitleBarTabStrip strip;
    strip.resize(800, 36);
    strip.show();
    QApplication::processEvents();

    QWidget pageA;
    QWidget pageB;
    QCOMPARE(strip.addTab(&pageA, QStringLiteral("root@host"), TransportKind::Ssh), 0);
    QCOMPARE(strip.addTab(&pageB, strip.uniqueTabTitle(QStringLiteral("root@host")), TransportKind::Ssh), 1);
    QCOMPARE(strip.count(), 2);
    QCOMPARE(strip.uniqueTabTitle(QStringLiteral("root@host")), QStringLiteral("root@host:3"));
    QCOMPARE(strip.currentPage(), &pageA);

    // 顶部 8px 留白与右侧空白区域不拦截鼠标，保留原生窗口拖拽能力。
    QVERIFY(!strip.isInteractiveAt(strip.mapToGlobal(QPoint(40, 2))));
    QVERIFY(!strip.isInteractiveAt(strip.mapToGlobal(QPoint(760, 20))));

    // 标签区域与“+”按钮必须判定为可交互区域。
    QVERIFY(strip.isInteractiveAt(strip.mapToGlobal(QPoint(40, 22))));
    QVERIFY(strip.isInteractiveAt(strip.mapToGlobal(strip.newSessionButtonRect().center())));

    // 非当前标签活动状态切换至当前标签后自动清除。
    strip.markTabActivity(&pageB);
    strip.setCurrentPage(&pageB);
    QCOMPARE(strip.currentPage(), &pageB);

    // 断连可重连状态与关闭标签切换当前页。
    strip.setTabConnectionState(&pageB, false, true);
    strip.removeTab(&pageB);
    QCOMPARE(strip.count(), 1);
    QCOMPARE(strip.currentPage(), &pageA);
}

void QWidgetUiRefactorTests::titleBarActivityPaint()
{
    struct PaintProbe final : QObject {
        int pulses = 0;
        QPoint center;
        bool eventFilter(QObject*, QEvent* event) override
        {
            if (event->type() == QEvent::Paint) {
                const QRect area = static_cast<QPaintEvent*>(event)->rect();
                if (area.width() <= 12 && area.height() <= 12) {
                    center = area.center();
                    ++pulses;
                }
            }
            return false;
        }
    } probe;
    QWidget first, second;
    TitleBarTabStrip strip;
    strip.resize(600, 36);
    strip.addTab(&first, QStringLiteral("first"));
    strip.addTab(&second, QStringLiteral("second"));
    strip.installEventFilter(&probe);
    strip.show();
    QApplication::processEvents();
    strip.markTabActivity(&second);
    QTRY_VERIFY_WITH_TIMEOUT(probe.pulses >= 3, 1000);
    strip.setTabConnectionState(&second, false, false);
    QApplication::processEvents();
    probe.pulses = 0;
    QTest::qWait(160);
    QCOMPARE(probe.pulses, 0);
    const QPixmap image = strip.grab();
    const QColor dot = image.toImage().pixelColor(probe.center * image.devicePixelRatio());
    QCOMPARE(dot.rgb(), ElaThemeColor(eTheme->getThemeMode(), StatusDanger).rgb());
    strip.setTabConnectionState(&second, true, false);
    QTRY_VERIFY_WITH_TIMEOUT(probe.pulses >= 2, 1000);
    strip.hide();
    strip.show();
    probe.pulses = 0;
    QTRY_VERIFY_WITH_TIMEOUT(probe.pulses >= 2, 1000);
    strip.resize(160, 36);
    QApplication::processEvents();
    probe.pulses = 0;
    QTest::qWait(160);
    QCOMPARE(probe.pulses, 0);
    strip.resize(600, 36);
    QTRY_VERIFY_WITH_TIMEOUT(probe.pulses >= 2, 1000);
    strip.setCurrentPage(&second);
    strip.setCurrentPage(&first);
    QApplication::processEvents();
    probe.pulses = 0;
    QTest::qWait(160);
    QCOMPARE(probe.pulses, 0);
}

void QWidgetUiRefactorTests::settingsPageTwoColumnSearchAndPersistence()
{
    SettingsPage page;
    page.resize(940, 680);
    page.show();
    QApplication::processEvents();

    auto* stack = page.findChild<QStackedWidget*>();
    QVERIFY(stack);
    QCOMPARE(stack->count(), 4);
    // 默认打开“外观与主题”分类（索引 1）。
    QCOMPARE(stack->currentIndex(), 1);

    // 搜索关键词自动跳转到匹配分类。
    const auto edits = page.findChildren<ElaLineEdit*>();
    QVERIFY(!edits.isEmpty());
    auto* searchEdit = edits.first();
    searchEdit->setText(QStringLiteral("font"));
    QApplication::processEvents();
    QCOMPARE(stack->currentIndex(), 2);

    // 修改终端字号应持久化到 ConfigManager。
    auto* sizeSpin = page.findChild<ElaSpinBox*>();
    QVERIFY(sizeSpin);
    sizeSpin->setValue(14);
    QCOMPARE(ConfigManager::get<int>(QStringLiteral("terminal.fontSize")), 14);
}

void QWidgetUiRefactorTests::sessionPanelPopoverModeAndEmptyState()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    SessionPanel panel(nullptr, dir.filePath(QStringLiteral("history.json")));
    panel.setPopoverMode(true);
    panel.resize(300, 460);
    panel.show();
    QApplication::processEvents();

    QVERIFY(panel.isPopoverMode());
    QVERIFY(!panel.isCollapsed());

    auto* stack = panel.findChild<QStackedWidget*>();
    QVERIFY(stack);
    // 无保存会话时显示空状态占位页（索引 1）。
    QCOMPARE(stack->currentIndex(), 1);

    // 记录一条会话后切回树视图（索引 0）。
    panel.recordLocal(TerminalView::LocalShellType::Cmd, {}, QStringLiteral("Dev Shell"));
    QCOMPARE(stack->currentIndex(), 0);
}

void QWidgetUiRefactorTests::dockDropOverlayHitsAllFourEdges()
{
    QWidget host;
    host.resize(1000, 700);
    host.show();
    QApplication::processEvents();

    DockDropOverlay overlay(&host);
    overlay.begin(Qt::AllDockWidgetAreas, QStringLiteral("SFTP transfer"));
    QVERIFY(overlay.isVisible());

    overlay.updateTarget(host.mapToGlobal(QPoint(20, 350)));
    QCOMPARE(overlay.activeArea(), Qt::LeftDockWidgetArea);

    overlay.updateTarget(host.mapToGlobal(QPoint(980, 350)));
    QCOMPARE(overlay.activeArea(), Qt::RightDockWidgetArea);

    overlay.updateTarget(host.mapToGlobal(QPoint(500, 20)));
    QCOMPARE(overlay.activeArea(), Qt::TopDockWidgetArea);

    overlay.updateTarget(host.mapToGlobal(QPoint(500, 680)));
    QCOMPARE(overlay.activeArea(), Qt::BottomDockWidgetArea);

    overlay.updateTarget(host.mapToGlobal(QPoint(500, 350)));
    QCOMPARE(overlay.activeArea(), Qt::NoDockWidgetArea);

    overlay.finish();
    QVERIFY(!overlay.isVisible());
}

void QWidgetUiRefactorTests::qwidgetTranslationsAndDynamicSwitch()
{
    LanguageManager::instance().install(QStringLiteral("zh_CN"));
    QCOMPARE(LanguageManager::instance().currentLocale(), QStringLiteral("zh_CN"));

    // 1. 验证 DockDropOverlay / DraggableDockWidget（补齐 Q_OBJECT 后上下文生效）
    QCOMPARE(DockDropOverlay::tr("Left"), QStringLiteral("左侧"));
    QCOMPARE(DockDropOverlay::tr("Right"), QStringLiteral("右侧"));
    QCOMPARE(DockDropOverlay::tr("Top"), QStringLiteral("顶部"));
    QCOMPARE(DockDropOverlay::tr("Bottom"), QStringLiteral("底部"));

    QWidget host;
    DraggableDockWidget dock(QStringLiteral("SFTP"), &host);
    auto* closeBtn = dock.findChild<ElaIconButton*>(QStringLiteral("dockCloseButton"));
    auto* collapseBtn = dock.findChild<ElaIconButton*>(QStringLiteral("dockCollapseButton"));
    QVERIFY(closeBtn);
    QVERIFY(collapseBtn);
    QCOMPARE(closeBtn->toolTip(), QStringLiteral("关闭面板"));
    QCOMPARE(collapseBtn->toolTip(), QStringLiteral("收起面板"));

    // 2. 验证 SettingsPage / SessionPanel / TitleBarTabStrip / ElaColorDialog 中文译文
    SettingsPage settings;
    auto* settingsSearch = settings.findChild<ElaLineEdit*>();
    QVERIFY(settingsSearch);
    QCOMPARE(settingsSearch->placeholderText(), QStringLiteral("搜索设置…"));

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    SessionPanel panel(nullptr, dir.filePath(QStringLiteral("history.json")));
    panel.setPopoverMode(true);
    auto* sessionSearch = panel.findChild<ElaLineEdit*>();
    QVERIFY(sessionSearch);
    QCOMPARE(sessionSearch->placeholderText(), QStringLiteral("按名称或主机搜索..."));

    QCOMPARE(TitleBarTabStrip::tr("Close Others"), QStringLiteral("关闭其他"));
    QCOMPARE(QCoreApplication::translate("TerminalView", "Copy\tCtrl+Shift+C"),
             QStringLiteral("复制\tCtrl+Shift+C"));
    QCOMPARE(QCoreApplication::translate("TerminalPage", "No active terminal sessions"),
             QStringLiteral("暂无活动终端会话"));
    QCOMPARE(QCoreApplication::translate("MainWindow", "Edit session"),
             QStringLiteral("编辑会话"));
    QCOMPARE(ElaColorDialog::tr("编辑颜色"), QStringLiteral("编辑颜色"));

    // 3. 运行时切换到英文并验证实时重译
    LanguageManager::instance().switchLanguage(QStringLiteral("en"));
    QCOMPARE(LanguageManager::instance().currentLocale(), QStringLiteral("en"));
    QCOMPARE(closeBtn->toolTip(), QStringLiteral("Close panel"));
    QCOMPARE(collapseBtn->toolTip(), QStringLiteral("Collapse panel"));
    QCOMPARE(DockDropOverlay::tr("Left"), QStringLiteral("Left"));
    QCOMPARE(settingsSearch->placeholderText(), QStringLiteral("Search settings..."));
    QCOMPARE(sessionSearch->placeholderText(), QStringLiteral("Search by name or host..."));
    QCOMPARE(TitleBarTabStrip::tr("Close Others"), QStringLiteral("Close Others"));
    QCOMPARE(QCoreApplication::translate("TerminalView", "Copy\tCtrl+Shift+C"),
             QStringLiteral("Copy\tCtrl+Shift+C"));
    QCOMPARE(ElaColorDialog::tr("编辑颜色"), QStringLiteral("Edit Color"));
    QCOMPARE(ElaColorDialog::tr("确定"), QStringLiteral("OK"));
    QCOMPARE(ElaColorDialog::tr("色调"), QStringLiteral("Hue"));

    // 验证 ElaColorDialog 实际控件在英文模式下不残留硬编码中文
    ElaColorDialog colorDialog;
    QCOMPARE(colorDialog.windowTitle(), QStringLiteral("Edit Color"));
    QStringList colorDialogTexts;
    for (const auto* t : colorDialog.findChildren<ElaText*>())
        colorDialogTexts.append(t->text());
    for (const auto* b : colorDialog.findChildren<ElaPushButton*>())
        colorDialogTexts.append(b->text());
    QVERIFY(colorDialogTexts.contains(QStringLiteral("Edit Color")));
    QVERIFY(colorDialogTexts.contains(QStringLiteral("Basic colors")));
    QVERIFY(colorDialogTexts.contains(QStringLiteral("OK")));
    QVERIFY(colorDialogTexts.contains(QStringLiteral("Cancel")));

    // 4. 再切回简体中文，确认双向动态切换均正常
    LanguageManager::instance().switchLanguage(QStringLiteral("zh_CN"));
    QCOMPARE(closeBtn->toolTip(), QStringLiteral("关闭面板"));
    QCOMPARE(collapseBtn->toolTip(), QStringLiteral("收起面板"));
    QCOMPARE(settingsSearch->placeholderText(), QStringLiteral("搜索设置…"));
}

void QWidgetUiRefactorTests::elaSpinBoxUpdatesTextColorOnLiveThemeSwitch()
{
    auto& applier = NovaTerm::Ui::UiThemeApplier::instance();
    applier.applyTheme(QStringLiteral("dark"),
                       QStringLiteral("snow"),
                       QStringLiteral("midnight"),
                       QStringLiteral("theme"),
                       QStringLiteral("221.2 83.2% 53.3%"),
                       /*emitThemeMode=*/true);

    SettingsPage settings;
    auto* fontSpin = settings.findChild<ElaSpinBox*>();
    QVERIFY(fontSpin);
    auto* edit = fontSpin->findChild<QLineEdit*>();
    QVERIFY(edit);

    // 实时由深色切浅色（模拟设置弹窗打开期间切换色彩模式）
    applier.applyTheme(QStringLiteral("light"),
                       QStringLiteral("snow"),
                       QStringLiteral("midnight"),
                       QStringLiteral("theme"),
                       QStringLiteral("221.2 83.2% 53.3%"),
                       /*emitThemeMode=*/true);

    const QColor expectedLight = ElaThemeColor(ElaThemeType::Light, BasicText);
    QCOMPARE(fontSpin->palette().color(QPalette::Text), expectedLight);
    QCOMPARE(edit->palette().color(QPalette::Text), expectedLight);
    QVERIFY(edit->styleSheet().contains(expectedLight.name(QColor::HexRgb), Qt::CaseInsensitive));
    QVERIFY(expectedLight.lightness() < 128);

    // 再切回深色，确认双向刷新正常
    applier.applyTheme(QStringLiteral("dark"),
                       QStringLiteral("snow"),
                       QStringLiteral("midnight"),
                       QStringLiteral("theme"),
                       QStringLiteral("221.2 83.2% 53.3%"),
                       /*emitThemeMode=*/true);

    const QColor expectedDark = ElaThemeColor(ElaThemeType::Dark, BasicText);
    QCOMPARE(fontSpin->palette().color(QPalette::Text), expectedDark);
    QCOMPARE(edit->palette().color(QPalette::Text), expectedDark);
    QVERIFY(edit->styleSheet().contains(expectedDark.name(QColor::HexRgb), Qt::CaseInsensitive));
    QVERIFY(expectedDark.lightness() > 128);
}

void QWidgetUiRefactorTests::disabledSpinBoxPaintDoesNotRestyleEditor()
{
    struct StyleObserver final : QObject {
        int changes{0};
        bool eventFilter(QObject*, QEvent* event) override
        {
            if (event->type() == QEvent::StyleChange)
                ++changes;
            return false;
        }
    } observer;

    ElaSpinBox spin;
    auto* edit = spin.findChild<QLineEdit*>();
    QVERIFY(edit);
    spin.setEnabled(false);
    spin.ensurePolished();
    const QColor disabled = ElaThemeColor(eTheme->getThemeMode(), BasicTextDisable);
    QCOMPARE(spin.palette().color(QPalette::Disabled, QPalette::Text), disabled);
    edit->installEventFilter(&observer);
    // 同步触发绘制，避免依赖窗口系统的帧率或等待时间。
    QVERIFY(!spin.grab().isNull());
    QCOMPARE(observer.changes, 0);
}

QTEST_MAIN(QWidgetUiRefactorTests)
#include "QWidgetUiRefactorTests.moc"
