/**
 * @file SerialTransferBridge.h
 * @brief M4 串口文件传输（XMODEM / YMODEM / ZMODEM）QML 桥接控制器（NTQ-402）。
 *
 * 严格保持 §2.1 语义：
 * - “在设备上执行 rz” 默认关闭（startRemoteRz == false），每次切换串口会话重置为 false；
 * - 仅在用户显式开启且为 ZMODEM 发送时通过 SerialTransferRequest::startRemoteRz 传递；
 * - 复用纯头文件 SerialTransferForm.h 校验逻辑与 Session 持有的 SerialFileTransferController。
 */
#pragma once

#include "session/transfer/SerialFileTransferController.h"
#include "session/transfer/SerialTransferTypes.h"

#include <QList>
#include <QMetaObject>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QUrl>

namespace NovaTerm::Ui {

class SerialTransferBridge final : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool serialSession READ serialSession NOTIFY stateChanged)
    Q_PROPERTY(bool available READ available NOTIFY stateChanged)
    Q_PROPERTY(bool active READ active NOTIFY stateChanged)
    Q_PROPERTY(QString sessionLabel READ sessionLabel NOTIFY stateChanged)
    Q_PROPERTY(QStringList protocolNames READ protocolNames CONSTANT)
    Q_PROPERTY(int protocolIndex READ protocolIndex WRITE setProtocolIndex NOTIFY formChanged)
    Q_PROPERTY(bool isSend READ isSend WRITE setIsSend NOTIFY formChanged)
    Q_PROPERTY(bool isXmodem READ isXmodem NOTIFY formChanged)
    Q_PROPERTY(bool canStartRemoteRz READ canStartRemoteRz NOTIFY formChanged)
    Q_PROPERTY(bool startRemoteRz READ startRemoteRz WRITE setStartRemoteRz NOTIFY formChanged)
    Q_PROPERTY(QString pathDisplay READ pathDisplay WRITE setPathDisplay NOTIFY formChanged)
    Q_PROPERTY(QString expectedSize READ expectedSize WRITE setExpectedSize NOTIFY formChanged)
    Q_PROPERTY(QString hintText READ hintText NOTIFY stateChanged)
    Q_PROPERTY(QString statusText READ statusText NOTIFY stateChanged)
    Q_PROPERTY(QString detailsText READ detailsText NOTIFY stateChanged)
    Q_PROPERTY(double progress READ progress NOTIFY stateChanged)
    Q_PROPERTY(bool indeterminate READ indeterminate NOTIFY stateChanged)

public:
    explicit SerialTransferBridge(QObject* parent = nullptr);
    ~SerialTransferBridge() override;

    void setSessionContext(bool isSerialSession,
                           const QString& label,
                           SerialFileTransferController* controller);

    [[nodiscard]] bool serialSession() const noexcept { return _serialSession; }
    [[nodiscard]] bool available() const noexcept { return _serialSession && _controller != nullptr; }
    [[nodiscard]] bool active() const noexcept { return _active; }
    [[nodiscard]] QString sessionLabel() const { return _sessionLabel; }
    [[nodiscard]] QStringList protocolNames() const;
    [[nodiscard]] int protocolIndex() const noexcept { return _protocolIndex; }
    void setProtocolIndex(int index);
    [[nodiscard]] bool isSend() const noexcept { return _isSend; }
    void setIsSend(bool send);
    [[nodiscard]] bool isXmodem() const noexcept;
    [[nodiscard]] bool canStartRemoteRz() const noexcept;
    [[nodiscard]] bool startRemoteRz() const noexcept { return _startRemoteRz; }
    void setStartRemoteRz(bool enabled);
    [[nodiscard]] QString pathDisplay() const { return _pathDisplay; }
    void setPathDisplay(const QString& text);
    [[nodiscard]] QString expectedSize() const { return _expectedSize; }
    void setExpectedSize(const QString& text);

    [[nodiscard]] QString hintText() const { return _hintText; }
    [[nodiscard]] QString statusText() const { return _statusText; }
    [[nodiscard]] QString detailsText() const { return _detailsText; }
    [[nodiscard]] double progress() const noexcept { return _progressValue; }
    [[nodiscard]] bool indeterminate() const noexcept { return _indeterminate; }

    Q_INVOKABLE void setSelectedFiles(const QStringList& localPaths);
    Q_INVOKABLE void setSelectedFileUrls(const QList<QUrl>& urls);
    Q_INVOKABLE void setDestinationPath(const QString& localPath);
    Q_INVOKABLE void setDestinationUrl(const QUrl& url);
    Q_INVOKABLE bool startTransfer();
    Q_INVOKABLE void cancelTransfer();

    /** @brief 语言切换后刷新依赖 tr() 的提示与状态文案。 */
    void retranslate()
    {
        updateHintAndStatus();
        emit stateChanged();
    }

    /** @brief 供单测核验请求构造（不改变运行时状态）。 */
    [[nodiscard]] QString buildCurrentRequest(SerialTransferRequest* out) const;

signals:
    void stateChanged();
    void formChanged();

private:
    SerialTransferProtocol currentProtocol() const noexcept;
    void bindController(SerialFileTransferController* controller);
    void resetForm();
    void updateHintAndStatus();

    bool _serialSession{false};
    bool _active{false};
    QString _sessionLabel;
    QPointer<SerialFileTransferController> _controller;
    QList<QMetaObject::Connection> _connections;

    // 默认协议为 ZMODEM（索引 4），方向为发送，自动执行 rz 严格默认 false。
    int _protocolIndex{4};
    bool _isSend{true};
    bool _startRemoteRz{false};
    QStringList _files;
    QString _destination;
    QString _pathDisplay;
    QString _expectedSize;

    QString _hintText;
    QString _statusText;
    QString _detailsText;
    double _progressValue{0.0};
    bool _indeterminate{false};
};

} // namespace NovaTerm::Ui
