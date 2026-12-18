/**
 * @file   RuntimeConfigCodec.h
 * @brief  RuntimeConfig 与各传输配置快照之间的单一真源编解码辅助函数。
 *
 * 供 SessionFactory、TerminalPage、SessionPanel、SessionPage 共用，集中维护
 * 传输字段键名、默认值与端口边界校验，避免多处手写裸字符串键导致漂移。
 * 密码与私钥口令绝不写入 RuntimeConfig::transport。
 */
#pragma once

#include "SessionTypes.h"

#include <QByteArray>

namespace NovaTerm::RuntimeConfigCodec {

/**
 * @brief 解码缺省字段的策略。
 */
enum class DecodeMode {
    Strict,       ///< 历史重连严格模式：缺省关键字段保持零/空，交由 isValid() 拦截不完整记录
    WithDefaults  ///< 表单编辑与 Profile 装配模式：缺省字段补齐标准默认值
};

/**
 * @brief 安全解析 TCP 端口，杜绝 >65535 截断回绕到错误端口。
 *
 * - 键缺失时：WithDefaults 返回 defaultPort，Strict 返回 0；
 * - 键存在但非整数、<= 0 或 > 65535 时：统一返回 0（由 isValid() 拦截）。
 */
[[nodiscard]] inline quint16 decodePort(const QVariantMap& values,
                                        quint16 defaultPort,
                                        DecodeMode mode)
{
    const QString key = QStringLiteral("port");
    if (!values.contains(key))
        return mode == DecodeMode::WithDefaults ? defaultPort : quint16{0};

    bool ok = false;
    const qlonglong raw = values.value(key).toLongLong(&ok);
    if (!ok || raw < 1 || raw > 65535)
        return 0;
    return static_cast<quint16>(raw);
}

/** @brief 构造本地 Shell 的通用运行时配置快照（不含 UI 标题与 hook 探测字段）。 */
[[nodiscard]] inline RuntimeConfig fromLocalShell(
    int shellType,
    const QString& wslDistribution,
    const QString& label,
    const QString& workingDirectory)
{
    RuntimeConfig runtime;
    runtime.transportKind = TransportKind::LocalShell;
    runtime.title = label.trimmed();
    runtime.transport = {
        {QStringLiteral("shellType"), shellType},
        {QStringLiteral("wslDistribution"), wslDistribution.trimmed()},
        {QStringLiteral("workingDirectory"), workingDirectory.trimmed()},
        {QStringLiteral("label"), label.trimmed()}
    };
    return runtime;
}

/** @brief 编码串口配置到 RuntimeConfig。 */
[[nodiscard]] inline RuntimeConfig fromSerial(const SerialConfig& config)
{
    RuntimeConfig runtime;
    runtime.transportKind = TransportKind::Serial;
    runtime.title = config.label.trimmed();
    runtime.transport = {
        {QStringLiteral("portName"), config.portName},
        {QStringLiteral("baudRate"), config.baudRate},
        {QStringLiteral("dataBits"), static_cast<int>(config.dataBits)},
        {QStringLiteral("parity"), static_cast<int>(config.parity)},
        {QStringLiteral("stopBits"), static_cast<int>(config.stopBits)},
        {QStringLiteral("flowControl"), static_cast<int>(config.flowControl)},
        {QStringLiteral("reconnectSeconds"), config.reconnectSeconds},
        {QStringLiteral("lfImpliesCr"), config.lfImpliesCr},
        {QStringLiteral("interactivePromptPattern"), config.interactivePromptPattern},
        {QStringLiteral("interactiveLineEnding"), config.interactiveLineEnding},
        {QStringLiteral("interactiveRemoteEcho"), config.interactiveRemoteEcho},
        {QStringLiteral("label"), config.label}
    };
    return runtime;
}

/** @brief 从 RuntimeConfig 解码串口配置。 */
[[nodiscard]] inline SerialConfig toSerial(const RuntimeConfig& runtime,
                                           DecodeMode mode = DecodeMode::Strict)
{
    const QVariantMap& values = runtime.transport;
    const bool useDefaults = (mode == DecodeMode::WithDefaults);
    SerialConfig config;
    config.portName = values.value(QStringLiteral("portName")).toString();
    config.baudRate = useDefaults
        ? values.value(QStringLiteral("baudRate"), 115200).toInt()
        : values.value(QStringLiteral("baudRate")).toInt();
    config.dataBits = static_cast<QSerialPort::DataBits>(useDefaults
        ? values.value(QStringLiteral("dataBits"), QSerialPort::Data8).toInt()
        : values.value(QStringLiteral("dataBits")).toInt());
    config.parity = static_cast<QSerialPort::Parity>(useDefaults
        ? values.value(QStringLiteral("parity"), QSerialPort::NoParity).toInt()
        : values.value(QStringLiteral("parity")).toInt());
    config.stopBits = static_cast<QSerialPort::StopBits>(useDefaults
        ? values.value(QStringLiteral("stopBits"), QSerialPort::OneStop).toInt()
        : values.value(QStringLiteral("stopBits")).toInt());
    config.flowControl = static_cast<QSerialPort::FlowControl>(useDefaults
        ? values.value(QStringLiteral("flowControl"), QSerialPort::NoFlowControl).toInt()
        : values.value(QStringLiteral("flowControl")).toInt());
    config.reconnectSeconds = values.value(QStringLiteral("reconnectSeconds"), 0).toInt();
    config.lfImpliesCr = values.value(QStringLiteral("lfImpliesCr"), false).toBool();
    config.interactivePromptPattern =
        values.value(QStringLiteral("interactivePromptPattern")).toString();
    config.interactiveLineEnding =
        values.value(QStringLiteral("interactiveLineEnding"), QStringLiteral("cr")).toString();
    config.interactiveRemoteEcho =
        values.value(QStringLiteral("interactiveRemoteEcho"), true).toBool();
    config.label = values.value(QStringLiteral("label")).toString();
    return config;
}

/** @brief 编码 SSH 非敏感字段到 RuntimeConfig（密码/私钥口令仅走 CredentialStore）。 */
[[nodiscard]] inline RuntimeConfig fromSsh(const SshConfig& config)
{
    RuntimeConfig runtime;
    runtime.transportKind = TransportKind::Ssh;
    runtime.title = config.label.trimmed();
    runtime.transport = {
        {QStringLiteral("host"), config.host},
        {QStringLiteral("username"), config.username},
        {QStringLiteral("port"), config.port},
        {QStringLiteral("authMethod"), config.authMethod},
        {QStringLiteral("privateKeyPath"), config.privateKeyPath},
        {QStringLiteral("terminalType"), config.terminalType},
        {QStringLiteral("interactiveShellKind"), config.interactiveShellKind},
        {QStringLiteral("keepAliveSeconds"), config.keepAliveSeconds},
        {QStringLiteral("label"), config.label}
    };
    return runtime;
}

/** @brief 从 RuntimeConfig 解码 SSH 非敏感配置（不填充密码/私钥口令）。 */
[[nodiscard]] inline SshConfig toSsh(const RuntimeConfig& runtime,
                                     DecodeMode mode = DecodeMode::Strict)
{
    const QVariantMap& values = runtime.transport;
    const bool useDefaults = (mode == DecodeMode::WithDefaults);
    SshConfig config;
    config.host = values.value(QStringLiteral("host")).toString();
    config.username = values.value(QStringLiteral("username")).toString();
    config.port = decodePort(values, 22, mode);
    config.authMethod = useDefaults
        ? values.value(QStringLiteral("authMethod"), QStringLiteral("password")).toString()
        : values.value(QStringLiteral("authMethod")).toString();
    config.privateKeyPath = values.value(QStringLiteral("privateKeyPath")).toString();
    config.terminalType = useDefaults
        ? values.value(QStringLiteral("terminalType"), QStringLiteral("xterm-256color")).toString()
        : values.value(QStringLiteral("terminalType")).toString();
    // 旧记录缺少保活字段时沿用新会话默认值，显式的 0 仍表示禁用。
    config.keepAliveSeconds = values.value(QStringLiteral("keepAliveSeconds"),
                                           config.keepAliveSeconds).toInt();
    config.label = values.value(QStringLiteral("label")).toString();
    config.interactiveShellKind =
        values.value(QStringLiteral("interactiveShellKind")).toString();
    return config;
}

/** @brief 取出 SSH 凭据字节（按 authMethod 区分密码或私钥口令）。 */
[[nodiscard]] inline QByteArray sshSecretBytes(const SshConfig& config)
{
    return config.authMethod == QStringLiteral("password")
        ? config.password.toUtf8()
        : config.keyPassphrase.toUtf8();
}

/** @brief 编码 Telnet 配置到 RuntimeConfig。 */
[[nodiscard]] inline RuntimeConfig fromTelnet(const TelnetConfig& config)
{
    RuntimeConfig runtime;
    runtime.transportKind = TransportKind::Telnet;
    runtime.title = config.label.trimmed();
    runtime.transport = {
        {QStringLiteral("host"), config.host},
        {QStringLiteral("port"), config.port},
        {QStringLiteral("terminalType"), config.terminalType},
        {QStringLiteral("naws"), config.naws},
        {QStringLiteral("binaryMode"), config.binaryMode},
        {QStringLiteral("keepAliveSeconds"), config.keepAliveSeconds},
        {QStringLiteral("label"), config.label}
    };
    return runtime;
}

/** @brief 从 RuntimeConfig 解码 Telnet 配置。 */
[[nodiscard]] inline TelnetConfig toTelnet(const RuntimeConfig& runtime,
                                           DecodeMode mode = DecodeMode::WithDefaults)
{
    const QVariantMap& values = runtime.transport;
    TelnetConfig config;
    config.host = values.value(QStringLiteral("host")).toString();
    config.port = decodePort(values, 23, mode);
    config.terminalType = values.value(
        QStringLiteral("terminalType"), QStringLiteral("xterm-256color")).toString();
    config.naws = values.value(QStringLiteral("naws"), true).toBool();
    config.binaryMode = values.value(QStringLiteral("binaryMode"), false).toBool();
    config.keepAliveSeconds =
        values.value(QStringLiteral("keepAliveSeconds"), 0).toInt();
    config.label = values.value(QStringLiteral("label")).toString();
    return config;
}

} // namespace NovaTerm::RuntimeConfigCodec
