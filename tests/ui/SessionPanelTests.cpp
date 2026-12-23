/**
 * @file   SessionPanelTests.cpp
 * @brief  会话历史面板的选区与状态保持回归测试。
 *
 * 覆盖 `SessionPanel::showItemContextMenu` 的多选保持：在
 * `ExtendedSelection` 下 `setCurrentItem` 等价于 ClearAndSelect，无修饰键的
 * 右键会清掉已有的多选。右键点中**未选中**条目时才应切换选区，点在已选条目上
 * 必须保持原选区 —— 否则「Ctrl+A 选中一批 → 右键其中一项 → 编辑」会把整批选区
 * 静默销毁，且同一控件上按 Delete 键删除整批、右键删除却只有一条，两条路径互相
 * 矛盾。
 */
#include "ui/widgets/SessionPanel.h"
#include "ui/pages/SessionPage.h"
#include "session/RuntimeConfigCodec.h"
#include "transport/serialport_info.h"

#include "ElaTreeWidget.h"
#include "ElaLineEdit.h"
#include "ElaComboBox.h"
#include "ElaCheckBox.h"
#include "ElaPushButton.h"
#include "ui/widgets/MessagePrompts.h"

#include <QTemporaryDir>
#include <QDockWidget>
#include <QMainWindow>
#include <QToolButton>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QtTest>

#include <algorithm>
#include <memory>

namespace {

// 显式注入临时历史路径；Qt test mode 在部分平台不遵循 XDG_DATA_HOME。
struct ScopedAppDataIsolation
{
    QString historyPath() const { return _dir.filePath(QStringLiteral("session-history.json")); }
    QTemporaryDir _dir;
};

} // namespace

class SessionPanelTests final : public QObject
{
    Q_OBJECT

private slots:
    void contextMenuOnSelectedRowKeepsMultiSelection();
    void contextMenuOnUnselectedRowMovesCurrent();
    void contextMenuOnGroupRowDoesNothing();
    void serialCommandSettingsRoundTripThroughFormAndHistory();
    void relaxedPreferenceFollowsHistoryEntry();
    void serialDeviceChangesRefreshAvailablePorts();
#ifdef Q_OS_WIN
    void serialRemovalPrecedesDebouncedArrival();
#endif
    void compactLayoutRespectsManualChoice();
    void compactDockRestoresWidth();
    void manualSshReconnectRestoresSavedConfiguration();
    void sshPasswordVisibilityCanBeToggled();
    void runtimeConfigCodecRoundTripAndBounds();

private:
    // 在树里造出 group -> leaf 的结构，并返回按顺序排列的叶子节点。
    static QList<QTreeWidgetItem*> populate(QTreeWidget* tree)
    {
        auto* group = new QTreeWidgetItem(tree);
        group->setText(0, QStringLiteral("SSH"));
        group->setData(0, Qt::UserRole, QString()); // 分组不带会话 UUID
        QList<QTreeWidgetItem*> leaves;
        for (int i = 0; i < 3; ++i) {
            auto* leaf = new QTreeWidgetItem(group);
            leaf->setText(0, QStringLiteral("session-%1").arg(i));
            leaf->setData(0, Qt::UserRole,
                          QStringLiteral("00000000-0000-4000-8000-00000000000%1")
                              .arg(i));
            leaves.append(leaf);
        }
        group->setExpanded(true);
        return leaves;
    }
};

void SessionPanelTests::compactDockRestoresWidth()
{
    ScopedAppDataIsolation isolation;
    QMainWindow window;
    window.resize(1200, 600);
    window.setCentralWidget(new QWidget);
    auto* dock = new QDockWidget(&window);
    dock->setTitleBarWidget(new QWidget);
    auto* panel = new SessionPanel(dock, isolation.historyPath());
    dock->setWidget(panel);
    window.addDockWidget(Qt::LeftDockWidgetArea, dock);
    connect(panel, &SessionPanel::panelWidthChangeRequested, &window, [&](int width) {
        window.resizeDocks({dock}, {width}, Qt::Horizontal);
    });
    window.show();
    QApplication::processEvents();
    panel->setExpandedWidth(320);
    QTRY_COMPARE(panel->width(), 320);
    panel->adaptToAvailableWidth(800);
    QApplication::processEvents();
    panel->adaptToAvailableWidth(1200);
    QApplication::processEvents();
    QCOMPARE(panel->width(), 320);
}

void SessionPanelTests::compactLayoutRespectsManualChoice()
{
    ScopedAppDataIsolation isolation;
    SessionPanel panel(nullptr, isolation.historyPath());
    panel.resize(260, 600);
    panel.adaptToAvailableWidth(800);
    QVERIFY(panel.isCollapsed());
    QVERIFY(!panel.userCollapsed());
    panel.adaptToAvailableWidth(910);
    QVERIFY(panel.isCollapsed());
    panel.adaptToAvailableWidth(1000);
    QVERIFY(!panel.isCollapsed());
    panel.resize(260, 600);
    panel.adaptToAvailableWidth(800);
    panel.setCollapsed(false);
    panel.resize(260, 600);
    panel.adaptToAvailableWidth(810);
    QVERIFY(!panel.isCollapsed());
    panel.setCollapsed(true);
    panel.adaptToAvailableWidth(1100);
    QVERIFY(panel.userCollapsed());
}

void SessionPanelTests::manualSshReconnectRestoresSavedConfiguration()
{
    ScopedAppDataIsolation isolation;
    SshConfig saved;
    saved.host = "fixture.invalid"; saved.username = "manual-user";
    saved.port = 2222; saved.authMethod = "publickey";
    saved.privateKeyPath = "fixture-key-never-opened"; saved.label = "Manual SSH";
    saved.interactiveShellKind = "posix";
    {
        SessionPanel panel(nullptr, isolation.historyPath());
        panel.recordSsh(saved);
    }
    SessionPanel restored(nullptr, isolation.historyPath());
    auto* tree = restored.findChild<ElaTreeWidget*>();
    QVERIFY(tree && tree->topLevelItemCount() == 1);
    auto* leaf = tree->topLevelItem(0)->child(0); QVERIFY(leaf);
    QSignalSpy reconnected(&restored, &SessionPanel::sshReconnectRequested);
    tree->itemDoubleClicked(leaf, 0);
    QCOMPARE(reconnected.size(), 1);
    const auto actual = reconnected.first().first().value<SshConfig>();
    QCOMPARE(actual.host, saved.host); QCOMPARE(actual.username, saved.username);
    QCOMPARE(actual.port, saved.port); QCOMPARE(actual.authMethod, saved.authMethod);
    QCOMPARE(actual.privateKeyPath, saved.privateKeyPath); QCOMPARE(actual.label, saved.label);
    QCOMPARE(actual.interactiveShellKind, saved.interactiveShellKind);
}

void SessionPanelTests::sshPasswordVisibilityCanBeToggled()
{
    const QByteArray secret = QByteArrayLiteral("fixture-password");
    SessionPage page;
    page.applyRuntimeConfig(NovaTerm::RuntimeConfigCodec::fromSsh(SshConfig{}), secret);
    page.resize(800, 640);
    page.show();

    const auto edits = page.findChildren<ElaLineEdit*>();
    const auto password = std::find_if(edits.cbegin(), edits.cend(), [&secret](const auto* edit) {
        return edit->text() == QString::fromUtf8(secret);
    });
    QVERIFY(password != edits.cend());
    QVERIFY((*password)->isVisible());
    QCOMPARE((*password)->echoMode(), QLineEdit::Password);

    (*password)->setFocus(Qt::MouseFocusReason);
    const auto buttons = (*password)->findChildren<QToolButton*>();
    const auto toggleButton = std::find_if(buttons.cbegin(), buttons.cend(), [](const auto* button) {
        return button->toolTip() == QStringLiteral("Show password");
    });
    QVERIFY(toggleButton != buttons.cend());
    auto* toggle = *toggleButton;
    QVERIFY(toggle->isVisible());
    for (const auto* button : buttons) {
        if (button != toggle && button->isVisible())
            QVERIFY(toggle->x() > button->x());
    }
    QTest::mouseClick(toggle, Qt::LeftButton);
    QCOMPARE((*password)->echoMode(), QLineEdit::Normal);
    QCOMPARE((*password)->displayText(), QString::fromUtf8(secret));
    QTest::mouseClick(toggle, Qt::LeftButton);
    QCOMPARE((*password)->echoMode(), QLineEdit::Password);
    QCOMPARE((*password)->text(), QString::fromUtf8(secret));

    const auto combos = page.findChildren<ElaComboBox*>();
    const auto auth = std::find_if(combos.cbegin(), combos.cend(), [](const auto* combo) {
        return combo->findData(QStringLiteral("publickey")) >= 0;
    });
    QVERIFY(auth != combos.cend());
    QTest::mouseClick(toggle, Qt::LeftButton);
    (*auth)->setCurrentIndex((*auth)->findData(QStringLiteral("publickey")));
    QVERIFY(!toggle->isVisible());
    (*auth)->setCurrentIndex((*auth)->findData(QStringLiteral("password")));
    QVERIFY(toggle->isVisible());
    QCOMPARE((*password)->echoMode(), QLineEdit::Password);
}

void SessionPanelTests::runtimeConfigCodecRoundTripAndBounds()
{
    namespace Codec = NovaTerm::RuntimeConfigCodec;

    // 1. LocalShell 编码：裁剪首尾空白并保留 shellType。
    const RuntimeConfig local = Codec::fromLocalShell(
        2, QStringLiteral(" Ubuntu "), QStringLiteral(" Dev Shell "), QStringLiteral(" /tmp "));
    QCOMPARE(local.transportKind, TransportKind::LocalShell);
    QCOMPARE(local.title, QStringLiteral("Dev Shell"));
    QCOMPARE(local.transport.value(QStringLiteral("shellType")).toInt(), 2);
    QCOMPARE(local.transport.value(QStringLiteral("wslDistribution")).toString(),
             QStringLiteral("Ubuntu"));
    QCOMPARE(local.transport.value(QStringLiteral("workingDirectory")).toString(),
             QStringLiteral("/tmp"));

    // 2. SSH 编码绝不泄漏密码/私钥口令；sshSecretBytes 按 authMethod 区分。
    SshConfig ssh;
    ssh.host = QStringLiteral("10.0.0.10");
    ssh.username = QStringLiteral("alice");
    ssh.port = 2222;
    ssh.authMethod = QStringLiteral("password");
    ssh.password = QStringLiteral("top-secret-password");
    ssh.keyPassphrase = QStringLiteral("top-secret-passphrase");
    ssh.privateKeyPath = QStringLiteral("/home/alice/.ssh/id_ed25519");
    ssh.terminalType = QStringLiteral("xterm-256color");
    ssh.interactiveShellKind = QStringLiteral("posix");
    ssh.keepAliveSeconds = 45;
    ssh.label = QStringLiteral("Prod");

    const RuntimeConfig sshRuntime = Codec::fromSsh(ssh);
    QVERIFY(!sshRuntime.transport.contains(QStringLiteral("password")));
    QVERIFY(!sshRuntime.transport.contains(QStringLiteral("keyPassphrase")));
    QVERIFY(!sshRuntime.transport.contains(QStringLiteral("passphrase")));
    QCOMPARE(Codec::sshSecretBytes(ssh), QByteArrayLiteral("top-secret-password"));
    ssh.authMethod = QStringLiteral("publickey");
    QCOMPARE(Codec::sshSecretBytes(ssh), QByteArrayLiteral("top-secret-passphrase"));

    const SshConfig decodedSsh = Codec::toSsh(sshRuntime, Codec::DecodeMode::Strict);
    QCOMPARE(decodedSsh.host, ssh.host);
    QCOMPARE(decodedSsh.username, ssh.username);
    QCOMPARE(decodedSsh.port, quint16{2222});
    QCOMPARE(decodedSsh.authMethod, QStringLiteral("password"));
    QCOMPARE(decodedSsh.keepAliveSeconds, 45);
    QVERIFY(decodedSsh.password.isEmpty());
    QVERIFY(decodedSsh.keyPassphrase.isEmpty());

    // 3. Strict vs WithDefaults 缺省字段语义。
    RuntimeConfig partialSsh;
    partialSsh.transportKind = TransportKind::Ssh;
    partialSsh.transport = {
        {QStringLiteral("host"), QStringLiteral("10.0.0.11")},
        {QStringLiteral("username"), QStringLiteral("bob")}
    };
    const SshConfig strictSsh = Codec::toSsh(partialSsh, Codec::DecodeMode::Strict);
    QCOMPARE(strictSsh.port, quint16{0});
    QVERIFY(strictSsh.authMethod.isEmpty());
    QVERIFY(!strictSsh.isValid());
    const SshConfig defaultSsh = Codec::toSsh(partialSsh, Codec::DecodeMode::WithDefaults);
    QCOMPARE(defaultSsh.port, quint16{22});
    QCOMPARE(defaultSsh.authMethod, QStringLiteral("password"));
    QCOMPARE(defaultSsh.terminalType, QStringLiteral("xterm-256color"));
    QCOMPARE(defaultSsh.keepAliveSeconds, 30);
    QCOMPARE(strictSsh.keepAliveSeconds, defaultSsh.keepAliveSeconds);
    partialSsh.transport.insert(QStringLiteral("keepAliveSeconds"), 0);
    QCOMPARE(Codec::toSsh(partialSsh).keepAliveSeconds, 0);

    // 4. 越界与非法端口不得截断回绕（例如 70000 绝不能静默变成 4464）。
    for (const QVariant& badPort : {QVariant(0), QVariant(-1), QVariant(70000), QVariant(QStringLiteral("abc"))}) {
        RuntimeConfig badSsh = partialSsh;
        badSsh.transport.insert(QStringLiteral("port"), badPort);
        QCOMPARE(Codec::toSsh(badSsh, Codec::DecodeMode::WithDefaults).port, quint16{0});
        QCOMPARE(Codec::toSsh(badSsh, Codec::DecodeMode::Strict).port, quint16{0});

        RuntimeConfig badTelnet;
        badTelnet.transportKind = TransportKind::Telnet;
        badTelnet.transport = {
            {QStringLiteral("host"), QStringLiteral("10.0.0.12")},
            {QStringLiteral("port"), badPort}
        };
        const TelnetConfig decodedBadTelnet = Codec::toTelnet(badTelnet);
        QCOMPARE(decodedBadTelnet.port, quint16{0});
        QVERIFY(!decodedBadTelnet.isValid());
    }

    // 5. Serial 与 Telnet 编解码往返及默认模式差异。
    RuntimeConfig partialSerial;
    partialSerial.transportKind = TransportKind::Serial;
    partialSerial.transport = {{QStringLiteral("portName"), QStringLiteral("COM9")}};
    QCOMPARE(Codec::toSerial(partialSerial, Codec::DecodeMode::Strict).baudRate, 0);
    QVERIFY(!Codec::toSerial(partialSerial, Codec::DecodeMode::Strict).isValid());
    const SerialConfig defaultSerial = Codec::toSerial(partialSerial, Codec::DecodeMode::WithDefaults);
    QCOMPARE(defaultSerial.baudRate, 115200);
    QCOMPARE(defaultSerial.dataBits, QSerialPort::Data8);
    QVERIFY(defaultSerial.isValid());

    TelnetConfig telnet;
    telnet.host = QStringLiteral("10.0.0.13");
    telnet.port = 2323;
    telnet.terminalType = QStringLiteral("vt100");
    telnet.naws = false;
    telnet.binaryMode = true;
    telnet.keepAliveSeconds = 60;
    telnet.label = QStringLiteral("Switch");
    const TelnetConfig roundTrippedTelnet = Codec::toTelnet(Codec::fromTelnet(telnet));
    QCOMPARE(roundTrippedTelnet.host, telnet.host);
    QCOMPARE(roundTrippedTelnet.port, telnet.port);
    QCOMPARE(roundTrippedTelnet.terminalType, telnet.terminalType);
    QCOMPARE(roundTrippedTelnet.naws, telnet.naws);
    QCOMPARE(roundTrippedTelnet.binaryMode, telnet.binaryMode);
    QCOMPARE(roundTrippedTelnet.keepAliveSeconds, telnet.keepAliveSeconds);
    QCOMPARE(roundTrippedTelnet.label, telnet.label);
}

#ifdef Q_OS_WIN
void SessionPanelTests::serialRemovalPrecedesDebouncedArrival()
{
    struct Monitor : SerialPortInfo { using SerialPortInfo::nativeEvent; } monitor;
    monitor.registerUsingSerialPort("COM999:fixture");
    QSignalSpy disconnected(&monitor, &SerialPortInfo::disconnected);
    struct {
        DWORD size, type, reserved;
        wchar_t name[7];
    } port{sizeof(port), DBT_DEVTYP_PORT, 0, L"COM999"};
    MSG event{};
    event.message = WM_DEVICECHANGE;
    event.wParam = DBT_DEVICEREMOVECOMPLETE;
    event.lParam = reinterpret_cast<LPARAM>(&port);
    monitor.nativeEvent("windows_generic_MSG", &event, nullptr);
    event.wParam = DBT_DEVICEARRIVAL;
    monitor.nativeEvent("windows_generic_MSG", &event, nullptr);
    QCOMPARE(disconnected.count(), 1);
    QCOMPARE(disconnected.first().first().toString(), QStringLiteral("COM999:fixture"));
}
#endif

void SessionPanelTests::serialDeviceChangesRefreshAvailablePorts()
{
    SessionPage page;
    page.selectTransport(TransportKind::Serial);
    auto* ports = page.findChild<ElaMultiSelectComboBox*>();
    auto* monitor = page.findChild<SerialPortInfo*>();
    QVERIFY(ports && monitor);

    monitor->update({QStringLiteral("COM2:Adapter"), QStringLiteral("COM4:Other")});
    QCOMPARE(ports->count(), 2);
    ports->setCurrentSelection(QList<int>{0, 1});

    monitor->update({QStringLiteral("COM4:Renamed"), QStringLiteral("COM6:New")});
    QCOMPARE(ports->count(), 2);
    QCOMPARE(ports->itemText(0), QStringLiteral("COM4:Renamed"));
    QCOMPARE(ports->itemText(1), QStringLiteral("COM6:New"));
    QCOMPARE(ports->getCurrentSelectionIndex(), QList<int>{0});

    monitor->update({});
    QCOMPARE(ports->count(), 0);
    QVERIFY(ports->getCurrentSelectionIndex().isEmpty());
    QCOMPARE(ports->placeholderText(), QStringLiteral("No serial ports detected"));

    monitor->update({QStringLiteral("COM2:Adapter")});
    QCOMPARE(ports->count(), 1);
    QVERIFY(ports->getCurrentSelectionIndex().isEmpty());
}

void SessionPanelTests::relaxedPreferenceFollowsHistoryEntry()
{
    ScopedAppDataIsolation isolation;
    SerialConfig config;
    config.portName = QStringLiteral("fake-history-port");
    QObject first, second;
    SessionId id;
    {
        SessionPanel panel(nullptr, isolation.historyPath());
        id = panel.recordSerial(config);
        panel.bindHistory(&first, id);
        QVERIFY(!panel.relaxedPreference(&first));
        panel.setRelaxedPreference(&first, true);
    }
    {
        SessionPanel restored(nullptr, isolation.historyPath());
        auto* tree = restored.findChild<ElaTreeWidget*>();
        QVERIFY(tree && tree->topLevelItemCount() == 1);
        QSignalSpy spy(&restored, &SessionPanel::serialReconnectRequested);
        tree->itemDoubleClicked(tree->topLevelItem(0)->child(0), 0);
        QCOMPARE(spy.size(), 1);
        QCOMPARE(spy.first().last().toUuid(), id);
        restored.bindHistory(&second, id);
        QVERIFY(restored.relaxedPreference(&second));
        QVERIFY(!restored.relaxedPreference(&first));
        restored.setRelaxedPreference(&second, false);
    }
    SessionPanel reopened(nullptr, isolation.historyPath());
    reopened.bindHistory(&first, id);
    QCOMPARE(reopened.boundHistoryId(&first), id);
    QVERIFY(!reopened.relaxedPreference(&first));
    reopened.setRelaxedPreference(&first, true);
    config.portName += QStringLiteral("-other");
    reopened.updateSerial(id, config);
    QVERIFY(reopened.boundHistoryId(&first).isNull());
    reopened.setRelaxedPreference(&first, true);
    reopened.bindHistory(&second, id);
    QCOMPARE(reopened.boundHistoryId(&second), id);
    QVERIFY(!reopened.relaxedPreference(&second));

    SessionPanel edited(nullptr, isolation.historyPath());
    auto* tree = edited.findChild<ElaTreeWidget*>();
    QVERIFY(tree && tree->topLevelItemCount() == 1);
    QCOMPARE(tree->topLevelItem(0)->childCount(), 1);
    QSignalSpy reconnect(&edited, &SessionPanel::serialReconnectRequested);
    tree->itemDoubleClicked(tree->topLevelItem(0)->child(0), 0);
    QCOMPARE(reconnect.size(), 1);
    QCOMPARE(reconnect.first().last().toUuid(), id);
    QCOMPARE(reconnect.first().first().value<SerialConfig>().portName, config.portName);
}

void SessionPanelTests::serialCommandSettingsRoundTripThroughFormAndHistory()
{
    ScopedAppDataIsolation isolation;
    RuntimeConfig runtime;
    runtime.transportKind = TransportKind::Serial;
    runtime.transport = {
        {QStringLiteral("portName"), QStringLiteral("fake-serial-never-opened")},
        {QStringLiteral("baudRate"), 115200},
        {QStringLiteral("interactivePromptPattern"), QStringLiteral("^device> $")},
        {QStringLiteral("interactiveLineEnding"), QStringLiteral("crlf")},
        {QStringLiteral("interactiveRemoteEcho"), false}};
    SerialConfig emitted;
    {
        SessionPage page;
        page.applyRuntimeConfig(runtime);
        auto* ports = page.findChild<ElaMultiSelectComboBox*>();
        auto* monitor = page.findChild<SerialPortInfo*>();
        QVERIFY(ports && monitor);
        monitor->update({QStringLiteral("COM2:Other")});
        QCOMPARE(ports->count(), 2);
        QCOMPARE(ports->getCurrentSelection(),
                 QStringList{QStringLiteral("fake-serial-never-opened (unavailable)")});
        auto* pattern = page.findChild<ElaLineEdit*>(QStringLiteral("serialMcpPromptPattern"));
        auto* ending = page.findChild<ElaComboBox*>(QStringLiteral("serialMcpLineEnding"));
        auto* echo = page.findChild<ElaCheckBox*>(QStringLiteral("serialMcpRemoteEcho"));
        auto* confirm = page.findChild<ElaPushButton*>(QStringLiteral("sessionConfirmButton"));
        QVERIFY(pattern && ending && echo && confirm);
        QCOMPARE(pattern->text(), QStringLiteral("^device> $"));
        QCOMPARE(ending->currentData().toString(), QStringLiteral("crlf"));
        QVERIFY(!echo->isChecked());
        QSignalSpy requested(&page, &SessionPage::serialSessionRequested);
        confirm->click();
        QCOMPARE(requested.size(), 1);
        emitted = requested.first().first().value<SerialConfig>();
        QCOMPARE(emitted.portName, QStringLiteral("fake-serial-never-opened"));
        QCOMPARE(emitted.interactivePromptPattern, pattern->text());
        QCOMPARE(emitted.interactiveLineEnding, QStringLiteral("crlf"));
        QVERIFY(!emitted.interactiveRemoteEcho);
        auto panel = std::make_unique<SessionPanel>(nullptr, isolation.historyPath());
        panel->recordSerial(emitted);
    }
    // 重建面板后双击历史条目，不打开真实端口，只核对发出的重连配置。
    SessionPanel restored(nullptr, isolation.historyPath());
    auto* tree = restored.findChild<ElaTreeWidget*>();
    QVERIFY(tree && tree->topLevelItemCount() == 1);
    auto* leaf = tree->topLevelItem(0)->child(0);
    QVERIFY(leaf);
    QSignalSpy reconnected(&restored, &SessionPanel::serialReconnectRequested);
    tree->itemDoubleClicked(leaf, 0);
    QCOMPARE(reconnected.size(), 1);
    const auto actual = reconnected.first().first().value<SerialConfig>();
    QCOMPARE(actual.interactivePromptPattern, emitted.interactivePromptPattern);
    QCOMPARE(actual.interactiveLineEnding, emitted.interactiveLineEnding);
    QCOMPARE(actual.interactiveRemoteEcho, emitted.interactiveRemoteEcho);
}

void SessionPanelTests::contextMenuOnSelectedRowKeepsMultiSelection()
{
    ScopedAppDataIsolation isolation;
    auto panel = std::make_unique<SessionPanel>(nullptr, isolation.historyPath());
    auto* tree = panel->findChild<ElaTreeWidget*>();
    QVERIFY(tree != nullptr);
    QCOMPARE(tree->selectionMode(), QAbstractItemView::ExtendedSelection);

    const auto leaves = populate(tree);
    // 注意：只能用 setSelected 建立多选。setCurrentItem 在 ExtendedSelection 下
    // 本身就是 ClearAndSelect —— 用它来「准备」多选会把选区打回 1，那正是本
    // 用例要检的失效模式本身，不能自己踩进去造出假阳性。
    for (QTreeWidgetItem* leaf : leaves)
        leaf->setSelected(true);
    QCOMPARE(tree->selectedItems().size(), 3);

    // 右键命中**已选中**的第二行：选区必须原样保留。
    const QPoint position = tree->visualItemRect(leaves.at(1)).center();
    tree->customContextMenuRequested(position);

    QCOMPARE(tree->selectedItems().size(), 3);

    // 弹出的菜单是 _tree 的子对象，随面板一起销毁，不留悬挂窗口。
    panel.reset();
}

void SessionPanelTests::contextMenuOnUnselectedRowMovesCurrent()
{
    ScopedAppDataIsolation isolation;
    auto panel = std::make_unique<SessionPanel>(nullptr, isolation.historyPath());
    auto* tree = panel->findChild<ElaTreeWidget*>();
    QVERIFY(tree != nullptr);

    const auto leaves = populate(tree);
    // 只选中第一行，右键点第三行。
    leaves.at(0)->setSelected(true);
    QCOMPARE(tree->selectedItems().size(), 1);

    const QPoint position = tree->visualItemRect(leaves.at(2)).center();
    tree->customContextMenuRequested(position);

    // 未选中时必须切换选区到被点中的那一行。
    QCOMPARE(tree->selectedItems().size(), 1);
    QCOMPARE(tree->currentItem(), leaves.at(2));

    panel.reset();
}

void SessionPanelTests::contextMenuOnGroupRowDoesNothing()
{
    ScopedAppDataIsolation isolation;
    auto panel = std::make_unique<SessionPanel>(nullptr, isolation.historyPath());
    auto* tree = panel->findChild<ElaTreeWidget*>();
    QVERIFY(tree != nullptr);

    const auto leaves = populate(tree);
    for (QTreeWidgetItem* leaf : leaves)
        leaf->setSelected(true);
    QTreeWidgetItem* group = tree->topLevelItem(0);
    QVERIFY(group != nullptr);

    // 分组行不带会话 UUID，必须被跳过：不弹菜单、不动当前项、不清选区。
    const QPoint position = tree->visualItemRect(group).center();
    tree->customContextMenuRequested(position);

    QCOMPARE(tree->selectedItems().size(), 3);
    QVERIFY(tree->currentItem() == nullptr || tree->currentItem() != group);

    panel.reset();
}

QTEST_MAIN(SessionPanelTests)

#include "SessionPanelTests.moc"
