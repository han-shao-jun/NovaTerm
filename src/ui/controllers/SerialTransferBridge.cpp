#include "SerialTransferBridge.h"

#include "session/transfer/SerialFileTransferController.h"
#include "ui/widgets/SerialTransferForm.h"

#include <QDir>
#include <QUrl>

#include <algorithm>

namespace NovaTerm::Ui {

namespace Form = NovaTerm::Ui::SerialTransferForm;

SerialTransferBridge::SerialTransferBridge(QObject* parent)
    : QObject(parent)
{
    updateHintAndStatus();
}

SerialTransferBridge::~SerialTransferBridge()
{
    bindController(nullptr);
}

QStringList SerialTransferBridge::protocolNames() const
{
    QStringList names;
    for (const auto proto : Form::Protocols)
        names.append(Form::protocolName(proto));
    return names;
}

SerialTransferProtocol SerialTransferBridge::currentProtocol() const noexcept
{
    const int clamped = std::clamp(_protocolIndex, 0, static_cast<int>(std::size(Form::Protocols)) - 1);
    return Form::Protocols[clamped];
}

bool SerialTransferBridge::isXmodem() const noexcept
{
    return Form::isXmodem(currentProtocol());
}

bool SerialTransferBridge::canStartRemoteRz() const noexcept
{
    return _isSend && currentProtocol() == SerialTransferProtocol::Zmodem;
}

void SerialTransferBridge::setProtocolIndex(int index)
{
    const int clamped = std::clamp(index, 0, static_cast<int>(std::size(Form::Protocols)) - 1);
    if (_protocolIndex == clamped)
        return;
    _protocolIndex = clamped;
    if (!canStartRemoteRz())
        _startRemoteRz = false;
    updateHintAndStatus();
    emit formChanged();
    emit stateChanged();
}

void SerialTransferBridge::setIsSend(bool send)
{
    if (_isSend == send)
        return;
    _isSend = send;
    _files.clear();
    _destination.clear();
    _pathDisplay.clear();
    _expectedSize.clear();
    if (!canStartRemoteRz())
        _startRemoteRz = false;
    updateHintAndStatus();
    emit formChanged();
    emit stateChanged();
}

void SerialTransferBridge::setStartRemoteRz(bool enabled)
{
    const bool normalized = enabled && canStartRemoteRz();
    if (_startRemoteRz == normalized)
        return;
    _startRemoteRz = normalized;
    emit formChanged();
}

void SerialTransferBridge::setPathDisplay(const QString& text)
{
    if (_pathDisplay == text)
        return;
    _pathDisplay = text;
    if (_isSend) {
        const QString trimmed = text.trimmed();
        _files = trimmed.isEmpty() ? QStringList{} : QStringList{trimmed};
    } else {
        _destination = text.trimmed();
    }
    updateHintAndStatus();
    emit formChanged();
    emit stateChanged();
}

void SerialTransferBridge::setExpectedSize(const QString& text)
{
    if (_expectedSize == text)
        return;
    _expectedSize = text;
    emit formChanged();
}

void SerialTransferBridge::setSelectedFiles(const QStringList& localPaths)
{
    _files.clear();
    for (const QString& p : localPaths) {
        if (!p.trimmed().isEmpty())
            _files.append(QDir::toNativeSeparators(p.trimmed()));
    }
    if (_files.size() == 1)
        _pathDisplay = _files.first();
    else if (_files.size() > 1)
        _pathDisplay = tr("%1 files selected").arg(_files.size());
    else
        _pathDisplay.clear();
    updateHintAndStatus();
    emit formChanged();
    emit stateChanged();
}

void SerialTransferBridge::setSelectedFileUrls(const QList<QUrl>& urls)
{
    QStringList paths;
    for (const QUrl& u : urls) {
        if (u.isLocalFile())
            paths.append(u.toLocalFile());
    }
    setSelectedFiles(paths);
}

void SerialTransferBridge::setDestinationPath(const QString& localPath)
{
    _destination = localPath.trimmed();
    _pathDisplay = _destination.isEmpty() ? QString{} : QDir::toNativeSeparators(_destination);
    updateHintAndStatus();
    emit formChanged();
    emit stateChanged();
}

void SerialTransferBridge::setDestinationUrl(const QUrl& url)
{
    if (url.isLocalFile())
        setDestinationPath(url.toLocalFile());
}

void SerialTransferBridge::setSessionContext(bool isSerialSession,
                                             const QString& label,
                                             SerialFileTransferController* controller)
{
    // 仅会话类型或传输控制器身份变化才视为切换会话；标题变化只更新显示标签，保留已填写的表单。
    const bool changed = (_serialSession != isSerialSession)
        || (_controller != controller);
    _serialSession = isSerialSession;
    _sessionLabel = isSerialSession ? label : QString{};
    if (changed) {
        resetForm();
        bindController(isSerialSession ? controller : nullptr);
    }
    updateHintAndStatus();
    emit formChanged();
    emit stateChanged();
}

void SerialTransferBridge::resetForm()
{
    // 切换会话时严格重置 startRemoteRz 为 false，绝不跨会话继承自动发送 rz。
    _startRemoteRz = false;
    _files.clear();
    _destination.clear();
    _pathDisplay.clear();
    _expectedSize.clear();
    _detailsText.clear();
    // 清除上个会话的占位/结果文本，否则 updateHintAndStatus 不会回到“就绪”。
    _statusText.clear();
    _progressValue = 0.0;
    _indeterminate = false;
}

void SerialTransferBridge::bindController(SerialFileTransferController* controller)
{
    for (const auto& conn : _connections)
        QObject::disconnect(conn);
    _connections.clear();
    _controller = controller;
    _active = _controller && _controller->isActive();
    if (!_controller)
        return;

    _connections.append(connect(_controller, &SerialFileTransferController::activeChanged,
                                this, [this](bool running) {
        _active = running;
        if (!running)
            _indeterminate = false;
        emit stateChanged();
    }));
    _connections.append(connect(_controller, &SerialFileTransferController::progressChanged,
                                this, [this](const SerialTransferProgress& p) {
        _active = p.active;
        _statusText = p.status;
        if (p.totalBytes && *p.totalBytes > 0) {
            _indeterminate = false;
            _progressValue = std::clamp(
                static_cast<double>(p.transferredBytes) / static_cast<double>(*p.totalBytes),
                0.0, 1.0);
        } else {
            _indeterminate = p.active;
            _progressValue = 0.0;
        }
        _detailsText = p.currentFile.isEmpty()
            ? QStringLiteral("%1 B").arg(p.transferredBytes)
            : QStringLiteral("%1 — %2 B").arg(p.currentFile).arg(p.transferredBytes);
        emit stateChanged();
    }));
    _connections.append(connect(_controller, &SerialFileTransferController::finished,
                                this, [this](bool success, const QString& message) {
        _active = false;
        _indeterminate = false;
        if (success)
            _progressValue = 1.0;
        _statusText = message;
        emit stateChanged();
    }));
    _connections.append(connect(_controller, &QObject::destroyed, this, [this]() {
        _controller = nullptr;
        _active = false;
        updateHintAndStatus();
        emit stateChanged();
    }));
}

QString SerialTransferBridge::buildCurrentRequest(SerialTransferRequest* out) const
{
    Form::Input input;
    input.protocol = currentProtocol();
    input.direction = _isSend ? NovaTerm::FileTransfer::Direction::Send
                              : NovaTerm::FileTransfer::Direction::Receive;
    input.files = _files;
    input.destination = _destination;
    input.expectedSizeText = _expectedSize;
    // §2.1 硬约束：仅在 ZMODEM 发送且用户显式勾选时允许 startRemoteRz。
    input.startRemoteRz = _startRemoteRz && canStartRemoteRz();
    return Form::buildRequest(input, out);
}

bool SerialTransferBridge::startTransfer()
{
    if (!_controller) {
        _statusText = tr("No active serial session.");
        emit stateChanged();
        return false;
    }
    SerialTransferRequest req;
    const QString err = buildCurrentRequest(&req);
    if (!err.isEmpty()) {
        _hintText = err;
        _statusText = err;
        emit stateChanged();
        return false;
    }
    _hintText.clear();
    if (!_controller->start(req)) {
        _statusText = _controller->errorString();
        emit stateChanged();
        return false;
    }
    _active = true;
    _statusText = tr("Starting transfer…");
    emit stateChanged();
    return true;
}

void SerialTransferBridge::cancelTransfer()
{
    if (_controller && _controller->isActive())
        _controller->cancel();
}

void SerialTransferBridge::updateHintAndStatus()
{
    _hintText.clear();
    if (!_serialSession) {
        _statusText = tr("Select a serial session to transfer files.");
        return;
    }
    if (!_controller) {
        _statusText = tr("Serial session is disconnected.");
        return;
    }
    if (_isSend && isXmodem() && _files.size() > 1) {
        _hintText = tr("XMODEM sends one file at a time. Choose a single file.");
    }
    if (!_active && _statusText.isEmpty())
        _statusText = tr("Ready");
}

} // namespace NovaTerm::Ui
