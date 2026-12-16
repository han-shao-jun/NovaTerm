/** @file SerialFileTransferController.cpp @brief 串口独占、异步磁盘与有界协议驱动。 */
#include "SerialFileTransferController.h"
#include "TransferFileWorker.h"
#include "filetransfer/XmodemEngine.h"
#include "filetransfer/YmodemEngine.h"
#include "filetransfer/ZmodemEngine.h"
#include "filetransfer/XyPacketCodec.h"
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QPointer>
#include <QScopeGuard>
#include <QTimer>
#include <algorithm>
#include <limits>

namespace FT = NovaTerm::FileTransfer;
namespace {
constexpr qsizetype InputLimit = 256 * 1024;
constexpr qsizetype InputHigh = 192 * 1024;
constexpr qsizetype InputLow = 64 * 1024;
constexpr qint64 OutputLimit = 16 * 1024;
constexpr quint64 CancelQuietMs = 150;
constexpr qsizetype CancelTailLimit = 8 * 1024;

QString errorText(FT::Error error)
{
    switch (error) {
    case FT::Error::InvalidRequest:
        return QCoreApplication::translate("SerialFileTransferController",
            "The transfer request is invalid. Check the protocol and selected files.");
    case FT::Error::Protocol:
        return QCoreApplication::translate("SerialFileTransferController",
            "Invalid data from the peer. Check that both devices use the same protocol.");
    case FT::Error::UnsupportedVariant:
        return QCoreApplication::translate("SerialFileTransferController",
            "The peer requested an unsupported protocol variant.");
    case FT::Error::RetryLimit:
        return QCoreApplication::translate("SerialFileTransferController",
            "The retry limit was reached. Check the serial connection and peer.");
    case FT::Error::Timeout:
        return QCoreApplication::translate("SerialFileTransferController",
            "The device did not respond in time. Check the connection and peer.");
    case FT::Error::FileIo:
        return QCoreApplication::translate("SerialFileTransferController",
            "File access failed. Check the source file and receiving folder.");
    case FT::Error::SizeMismatch:
        return QCoreApplication::translate("SerialFileTransferController",
            "The transferred file size does not match the declared size.");
    case FT::Error::ResourceLimit:
        return QCoreApplication::translate("SerialFileTransferController",
            "The transfer exceeded its memory or file limit.");
    default:
        return QCoreApplication::translate("SerialFileTransferController",
            "The transfer failed.");
    }
}

QString stateText(FT::State state)
{
    switch (state) {
    case FT::State::Negotiating:
        return QCoreApplication::translate("SerialFileTransferController", "Waiting for peer handshake");
    case FT::State::Transferring:
        return QCoreApplication::translate("SerialFileTransferController", "Transferring");
    case FT::State::Finishing:
        return QCoreApplication::translate("SerialFileTransferController", "Committing file");
    case FT::State::Closing:
        return QCoreApplication::translate("SerialFileTransferController", "Waiting for final confirmation");
    case FT::State::Completed:
        return QCoreApplication::translate("SerialFileTransferController", "Transfer completed");
    case FT::State::Cancelled:
        return QCoreApplication::translate("SerialFileTransferController", "Transfer cancelled");
    case FT::State::Failed:
        return QCoreApplication::translate("SerialFileTransferController", "Transfer failed");
    default:
        return QCoreApplication::translate("SerialFileTransferController", "Preparing transfer");
    }
}
} // namespace

class SerialFileTransferController::Impl {
public:
    Impl(SerialFileTransferController* owner, Channel channel)
        : q(owner), channel(std::move(channel))
    {
        clock.start();
        timer.setSingleShot(true);
        const auto derivedTimeout = std::max<quint64>(
            15000,
            4ULL * quint64(OutputLimit) * 12 * 1000 / quint64(std::max(1, this->channel.baudRate)));
        writeDrainTimeout = this->channel.writeDrainTimeoutMs > 0
            ? quint64(this->channel.writeDrainTimeoutMs)
            : std::min<quint64>(derivedTimeout, std::numeric_limits<int>::max());
        QObject::connect(&timer, &QTimer::timeout, q, [this] { drive(); });
    }

    ~Impl()
    {
        timer.stop();
        stopWorker();
        if (active && channel.release)
            channel.release();
    }

    FT::TimePoint now() const { return FT::TimePoint(clock.elapsed()); }

    /** @brief 单次采样时钟，已到期用零间隔驱动，避免无符号时间差下溢。 */
    void scheduleAt(FT::TimePoint deadline, int limit = std::numeric_limits<int>::max())
    {
        const auto current = now();
        const auto remaining = deadline > current ? deadline - current : 0;
        timer.start(int(std::min<FT::TimePoint>(remaining, FT::TimePoint(limit))));
    }

    void stopWorker()
    {
        if (worker) {
            worker->requestStop();
            worker = nullptr;
        }
        busy = false;
    }

    void pauseCheck()
    {
        const auto used = input.size() + tail.size() + closingPacket.size();
        if (!paused && used >= InputHigh) {
            paused = true;
            emit q->readPauseChanged(true);
        } else if (paused && used <= InputLow) {
            paused = false;
            emit q->readPauseChanged(false);
        }
    }

    void update()
    {
        progress.active = active;
        progress.preparing = active && !started;
        progress.elapsedMs = now() - began;
        if (engine && started && !cancelling) {
            const auto p = engine->progress();
            progress.transferredBytes = p.transferredBytes;
            progress.completedFiles = p.completedFiles;
            progress.status = stateText(p.state);
            if (p.fileIndex < prepared.files.size()) {
                const auto& file = prepared.files[p.fileIndex];
                progress.currentFile = QString::fromUtf8(file.name.data(), qsizetype(file.name.size()));
            }
        }
        const auto snapshot = progress;
        emit q->progressChanged(snapshot);
    }

    void finish(bool success, const QString& message, bool disconnect = false)
    {
        if (!active || ending)
            return;
        const QPointer<SerialFileTransferController> guard(q);
        const QString finalMessage(message);
        auto finalProgress = progress;
        auto finalError = transferError;
        if (engine && started) {
            const auto protocol = engine->progress();
            finalProgress.transferredBytes = protocol.transferredBytes;
            finalProgress.completedFiles = protocol.completedFiles;
            if (protocol.error != FT::Error::None)
                finalError = protocol.error;
        }
        finalProgress.active = false;
        finalProgress.preparing = false;
        finalProgress.elapsedMs = now() - began;
        finalProgress.status = finalMessage;
        const SerialTransferResult result{progress.transferId, success, finalProgress, finalError};
        ending = true;
        timer.stop();
        stopWorker();
        ++epoch;

        QByteArray remainder;
        if (success) {
            remainder = tail + closingPacket + input;
        } else if (cancelling && !cancelDisconnect && cancelReplyVerified
                   && request.direction == FT::Direction::Send) {
            remainder = cancelTail;
        }
        input.clear();
        tail.clear();
        closingPacket.clear();
        cancelTail.clear();

        const bool resumeRead = paused;
        paused = false;
        if (!success)
            error = finalMessage;
        if (!remainder.isEmpty()) {
            emit q->visibleRemainder(remainder);
            if (!guard)
                return;
        }
        // 先要求 Session 断开，避免解除独占后新输入进入残留二进制通道。
        if (disconnect) {
            emit q->disconnectRequired();
            if (!guard)
                return;
        }
        active = false;
        started = false;
        cancelling = false;
        submitted = 0;
        if (channel.release)
            channel.release();
        if (!guard)
            return;
        progress = finalProgress;
        emit q->progressChanged(result.progress);
        if (!guard)
            return;
        emit q->activeChanged(false);
        if (!guard)
            return;
        if (resumeRead) {
            emit q->readPauseChanged(false);
            if (!guard)
                return;
        }
        emit q->resultReady(result);
        if (!guard)
            return;
        emit q->finished(success, finalMessage);
        if (!guard)
            return;
        ending = false;
    }

    /** @brief 授权回调可能同步取消、结束或销毁原 owner。 */
    bool admitted()
    {
        if (!active || ending || cancelling)
            return false;
        const QPointer<SerialFileTransferController> guard(q);
        const auto generation = epoch;
        const auto check = request.admission;
        const bool allowed = !check || check();
        if (!guard || !active || epoch != generation || ending || cancelling)
            return false;
        if (allowed)
            return true;
        const auto message = QCoreApplication::translate(
            "SerialFileTransferController", "File transfer authorization changed.");
        if (!started)
            finish(false, message);
        else
            beginCancel(message, false);
        return false;
    }

    void fail(const QString& message)
    {
        error = message;
        if (!started) {
            finish(false, message);
            return;
        }
        beginCancel(message);
    }

    void beginCancel(const QString& message, bool disconnectAfter = true,
                     bool finishCurrentPacket = true, bool peerCancelled = false)
    {
        if (!active || cancelling || ending)
            return;
        const QPointer<SerialFileTransferController> guard(q);
        const auto generation = epoch;
        stopWorker();
        cancelling = true;
        cancelDisconnect = disconnectAfter;
        cancelPreparing = !started;
        cancelBarrierQueued = false;
        cancelBarrierPassed = false;
        cancelMessage = message;
        cancelDeadline = now() + 1500;
        lastCancelInput = now();
        cancelDrainedAt.reset();
        cancelTail.clear();
        // 引擎已验证对端取消边界时，保留同批提示且无需第二份 CAN 回显。
        // 接收方向仍丢弃尾部，避免把晚到文件载荷猜测为普通终端文本。
        cancelReplyVerified = peerCancelled && !cancelDisconnect
            && request.direction == FT::Direction::Send;
        cancelReplyMatched = 0;
        cancelTailRejected = false;
        const QByteArray peerRemainder = cancelReplyVerified ? input : QByteArray{};
        input.clear();
        tail.clear();
        closingPacket.clear();

        // X/Y 的 CAN 在 payload 内是合法数据。已开始发送的当前包必须完整
        // 排出，再发取消；否则接收方会把 CAN 当包尾，无法退出等待状态。
        const bool finishXyPacket = finishCurrentPacket && !disconnectAfter && started
            && request.direction == FT::Direction::Send
            && request.protocol != SerialTransferProtocol::Zmodem;
        QByteArray packetSuffix;
        if (finishXyPacket) {
            const auto output = engine->pendingOutput();
            if (output.size > submitted)
                packetSuffix = QByteArray(output.data + submitted, output.size - submitted);
        }
        const auto queued = finishXyPacket && channel.pendingWriteBytes
            ? std::max<qint64>(0, channel.pendingWriteBytes())
            : 0;
        if (!guard || !active || epoch != generation || ending)
            return;

        submitted = 0;
        // 引擎取消同时使在途文件动作失效；采用引擎定义的 CAN，而不是旧数据。
        engine->cancel(now());
        const auto canonical = engine->pendingOutput();
        cancelSequence = engine->progress().state != FT::State::Cancelled || canonical.empty()
            ? QByteArray(5, char(0x18))
            : QByteArray(canonical.data, canonical.size);
        cancelBytes = packetSuffix + cancelSequence;
        if (cancelReplyVerified && !peerRemainder.isEmpty())
            acceptCancelBytes(peerRemainder);

        // 低波特率也需给当前包和 CAN 排空留足时间，期限始终有界。
        const auto serialTime = quint64(queued + cancelBytes.size()) * 12ULL * 1000
            / quint64(std::max(1, channel.baudRate));
        cancelDeadline = now() + std::max<quint64>(1500, serialTime + 1000 + CancelQuietMs);
        progress.status = message;

        if (!cancelPreparing && !finishXyPacket) {
            const bool cleared = channel.clearWrites && channel.clearWrites();
            if (!guard || !active || epoch != generation || !cancelling || ending)
                return;
            if (!cleared) {
                finish(false, cancelMessage, cancelDisconnect);
                return;
            }
            // 清写可能只接受了异步请求，底层有限前缀和屏障仍未排空。
            // 其等待预算必须算在 CAN 之前，不能把低波特率取消提前截断。
            const auto clearing = channel.pendingWriteBytes ? channel.pendingWriteBytes() : -1;
            if (!guard || !active || epoch != generation || !cancelling || ending)
                return;
            if (clearing < 0) {
                finish(false, message, true);
                return;
            }
            const auto clearBytes = std::min<qint64>(clearing, OutputLimit + 1);
            const auto clearTime = quint64(clearBytes + cancelBytes.size()) * 12ULL * 1000
                / quint64(std::max(1, channel.baudRate));
            cancelDeadline = now() + std::max<quint64>(1500, clearTime + 1000 + CancelQuietMs);
        }
        // 恢复读取可能同步调用 acceptBytes/drive，必须在清理旧输出之后。
        pauseCheck();
        if (!guard || !active || epoch != generation || !cancelling || ending)
            return;
        drive();
    }

    /** @brief 仅取消收尾期间验证对端 CAN；不在空闲终端中探测任何协议。 */
    void acceptCancelBytes(const QByteArray& data)
    {
        lastCancelInput = now();
        // 接收方向的对端可能仍在发送文件 payload，不能猜测其中的文本。
        if (cancelDisconnect || request.direction != FT::Direction::Send
            || cancelTailRejected || cancelSequence.isEmpty()) {
            return;
        }
        if (data.size() > CancelTailLimit + cancelSequence.size()) {
            cancelTail.clear();
            cancelTailRejected = true;
            return;
        }
        for (const auto byte : data) {
            if (!cancelReplyVerified) {
                if (byte == cancelSequence.at(cancelReplyMatched))
                    ++cancelReplyMatched;
                else
                    cancelReplyMatched = byte == cancelSequence.at(0) ? 1 : 0;
                if (cancelReplyMatched == cancelSequence.size())
                    cancelReplyVerified = true;
            } else {
                // 常见对端以额外 CAN/退格清理取消提示，只在普通文本开始前跳过。
                if (cancelTail.isEmpty()
                    && (byte == char(0x18) || byte == '\b' || byte == char(0x7f))) {
                    continue;
                }
                const auto value = quint8(byte);
                if ((value < 0x20 && byte != '\r' && byte != '\n' && byte != '\t')
                    || value > 0x7e || cancelTail.size() >= CancelTailLimit) {
                    cancelTail.clear();
                    cancelTailRejected = true;
                    return;
                }
                cancelTail.append(byte);
            }
        }
    }

    /** @brief 准备阶段取消也尊重旧 Core 输出屏障，不清除正常会话待写。 */
    void preparingCancelDrive()
    {
        const QPointer<SerialFileTransferController> guard(q);
        const auto generation = epoch;
        if (now() >= cancelDeadline) {
            finish(false, QCoreApplication::translate(
                "SerialFileTransferController",
                "Transfer cancelled before the serial channel was ready."));
            return;
        }
        const bool idle = channel.coreIdle && channel.coreIdle();
        if (!guard || !active || epoch != generation || !cancelling || ending)
            return;
        if (!idle) {
            timer.start(20);
            return;
        }
        if (!cancelBarrierQueued) {
            cancelBarrierQueued = true;
            QMetaObject::invokeMethod(q, [this, generation] {
                if (active && epoch == generation && cancelPreparing && !ending) {
                    cancelBarrierPassed = true;
                    drive();
                }
            }, Qt::QueuedConnection);
            return;
        }
        if (!cancelBarrierPassed) {
            timer.start(20);
            return;
        }
        const auto pending = channel.pendingWriteBytes ? channel.pendingWriteBytes() : -1;
        if (!guard || !active || epoch != generation || !cancelling || ending)
            return;
        if (pending < 0) {
            finish(false, cancelMessage);
            return;
        }
        if (pending != 0) {
            timer.start(20);
            return;
        }
        if (channel.activate)
            channel.activate();
        if (!guard || !active || epoch != generation || !cancelling || ending)
            return;
        started = true;
        cancelPreparing = false;
        const bool cleared = channel.clearWrites && channel.clearWrites();
        if (!guard || !active || epoch != generation || !cancelling || ending)
            return;
        if (!cleared) {
            finish(false, cancelMessage);
            return;
        }
        driveAgain = true;
    }

    void cancellingDrive()
    {
        const QPointer<SerialFileTransferController> guard(q);
        const auto generation = epoch;
        if (cancelPreparing) {
            preparingCancelDrive();
            return;
        }
        const bool connected = channel.connected && channel.connected();
        if (!guard || !active || epoch != generation || !cancelling || ending)
            return;
        if (!connected) {
            finish(false, cancelMessage, cancelDisconnect);
            return;
        }
        if (now() >= cancelDeadline) {
            // CAN 也不能无限占用 Lease；清掉尚未排出的取消字节，保留连接。
            const bool incomplete = !cancelBytes.isEmpty() || !channel.pendingWriteBytes
                || channel.pendingWriteBytes() != 0;
            if (!guard || !active || epoch != generation || !cancelling || ending)
                return;
            // CAN 与待写都已排空，只是静默等待到期；不能新建空清写
            // 屏障，再把尚未确认的哨兵误认为残留输出而断开连接。
            if (!incomplete) {
                finish(false, cancelMessage, cancelDisconnect);
                return;
            }
            const bool clearAccepted = channel.clearWrites && channel.clearWrites();
            if (!guard || !active || epoch != generation || !cancelling || ending)
                return;
            const auto afterClear = channel.pendingWriteBytes ? channel.pendingWriteBytes() : -1;
            if (!guard || !active || epoch != generation || !cancelling || ending)
                return;
            const auto message = !cancelDisconnect && incomplete
                ? QCoreApplication::translate("SerialFileTransferController",
                    "The cancel sequence could not be sent. Check flow control and the connection.")
                : cancelMessage;
            // 无法确认清写时先关闭字节通道，再释放独占；否则下一次输入
            // 会排在仍可能复活的文件字节之后。
            finish(false, message, cancelDisconnect || !clearAccepted || afterClear != 0);
            return;
        }

        const auto pending = channel.pendingWriteBytes ? channel.pendingWriteBytes() : -1;
        if (!guard || !active || epoch != generation || !cancelling || ending)
            return;
        if (pending < 0) {
            finish(false, cancelMessage, cancelDisconnect);
            return;
        }
        if (!cancelBytes.isEmpty() && pending < OutputLimit && channel.write) {
            const auto offered = std::min<qint64>(cancelBytes.size(), OutputLimit - pending);
            const auto count = channel.write(QByteArrayView(cancelBytes).first(offered));
            if (!guard || !active || epoch != generation || !cancelling || ending)
                return;
            if (count < 0 || count > offered) {
                if (channel.clearWrites)
                    channel.clearWrites();
                if (!guard || !active || epoch != generation || !cancelling || ending)
                    return;
                finish(false, cancelMessage, cancelDisconnect);
                return;
            }
            cancelBytes.remove(0, count);
        }
        const bool drained = cancelBytes.isEmpty()
            && channel.pendingWriteBytes && channel.pendingWriteBytes() == 0;
        if (!guard || !active || epoch != generation || !cancelling || ending)
            return;
        if (drained) {
            if (cancelDisconnect) {
                finish(false, cancelMessage, true);
                return;
            }
            if (!cancelDrainedAt)
                cancelDrainedAt = now();
            const auto quietEnd = std::max(*cancelDrainedAt, lastCancelInput) + CancelQuietMs;
            if (now() >= quietEnd) {
                finish(false, cancelMessage);
                return;
            }
            scheduleAt(std::min<quint64>(quietEnd, cancelDeadline));
        } else {
            cancelDrainedAt.reset();
            scheduleAt(cancelDeadline, 20);
        }
        update();
    }

    void preparationDrive()
    {
        if (!admitted())
            return;
        const QPointer<SerialFileTransferController> guard(q);
        const auto generation = epoch;
        if (now() - began >= 5000) {
            transferError = FT::Error::Timeout;
            finish(false, QCoreApplication::translate(
                "SerialFileTransferController", "Transfer preparation timed out"));
            return;
        }
        const bool idle = ready && channel.coreIdle && channel.coreIdle();
        if (!guard || !active || epoch != generation || cancelling || ending)
            return;
        if (!idle) {
            timer.start(10);
            return;
        }
        if (!barrier) {
            barrier = true;
            // queued 屏障让已发布的旧 Core outputReady 先由 Session 处理。
            QMetaObject::invokeMethod(q, [this, generation] {
                if (active && epoch == generation && !cancelling && !ending) {
                    barrierPassed = true;
                    drive();
                }
            }, Qt::QueuedConnection);
            return;
        }
        if (!barrierPassed) {
            timer.start(10);
            return;
        }
        const auto pending = channel.pendingWriteBytes ? channel.pendingWriteBytes() : -1;
        if (!guard || !active || epoch != generation || cancelling || ending)
            return;
        if (pending < 0) {
            finish(false, QCoreApplication::translate(
                "SerialFileTransferController", "Serial port disconnected"));
            return;
        }
        if (pending != 0) {
            timer.start(10);
            return;
        }
        if (!admitted())
            return;
        if (channel.activate)
            channel.activate();
        if (!guard || !active || epoch != generation || cancelling || ending)
            return;
        if (!admitted())
            return;
        started = true;
        if (!engine->start(prepared, now())) {
            fail(QCoreApplication::translate(
                "SerialFileTransferController", "Invalid protocol request"));
            return;
        }
        driveAgain = true;
    }

    /** @brief 收尾窗口保留普通提示文本，并响应有效重复结束包。 */
    bool consumeClosingByte(quint8 byte)
    {
        if (closingPacket.isEmpty() && byte == 0x18) {
            if (closingCanSeen)
                engine->cancel(now());
            closingCanSeen = true;
            return true;
        }
        closingCanSeen = false;
        if (closingPacket.isEmpty() && byte == 4) {
            engine->consume({reinterpret_cast<const char*>(&byte), 1}, now());
            return true;
        }
        if (request.protocol <= SerialTransferProtocol::Xmodem1K) {
            if (byte == 4)
                engine->consume({reinterpret_cast<const char*>(&byte), 1}, now());
            else
                tail.append(char(byte));
            return true;
        }
        if (closingPacket.isEmpty() && byte != 1 && byte != 2) {
            tail.append(char(byte));
            return true;
        }
        closingPacket.append(char(byte));
        const auto result = closingCodec.push(byte, true);
        if (result == FT::XyPacketCodec::Result::Valid
            || result == FT::XyPacketCodec::Result::Invalid) {
            const bool emptyYmodemEnd = result == FT::XyPacketCodec::Result::Valid
                && closingCodec.packet().number == 0
                && std::all_of(closingCodec.packet().bytes.begin(),
                               closingCodec.packet().bytes.end(),
                               [](quint8 c) { return c == 0; });
            if (emptyYmodemEnd)
                engine->consume({closingPacket.constData(), closingPacket.size()}, now());
            else
                tail.append(closingPacket);
            closingPacket.clear();
            closingCodec.reset();
        }
        return true;
    }

    void protocolDrive()
    {
        if (!admitted())
            return;
        const QPointer<SerialFileTransferController> guard(q);
        const auto generation = epoch;
        // 仅用实际待写量确认已排空前缀；入站先于下一包输出提交。
        const auto pending = channel.pendingWriteBytes ? channel.pendingWriteBytes() : -1;
        if (!guard || !active || epoch != generation || cancelling || ending)
            return;
        if (pending < 0) {
            fail(QCoreApplication::translate(
                "SerialFileTransferController", "Invalid serial write queue state"));
            return;
        }
        if (pending <= submitted) {
            const auto drained = submitted - pending;
            if (drained) {
                submitted -= drained;
                engine->acknowledgeOutput(std::size_t(drained), now());
                lastOutputProgress = now();
            }
        }

        int budget = 8192;
        qsizetype consumedInput = 0;
        while (consumedInput < input.size() && budget-- > 0) {
            const auto p = engine->progress();
            if (FT::terminal(p.state))
                break;
            if (p.state == FT::State::Closing
                && request.protocol != SerialTransferProtocol::Zmodem
                && request.direction == FT::Direction::Receive) {
                consumeClosingByte(quint8(input.at(consumedInput++)));
                continue;
            }
            const auto result = engine->consume({input.constData() + consumedInput, 1}, now());
            if (!result.consumed)
                break;
            consumedInput += qsizetype(result.consumed);
        }
        input.remove(0, consumedInput);
        pauseCheck();
        if (!guard || !active || epoch != generation || cancelling || ending)
            return;

        engine->advance(now());
        const auto p = engine->progress();
        if (p.state == FT::State::Failed || p.state == FT::State::Cancelled) {
            transferError = p.error;
            const auto message = p.state == FT::State::Cancelled
                ? QCoreApplication::translate("SerialFileTransferController", "Transfer cancelled")
                : (error.isEmpty() ? errorText(p.error) : error);
            if (p.state == FT::State::Cancelled)
                beginCancel(message, false, false, true);
            else
                fail(message);
            return;
        }

        if (!busy) {
            if (auto action = engine->takeAction()) {
                progress.currentFile = QString::fromUtf8(
                    action->file.name.data(), qsizetype(action->file.name.size()));
                if (action->kind == FT::ActionKind::OfferFile) {
                    receiveLengthKnown = receiveLengthKnown && action->file.size.has_value();
                    if (receiveLengthKnown) {
                        receiveTotal += *action->file.size;
                        progress.totalBytes = receiveTotal;
                    } else {
                        progress.totalBytes.reset();
                    }
                }
                if (!admitted())
                    return;
                if (!worker || !worker->submit(std::move(*action))) {
                    fail(QCoreApplication::translate(
                        "SerialFileTransferController", "File worker is unavailable"));
                    return;
                }
                busy = true;
            }
        }

        const auto output = engine->pendingOutput();
        if (output.size > submitted && pending < OutputLimit) {
            const auto count = std::min<qint64>(output.size - submitted, OutputLimit - pending);
            if (!admitted())
                return;
            const auto accepted = channel.write
                ? channel.write(QByteArrayView(output.data + submitted, count))
                : -1;
            if (!guard || !active || epoch != generation || cancelling || ending)
                return;
            if (accepted < 0 || accepted > count) {
                fail(QCoreApplication::translate(
                    "SerialFileTransferController", "Serial write failed"));
                return;
            }
            submitted += accepted;
            if (accepted) {
                lastOutputProgress = now();
                // 同步 Fake/底层允许立即排空；下一轮仍先消费入站反馈。
                const auto remaining = channel.pendingWriteBytes ? channel.pendingWriteBytes() : -1;
                if (!guard || !active || epoch != generation || cancelling || ending)
                    return;
                if (remaining < submitted)
                    driveAgain = true;
            }
        }

        if (p.state == FT::State::Completed && submitted == 0
            && pending == 0 && engine->pendingOutput().empty()) {
            finish(true, QCoreApplication::translate(
                "SerialFileTransferController", "Transfer completed"));
            return;
        }

        update();
        if (!guard || !active || epoch != generation || cancelling || ending)
            return;

        auto deadline = engine->nextDeadline();
        const bool hostOutputPending = submitted > 0 || pending > 0
            || !engine->pendingOutput().empty();
        if (hostOutputPending) {
            if (!lastOutputProgress)
                lastOutputProgress = now();
            const auto drainDeadline = *lastOutputProgress + writeDrainTimeout;
            if (now() >= drainDeadline) {
                transferError = FT::Error::Timeout;
                fail(QCoreApplication::translate(
                    "SerialFileTransferController",
                    "The serial output stopped progressing. Check flow control and the connection."));
                return;
            }
            // 即使驱动没有 writable 通知，也以有界间隔重试与检查真实排空。
            const auto pollDeadline = std::min<quint64>(drainDeadline, now() + 50);
            deadline = deadline ? std::min<FT::TimePoint>(*deadline, pollDeadline) : pollDeadline;
        } else {
            lastOutputProgress.reset();
        }
        timer.stop();
        if (deadline)
            scheduleAt(*deadline);
        if (budget < 0 && !input.isEmpty())
            timer.start(0);
    }

    void drive()
    {
        if (!active || ending)
            return;
        if (driving) {
            driveAgain = true;
            return;
        }
        const QPointer<SerialFileTransferController> guard(q);
        const auto generation = epoch;
        driving = true;
        int rounds = 0;
        do {
            driveAgain = false;
            const bool connected = channel.connected && channel.connected();
            if (!guard)
                return;
            if (!active || ending || epoch != generation)
                break;
            if (!connected) {
                finish(false, QCoreApplication::translate(
                    "SerialFileTransferController", "Serial port disconnected"));
                break;
            }
            if (cancelling)
                cancellingDrive();
            else if (!started)
                preparationDrive();
            else
                protocolDrive();
            if (!guard)
                return;
        } while (active && epoch == generation && driveAgain && ++rounds < 8);
        if (!guard)
            return;
        driving = false;
        if (active && driveAgain)
            timer.start(0);
    }

    SerialFileTransferController* q;
    Channel channel;
    QTimer timer;
    QElapsedTimer clock;
    QPointer<TransferFileWorker> worker;
    std::unique_ptr<FT::ITransferEngine> engine;
    SerialTransferRequest request;
    FT::TransferRequest prepared;
    SerialTransferProgress progress;
    QByteArray input;
    QByteArray tail;
    QByteArray closingPacket;
    QByteArray cancelBytes;
    QByteArray cancelSequence;
    QByteArray cancelTail;
    FT::XyPacketCodec closingCodec;
    QString error;
    QString cancelMessage;
    FT::Error transferError{FT::Error::None};
    quint64 epoch{0};
    quint64 began{0};
    quint64 cancelDeadline{0};
    quint64 receiveTotal{0};
    quint64 writeDrainTimeout{15000};
    std::optional<quint64> lastOutputProgress;
    std::optional<quint64> cancelDrainedAt;
    quint64 lastCancelInput{0};
    qsizetype cancelReplyMatched{0};
    bool cancelDisconnect{true};
    bool cancelReplyVerified{false};
    bool cancelTailRejected{false};
    bool cancelPreparing{false};
    bool cancelBarrierQueued{false};
    bool cancelBarrierPassed{false};
    bool receiveLengthKnown{true};
    bool closingCanSeen{false};
    qint64 submitted{0};
    bool active{false};
    bool started{false};
    bool ready{false};
    bool barrier{false};
    bool barrierPassed{false};
    bool paused{false};
    bool busy{false};
    bool cancelling{false};
    bool driving{false};
    bool driveAgain{false};
    bool ending{false};
    bool starting{false};
};

SerialFileTransferController::SerialFileTransferController(Channel channel, QObject* parent)
    : QObject(parent), _impl(std::make_unique<Impl>(this, std::move(channel))) {}

SerialFileTransferController::~SerialFileTransferController() = default;

bool SerialFileTransferController::start(const SerialTransferRequest& request, quint64* acceptedId)
{
    if (acceptedId)
        *acceptedId = 0;
    const QPointer<SerialFileTransferController> guard(this);
    auto& d = *_impl;
    if (d.ending || d.starting)
        return false;
    if (d.active) {
        d.error = QCoreApplication::translate("SerialFileTransferController", "A transfer is already active");
        return false;
    }
    d.starting = true;
    const auto resetStarting = qScopeGuard([guard] {
        if (guard)
            guard->_impl->starting = false;
    });
    d.error.clear();

    const bool connected = d.channel.connected && d.channel.connected();
    if (!guard)
        return false;
    if (!connected) {
        d.error = QCoreApplication::translate("SerialFileTransferController", "Serial port is not connected");
        return false;
    }
    if (int(request.protocol) < int(SerialTransferProtocol::XmodemChecksum)
        || int(request.protocol) > int(SerialTransferProtocol::Zmodem)
        || (request.direction != FT::Direction::Send && request.direction != FT::Direction::Receive)) {
        d.error = QCoreApplication::translate("SerialFileTransferController", "Invalid protocol request");
        return false;
    }
    const auto xmodem = request.protocol <= SerialTransferProtocol::Xmodem1K;
    if (!d.channel.eightDataBits
        || (xmodem && d.channel.softwareFlowControl)
        || (request.protocol == SerialTransferProtocol::Ymodem && d.channel.softwareFlowControl)) {
        d.error = QCoreApplication::translate(
            "SerialFileTransferController",
            "File transfers require 8 data bits; X/YMODEM cannot use software flow control");
        return false;
    }
    if (request.source
        && (request.protocol != SerialTransferProtocol::Zmodem
            || request.direction != FT::Direction::Send
            || !request.files.isEmpty()
            || !request.destination.isEmpty()
            || request.expectedSize
            || request.startRemoteRz
            || !request.source->open
            || !validSerialTransferSourceName(request.source->name))) {
        d.error = QCoreApplication::translate("SerialFileTransferController", "Invalid source adapter request");
        return false;
    }
    if (request.direction == FT::Direction::Send && !request.source
        && (request.files.isEmpty()
            || request.files.size() > int(FT::MaxFiles)
            || (xmodem && request.files.size() != 1))) {
        d.error = QCoreApplication::translate("SerialFileTransferController", "Invalid source file count");
        return false;
    }
    if (request.direction == FT::Direction::Receive && request.destination.isEmpty()) {
        d.error = QCoreApplication::translate("SerialFileTransferController", "Select a receive destination");
        return false;
    }
    if (request.expectedSize && *request.expectedSize > FT::MaxFileSize) {
        d.error = QCoreApplication::translate(
            "SerialFileTransferController", "Expected length exceeds the protocol limit");
        return false;
    }

    const auto check = request.admission;
    const bool allowed = !check || check();
    if (!guard)
        return false;
    if (!allowed) {
        d.error = QCoreApplication::translate(
            "SerialFileTransferController", "File transfer authorization changed.");
        return false;
    }
    const auto id = ++d.epoch;
    const bool reserved = d.channel.reserve && d.channel.reserve(id);
    if (!guard)
        return false;
    if (!reserved) {
        d.error = QCoreApplication::translate(
            "SerialFileTransferController", "The channel is reserved by another input task");
        return false;
    }
    if (acceptedId)
        *acceptedId = id;

    d.transferError = FT::Error::None;
    d.request = request;
    d.active = true;
    d.started = false;
    d.ready = false;
    d.barrier = false;
    d.barrierPassed = false;
    d.began = d.now();
    d.submitted = 0;
    d.busy = true;
    d.progress = {};
    d.receiveTotal = 0;
    d.receiveLengthKnown = true;
    d.closingCanSeen = false;
    d.lastOutputProgress.reset();
    d.progress.transferId = id;
    d.progress.direction = request.direction;
    d.progress.status = QCoreApplication::translate(
        "SerialFileTransferController", "Preparing files and channel");
    d.closingCodec.reset();
    d.input.clear();
    d.tail.clear();
    d.closingPacket.clear();

    switch (request.protocol) {
    case SerialTransferProtocol::Ymodem:
        d.engine = std::make_unique<FT::YmodemEngine>();
        break;
    case SerialTransferProtocol::Zmodem:
        d.engine = std::make_unique<FT::ZmodemEngine>();
        break;
    default:
        d.engine = std::make_unique<FT::XmodemEngine>();
        break;
    }

    emit activeChanged(true);
    if (!guard || !d.active || d.epoch != id || d.cancelling)
        return true;
    d.update();
    if (!guard || !d.active || d.epoch != id || d.cancelling)
        return true;
    if (!d.admitted())
        return true;

    auto workerRequest = d.request;
    workerRequest.admission = {};
    auto* worker = new TransferFileWorker(id, std::move(workerRequest));
    d.worker = worker;
    QObject::connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    QObject::connect(worker, &TransferFileWorker::resultReady, this,
        [this, id](const TransferFileResult& result) {
            auto& current = *_impl;
            if (!current.active || current.epoch != id || result.epoch != id
                || current.cancelling || current.ending) {
                return;
            }
            if (!current.admitted())
                return;
            current.busy = false;
            if (result.preparation) {
                if (!result.error.isEmpty()) {
                    current.transferError = FT::Error::FileIo;
                    current.fail(result.error);
                    return;
                }
                current.prepared = result.request;
                if (current.request.direction == FT::Direction::Send) {
                    quint64 total = 0;
                    for (const auto& file : current.prepared.files)
                        total += *file.size;
                    current.progress.totalBytes = total;
                }
                auto& config = current.prepared.config;
                config.zmodemStartRz = current.request.startRemoteRz && !current.request.source
                    && current.request.protocol == SerialTransferProtocol::Zmodem
                    && current.request.direction == FT::Direction::Send;
                if (current.request.protocol == SerialTransferProtocol::XmodemChecksum)
                    config.xmodemMode = FT::XmodemMode::Checksum;
                else if (current.request.protocol == SerialTransferProtocol::Xmodem1K)
                    config.xmodemMode = FT::XmodemMode::OneK;
                // 低波特率下给 1K 数据包及物理排空留足时间。
                config.responseTimeoutMs = std::max<quint64>(
                    10000, 2048ULL * 12 * 1000 / quint64(std::max(50, current.channel.baudRate)));
                current.ready = true;
            } else {
                if (!result.error.isEmpty())
                    current.error = result.error;
                current.engine->completeOperation(result.operation, result.result, current.now());
            }
            current.drive();
        }, Qt::QueuedConnection);
    worker->start();
    d.drive();
    return true;
}

bool SerialFileTransferController::isActive() const { return _impl->active; }
QString SerialFileTransferController::errorString() const { return _impl->error; }
SerialTransferProgress SerialFileTransferController::progress() const { return _impl->progress; }

void SerialFileTransferController::acceptBytes(const QByteArray& data)
{
    auto& d = *_impl;
    if (!d.active || d.ending || data.isEmpty())
        return;
    const QPointer<SerialFileTransferController> guard(this);
    const auto generation = d.epoch;
    if (d.cancelling) {
        d.acceptCancelBytes(data);
        d.drive();
        return;
    }
    if (data.size() > InputLimit - d.input.size() - d.tail.size() - d.closingPacket.size()) {
        d.fail(QCoreApplication::translate(
            "SerialFileTransferController", "Receive buffer exceeded the 256 KiB limit"));
        return;
    }
    d.input.append(data);
    d.pauseCheck();
    if (!guard || !d.active || d.epoch != generation || d.ending)
        return;
    d.drive();
}

void SerialFileTransferController::notifyWritable() { _impl->drive(); }

void SerialFileTransferController::cancel()
{
    auto& d = *_impl;
    if (!d.active || d.ending)
        return;
    d.beginCancel(QCoreApplication::translate(
        "SerialFileTransferController", "Transfer cancelled"), false);
}

void SerialFileTransferController::abort(const QString& reason)
{
    if (_impl->active)
        _impl->finish(false, reason);
}

bool SerialFileTransferController::cancel(quint64 expectedId)
{
    if (!expectedId || !_impl->active || _impl->ending || _impl->progress.transferId != expectedId)
        return false;
    cancel();
    return true;
}

bool SerialFileTransferController::abort(quint64 expectedId, const QString& reason)
{
    if (!expectedId || !_impl->active || _impl->ending || _impl->progress.transferId != expectedId)
        return false;
    abort(reason);
    return true;
}
