/** @file SerialFileTransferDialog.cpp @brief 串口手动文件传输窗口实现。 */
#include "SerialFileTransferDialog.h"
#include "DialogThemeHelper.h"
#include "MessagePrompts.h"
#include "session/transfer/SerialFileTransferController.h"
#include "service/LanguageManager.h"
#include "ElaComboBox.h"
#include "ElaLineEdit.h"
#include "ElaProgressBar.h"
#include "ElaPushButton.h"
#include "ElaText.h"
#include <QCloseEvent>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLocale>
#include <QRegularExpression>
#include <QRegularExpressionValidator>
#include <QVBoxLayout>
#include <algorithm>

namespace {

/** @brief 格式化字节数为人类易读的容量字符串。 */
QString formatByteCount(quint64 bytes, const QLocale& locale)
{
    constexpr double KiB = 1024.0;
    constexpr double MiB = KiB * 1024.0;
    constexpr double GiB = MiB * 1024.0;
    if (bytes >= static_cast<quint64>(GiB))
        return QStringLiteral("%1 GiB").arg(locale.toString(bytes / GiB, 'f', 2));
    if (bytes >= static_cast<quint64>(MiB))
        return QStringLiteral("%1 MiB").arg(locale.toString(bytes / MiB, 'f', 2));
    if (bytes >= static_cast<quint64>(KiB))
        return QStringLiteral("%1 KiB").arg(locale.toString(bytes / KiB, 'f', 1));
    return QStringLiteral("%1 B").arg(locale.toString(bytes));
}

/** @brief 格式化传输速率。 */
QString formatTransferRate(quint64 bytes, qint64 elapsedMs, const QLocale& locale)
{
    if (elapsedMs < 200 || bytes == 0)
        return {};
    const double bytesPerSecond = (static_cast<double>(bytes) * 1000.0) / static_cast<double>(elapsedMs);
    constexpr double KiB = 1024.0;
    constexpr double MiB = KiB * 1024.0;
    if (bytesPerSecond >= MiB)
        return QStringLiteral("%1 MiB/s").arg(locale.toString(bytesPerSecond / MiB, 'f', 2));
    if (bytesPerSecond >= KiB)
        return QStringLiteral("%1 KiB/s").arg(locale.toString(bytesPerSecond / KiB, 'f', 1));
    return QStringLiteral("%1 B/s").arg(locale.toString(static_cast<quint64>(bytesPerSecond)));
}

} // namespace

SerialFileTransferDialog::SerialFileTransferDialog(
    SerialFileTransferController* controller,
    NovaTerm::FileTransfer::Direction initialDirection, QWidget* parent)
    : ElaDialog(parent), _controller(controller)
{
    setModal(false);
    setIsStayTop(false);
    setIsDefaultClosed(false);
    setWindowButtonFlags(ElaAppBarType::CloseButtonHint);
    setAppBarHeight(36);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(20, 12, 20, 18);
    layout->setSpacing(12);

    // ── 顶部操作指引卡片（原装 ElaScrollPageArea + ElaText）──
    auto* guideCard = NovaTerm::Ui::createInfoBannerCard(
        ElaIconType::CircleInfo, QString{}, this, &_instructions);
    _instructions->setTextStyle(ElaTextType::BodyStrong);
    _instructions->setTextPixelSize(13);
    layout->addWidget(guideCard);

    // ── 传输配置卡片 ────────────────────────────────────────
    auto* settingsCard = NovaTerm::Ui::createCardArea(this);
    auto* settingsLayout = new QVBoxLayout(settingsCard);
    settingsLayout->setContentsMargins(16, 14, 16, 14);
    settingsLayout->setSpacing(10);

    settingsLayout->addLayout(NovaTerm::Ui::createSectionHeader(
        ElaIconType::ArrowRightArrowLeft, QString{}, settingsCard, &_settingsTitle));

    auto* form = new QGridLayout;
    form->setHorizontalSpacing(12);
    form->setVerticalSpacing(10);
    form->setColumnStretch(1, 2);
    form->setColumnStretch(3, 1);

    // 第 0 行：协议 + 方向并排（紧凑高效，视觉均衡）
    _protocolLabel = new ElaText(settingsCard);
    _protocolLabel->setTextPixelSize(13);
    _protocolLabel->setWordWrap(false);
    _protocol = new ElaComboBox(settingsCard);
    _protocol->setProperty("serialTransferRole", QStringLiteral("transferProtocol"));
    _protocol->setMinimumWidth(180);
    _protocol->setFixedHeight(35);
    _protocol->addItem(QString{}, static_cast<int>(SerialTransferProtocol::XmodemChecksum));
    _protocol->addItem(QString{}, static_cast<int>(SerialTransferProtocol::XmodemCrc));
    _protocol->addItem(QString{}, static_cast<int>(SerialTransferProtocol::Xmodem1K));
    _protocol->addItem(QString{}, static_cast<int>(SerialTransferProtocol::Ymodem));
    _protocol->addItem(QString{}, static_cast<int>(SerialTransferProtocol::Zmodem));
    _protocol->setCurrentIndex(4);
    _protocolLabel->setBuddy(_protocol);

    _directionLabel = new ElaText(settingsCard);
    _directionLabel->setTextPixelSize(13);
    _directionLabel->setWordWrap(false);
    _direction = new ElaComboBox(settingsCard);
    _direction->setProperty("serialTransferRole", QStringLiteral("transferDirection"));
    _direction->setMinimumWidth(110);
    _direction->setFixedHeight(35);
    _direction->addItem(QString{}, static_cast<int>(NovaTerm::FileTransfer::Direction::Send));
    _direction->addItem(QString{}, static_cast<int>(NovaTerm::FileTransfer::Direction::Receive));
    _direction->setCurrentIndex(initialDirection == NovaTerm::FileTransfer::Direction::Send ? 0 : 1);
    _directionLabel->setBuddy(_direction);

    form->addWidget(_protocolLabel, 0, 0, Qt::AlignVCenter);
    form->addWidget(_protocol, 0, 1);
    form->addWidget(_directionLabel, 0, 2, Qt::AlignVCenter);
    form->addWidget(_direction, 0, 3);

    // 第 1 行：文件/目录路径 + 浏览按钮
    _pathLabel = new ElaText(settingsCard);
    _pathLabel->setTextPixelSize(13);
    _pathLabel->setWordWrap(false);
    _path = new ElaLineEdit(settingsCard);
    _path->setProperty("serialTransferRole", QStringLiteral("transferPath"));
    _path->setMinimumWidth(200);
    _path->setFixedHeight(35);
    _pathLabel->setBuddy(_path);
    _browse = new ElaPushButton(settingsCard);
    _browse->setProperty("serialTransferRole", QStringLiteral("transferBrowse"));
    NovaTerm::Ui::styleSecondaryButton(_browse, 35);
    _browse->setFixedHeight(35);
    _browse->setMinimumWidth(92);

    // Ela 下拉框可见边框左右各内缩 6px，输入框 1px、按钮 3px；补齐差值使各行左右边缘对齐。
    auto* pathRow = new QHBoxLayout;
    pathRow->setContentsMargins(5, 0, 3, 0);
    pathRow->setSpacing(8);
    pathRow->addWidget(_path, 1);
    pathRow->addWidget(_browse);
    form->addWidget(_pathLabel, 1, 0, Qt::AlignVCenter);
    form->addLayout(pathRow, 1, 1, 1, 3);

    // 第 2 行：XMODEM 接收可选精确文件大小
    _sizeLabel = new ElaText(settingsCard);
    _sizeLabel->setTextPixelSize(13);
    _sizeLabel->setWordWrap(false);
    _expectedSize = new ElaLineEdit(settingsCard);
    _expectedSize->setProperty("serialTransferRole", QStringLiteral("transferExpectedSize"));
    _expectedSize->setFixedHeight(35);
    _expectedSize->setValidator(new QRegularExpressionValidator(
        QRegularExpression(QStringLiteral("[0-9]{0,10}")), _expectedSize));
    _sizeLabel->setBuddy(_expectedSize);
    auto* sizeRow = new QHBoxLayout;
    sizeRow->setContentsMargins(5, 0, 5, 0);
    sizeRow->addWidget(_expectedSize);
    form->addWidget(_sizeLabel, 2, 0, Qt::AlignVCenter);
    form->addLayout(sizeRow, 2, 1, 1, 3);

    settingsLayout->addLayout(form);

    _note = NovaTerm::Ui::createCaptionText(QString{}, settingsCard, 12);
    settingsLayout->addWidget(_note);
    layout->addWidget(settingsCard);

    // ── 传输状态与进度卡片 ──────────────────────────────────
    auto* progressCard = NovaTerm::Ui::createCardArea(this);
    auto* progressLayout = new QVBoxLayout(progressCard);
    progressLayout->setContentsMargins(16, 14, 16, 14);
    progressLayout->setSpacing(8);

    auto* progressHeader = NovaTerm::Ui::createSectionHeader(
        ElaIconType::Gauge, QString{}, progressCard, &_progressTitle);

    _percentLabel = new ElaText(progressCard);
    _percentLabel->setTextStyle(ElaTextType::BodyStrong);
    _percentLabel->setTextPixelSize(14);
    _percentLabel->setWordWrap(false);
    _percentLabel->hide();
    progressHeader->addWidget(_percentLabel, 0, Qt::AlignRight | Qt::AlignVCenter);
    progressLayout->addLayout(progressHeader);

    _status = new ElaText(progressCard);
    _status->setProperty("serialTransferRole", QStringLiteral("transferStatus"));
    _status->setTextStyle(ElaTextType::Body);
    _status->setTextPixelSize(13);
    _status->setWordWrap(true);
    progressLayout->addWidget(_status);

    _progressBar = new ElaProgressBar(progressCard);
    _progressBar->setProperty("serialTransferRole", QStringLiteral("transferProgress"));
    _progressBar->setRange(0, 1000);
    _progressBar->setValue(0);
    _progressBar->setFixedHeight(10);
    _progressBar->setTextVisible(false);
    progressLayout->addWidget(_progressBar);

    _currentFile = new ElaText(progressCard);
    _currentFile->setProperty("serialTransferRole", QStringLiteral("transferCurrentFile"));
    _currentFile->setTextPixelSize(12);
    _currentFile->setWordWrap(true);
    _currentFile->setTextInteractionFlags(Qt::TextSelectableByMouse);
    _currentFile->hide();
    progressLayout->addWidget(_currentFile);

    _details = NovaTerm::Ui::createCaptionText(QString{}, progressCard, 12);
    _details->setProperty("serialTransferRole", QStringLiteral("transferDetails"));
    progressLayout->addWidget(_details);

    layout->addWidget(progressCard);
    layout->addStretch();

    // ── 底部操作栏（左次右主：Close / Cancel Transfer / Start）──
    auto* buttons = new QHBoxLayout;
    buttons->setSpacing(10);
    buttons->addStretch();

    _close = new ElaPushButton(this);
    NovaTerm::Ui::styleSecondaryButton(_close, 36);
    _close->setMinimumWidth(88);

    _cancel = new ElaPushButton(this);
    _cancel->setProperty("serialTransferRole", QStringLiteral("transferCancel"));
    NovaTerm::Ui::styleSecondaryButton(_cancel, 36);
    _cancel->setMinimumWidth(118);

    _start = new ElaPushButton(this);
    _start->setProperty("serialTransferRole", QStringLiteral("transferStart"));
    NovaTerm::Ui::stylePrimaryButton(_start, 36);
    _start->setMinimumWidth(104);
    _start->setDefault(true);

    buttons->addWidget(_close);
    buttons->addWidget(_cancel);
    buttons->addWidget(_start);
    layout->addLayout(buttons);

    connect(_browse, &QPushButton::clicked, this, &SerialFileTransferDialog::choosePath);
    connect(_start, &QPushButton::clicked, this, &SerialFileTransferDialog::startTransfer);
    connect(_cancel, &QPushButton::clicked, this, [this] {
        if (_controller)
            _controller->cancel();
    });
    connect(_close, &QPushButton::clicked, this, &SerialFileTransferDialog::reject);
    connect(this, &ElaDialog::closeButtonClicked, this, &SerialFileTransferDialog::reject);
    connect(_protocol, &QComboBox::currentIndexChanged,
            this, &SerialFileTransferDialog::updateSetup);
    connect(_direction, &QComboBox::currentIndexChanged, this, [this] {
        _files.clear();
        _path->clear();
        _path->setToolTip(QString{});
        _expectedSize->clear();
        updateSetup();
    });
    connect(&LanguageManager::instance(), &LanguageManager::languageChanged,
            this, [this] { retranslateUi(); });
    if (_controller) {
        connect(_controller, &SerialFileTransferController::activeChanged,
                this, &SerialFileTransferDialog::setActive);
        connect(_controller, &SerialFileTransferController::progressChanged,
                this, &SerialFileTransferDialog::updateProgress);
        connect(_controller, &SerialFileTransferController::finished,
                this, [this](bool success, const QString& message) {
            _status->setText(success ? tr("Transfer completed.")
                                    : tr("Transfer stopped: %1").arg(message));
            if (success) {
                _progressBar->setMinimum(0);
                _progressBar->setMaximum(1000);
                _progressBar->setValue(1000);
                if (_percentLabel) {
                    _percentLabel->setText(QStringLiteral("100%"));
                    _percentLabel->show();
                }
            }
        });
        connect(_controller, &QObject::destroyed, this, [this] {
            // destroyed 发出时控制器的实现已经析构，不再向它调用 cancel。
            _controller.clear();
            setActive(false);
            ElaDialog::reject();
        });
        _progress = _controller->progress();
        if (_controller->isActive()) {
            _direction->setCurrentIndex(
                _progress.direction == NovaTerm::FileTransfer::Direction::Send ? 0 : 1);
        }
    }
    retranslateUi();
    setActive(_controller && _controller->isActive());
    updateMinimumWindowSize();
    NovaTerm::Ui::clampDialogToScreen(
        this, QSize(std::max(680, minimumWidth()), std::max(540, minimumHeight() + 12)));
}

bool SerialFileTransferDialog::isXmodem() const
{
    const auto protocol = static_cast<SerialTransferProtocol>(_protocol->currentData().toInt());
    return protocol == SerialTransferProtocol::XmodemChecksum
        || protocol == SerialTransferProtocol::XmodemCrc
        || protocol == SerialTransferProtocol::Xmodem1K;
}

NovaTerm::FileTransfer::Direction SerialFileTransferDialog::direction() const
{
    return static_cast<NovaTerm::FileTransfer::Direction>(_direction->currentData().toInt());
}

SerialFileTransferController* SerialFileTransferDialog::controller() const
{
    return _controller.data();
}

void SerialFileTransferDialog::setDirection(NovaTerm::FileTransfer::Direction value)
{
    if (!_active && (!_controller || !_controller->isActive()))
        _direction->setCurrentIndex(value == NovaTerm::FileTransfer::Direction::Send ? 0 : 1);
}

void SerialFileTransferDialog::updateSetup()
{
    const bool sending = direction() == NovaTerm::FileTransfer::Direction::Send;
    const bool receiveX = !sending && isXmodem();
    _path->setReadOnly(sending);
    _pathLabel->setText(sending ? tr("Files")
                               : receiveX ? tr("Save as") : tr("Folder"));
    _path->setAccessibleName(_pathLabel->text());
    _path->setPlaceholderText(sending ? tr("Choose files to send")
        : receiveX ? tr("Full path of the new file") : tr("Choose a receiving folder"));
    _sizeLabel->setVisible(receiveX);
    _expectedSize->setVisible(receiveX);
    _instructions->setText(sending
        ? tr("On the device, start its receiving program with the same protocol, then click Start.")
        : tr("On the device, start its sending program with the same protocol, then click Start."));
    QString note = tr("Existing files will not be overwritten. Cancelling sends a protocol cancel sequence and keeps the serial port connected.");
    if (receiveX)
        note += QLatin1Char('\n') + tr("For XMODEM, enter the exact size to remove padding. Leave it blank to keep padding bytes.");
    // 多文件协议下已选的文件列表保持不变，切回 XMODEM 时只提示，避免静默丢弃用户选择。
    if (sending && isXmodem() && _files.size() > 1)
        note += QLatin1Char('\n') + tr("XMODEM sends one file at a time. %1 files are selected; choose a single file or switch to YMODEM/ZMODEM.")
            .arg(_files.size());
    _note->setText(note);
    updateMinimumWindowSize();
}

void SerialFileTransferDialog::updateMinimumWindowSize()
{
    if (!layout())
        return;
    layout()->activate();
    // 始终基于布局的真实最小尺寸设定窗口下限，避免拖小时卡片内部控件发生垂直或水平重叠。
    const QSize layoutMin = minimumSizeHint();
    const int minWidth = std::max(580, layoutMin.width());
    const int minHeight = std::max(500, layoutMin.height() + 8);
    setMinimumSize(minWidth, minHeight);
    if (width() < minWidth || height() < minHeight)
        resize(std::max(width(), minWidth), std::max(height(), minHeight));
}

void SerialFileTransferDialog::setActive(bool active)
{
    _active = active;
    for (auto* control : {static_cast<QWidget*>(_protocol), static_cast<QWidget*>(_direction),
            static_cast<QWidget*>(_path), static_cast<QWidget*>(_expectedSize),
            static_cast<QWidget*>(_browse)})
        control->setEnabled(!active && _controller);
    _start->setEnabled(!active && _controller);
    _cancel->setEnabled(active && _controller);
    if (!active && _progressBar->maximum() == 0) {
        _progressBar->setMinimum(0);
        _progressBar->setMaximum(1000);
        _progressBar->setValue(0);
    }
}

void SerialFileTransferDialog::choosePath()
{
    if (!_controller || _active)
        return;
    // 原生文件选择器是 Ela 没有对应控件的例外；嵌套事件循环后必须重新判活。
    const QPointer<SerialFileTransferDialog> guard(this);
    const bool sending = direction() == NovaTerm::FileTransfer::Direction::Send;
    const bool single = isXmodem();
    QStringList files;
    QString path;
    if (sending) {
        if (single) {
            path = QFileDialog::getOpenFileName(this, tr("Choose a file to send"));
            if (!path.isEmpty())
                files.append(path);
        } else {
            files = QFileDialog::getOpenFileNames(this, tr("Choose files to send"));
        }
    } else if (single) {
        path = QFileDialog::getSaveFileName(this, tr("Choose a new receiving file"),
            _path->text(), QString{}, nullptr, QFileDialog::DontConfirmOverwrite);
    } else {
        path = QFileDialog::getExistingDirectory(this, tr("Choose a receiving folder"),
                                                _path->text());
    }
    if (!guard || !_controller || _controller->isActive())
        return;
    if (sending && !files.isEmpty()) {
        _files = files;
        QStringList names;
        for (const auto& file : files)
            names.append(QFileInfo(file).fileName());
        QString summary = names.join(QStringLiteral("; "));
        if (files.size() > 1)
            summary += QStringLiteral(" (%1)").arg(files.size());
        _path->setText(summary);
        _path->setToolTip(files.join(QLatin1Char('\n')));
        updateSetup();
    } else if (!sending && !path.isEmpty()) {
        _path->setText(QDir::toNativeSeparators(path));
        _path->setToolTip(_path->text());
    }
}

void SerialFileTransferDialog::showError(const QString& message)
{
    _status->setText(message);
    NovaTerm::Ui::warn(this, tr("Cannot start transfer"), message);
}

void SerialFileTransferDialog::startTransfer()
{
    if (!_controller || _controller->isActive())
        return;
    SerialTransferRequest request;
    request.protocol = static_cast<SerialTransferProtocol>(_protocol->currentData().toInt());
    request.direction = direction();
    if (request.direction == NovaTerm::FileTransfer::Direction::Send) {
        if (_files.isEmpty()) {
            showError(tr("Choose at least one file to send."));
            return;
        }
        if (isXmodem() && _files.size() != 1) {
            showError(tr("XMODEM sends one file at a time. Choose a single file."));
            return;
        }
        if (_files.size() > static_cast<qsizetype>(NovaTerm::FileTransfer::MaxFiles)) {
            showError(tr("Choose no more than %1 files.").arg(NovaTerm::FileTransfer::MaxFiles));
            return;
        }
        request.files = _files;
    } else {
        request.destination = _path->text();
        if (request.destination.isEmpty()) {
            showError(tr("Choose where to save the received files."));
            return;
        }
        const QFileInfo target(request.destination);
        if (isXmodem()) {
            if (target.exists() || target.isSymLink()) {
                showError(tr("The receiving file already exists. Choose a new file name."));
                return;
            }
            const QString size = _expectedSize->text().trimmed();
            if (!size.isEmpty()) {
                bool valid = false;
                const quint64 bytes = size.toULongLong(&valid);
                if (!valid || bytes > NovaTerm::FileTransfer::MaxFileSize) {
                    showError(tr("Enter a file size from 0 to 4294967295 bytes, or leave it blank."));
                    return;
                }
                request.expectedSize = bytes;
            }
        } else if (!target.isDir()) {
            showError(tr("Choose an existing receiving folder."));
            return;
        }
    }
    const QPointer<SerialFileTransferDialog> guard(this);
    if (!_controller->start(request) && guard)
        showError(_controller ? _controller->errorString() : tr("The session is no longer available."));
}

void SerialFileTransferDialog::updateProgress(const SerialTransferProgress& progress)
{
    _progress = progress;
    _status->setText(progress.preparing ? tr("Preparing transfer…")
        : progress.status.isEmpty() ? (progress.active ? tr("Transferring…") : tr("Ready"))
                                    : progress.status);
    if (progress.active && !progress.totalBytes) {
        _progressBar->setMinimum(0);
        _progressBar->setMaximum(0);
        if (_percentLabel)
            _percentLabel->hide();
    } else {
        // 避免 32 位进度控件截断大文件；先用浮点比值归一化到千分比。
        const double ratio = progress.totalBytes && *progress.totalBytes != 0
            ? std::min(1.0, static_cast<double>(progress.transferredBytes) / static_cast<double>(*progress.totalBytes))
            : 0.0;
        const int value = static_cast<int>(1000.0 * ratio);
        _progressBar->setMinimum(0);
        _progressBar->setMaximum(1000);
        _progressBar->setValue(value);
        if (_percentLabel) {
            if (progress.totalBytes && *progress.totalBytes != 0) {
                _percentLabel->setText(QStringLiteral("%1%").arg(ratio * 100.0, 0, 'f', 1));
                _percentLabel->show();
            } else {
                _percentLabel->hide();
            }
        }
    }
    const bool fileVisible = !progress.currentFile.isEmpty();
    const bool visibilityChanged = (_currentFile->isVisible() != fileVisible);
    _currentFile->setText(fileVisible ? tr("File: %1").arg(progress.currentFile) : QString{});
    _currentFile->setVisible(fileVisible);
    if (visibilityChanged)
        updateMinimumWindowSize();

    const QLocale locale;
    const QString bytes = progress.totalBytes
        ? tr("%1 / %2").arg(formatByteCount(progress.transferredBytes, locale),
                            formatByteCount(*progress.totalBytes, locale))
        : tr("%1 (total unknown)").arg(formatByteCount(progress.transferredBytes, locale));
    const QString rate = formatTransferRate(progress.transferredBytes, progress.elapsedMs, locale);
    const QString transferSummary = rate.isEmpty()
        ? bytes
        : QStringLiteral("%1 (%2)").arg(bytes, rate);
    _details->setText(tr("%1 · %2 files completed · %3 s elapsed")
        .arg(transferSummary, locale.toString(progress.completedFiles),
             locale.toString(static_cast<double>(progress.elapsedMs) / 1000.0, 'f', 1)));
}

void SerialFileTransferDialog::retranslateUi()
{
    setWindowTitle(tr("Serial File Transfer"));
    if (_settingsTitle) _settingsTitle->setText(tr("Transfer settings"));
    if (_progressTitle) _progressTitle->setText(tr("Transfer progress"));
    // 表单标签与会话对话框一致，不带冒号。
    _protocolLabel->setText(tr("Protocol"));
    _protocol->setAccessibleName(tr("Protocol"));
    _protocol->setItemText(0, tr("XMODEM (Checksum)"));
    _protocol->setItemText(1, tr("XMODEM (CRC)"));
    _protocol->setItemText(2, tr("XMODEM-1K"));
    _protocol->setItemText(3, tr("YMODEM"));
    _protocol->setItemText(4, tr("ZMODEM"));
    _directionLabel->setText(tr("Direction"));
    _direction->setAccessibleName(tr("Direction"));
    _direction->setItemText(0, tr("Send"));
    _direction->setItemText(1, tr("Receive"));
    _sizeLabel->setText(tr("Exact size (bytes)"));
    _expectedSize->setAccessibleName(tr("Exact size (bytes)"));
    _expectedSize->setPlaceholderText(tr("Optional, 0–4294967295"));
    _browse->setText(tr("Browse…"));
    _start->setText(tr("Start"));
    _cancel->setText(tr("Cancel Transfer"));
    _close->setText(tr("Close"));
    // 按钮文字在此才确定，按译文补足左右留白。
    for (auto* button : {_browse, _start, _cancel, _close})
        NovaTerm::Ui::fitButtonToText(button);
    updateSetup();
    updateProgress(_progress);
}

void SerialFileTransferDialog::reject()
{
    const QPointer<SerialFileTransferDialog> guard(this);
    if (_controller && _controller->isActive())
        _controller->cancel();
    if (guard)
        ElaDialog::reject();
}

void SerialFileTransferDialog::closeEvent(QCloseEvent* event)
{
    const QPointer<SerialFileTransferDialog> guard(this);
    if (_controller && _controller->isActive())
        _controller->cancel();
    if (guard)
        ElaDialog::closeEvent(event);
}
