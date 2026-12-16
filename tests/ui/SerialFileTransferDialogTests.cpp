/** @file SerialFileTransferDialogTests.cpp @brief 串口传输窗口状态与生命周期测试。 */
#include "ui/widgets/SerialFileTransferDialog.h"
#include "ui/widgets/SerialTransferForm.h"
#include "ui/widgets/SerialTransferPanel.h"
#include "session/transfer/SerialFileTransferController.h"
#include "ElaApplication.h"
#include "ElaCheckBox.h"
#include "ElaComboBox.h"
#include "ElaIconButton.h"
#include "ElaRadioButton.h"
#include "ElaLineEdit.h"
#include "ElaProgressBar.h"
#include "ElaPushButton.h"
#include "ElaText.h"
#include <QApplication>
#include <QPointer>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

namespace {

/** @brief 通过测试角色定位控件，不改变 Ela 样式使用的对象名称。 */
template<class Widget>
Widget* transferControl(QWidget& dialog, const char* role)
{
    for (auto* widget : dialog.findChildren<Widget*>()) {
        if (widget->property("serialTransferRole").toString() == QLatin1String(role))
            return widget;
    }
    return nullptr;
}

} // namespace

class SerialFileTransferDialogTests final : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase() { eApp->init(); }

    void remoteRzRequiresExplicitZmodemSend()
    {
        SerialFileTransferController controller({});
        SerialFileTransferDialog dialog(&controller, NovaTerm::FileTransfer::Direction::Send);
        SerialTransferPanel panel;
        panel.setSessionContext(QStringLiteral("COM6"), &controller);
        auto* mainRz = transferControl<ElaCheckBox>(dialog, "startRemoteRz");
        auto* sideRz = transferControl<ElaCheckBox>(panel, "startRemoteRz");
        for (auto* box : {mainRz, sideRz}) {
            QVERIFY(box && !box->isHidden() && !box->isChecked());
            box->setChecked(true);
        }
        QVERIFY(!sideRz->toolTip().isEmpty());

        auto* dialogProtocol = transferControl<ElaComboBox>(dialog, "transferProtocol");
        dialogProtocol->setCurrentIndex(0);
        QVERIFY(mainRz->isHidden() && !mainRz->isChecked());
        dialogProtocol->setCurrentIndex(4);
        QVERIFY(!mainRz->isHidden() && !mainRz->isChecked());
        mainRz->setChecked(true);
        dialog.setDirection(NovaTerm::FileTransfer::Direction::Receive);
        QVERIFY(mainRz->isHidden() && !mainRz->isChecked());

        panel.setSessionContext(QStringLiteral("COM7"), &controller);
        QVERIFY(!sideRz->isChecked());
        sideRz->setChecked(true);
        auto* panelProtocol = transferControl<ElaComboBox>(panel, "panelProtocol");
        panelProtocol->setCurrentIndex(0);
        QVERIFY(sideRz->isHidden() && !sideRz->isChecked());
        panelProtocol->setCurrentIndex(4);
        QVERIFY(!sideRz->isHidden() && !sideRz->isChecked());
        sideRz->setChecked(true);
        transferControl<ElaRadioButton>(panel, "panelReceive")->setChecked(true);
        QVERIFY(sideRz->isHidden() && !sideRz->isChecked());

        // 外部（完整窗口）发起接收时，侧边面板应同步隐藏并取消勾选 startRemoteRz。
        transferControl<ElaRadioButton>(panel, "panelSend")->setChecked(true);
        QVERIFY(!sideRz->isHidden() && !sideRz->isChecked());
        sideRz->setChecked(true);
        SerialTransferProgress externalReceive;
        externalReceive.active = true;
        externalReceive.transferId = 9;
        externalReceive.direction = NovaTerm::FileTransfer::Direction::Receive;
        controller.activeChanged(true);
        controller.progressChanged(externalReceive);
        QVERIFY(sideRz->isHidden() && !sideRz->isChecked() && !sideRz->isEnabled());
        controller.activeChanged(false);
        QVERIFY(sideRz->isHidden() && !sideRz->isChecked());

        // 表单构造仅在 ZMODEM 发送时保留 startRemoteRz。
        NovaTerm::Ui::SerialTransferForm::Input input;
        input.protocol = SerialTransferProtocol::Zmodem;
        input.direction = NovaTerm::FileTransfer::Direction::Send;
        input.files = {QStringLiteral("a.bin")};
        input.startRemoteRz = true;
        SerialTransferRequest request;
        QVERIFY(NovaTerm::Ui::SerialTransferForm::buildRequest(input, &request).isEmpty());
        QVERIFY(request.startRemoteRz);
        input.protocol = SerialTransferProtocol::Ymodem;
        QVERIFY(NovaTerm::Ui::SerialTransferForm::buildRequest(input, &request).isEmpty());
        QVERIFY(!request.startRemoteRz);
    }

    void protocolControlsFollowReceiveMode()
    {
        SerialFileTransferController controller({});
        SerialFileTransferDialog dialog(&controller,
            NovaTerm::FileTransfer::Direction::Receive);
        auto* protocol = transferControl<ElaComboBox>(dialog, "transferProtocol");
        auto* size = transferControl<ElaLineEdit>(dialog, "transferExpectedSize");
        QVERIFY(protocol);
        QVERIFY(size);
        QCOMPARE(protocol->count(), 5);
        QCOMPARE(protocol->objectName(), QStringLiteral("ElaComboBox"));
        QCOMPARE(size->objectName(), QStringLiteral("ElaLineEdit"));
        QCOMPARE(transferControl<ElaPushButton>(dialog, "transferStart")->objectName(),
                 QStringLiteral("ElaPushButton"));
        QCOMPARE(transferControl<ElaProgressBar>(dialog, "transferProgress")->objectName(),
                 QStringLiteral("ElaProgressBar"));
        protocol->setCurrentIndex(0);
        QVERIFY(!size->isHidden());
        protocol->setCurrentIndex(4);
        QVERIFY(size->isHidden());
        dialog.setDirection(NovaTerm::FileTransfer::Direction::Send);
        protocol->setCurrentIndex(0);
        QVERIFY(size->isHidden());
        QVERIFY(!dialog.isModal());
    }

    void preparingLocksSetupAndUnknownLengthIsBusy()
    {
        SerialFileTransferController controller({});
        SerialFileTransferDialog dialog(&controller,
            NovaTerm::FileTransfer::Direction::Send);
        SerialTransferProgress progress;
        progress.active = true;
        progress.preparing = true;
        progress.transferredBytes = 17;
        controller.activeChanged(true);
        controller.progressChanged(progress);
        QVERIFY(!transferControl<ElaComboBox>(dialog, "transferProtocol")->isEnabled());
        QVERIFY(!transferControl<ElaComboBox>(dialog, "transferDirection")->isEnabled());
        QVERIFY(!transferControl<ElaCheckBox>(dialog, "startRemoteRz")->isEnabled());
        QVERIFY(!transferControl<ElaPushButton>(dialog, "transferStart")->isEnabled());
        QVERIFY(transferControl<ElaPushButton>(dialog, "transferCancel")->isEnabled());
        auto* bar = transferControl<ElaProgressBar>(dialog, "transferProgress");
        QCOMPARE(bar->minimum(), 0);
        QCOMPARE(bar->maximum(), 0);
        progress.preparing = false;
        progress.totalBytes = 0xffffffffULL;
        progress.transferredBytes = 0x80000000ULL;
        controller.progressChanged(progress);
        QCOMPARE(bar->maximum(), 1000);
        QVERIFY(bar->value() >= 499 && bar->value() <= 501);
        controller.activeChanged(false);
        QVERIFY(transferControl<ElaComboBox>(dialog, "transferProtocol")->isEnabled());
        QVERIFY(!transferControl<ElaPushButton>(dialog, "transferCancel")->isEnabled());
    }

    void controllerDestructionClosesWindowSafely()
    {
        auto controller = std::make_unique<SerialFileTransferController>(
            SerialFileTransferController::Channel{});
        SerialFileTransferDialog dialog(controller.get(),
            NovaTerm::FileTransfer::Direction::Receive);
        QCOMPARE(dialog.controller(), controller.get());
        dialog.show();
        QVERIFY(dialog.isVisible());
        controller.reset();
        QVERIFY(!dialog.controller());
        SerialFileTransferController replacement({});
        QVERIFY(dialog.controller() != &replacement);
        QVERIFY(!dialog.isVisible());
        QVERIFY(!transferControl<ElaPushButton>(dialog, "transferStart")->isEnabled());
        dialog.reject();
    }

    void existingXmodemTargetDoesNotReserveChannel()
    {
        QTemporaryDir folder;
        QVERIFY(folder.isValid());
        const auto path = folder.filePath("existing.bin");
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write("preserve"), 8);
        file.close();
        int reservations = 0;
        SerialFileTransferController::Channel channel;
        channel.connected = [] { return true; };
        channel.reserve = [&reservations](quint64) { ++reservations; return true; };
        SerialFileTransferController controller(std::move(channel));
        SerialFileTransferDialog dialog(&controller,
            NovaTerm::FileTransfer::Direction::Receive);
        transferControl<ElaComboBox>(dialog, "transferProtocol")->setCurrentIndex(0);
        transferControl<ElaLineEdit>(dialog, "transferPath")->setText(path);
        transferControl<ElaPushButton>(dialog, "transferStart")->click();
        QCOMPARE(reservations, 0);
        QVERIFY(!controller.isActive());
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), QByteArray("preserve"));
    }

    void cancelButtonKeepsChannelConnected()
    {
        QTemporaryDir folder;
        QFile source(folder.filePath("source.bin"));
        QVERIFY(source.open(QIODevice::WriteOnly));
        source.write("data"); source.close();
        QByteArray output;
        bool reserved = false;
        SerialFileTransferController::Channel channel;
        channel.connected = [] { return true; };
        channel.reserve = [&reserved](quint64) { reserved = true; return true; };
        channel.release = [&reserved] { reserved = false; };
        channel.activate = [] {};
        channel.coreIdle = [] { return true; };
        channel.pendingWriteBytes = [] { return qint64(0); };
        channel.clearWrites = [&output] { output.clear(); return true; };
        channel.write = [&output](QByteArrayView bytes) { output.append(bytes); return bytes.size(); };
        SerialFileTransferController controller(channel);
        SerialFileTransferDialog dialog(&controller, NovaTerm::FileTransfer::Direction::Send);
        QSignalSpy disconnected(&controller, &SerialFileTransferController::disconnectRequired);
        QSignalSpy finished(&controller, &SerialFileTransferController::finished);
        SerialTransferRequest request; request.files = {source.fileName()};
        QVERIFY(controller.start(request));
        QTRY_VERIFY(!controller.progress().preparing);
        auto* cancel = transferControl<ElaPushButton>(dialog, "transferCancel");
        QVERIFY(cancel->isEnabled());
        cancel->click();
        QTRY_VERIFY(!controller.isActive());
        QCOMPARE(disconnected.size(), 0);
        QCOMPARE(finished.size(), 1);
        QVERIFY(output.contains(QByteArray(5, char(0x18))));
        QVERIFY(!reserved);
        QVERIFY(transferControl<ElaPushButton>(dialog, "transferStart")->isEnabled());
    }

    void closingDuringPreparationCancels()
    {
        QTemporaryDir folder;
        QVERIFY(folder.isValid());
        SerialFileTransferController::Channel channel;
        channel.connected = [] { return true; };
        channel.reserve = [](quint64) { return true; };
        channel.coreIdle = [] { return false; };
        channel.pendingWriteBytes = [] { return qint64(0); };
        channel.write = [](QByteArrayView bytes) { return bytes.size(); };
        channel.release = [] {};
        SerialFileTransferController controller(std::move(channel));
        SerialFileTransferDialog dialog(&controller,
            NovaTerm::FileTransfer::Direction::Receive);
        transferControl<ElaLineEdit>(dialog, "transferPath")->setText(folder.path());
        dialog.show();
        transferControl<ElaPushButton>(dialog, "transferStart")->click();
        QVERIFY(controller.isActive());
        QVERIFY(controller.progress().preparing);
        QVERIFY(!transferControl<ElaPushButton>(dialog, "transferBrowse")->isEnabled());
        dialog.reject();
        QVERIFY(!dialog.isVisible());
        QTRY_VERIFY_WITH_TIMEOUT(!controller.isActive(), 5000);
    }

    /** @brief 侧边面板：无可用通道时整表禁用，提示连接条件。 */
    void panelWithoutChannelDisablesForm()
    {
        SerialTransferPanel panel;
        panel.setSessionContext(QStringLiteral("COM6"), nullptr);
        QCOMPARE(panel.windowTitle(), QStringLiteral("COM6"));
        QVERIFY(!transferControl<ElaComboBox>(panel, "panelProtocol")->isEnabled());
        QVERIFY(!transferControl<ElaRadioButton>(panel, "panelSend")->isEnabled());
        QVERIFY(!transferControl<ElaPushButton>(panel, "panelStart")->isEnabled());
        QVERIFY(!transferControl<ElaIconButton>(panel, "panelOpenWindow")->isEnabled());
        QVERIFY(!transferControl<ElaText>(panel, "panelStatus")->text().isEmpty());
    }

    /** @brief 侧边面板：仅 XMODEM 接收显示精确大小；切换方向清空旧路径。 */
    void panelSizeFieldFollowsXmodemReceive()
    {
        SerialFileTransferController controller({});
        SerialTransferPanel panel;
        panel.setSessionContext(QStringLiteral("COM6"), &controller);
        auto* protocol = transferControl<ElaComboBox>(panel, "panelProtocol");
        auto* size = transferControl<ElaLineEdit>(panel, "panelExpectedSize");
        auto* path = transferControl<ElaLineEdit>(panel, "panelPath");
        QCOMPARE(protocol->count(), 5);
        QVERIFY(protocol->isEnabled());
        QVERIFY(path->isReadOnly());
        protocol->setCurrentIndex(0);
        QVERIFY(size->isHidden());
        transferControl<ElaRadioButton>(panel, "panelReceive")->setChecked(true);
        QVERIFY(!size->isHidden());
        QVERIFY(!path->isReadOnly());
        path->setText(QStringLiteral("C:/tmp/new.bin"));
        transferControl<ElaRadioButton>(panel, "panelSend")->setChecked(true);
        QVERIFY(path->text().isEmpty());
        QVERIFY(size->isHidden());
    }

    /** @brief 侧边面板：传输中锁定表单、显示取消，并跟随外部窗口发起的方向。 */
    void panelLocksDuringTransfer()
    {
        SerialFileTransferController controller({});
        SerialTransferPanel panel;
        panel.setSessionContext(QStringLiteral("COM6"), &controller);
        SerialTransferProgress progress;
        progress.active = true;
        progress.transferId = 7;
        progress.direction = NovaTerm::FileTransfer::Direction::Receive;
        progress.totalBytes = 0xffffffffULL;
        progress.transferredBytes = 0x80000000ULL;
        controller.activeChanged(true);
        controller.progressChanged(progress);
        QVERIFY(!transferControl<ElaComboBox>(panel, "panelProtocol")->isEnabled());
        QVERIFY(transferControl<ElaPushButton>(panel, "panelStart")->isHidden());
        QVERIFY(!transferControl<ElaPushButton>(panel, "panelCancel")->isHidden());
        QVERIFY(transferControl<ElaRadioButton>(panel, "panelReceive")->isChecked());
        auto* bar = transferControl<ElaProgressBar>(panel, "panelProgress");
        QVERIFY(!bar->isHidden());
        QCOMPARE(bar->maximum(), 1000);
        QVERIFY(bar->value() >= 499 && bar->value() <= 501);
        controller.activeChanged(false);
        controller.finished(true, QString{});
        QVERIFY(transferControl<ElaComboBox>(panel, "panelProtocol")->isEnabled());
        QVERIFY(!transferControl<ElaPushButton>(panel, "panelStart")->isHidden());
        QVERIFY(transferControl<ElaPushButton>(panel, "panelCancel")->isHidden());
        QCOMPARE(bar->value(), 1000);
    }

    /** @brief 侧边面板复用同一校验：已存在的 XMODEM 目标不占用通道、不覆盖文件。 */
    void panelRejectsExistingXmodemTarget()
    {
        QTemporaryDir folder;
        QVERIFY(folder.isValid());
        const auto path = folder.filePath("existing.bin");
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write("preserve"), 8);
        file.close();
        int reservations = 0;
        SerialFileTransferController::Channel channel;
        channel.connected = [] { return true; };
        channel.reserve = [&reservations](quint64) { ++reservations; return true; };
        SerialFileTransferController controller(std::move(channel));
        SerialTransferPanel panel;
        panel.setSessionContext(QStringLiteral("COM6"), &controller);
        transferControl<ElaRadioButton>(panel, "panelReceive")->setChecked(true);
        transferControl<ElaComboBox>(panel, "panelProtocol")->setCurrentIndex(0);
        transferControl<ElaLineEdit>(panel, "panelPath")->setText(path);
        transferControl<ElaPushButton>(panel, "panelStart")->click();
        QCOMPARE(reservations, 0);
        QVERIFY(!controller.isActive());
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), QByteArray("preserve"));
    }

    /** @brief 切换到另一会话时清空未提交的选择，并解除对原控制器的观察。 */
    void panelSessionSwitchResetsForm()
    {
        SerialFileTransferController first({});
        SerialFileTransferController second({});
        SerialTransferPanel panel;
        panel.setSessionContext(QStringLiteral("COM6"), &first);
        transferControl<ElaRadioButton>(panel, "panelReceive")->setChecked(true);
        auto* path = transferControl<ElaLineEdit>(panel, "panelPath");
        path->setText(QStringLiteral("C:/tmp"));
        panel.setSessionContext(QStringLiteral("COM7"), &second);
        QVERIFY(path->text().isEmpty());
        QCOMPARE(panel.windowTitle(), QStringLiteral("COM7"));
        // 原控制器的进度不再驱动面板。
        SerialTransferProgress progress;
        progress.active = true;
        first.activeChanged(true);
        first.progressChanged(progress);
        QVERIFY(transferControl<ElaComboBox>(panel, "panelProtocol")->isEnabled());
    }
};

QTEST_MAIN(SerialFileTransferDialogTests)
#include "SerialFileTransferDialogTests.moc"
