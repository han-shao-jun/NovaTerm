/**
 * @file   SerialTransferPanel.h
 * @brief  文件传输停靠区中的串口文件传输面板：窄栏紧凑表单，可直接发起、观察与取消传输。
 */
#pragma once

#include "session/transfer/SerialTransferTypes.h"

#include <QMetaObject>
#include <QPointer>
#include <QStringList>
#include <QWidget>

class ElaCheckBox;
class ElaComboBox;
class ElaIconButton;
class ElaLineEdit;
class ElaProgressBar;
class ElaPushButton;
class ElaRadioButton;
class ElaText;
class SerialFileTransferController;

/**
 * @brief 串口会话在文件传输停靠区中的面板。
 *
 * 只保留窄栏需要的控件：协议、方向、文件/目录、XMODEM 接收精确大小、开始/取消与进度。
 * 校验与请求构造复用 SerialTransferForm，和右键菜单打开的传输窗口规则一致；
 * 完整说明和更多状态仍可通过“在窗口中打开”查看。只保存控制器观察指针，控制器由 Session 持有。
 */
class SerialTransferPanel final : public QWidget
{
    Q_OBJECT
public:
    explicit SerialTransferPanel(QWidget* parent = nullptr);

    /**
     * @brief 切换观察的串口会话；换会话时清空未提交的文件选择。
     * @param label      会话显示名，同时作为面板 windowTitle 供停靠区标题使用。
     * @param controller 可传输时的会话控制器；串口未连接或非 8 数据位时为 nullptr。
     */
    void setSessionContext(const QString& label, SerialFileTransferController* controller);

signals:
    /** @brief 请求打开完整传输窗口；空闲时按给定方向预选，活动传输时仅显示窗口。 */
    void transferRequested(NovaTerm::FileTransfer::Direction direction);

private:
    [[nodiscard]] SerialTransferProtocol protocol() const;
    [[nodiscard]] NovaTerm::FileTransfer::Direction direction() const;
    void bindController(SerialFileTransferController* controller);
    void resetForm();
    void choosePath();
    void startTransfer();
    void showError(const QString& message);
    void updateSetup();
    void updateState();
    void updateProgress(const SerialTransferProgress& progress);
    void retranslateUi();

    QPointer<SerialFileTransferController> _controller;
    QList<QMetaObject::Connection> _controllerConnections;
    QStringList _files;
    SerialTransferProgress _progress;
    QString _resultText;
    bool _resultSuccess{false};
    bool _active{false}; ///< 最近一次 activeChanged 的值；绑定时取控制器当前状态。

    ElaText* _protocolLabel{nullptr};
    ElaComboBox* _protocol{nullptr};
    ElaText* _directionLabel{nullptr};
    ElaRadioButton* _send{nullptr};
    ElaRadioButton* _receive{nullptr};
    ElaText* _pathLabel{nullptr};
    ElaLineEdit* _path{nullptr};
    ElaIconButton* _browse{nullptr};
    ElaText* _sizeLabel{nullptr};
    ElaCheckBox* _startRz{nullptr};
    ElaLineEdit* _expectedSize{nullptr};
    ElaText* _hint{nullptr};
    ElaPushButton* _start{nullptr};
    ElaPushButton* _cancel{nullptr};
    ElaIconButton* _openWindow{nullptr};
    ElaText* _status{nullptr};
    ElaProgressBar* _progressBar{nullptr};
    ElaText* _details{nullptr};
};
