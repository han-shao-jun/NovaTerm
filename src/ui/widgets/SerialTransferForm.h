/**
 * @file   SerialTransferForm.h
 * @brief  串口文件传输窗口与侧边面板共用的表单校验、请求构造和进度格式化（纯头文件）。
 *
 * 文案沿用 SerialFileTransferDialog 的翻译上下文，窗口与面板显示一致的提示，
 * 也不产生重复译文。
 */
#pragma once

#include "session/transfer/SerialTransferTypes.h"

#include <QCoreApplication>
#include <QFileInfo>
#include <QLocale>
#include <QString>
#include <QStringList>
#include <algorithm>

namespace NovaTerm::Ui::SerialTransferForm {

/** @brief 协议下拉框条目顺序（与 SerialTransferProtocol 数值对应）。 */
inline constexpr SerialTransferProtocol Protocols[] = {
    SerialTransferProtocol::XmodemChecksum, SerialTransferProtocol::XmodemCrc,
    SerialTransferProtocol::Xmodem1K, SerialTransferProtocol::Ymodem,
    SerialTransferProtocol::Zmodem};

/** @brief 协议显示名。 */
inline QString protocolName(SerialTransferProtocol protocol)
{
    switch (protocol) {
    case SerialTransferProtocol::XmodemChecksum:
        return QCoreApplication::translate("SerialFileTransferDialog", "XMODEM (Checksum)");
    case SerialTransferProtocol::XmodemCrc:
        return QCoreApplication::translate("SerialFileTransferDialog", "XMODEM (CRC)");
    case SerialTransferProtocol::Xmodem1K:
        return QCoreApplication::translate("SerialFileTransferDialog", "XMODEM-1K");
    case SerialTransferProtocol::Ymodem:
        return QCoreApplication::translate("SerialFileTransferDialog", "YMODEM");
    case SerialTransferProtocol::Zmodem:
        break;
    }
    return QCoreApplication::translate("SerialFileTransferDialog", "ZMODEM");
}

/** @brief XMODEM 系列只支持单文件，接收时需要完整目标文件路径。 */
inline bool isXmodem(SerialTransferProtocol protocol)
{
    return protocol == SerialTransferProtocol::XmodemChecksum
        || protocol == SerialTransferProtocol::XmodemCrc
        || protocol == SerialTransferProtocol::Xmodem1K;
}

/** @brief 表单当前取值；文件列表只在发送时使用，目标路径与精确大小只在接收时使用。 */
struct Input {
    SerialTransferProtocol protocol{SerialTransferProtocol::Zmodem};
    NovaTerm::FileTransfer::Direction direction{NovaTerm::FileTransfer::Direction::Send};
    QStringList files;
    QString destination;
    QString expectedSizeText;
    bool startRemoteRz{false};
};

/**
 * @brief 校验表单并构造传输请求。
 * @return 空字符串表示成功并写入 @p request；否则为面向用户的错误说明。
 */
inline QString buildRequest(const Input& input, SerialTransferRequest* request)
{
    SerialTransferRequest result;
    result.protocol = input.protocol;
    result.direction = input.direction;
    const bool xmodem = isXmodem(input.protocol);
    if (input.direction == NovaTerm::FileTransfer::Direction::Send) {
        if (input.files.isEmpty())
            return QCoreApplication::translate("SerialFileTransferDialog",
                "Choose at least one file to send.");
        if (xmodem && input.files.size() != 1)
            return QCoreApplication::translate("SerialFileTransferDialog",
                "XMODEM sends one file at a time. Choose a single file.");
        if (input.files.size() > static_cast<qsizetype>(NovaTerm::FileTransfer::MaxFiles))
            return QCoreApplication::translate("SerialFileTransferDialog",
                "Choose no more than %1 files.").arg(NovaTerm::FileTransfer::MaxFiles);
        result.files = input.files;
        result.startRemoteRz = input.startRemoteRz && input.protocol == SerialTransferProtocol::Zmodem;
    } else {
        result.destination = input.destination;
        if (result.destination.isEmpty())
            return QCoreApplication::translate("SerialFileTransferDialog",
                "Choose where to save the received files.");
        const QFileInfo target(result.destination);
        if (xmodem) {
            if (target.exists() || target.isSymLink())
                return QCoreApplication::translate("SerialFileTransferDialog",
                    "The receiving file already exists. Choose a new file name.");
            const QString size = input.expectedSizeText.trimmed();
            if (!size.isEmpty()) {
                bool valid = false;
                const quint64 bytes = size.toULongLong(&valid);
                if (!valid || bytes > NovaTerm::FileTransfer::MaxFileSize)
                    return QCoreApplication::translate("SerialFileTransferDialog",
                        "Enter a file size from 0 to 4294967295 bytes, or leave it blank.");
                result.expectedSize = bytes;
            }
        } else if (!target.isDir()) {
            return QCoreApplication::translate("SerialFileTransferDialog",
                "Choose an existing receiving folder.");
        }
    }
    if (request)
        *request = std::move(result);
    return {};
}

/** @brief 已选发送文件的摘要：文件名以分号连接，多文件时附数量。 */
inline QString filesSummary(const QStringList& files)
{
    QStringList names;
    for (const auto& file : files)
        names.append(QFileInfo(file).fileName());
    QString summary = names.join(QStringLiteral("; "));
    if (files.size() > 1)
        summary += QStringLiteral(" (%1)").arg(files.size());
    return summary;
}

/** @brief 格式化字节数为人类易读的容量字符串。 */
inline QString formatByteCount(quint64 bytes, const QLocale& locale)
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

/** @brief 格式化传输速率；采样过短或尚无数据时返回空串。 */
inline QString formatTransferRate(quint64 bytes, qint64 elapsedMs, const QLocale& locale)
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

/** @brief 进度比例（0~1）；总量未知或为零时返回空。避免 32 位进度控件截断大文件。 */
inline std::optional<double> progressRatio(const SerialTransferProgress& progress)
{
    if (!progress.totalBytes || *progress.totalBytes == 0)
        return std::nullopt;
    return std::min(1.0, static_cast<double>(progress.transferredBytes)
                         / static_cast<double>(*progress.totalBytes));
}

} // namespace NovaTerm::Ui::SerialTransferForm
