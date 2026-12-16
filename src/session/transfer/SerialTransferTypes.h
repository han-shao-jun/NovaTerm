/** @file SerialTransferTypes.h @brief 串口文件传输门面的请求与进度值。 */
#pragma once
#include "SerialTransferSource.h"
#include "filetransfer/TransferTypes.h"
#include <QMetaType>
#include <QString>
#include <QStringList>
#include <optional>

enum class SerialTransferProtocol { XmodemChecksum, XmodemCrc, Xmodem1K, Ymodem, Zmodem };
struct SerialTransferRequest {
    SerialTransferProtocol protocol{SerialTransferProtocol::Zmodem};
    NovaTerm::FileTransfer::Direction direction{NovaTerm::FileTransfer::Direction::Send};
    QStringList files; ///< 上传源路径；X 单文件，Y/Z 可多文件。
    QString destination; ///< 接收 X 的完整目标路径，Y/Z 的接收目录。
    std::optional<quint64> expectedSize; ///< 仅 X 接收的已知长度，不猜测填充。
    std::function<bool()> admission; ///< GUI admission callback.
    bool startRemoteRz{false}; ///< 仅 GUI 明确选择的 ZMODEM 路径发送，独占后启动对端。
    std::optional<SerialTransferSourceSpec> source; ///< ZMODEM 单源发送，不与路径字段混用。
};
struct SerialTransferProgress {
    bool active{false};
    bool preparing{false};
    quint64 transferId{0};
    NovaTerm::FileTransfer::Direction direction{NovaTerm::FileTransfer::Direction::Send};
    QString currentFile;
    QString status;
    quint64 transferredBytes{0};
    std::optional<quint64> totalBytes;
    quint64 completedFiles{0};
    quint64 elapsedMs{0};
};
Q_DECLARE_METATYPE(SerialTransferProgress)

struct SerialTransferResult {
    quint64 transferId{0};
    bool protocolCompleted{false};
    SerialTransferProgress progress;
    NovaTerm::FileTransfer::Error error{NovaTerm::FileTransfer::Error::None};
};
Q_DECLARE_METATYPE(SerialTransferResult)
