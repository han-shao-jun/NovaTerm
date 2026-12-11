#pragma once
#include "McpAccess.h"
#include "contracts/TransferBinding.h"
#include "contracts/FileTransferRequest.h"
#include "contracts/FileTransferPaths.h"
#include "session/SftpFileUpload.h"
#include <QElapsedTimer>
#include <QJsonObject>
#include <QTimer>
#include <memory>

namespace NovaTerm::Mcp {
// GUI-thread bounded index. SftpSession remains the only transfer execution owner.
class FileTransfers final : public QObject {
public:
    struct Delivery {
        std::function<void(quint64, quint64)> progress;
        std::function<void()> publicationReady;
        std::function<void(const SftpFileUploadResult&)> finished;
    };
    using Start = std::function<bool(TerminalSession&, const SftpFileUploadRequest&, Delivery)>;
    using Now = std::function<qint64()>;
    FileTransfers(AccessStore&, SessionDirectory&, QString instance,
        QObject* parent = nullptr, Start = {}, Now = {});
    ~FileTransfers() override;
    /** @brief 解析当前已连接 SSH 会话的传输绑定（不新建连接）。 */
    [[nodiscard]] static std::optional<SessionBinding> liveBinding(
        SessionDirectory& sessions, const QString& sessionId);
    [[nodiscard]] static std::optional<SessionBinding> liveBinding(
        const SessionDirectory::Entry& entry);
    FileTransfers(const FileTransfers&) = delete;
    FileTransfers& operator=(const FileTransfers&) = delete;
    Result<QJsonObject> call(const QString& client, quint64 identity, const QString& connection,
        const FileTransferRequest&);
    // Pure retained-operation lookup; confirmation metadata does not change transfer identity.
    std::optional<Result<QJsonObject>> replay(const QString& client, quint64 identity,
        const FileTransferRequest&) const;
    bool busy(const QString& session) const;
    void disconnect(const QString& connection);
    void stop();
    void setStarter(Start start) { _start = std::move(start); }
private:
    struct Record;
    struct Authority { TransferPath local, remote; SessionBinding binding; QPointer<TerminalSession> session; };
    std::optional<Result<QJsonObject>> replayChecked(const QString& client, quint64 identity,
        SftpFileTransferDirection direction, const StartFileUploadRequest& normalized) const;
    Result<Authority> authorize(const QString&, quint64, const StartFileUploadRequest&);
    bool valid(const std::shared_ptr<Record>&);
    void cancel(const std::shared_ptr<Record>&, const QString& failure = {});
    void check();
    void scheduleCheck();
    QJsonObject project(const Record&) const;
    qint64 now() const;
    AccessStore& _access;
    SessionDirectory& _sessions;
    QString _instance;
    Start _start;
    QMap<QString, std::shared_ptr<Record>> _records;
    QElapsedTimer _clock;
    Now _now;
    QTimer _timer;
    quint64 _nextRequest{0};
    bool _checking{false};
};
}
