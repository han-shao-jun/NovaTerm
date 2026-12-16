/**
 * @file   SerialTransferPanel.cpp
 * @brief  串口文件传输停靠面板实现。
 *
 * 与传输窗口共用的文案直接使用 "SerialFileTransferDialog" 翻译上下文，
 * 两处显示一致且不产生重复译文。
 */
#include "SerialTransferPanel.h"
#include "DialogThemeHelper.h"
#include "MessagePrompts.h"
#include "SerialTransferForm.h"
#include "session/transfer/SerialFileTransferController.h"
#include "service/LanguageManager.h"

#include "ElaCheckBox.h"
#include "ElaComboBox.h"
#include "ElaIconButton.h"
#include "ElaLineEdit.h"
#include "ElaProgressBar.h"
#include "ElaPushButton.h"
#include "ElaRadioButton.h"
#include "ElaText.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileDialog>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLocale>
#include <QRegularExpression>
#include <QRegularExpressionValidator>
#include <QSignalBlocker>
#include <QVBoxLayout>

namespace Form = NovaTerm::Ui::SerialTransferForm;

namespace {
constexpr int FieldHeight = 32;
} // namespace

SerialTransferPanel::SerialTransferPanel(QWidget* parent)
    : QWidget(parent)
{
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(10, 8, 10, 10);
    layout->setSpacing(8);

    // 停靠区标题已显示“串口文件传输 — 会话名”，卡片内不再重复标题与会话行。
    auto* card = NovaTerm::Ui::createCardArea(this);
    auto* cardLayout = new QVBoxLayout(card);
    cardLayout->setContentsMargins(12, 12, 12, 12);
    cardLayout->setSpacing(10);

    auto* form = new QGridLayout;
    form->setHorizontalSpacing(10);
    form->setVerticalSpacing(8);
    form->setColumnStretch(1, 1);

    const auto makeLabel = [card] {
        auto* label = new ElaText(card);
        label->setTextPixelSize(NovaTerm::Ui::Metrics::Body);
        label->setWordWrap(false);
        return label;
    };

    _protocolLabel = makeLabel();
    _protocol = new ElaComboBox(card);
    _protocol->setProperty("serialTransferRole", QStringLiteral("panelProtocol"));
    _protocol->setFixedHeight(FieldHeight);
    _protocol->setMinimumWidth(120);
    for (const auto value : Form::Protocols)
        _protocol->addItem(QString{}, static_cast<int>(value));
    _protocol->setCurrentIndex(_protocol->findData(static_cast<int>(SerialTransferProtocol::Zmodem)));
    _protocolLabel->setBuddy(_protocol);
    form->addWidget(_protocolLabel, 0, 0, Qt::AlignVCenter);
    form->addWidget(_protocol, 0, 1);

    // 窄栏里两个方向用单选按钮直接可见，比下拉框少一次点击。
    _directionLabel = makeLabel();
    _send = new ElaRadioButton(card);
    _send->setProperty("serialTransferRole", QStringLiteral("panelSend"));
    _send->setChecked(true);
    _receive = new ElaRadioButton(card);
    _receive->setProperty("serialTransferRole", QStringLiteral("panelReceive"));
    auto* directionRow = new QHBoxLayout;
    directionRow->setContentsMargins(0, 0, 0, 0);
    directionRow->setSpacing(16);
    directionRow->addWidget(_send);
    directionRow->addWidget(_receive);
    directionRow->addStretch();
    form->addWidget(_directionLabel, 1, 0, Qt::AlignVCenter);
    form->addLayout(directionRow, 1, 1);

    _pathLabel = makeLabel();
    _path = new ElaLineEdit(card);
    _path->setProperty("serialTransferRole", QStringLiteral("panelPath"));
    _path->setFixedHeight(FieldHeight);
    _path->setMinimumWidth(80);
    _pathLabel->setBuddy(_path);
    _browse = new ElaIconButton(ElaIconType::FolderOpen, 15, FieldHeight, FieldHeight, card);
    _browse->setProperty("serialTransferRole", QStringLiteral("panelBrowse"));
    auto* pathRow = new QHBoxLayout;
    pathRow->setContentsMargins(0, 0, 0, 0);
    pathRow->setSpacing(4);
    pathRow->addWidget(_path, 1);
    pathRow->addWidget(_browse);
    form->addWidget(_pathLabel, 2, 0, Qt::AlignVCenter);
    form->addLayout(pathRow, 2, 1);

    _sizeLabel = makeLabel();
    _expectedSize = new ElaLineEdit(card);
    _expectedSize->setProperty("serialTransferRole", QStringLiteral("panelExpectedSize"));
    _expectedSize->setFixedHeight(FieldHeight);
    _expectedSize->setValidator(new QRegularExpressionValidator(
        QRegularExpression(QStringLiteral("[0-9]{0,10}")), _expectedSize));
    _sizeLabel->setBuddy(_expectedSize);
    form->addWidget(_sizeLabel, 3, 0, Qt::AlignVCenter);
    form->addWidget(_expectedSize, 3, 1);
    cardLayout->addLayout(form);
    _startRz = new ElaCheckBox(card);
    _startRz->setProperty("serialTransferRole", QStringLiteral("startRemoteRz"));
    cardLayout->addWidget(_startRz);
    connect(_startRz, &QCheckBox::toggled, this, &SerialTransferPanel::updateSetup);

    // 只显示需要用户处理的提示（如 XMODEM 选了多个文件）；常规说明放在开始按钮的悬停提示里。
    _hint = NovaTerm::Ui::createCaptionText(QString{}, card, 12);
    _hint->hide();
    cardLayout->addWidget(_hint);

    auto* actions = new QHBoxLayout;
    actions->setContentsMargins(0, 2, 0, 0);
    actions->setSpacing(6);
    _start = new ElaPushButton(card);
    _start->setProperty("serialTransferRole", QStringLiteral("panelStart"));
    NovaTerm::Ui::stylePrimaryButton(_start, FieldHeight + 2);
    _cancel = new ElaPushButton(card);
    _cancel->setProperty("serialTransferRole", QStringLiteral("panelCancel"));
    NovaTerm::Ui::styleSecondaryButton(_cancel, FieldHeight + 2);
    _cancel->hide();
    _openWindow = new ElaIconButton(ElaIconType::UpRightFromSquare, 14,
                                    FieldHeight + 2, FieldHeight + 2, card);
    _openWindow->setProperty("serialTransferRole", QStringLiteral("panelOpenWindow"));
    actions->addWidget(_start, 1);
    actions->addWidget(_cancel, 1);
    actions->addWidget(_openWindow);
    cardLayout->addLayout(actions);

    _status = new ElaText(card);
    _status->setProperty("serialTransferRole", QStringLiteral("panelStatus"));
    _status->setTextStyle(ElaTextType::Body);
    _status->setTextPixelSize(NovaTerm::Ui::Metrics::Body);
    _status->setWordWrap(true);
    cardLayout->addWidget(_status);

    _progressBar = new ElaProgressBar(card);
    _progressBar->setProperty("serialTransferRole", QStringLiteral("panelProgress"));
    _progressBar->setRange(0, 1000);
    _progressBar->setValue(0);
    _progressBar->setFixedHeight(8);
    _progressBar->setTextVisible(false);
    _progressBar->hide();
    cardLayout->addWidget(_progressBar);

    _details = NovaTerm::Ui::createCaptionText(QString{}, card, 12);
    _details->setProperty("serialTransferRole", QStringLiteral("panelDetails"));
    _details->hide();
    cardLayout->addWidget(_details);

    layout->addWidget(card);
    layout->addStretch();

    connect(_protocol, &QComboBox::currentIndexChanged, this, [this] { updateSetup(); });
    connect(_send, &QAbstractButton::toggled, this, [this](bool) {
        // 方向决定路径含义（发送文件 / 接收目录），切换时清空旧选择，与传输窗口一致。
        _files.clear();
        _path->clear();
        _path->setToolTip(QString{});
        _expectedSize->clear();
        updateSetup();
    });
    connect(_browse, &QPushButton::clicked, this, &SerialTransferPanel::choosePath);
    connect(_start, &QPushButton::clicked, this, &SerialTransferPanel::startTransfer);
    connect(_cancel, &QPushButton::clicked, this, [this] {
        if (_controller && _controller->isActive())
            _controller->cancel();
    });
    connect(_openWindow, &QPushButton::clicked, this, [this] {
        emit transferRequested(_active
            ? _progress.direction : direction());
    });
    connect(&LanguageManager::instance(), &LanguageManager::languageChanged,
            this, [this](const QString&) { retranslateUi(); });

    retranslateUi();
}

SerialTransferProtocol SerialTransferPanel::protocol() const
{
    return static_cast<SerialTransferProtocol>(_protocol->currentData().toInt());
}

NovaTerm::FileTransfer::Direction SerialTransferPanel::direction() const
{
    return _send->isChecked() ? NovaTerm::FileTransfer::Direction::Send
                              : NovaTerm::FileTransfer::Direction::Receive;
}

void SerialTransferPanel::setSessionContext(const QString& label,
                                            SerialFileTransferController* controller)
{
    const bool sessionChanged = label != windowTitle() || controller != _controller;
    setWindowTitle(label);
    if (sessionChanged) {
        // 未提交的选择和上一条结果只属于原会话。
        _resultText.clear();
        resetForm();
    }
    bindController(controller);
    if (sessionChanged)
        updateSetup();
    updateState();
}

void SerialTransferPanel::resetForm()
{
    {
        const QSignalBlocker blocker(_startRz);
        _startRz->setChecked(false);
    }
    _files.clear();
    _path->clear();
    _path->setToolTip(QString{});
    _expectedSize->clear();
    _progress = {};
    _progressBar->setRange(0, 1000);
    _progressBar->setValue(0);
}

void SerialTransferPanel::bindController(SerialFileTransferController* controller)
{
    if (controller == _controller && (!controller || !_controllerConnections.isEmpty()))
        return;
    for (const auto& connection : _controllerConnections)
        disconnect(connection);
    _controllerConnections.clear();
    _controller = controller;
    _active = _controller && _controller->isActive();
    if (!_controller)
        return;
    _controllerConnections.append(connect(_controller, &SerialFileTransferController::progressChanged,
        this, &SerialTransferPanel::updateProgress));
    _controllerConnections.append(connect(_controller, &SerialFileTransferController::activeChanged,
        this, [this](bool active) { _active = active; updateState(); }));
    _controllerConnections.append(connect(_controller, &SerialFileTransferController::finished,
        this, [this](bool success, const QString& message) {
            _resultSuccess = success;
            _resultText = success
                ? QCoreApplication::translate("SerialFileTransferDialog", "Transfer completed.")
                : QCoreApplication::translate("SerialFileTransferDialog", "Transfer stopped: %1").arg(message);
            if (success) {
                _progressBar->setRange(0, 1000);
                _progressBar->setValue(1000);
            }
            updateState();
        }));
    // 控制器由 Session 持有；析构时只清空观察状态，等待宿主下一次上下文更新。
    _controllerConnections.append(connect(_controller, &QObject::destroyed, this, [this] {
        _controllerConnections.clear();
        _active = false;
        updateState();
    }));
    _progress = _controller->progress();
    if (_controller->isActive()) {
        const bool sending = _progress.direction == NovaTerm::FileTransfer::Direction::Send;
        const bool directionChanged = _send->isChecked() != sending;
        {
            const QSignalBlocker sendBlocker(_send);
            const QSignalBlocker receiveBlocker(_receive);
            _send->setChecked(sending);
            _receive->setChecked(!sending);
        }
        if (directionChanged)
            updateSetup();
    }
}

void SerialTransferPanel::choosePath()
{
    if (!_controller || _controller->isActive())
        return;
    // 原生文件选择器是 Ela 没有对应控件的例外；嵌套事件循环后必须重新判活。
    const QPointer<SerialTransferPanel> guard(this);
    const QPointer<SerialFileTransferController> controller(_controller);
    const bool sending = direction() == NovaTerm::FileTransfer::Direction::Send;
    const bool single = Form::isXmodem(protocol());
    QStringList files;
    QString path;
    if (sending) {
        if (single) {
            path = QFileDialog::getOpenFileName(this,
                QCoreApplication::translate("SerialFileTransferDialog", "Choose a file to send"));
            if (!path.isEmpty())
                files.append(path);
        } else {
            files = QFileDialog::getOpenFileNames(this,
                QCoreApplication::translate("SerialFileTransferDialog", "Choose files to send"));
        }
    } else if (single) {
        path = QFileDialog::getSaveFileName(this,
            QCoreApplication::translate("SerialFileTransferDialog", "Choose a new receiving file"),
            _path->text(), QString{}, nullptr, QFileDialog::DontConfirmOverwrite);
    } else {
        path = QFileDialog::getExistingDirectory(this,
            QCoreApplication::translate("SerialFileTransferDialog", "Choose a receiving folder"),
            _path->text());
    }
    // 选择期间可能切换了标签（换控制器）或开始了传输，原选择不再适用。
    if (!guard || !controller || controller != _controller || controller->isActive())
        return;
    if (sending && !files.isEmpty()) {
        _files = files;
        _path->setText(Form::filesSummary(files));
        _path->setToolTip(files.join(QLatin1Char('\n')));
        updateSetup();
    } else if (!sending && !path.isEmpty()) {
        _path->setText(QDir::toNativeSeparators(path));
        _path->setToolTip(_path->text());
    }
}

void SerialTransferPanel::showError(const QString& message)
{
    _resultSuccess = false;
    _resultText = message;
    updateState();
    NovaTerm::Ui::warn(this,
        QCoreApplication::translate("SerialFileTransferDialog", "Cannot start transfer"), message);
}

void SerialTransferPanel::startTransfer()
{
    if (!_controller || _controller->isActive())
        return;
    Form::Input input;
    input.protocol = protocol();
    input.direction = direction();
    input.files = _files;
    input.destination = _path->text();
    input.startRemoteRz = _startRz->isChecked();
    input.expectedSizeText = _expectedSize->text();
    SerialTransferRequest request;
    if (const QString error = Form::buildRequest(input, &request); !error.isEmpty()) {
        showError(error);
        return;
    }
    _resultText.clear();
    const QPointer<SerialTransferPanel> guard(this);
    if (!_controller->start(request) && guard) {
        showError(_controller ? _controller->errorString()
            : QCoreApplication::translate("SerialFileTransferDialog",
                                          "The session is no longer available."));
    }
}

void SerialTransferPanel::updateSetup()
{
    const bool sending = direction() == NovaTerm::FileTransfer::Direction::Send;
    const bool xmodem = Form::isXmodem(protocol());
    const bool receiveX = !sending && xmodem;
    _path->setReadOnly(sending);
    _pathLabel->setText(sending
        ? QCoreApplication::translate("SerialFileTransferDialog", "Files")
        : receiveX ? QCoreApplication::translate("SerialFileTransferDialog", "Save as")
                   : QCoreApplication::translate("SerialFileTransferDialog", "Folder"));
    _path->setAccessibleName(_pathLabel->text());
    _path->setPlaceholderText(sending
        ? QCoreApplication::translate("SerialFileTransferDialog", "Choose files to send")
        : receiveX ? QCoreApplication::translate("SerialFileTransferDialog", "Full path of the new file")
                   : QCoreApplication::translate("SerialFileTransferDialog", "Choose a receiving folder"));
    _browse->setToolTip(_path->placeholderText());
    _sizeLabel->setVisible(receiveX);
    _expectedSize->setVisible(receiveX);
    const bool canStartRz = sending && protocol() == SerialTransferProtocol::Zmodem;
    _startRz->setVisible(canStartRz);
    if (!canStartRz && _startRz->isChecked()) {
        const QSignalBlocker blocker(_startRz);
        _startRz->setChecked(false);
    }

    const QString rzPrompt = QCoreApplication::translate("SerialFileTransferDialog",
        "Make sure the device is at a shell prompt. Start will send rz followed by Enter.");
    _startRz->setToolTip(rzPrompt);

    // 操作说明与覆盖/取消规则放在开始按钮的悬停提示中，窄栏只保留需要处理的提示。
    QString tooltip = _startRz->isChecked()
        ? rzPrompt
        : sending
        ? QCoreApplication::translate("SerialFileTransferDialog",
            "On the device, start its receiving program with the same protocol, then click Start.")
        : QCoreApplication::translate("SerialFileTransferDialog",
            "On the device, start its sending program with the same protocol, then click Start.");
    tooltip += QLatin1Char('\n') + QCoreApplication::translate("SerialFileTransferDialog",
        "Existing files will not be overwritten. Cancelling sends a protocol cancel sequence and keeps the serial port connected.");
    if (receiveX)
        tooltip += QLatin1Char('\n') + QCoreApplication::translate("SerialFileTransferDialog",
            "For XMODEM, enter the exact size to remove padding. Leave it blank to keep padding bytes.");
    _start->setToolTip(tooltip);

    const bool tooManyForXmodem = sending && xmodem && _files.size() > 1;
    QString hint;
    if (tooManyForXmodem) {
        hint = QCoreApplication::translate("SerialFileTransferDialog",
            "XMODEM sends one file at a time. %1 files are selected; choose a single file or switch to YMODEM/ZMODEM.")
            .arg(_files.size());
    } else if (_startRz->isChecked()) {
        hint = rzPrompt;
    }
    _hint->setText(hint);
    _hint->setVisible(!hint.isEmpty());
}

void SerialTransferPanel::updateState()
{
    const bool available = bool(_controller);
    const bool active = available && _active;

    for (QWidget* control : {static_cast<QWidget*>(_protocol), static_cast<QWidget*>(_send),
                             static_cast<QWidget*>(_receive), static_cast<QWidget*>(_path),
                             static_cast<QWidget*>(_browse), static_cast<QWidget*>(_startRz), static_cast<QWidget*>(_expectedSize)})
        control->setEnabled(available && !active);
    for (QWidget* label : {static_cast<QWidget*>(_protocolLabel), static_cast<QWidget*>(_directionLabel),
                           static_cast<QWidget*>(_pathLabel), static_cast<QWidget*>(_sizeLabel)})
        label->setEnabled(available && !active);
    _start->setVisible(!active);
    _start->setEnabled(available);
    _cancel->setVisible(active);
    _openWindow->setEnabled(available);

    if (active) {
        updateProgress(_controller->progress());
        return;
    }
    if (!available) {
        _status->setText(tr("Connect the serial port with 8 data bits to send or receive files over XMODEM, YMODEM or ZMODEM."));
        _status->show();
        _progressBar->hide();
        _details->hide();
        return;
    }
    // 空闲：有结果时保留结果、进度与明细；否则显示就绪。
    _status->setText(_resultText.isEmpty()
        ? QCoreApplication::translate("SerialFileTransferDialog", "Ready") : _resultText);
    _status->show();
    if (_progressBar->maximum() == 0)
        _progressBar->setRange(0, 1000);
    const bool hasResult = !_resultText.isEmpty() && _progress.transferId != 0;
    _progressBar->setVisible(hasResult);
    _details->setVisible(hasResult && !_details->text().isEmpty());
}

void SerialTransferPanel::updateProgress(const SerialTransferProgress& progress)
{
    _progress = progress;
    if (!progress.active)
        return;
    {
        // 传输可能由右键菜单的传输窗口发起，面板方向跟随实际传输。
        const bool sending = progress.direction == NovaTerm::FileTransfer::Direction::Send;
        const bool directionChanged = _send->isChecked() != sending;
        {
            const QSignalBlocker sendBlocker(_send);
            const QSignalBlocker receiveBlocker(_receive);
            _send->setChecked(sending);
            _receive->setChecked(!sending);
        }
        if (directionChanged)
            updateSetup();
    }
    _status->setText(progress.preparing
        ? QCoreApplication::translate("SerialFileTransferDialog", "Preparing transfer…")
        : progress.status.isEmpty()
            ? QCoreApplication::translate("SerialFileTransferDialog", "Transferring…")
            : progress.status);
    _status->show();

    const auto ratio = Form::progressRatio(progress);
    if (ratio) {
        _progressBar->setRange(0, 1000);
        _progressBar->setValue(static_cast<int>(1000.0 * *ratio));
    } else {
        // 总量未知时使用忙碌动画，不伪造百分比。
        _progressBar->setRange(0, 0);
    }
    _progressBar->show();

    const QLocale locale;
    QString bytes = progress.totalBytes
        ? QCoreApplication::translate("SerialFileTransferDialog", "%1 / %2")
              .arg(Form::formatByteCount(progress.transferredBytes, locale),
                   Form::formatByteCount(*progress.totalBytes, locale))
        : Form::formatByteCount(progress.transferredBytes, locale);
    if (ratio)
        bytes += QStringLiteral(" · %1%").arg(*ratio * 100.0, 0, 'f', 1);
    const QString rate = Form::formatTransferRate(progress.transferredBytes,
        static_cast<qint64>(progress.elapsedMs), locale);
    if (!rate.isEmpty())
        bytes += QStringLiteral(" · ") + rate;
    // 窄栏中文件名单独一行，容量、百分比与速率合并为第二行。
    const QString details = progress.currentFile.isEmpty()
        ? bytes : progress.currentFile + QLatin1Char('\n') + bytes;
    _details->setText(details);
    _details->setToolTip(progress.currentFile);
    _details->show();
}

void SerialTransferPanel::retranslateUi()
{
    _protocolLabel->setText(QCoreApplication::translate("SerialFileTransferDialog", "Protocol"));
    _protocol->setAccessibleName(_protocolLabel->text());
    for (int i = 0; i < _protocol->count(); ++i)
        _protocol->setItemText(i, Form::protocolName(
            static_cast<SerialTransferProtocol>(_protocol->itemData(i).toInt())));
    _directionLabel->setText(QCoreApplication::translate("SerialFileTransferDialog", "Direction"));
    _send->setText(QCoreApplication::translate("SerialFileTransferDialog", "Send"));
    _receive->setText(QCoreApplication::translate("SerialFileTransferDialog", "Receive"));
    _sizeLabel->setText(QCoreApplication::translate("SerialFileTransferDialog", "Exact size (bytes)"));
    _expectedSize->setAccessibleName(_sizeLabel->text());
    _expectedSize->setPlaceholderText(
        QCoreApplication::translate("SerialFileTransferDialog", "Optional, 0–4294967295"));
    _startRz->setText(QCoreApplication::translate("SerialFileTransferDialog", "Run rz on the device"));
    _start->setText(QCoreApplication::translate("SerialFileTransferDialog", "Start"));
    _cancel->setText(QCoreApplication::translate("SerialFileTransferDialog", "Cancel Transfer"));
    _openWindow->setToolTip(tr("Open in transfer window"));
    _openWindow->setAccessibleName(_openWindow->toolTip());
    NovaTerm::Ui::fitButtonToText(_start);
    NovaTerm::Ui::fitButtonToText(_cancel);
    updateSetup();
    updateState();
}
