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
#include <QPointer>
#ifdef Q_OS_WINDOWS
#include <cfgmgr32.h>
#include <ntddser.h>
#include <vector>
#endif

namespace {
constexpr int DeviceRefreshDelayMs = 150;
#ifdef Q_OS_WINDOWS
// 登记时保存设备接口路径，拔出后接口属性可能已不可查询。
QString interfaceForPort(const QString& name)
{
    GUID guid = GUID_DEVINTERFACE_COMPORT;
    std::vector<wchar_t> interfaces;
    CONFIGRET result;
    do {
        ULONG length = 0;
        if (CM_Get_Device_Interface_List_SizeW(&length, &guid, nullptr, CM_GET_DEVICE_INTERFACE_LIST_PRESENT) != CR_SUCCESS)
            return {};
        interfaces.resize(length);
        result = CM_Get_Device_Interface_ListW(&guid, nullptr, interfaces.data(), length, CM_GET_DEVICE_INTERFACE_LIST_PRESENT);
    } while (result == CR_BUFFER_SMALL);
    if (result != CR_SUCCESS)
        return {};
    for (auto* path = interfaces.data(); *path; path += wcslen(path) + 1) {
        wchar_t port[MAX_PATH];
        ULONG bytes = sizeof(port);
        DEVPROPTYPE type;
        if (CM_Get_Device_Interface_PropertyW(path, &DEVPKEY_DeviceInterface_Serial_PortName, &type,
                reinterpret_cast<BYTE*>(port), &bytes, 0) == CR_SUCCESS && type == DEVPROP_TYPE_STRING
            && name.compare(QString::fromWCharArray(port), Qt::CaseInsensitive) == 0)
            return QString::fromWCharArray(path);
    }
    return {};
}
#endif
}

SerialPortInfo::SerialPortInfo(QWidget *parent) : QWidget(parent)
{
    hide();
    _deviceRefreshTimer.setSingleShot(true);
    _deviceRefreshTimer.setInterval(DeviceRefreshDelayMs);
    connect(&_deviceRefreshTimer, &QTimer::timeout, this, &SerialPortInfo::refreshPorts);

#ifdef Q_OS_WINDOWS
    // RegisterDeviceNotification 需要 HWND，故 registerEvent() 内部会调用 winId()。
    // 若在 SessionPage 构造阶段立即调用，会迫使 Qt 在布局就绪前创建原生窗口层级，
    // 导致首帧残留脏绘制，直到对话框被重新调整大小才刷新。故推迟到事件循环。
    QTimer::singleShot(0, this, &SerialPortInfo::registerEvent);
#elif defined(Q_OS_LINUX)
    registerEvent();
#endif
    _portsAvailable = availablePorts();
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
    if (m_udevNotifier)
        m_udevNotifier->setEnabled(false);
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

void SerialPortInfo::refreshPorts()
{
    const QStringList ports = availablePorts();
    if (ports == _portsAvailable)
        return;

    _portsAvailable = ports;
    const QPointer<SerialPortInfo> self(this);
    const QStringList usingSnapshot = _portsUsing;
    for (const auto& port : usingSnapshot) {
        const auto portName = port.section(QLatin1Char(':'), 0, 0);
        const bool stillAvailable = std::any_of(_portsAvailable.cbegin(), _portsAvailable.cend(),
            [&portName](const QString& entry) {
                return entry.section(QLatin1Char(':'), 0, 0) == portName;
            });
        if (!stillAvailable && unregisterUsingSerialPort(port)) {
            emit disconnected(port);
            if (!self)
                return;
        }
    }
    if (_portsAvailable == ports)
        emit update(ports);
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
    DEV_BROADCAST_DEVICEINTERFACE filter{};
    filter.dbcc_size = sizeof(DEV_BROADCAST_DEVICEINTERFACE);
    filter.dbcc_devicetype = DBT_DEVTYP_DEVICEINTERFACE;
    filter.dbcc_classguid = GUID_DEVINTERFACE_COMPORT;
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
    const auto* msg = static_cast<const MSG*>(message);
    if (msg->message != WM_DEVICECHANGE)
        return false;
    switch (msg->wParam) {
    case DBT_DEVNODES_CHANGED:
        _deviceRefreshTimer.start();
        break;
    case DBT_DEVICEARRIVAL:
    case DBT_DEVICEREMOVECOMPLETE: {
        const auto* device = reinterpret_cast<const DEV_BROADCAST_HDR*>(msg->lParam);
        if (device && (device->dbch_devicetype == DBT_DEVTYP_DEVICEINTERFACE
                       || device->dbch_devicetype == DBT_DEVTYP_PORT)) {
            _deviceRefreshTimer.start();
            if (msg->wParam == DBT_DEVICEREMOVECOMPLETE && !_portsUsing.isEmpty()) {
                if (device->dbch_devicetype == DBT_DEVTYP_PORT) {
                    const auto* port = reinterpret_cast<const DEV_BROADCAST_PORT_W*>(device);
                    portRemoved(QString::fromWCharArray(port->dbcp_name));
                } else {
                    const auto* iface = reinterpret_cast<const DEV_BROADCAST_DEVICEINTERFACE_W*>(device);
                    const auto registration = _interfacesByPort.key(QString::fromWCharArray(iface->dbcc_name).toCaseFolded());
                    if (!registration.isEmpty())
                        portRemoved(registration.section(QLatin1Char(':'), 0, 0));
                }
            }
        }
        break;
    }
    default:
        break;
    }
    return false;
}

#elif defined(Q_OS_LINUX)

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
    if (udev_monitor_filter_add_match_subsystem_devtype(m_udevMonitor, "tty", nullptr) < 0
        || udev_monitor_enable_receiving(m_udevMonitor) < 0) {
        qWarning() << "SerialPortInfo: Failed to start udev monitor";
        return;
    }

    int fd = udev_monitor_get_fd(m_udevMonitor);
    m_udevNotifier = new QSocketNotifier(fd, QSocketNotifier::Read, this);
    connect(m_udevNotifier, &QSocketNotifier::activated, this, &SerialPortInfo::onDeviceChanged);
}

/**
 * @brief 处理 udev 设备变化事件
 */
void SerialPortInfo::onDeviceChanged()
{
    auto* device = udev_monitor_receive_device(m_udevMonitor);
    if (!device)
        return;

    const bool removed = qstrcmp(udev_device_get_action(device), "remove") == 0;
    const auto name = QString::fromLocal8Bit(udev_device_get_sysname(device));
    udev_device_unref(device);
    _deviceRefreshTimer.start();
    if (removed)
        portRemoved(name);
}

#endif

/**
 * @brief 注册要使用的串口
 * @param comport 串口名带描述符，用":"隔开
 */
void SerialPortInfo::registerUsingSerialPort(const QString &comport)
{
    _portsUsing.append(comport);
#ifdef Q_OS_WINDOWS
    const auto name = comport.section(QLatin1Char(':'), 0, 0);
    _interfacesByPort.insert(comport, interfaceForPort(name).toCaseFolded());
#endif
}

void SerialPortInfo::portRemoved(const QString& name)
{
    const auto registered = _portsUsing;
    const QPointer<SerialPortInfo> self(this);
    for (const auto& port : registered) {
        if (port.section(QLatin1Char(':'), 0, 0) == name && unregisterUsingSerialPort(port)) {
            emit disconnected(port);
            if (!self) return;
        }
    }
}

/**
 * @brief 取消注册使用的串口
 * @param comport 串口名带描述符，用":"隔开
 * @return 是否成功取消注册
 */
bool SerialPortInfo::unregisterUsingSerialPort(const QString &comport)
{
    const bool removed = _portsUsing.removeOne(comport);
#ifdef Q_OS_WINDOWS
    if (!_portsUsing.contains(comport))
        _interfacesByPort.remove(comport);
#endif
    return removed;
}

/**
 * @brief 获取可用的端口
 * @return 可用的端口的列表
 */
QStringList SerialPortInfo::availablePorts()
{
    QStringList portList;

    for (const auto &info : QSerialPortInfo::availablePorts()) {
        const QString portName = info.portName();
#ifdef Q_OS_LINUX
        // Linux 的 tty 子系统包含控制台、虚拟终端以及未实际连接的
        // ttyS 设备。串口助手默认只显示常见的 USB 串口设备。
        if (!portName.startsWith(QLatin1String("ttyUSB")) &&
            !portName.startsWith(QLatin1String("ttyACM"))) {
            continue;
        }
#endif

        QString displayName = portName;
        if (!info.description().isEmpty()) {
            displayName.append(QLatin1Char(':')).append(info.description());
        }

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
