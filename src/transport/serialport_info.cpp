/**
 * @file   serialport_info.cpp
 * @brief  串口枚举与热插拔监控实现。
 *
 * 平台相关部分用 #ifdef 隔离：
 *   • Windows: 注册设备接口通知，在 nativeEvent() 中处理 WM_DEVICECHANGE。
 *   • Linux  : udev monitor 通过 QSocketNotifier 异步通知设备变化。
 */
#include "serialport_info.h"

#include <QCollator>
#include <QTimer>

SerialPortInfo::SerialPortInfo(QWidget *parent) : QWidget(parent)
{
    setParent(parent);
    hide();
#ifdef Q_OS_WINDOWS
    // RegisterDeviceNotification 需要 HWND，故 registerEvent() 内部会调用 winId()。
    // 若在 SessionPage 构造阶段立即调用，会迫使 Qt 在布局就绪前创建原生窗口层级，
    // 导致首帧残留脏绘制，直到对话框被重新调整大小才刷新。故推迟到事件循环。
    QTimer::singleShot(0, this, [this]() { registerEvent(); });
#else
    registerEvent();
#endif
    portsAvailable = availablePorts();
    portsUsing.clear();
}

SerialPortInfo::~SerialPortInfo()
{
#ifdef Q_OS_WINDOWS
    if (m_deviceNotifier) {
        if (!UnregisterDeviceNotification(m_deviceNotifier)) {
            qWarning() << "SerialPortInfo: UnregisterDeviceNotification failed:"
                       << GetLastError();
        }
        m_deviceNotifier = nullptr;
    }
#elif defined(Q_OS_LINUX)
    if (m_udevMonitor) {
        udev_monitor_unref(m_udevMonitor);
        m_udevMonitor = nullptr;
    }
    if (m_udev) {
        udev_unref(m_udev);
        m_udev = nullptr;
    }
#endif
}

#ifdef Q_OS_WINDOWS

/**
 * @brief 注册 Windows 平台串口插拔事件。
 *
 * 通过 RegisterDeviceNotification 订阅设备接口变更通知，
 * 收到 WM_DEVICECHANGE 后在 nativeEvent() 中分发处理。
 */
void SerialPortInfo::registerEvent()
{
    // 仅订阅串口设备接口（GUID_DEVINTERFACE_COMPORT）。
    static const GUID ComPortInterfaceGuid = {
        0x86e0d1e0, 0x8089, 0x11d0,
        {0x9c, 0xe4, 0x08, 0x00, 0x3e, 0x30, 0x1f, 0x73}
    };
    DEV_BROADCAST_DEVICEINTERFACE filter{};
    filter.dbcc_size = sizeof(DEV_BROADCAST_DEVICEINTERFACE);
    filter.dbcc_devicetype = DBT_DEVTYP_DEVICEINTERFACE;
    filter.dbcc_classguid = ComPortInterfaceGuid;
    m_deviceNotifier = RegisterDeviceNotification(
        HANDLE(this->winId()), &filter, DEVICE_NOTIFY_WINDOW_HANDLE);
    if (!m_deviceNotifier) {
        qWarning() << "SerialPortInfo: RegisterDeviceNotification failed:"
                   << GetLastError();
    }
}

/**
 * @brief 处理 Windows 平台原生设备变更事件（WM_DEVICECHANGE）。
 * @param eventType 原生事件类型（此处为 "windows_generic_MSG"）。
 * @param message   指向 MSG 结构的指针。
 * @param result    事件处理结果输出（本实现始终不拦截，返回 false）。
 * @return 是否拦截该事件（false 表示交由 Qt 继续派发）。
 */
bool SerialPortInfo::nativeEvent(const QByteArray &eventType, void *message, qintptr *result)
{
    Q_UNUSED(eventType);
    Q_UNUSED(result);
    if (!message)
        return false;
    MSG *msg = reinterpret_cast<MSG *>(message); // 第一层解算
    if (msg->message != WM_DEVICECHANGE)
        return false;
    const PDEV_BROADCAST_HDR lParam =
        reinterpret_cast<PDEV_BROADCAST_HDR>(msg->lParam); // 第二层解算
    if (!lParam)
        return false;
    switch (msg->wParam) {
    case DBT_DEVICEARRIVAL: // 设备插入
        if (lParam->dbch_devicetype == DBT_DEVTYP_DEVICEINTERFACE) {
            qDebug() << "DBT_DEVICEARRIVAL";
            portsAvailable = availablePorts();
            emit update(portsAvailable);
        }
        break;
    case DBT_DEVICEREMOVECOMPLETE: // 设备移除
        if (lParam->dbch_devicetype == DBT_DEVTYP_DEVICEINTERFACE) {
            qDebug() << "DBT_DEVICEREMOVECOMPLETE";
            portsAvailable = availablePorts();
            if (!portsUsing.empty()) {
                const QStringList usingSnapshot = portsUsing;
                for (const auto &uart : usingSnapshot) {
                    if (!portsAvailable.contains(uart)) {
                        qDebug() << uart;
                        emit disconnected(uart);
                        this->unregisterUsingSerialPort(uart); // 移除正在被使用串口
                    }
                }
            }
            emit update(portsAvailable);
        }
        break;
    default:
        break;
    }
    return false;
}

#else  // Q_OS_LINUX

/**
 * @brief 注册linux平台串口插拔事件（通过 udev 监控 tty 设备变化）
 */
void SerialPortInfo::registerEvent()
{
    m_udev = udev_new();
    if (!m_udev) {
        qWarning() << "SerialPortInfo: Failed to create udev context";
        return;
    }

    m_udevMonitor = udev_monitor_new_from_netlink(m_udev, "udev");
    if (!m_udevMonitor) {
        qWarning() << "SerialPortInfo: Failed to create udev monitor";
        udev_unref(m_udev);
        m_udev = nullptr;
        return;
    }

    // 只监听 tty 子系统的设备变化（串口属于 tty 子系统）
    udev_monitor_filter_add_match_subsystem_devtype(m_udevMonitor, "tty", nullptr);
    udev_monitor_enable_receiving(m_udevMonitor);

    int fd = udev_monitor_get_fd(m_udevMonitor);
    m_udevNotifier = new QSocketNotifier(fd, QSocketNotifier::Read, this);
    connect(m_udevNotifier, &QSocketNotifier::activated, this, &SerialPortInfo::onDeviceChanged);
}

/**
 * @brief 处理 udev 设备变化事件
 */
void SerialPortInfo::onDeviceChanged()
{
    struct udev_device *dev = udev_monitor_receive_device(m_udevMonitor);
    if (!dev) {
        return;
    }

    QString action = QString::fromLatin1(udev_device_get_action(dev));
    QString devnode = QString::fromLatin1(udev_device_get_devnode(dev));
    udev_device_unref(dev);

    // 只处理 /dev/tty* 设备（串口设备）
    if (!devnode.startsWith("/dev/tty")) {
        return;
    }

    qDebug() << "Serial port" << action << ":" << devnode;

    portsAvailable = availablePorts();

    if (action == "remove") {
        if (!portsUsing.empty()) {
            const QStringList usingSnapshot = portsUsing;
            for (const auto &uart : usingSnapshot) {
                if (!portsAvailable.contains(uart)) {
                    qDebug() << uart;
                    emit disconnected(uart);
                    this->unregisterUsingSerialPort(uart); // 移除正在被使用串口
                }
            }
        }
    }
    emit update(portsAvailable);
}

#endif

/**
 * @brief 注册要使用的串口
 * @param comport 串口名带描述符，用":"隔开
 */
void SerialPortInfo::registerUsingSerialPort(const QString &comport) { portsUsing.append(comport); }

/**
 * @brief 取消注册使用的串口
 * @param comport 串口名带描述符，用":"隔开
 * @return 是否成功取消注册
 */
bool SerialPortInfo::unregisterUsingSerialPort(const QString &comport)
{
    return portsUsing.removeOne(comport);
}

/**
 * @brief 获取可用的端口
 * @return 可用的端口的列表
 */
QStringList SerialPortInfo::availablePorts()
{
    QStringList portList;

    for (const auto &info : QSerialPortInfo::availablePorts()) {
#ifdef Q_OS_WINDOWS
        const QString portName = info.portName();
#else
        // Linux 的 tty 子系统包含控制台、虚拟终端以及未实际连接的
        // ttyS 设备。串口助手默认只显示常见的 USB 串口设备。
        const QString portName = info.portName();
        if (!portName.startsWith(QLatin1String("ttyUSB")) &&
            !portName.startsWith(QLatin1String("ttyACM"))) {
            continue;
        }
#endif

        QString displayName = portName;
        if (!info.description().isEmpty()) {
            displayName.append(QLatin1Char(':')).append(info.description());
        }

        qDebug() << "Available port:" << displayName;
        portList.append(displayName);
    }

    QCollator collator;
    collator.setCaseSensitivity(Qt::CaseInsensitive);
    collator.setNumericMode(true);
    std::sort(portList.begin(), portList.end(),
              [&collator](const QString &left, const QString &right) {
                  return collator.compare(left, right) < 0;
              });

    return portList;
}
