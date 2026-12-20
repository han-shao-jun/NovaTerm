/**
 * @file   SftpSession.cpp
 * @brief  libssh SFTP 工作线程、目录操作与文件传输实现。
 */
#include "SftpSession.h"

#include "core/ThreadNaming.h"
#include "mcp/files/LocalFileAccess.h"
#include "mcp/contracts/Budget.h"

#include <libssh/libssh.h>
#include <libssh/sftp.h>

#include <QDeadlineTimer>
#include <QDir>
#include <QElapsedTimer>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QMetaObject>
#include <QMutexLocker>
#include <QRegularExpression>
#include <QSaveFile>
#include <QScopeGuard>
#include <QSet>
#include <QThread>
#include <QUuid>

#include <memory>
#include <functional>
#include <optional>
#include <utility>
#include <limits>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <system_error>
#include <thread>
#ifdef Q_OS_WIN
#include <windows.h>
#else
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <fcntl.h>

namespace {

// A transfer owns a dedicated SFTP connection. Interrupting its socket wakes
// libssh even when a peer trickles an incomplete packet indefinitely. Only the
// worker closes the socket; the watcher is joined before that can happen.
class TransferIoWatch final {
public:
    enum class Reason { None, Cancelled, Timeout };
    TransferIoWatch(ssh_session session, std::shared_ptr<SftpFileUploadControl> control,
                    const std::function<bool()>& stopped)
        : _fd(duplicate(ssh_get_fd(session))), _control(std::move(control)), _stopped(stopped),
          _started(std::chrono::steady_clock::now()) {
        if (!valid()) return;
        try { _thread = std::thread([this] { watch(); }); }
        catch (const std::system_error&) { closeDuplicate(); }
    }
    ~TransferIoWatch() { finish(); }
    bool valid() const {
#ifdef Q_OS_WIN
        return _fd != INVALID_SOCKET;
#else
        return _fd >= 0;
#endif
    }
    void progress(quint64 bytes) {
        if (bytes > _lastBytes) {
            _lastBytes = bytes;
            _lastProgress.store(elapsed(), std::memory_order_release);
        }
    }
    Reason finish() {
        if (_control) {
            {
                std::lock_guard<std::mutex> lock(_control->stateMutex);
                _finished.store(true, std::memory_order_release);
            }
            _control->stateChanged.notify_all();
        } else {
            {
                std::lock_guard<std::mutex> lock(_mutex);
                _finished.store(true, std::memory_order_release);
            }
            _wake.notify_one();
        }
        if (_thread.joinable()) _thread.join();
        closeDuplicate();
        return _reason;
    }
private:
    void closeDuplicate() {
        if (valid()) {
#ifdef Q_OS_WIN
            closesocket(_fd); _fd = INVALID_SOCKET;
#else
            ::close(_fd); _fd = -1;
#endif
        }
    }
    static socket_t duplicate(socket_t original) {
#ifdef Q_OS_WIN
        if (original == INVALID_SOCKET) return INVALID_SOCKET;
        WSAPROTOCOL_INFOW info{};
        if (WSADuplicateSocketW(original, GetCurrentProcessId(), &info) != 0) return INVALID_SOCKET;
        return WSASocketW(FROM_PROTOCOL_INFO, FROM_PROTOCOL_INFO, FROM_PROTOCOL_INFO, &info, 0,
                          WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
#else
        return original < 0 ? -1 : fcntl(original, F_DUPFD_CLOEXEC, 0);
#endif
    }
    qint64 elapsed() const {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - _started).count();
    }
    void watch() {
        const auto runLoop = [&](std::unique_lock<std::mutex>& lock, std::condition_variable& cv) {
            while (!_finished.load(std::memory_order_acquire)) {
                const auto age = elapsed();
                const auto lastProgress = _lastProgress.load(std::memory_order_acquire);
                const auto totalRemaining = NovaTerm::Mcp::Budget::FileUploadTimeout.count() - age;
                const auto stallRemaining =
                    NovaTerm::Mcp::Budget::FileUploadStallTimeout.count() - (age - lastProgress);
                const bool expired = totalRemaining <= 0 || stallRemaining <= 0;
                const bool cancelled = _stopped() || !_control
                    || _control->state.load(std::memory_order_acquire) == SftpFileUploadControl::State::Cancelled;
                if (expired || cancelled) {
                    _reason = expired ? Reason::Timeout : Reason::Cancelled;
                    if (_control) _control->ioInterrupted.store(true, std::memory_order_release);
#ifdef Q_OS_WIN
                    ::shutdown(_fd, SD_BOTH);
#else
                    ::shutdown(_fd, SHUT_RDWR);
#endif
                    return;
                }
                const auto waitMs = std::min(totalRemaining, stallRemaining);
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(waitMs);
                cv.wait_until(lock, deadline, [this] {
                    return _finished.load(std::memory_order_acquire) || _stopped()
                        || (_control && _control->state.load(std::memory_order_acquire)
                            == SftpFileUploadControl::State::Cancelled);
                });
            }
        };
        if (_control) {
            std::unique_lock<std::mutex> lock(_control->stateMutex);
            runLoop(lock, _control->stateChanged);
        } else {
            std::unique_lock<std::mutex> lock(_mutex);
            runLoop(lock, _wake);
        }
    }
    socket_t _fd;
    std::shared_ptr<SftpFileUploadControl> _control;
    std::function<bool()> _stopped;
    std::chrono::steady_clock::time_point _started;
    std::atomic<qint64> _lastProgress{0};
    quint64 _lastBytes{0}; // worker thread only
    std::mutex _mutex;
    std::condition_variable _wake;
    std::atomic_bool _finished{false};
    Reason _reason{Reason::None}; // read after thread joins
    std::thread _thread;
};

SftpFileUploadResult interruptedResult(SftpFileUploadResult result, TransferIoWatch::Reason reason)
{
    // An acknowledged or ambiguous publication remains authoritative.
    if (reason != TransferIoWatch::Reason::None && !result.published
        && result.publication != QStringLiteral("unknown"))
        result.errorCode = reason == TransferIoWatch::Reason::Timeout
            ? QStringLiteral("TRANSFER_TIMEOUT") : QStringLiteral("TRANSFER_CANCELLED");
    return result;
}

// SFTP 工作线程名：objectName 与 OS 级线程名共用同一字符串（理由同
// SshTransport）。
constexpr char SftpWorkerThreadName[] = "nvterm-sftp";
constexpr qsizetype TransferChunkBytes = 256 * 1024;
constexpr quint64 ProgressIntervalBytes = 1 * 1024 * 1024;

/** @brief 目录扫描的整次预算，包含被跳过的条目，防止无限 READDIR 流。 */
class DirectoryScanBudget final
{
public:
    DirectoryScanBudget() { _clock.start(); }
    bool expired() const { return _clock.elapsed() >= 30000; }
    bool take(const QString& path, int depth = 0)
    {
        constexpr qsizetype MaximumEntries = 16384;
        constexpr qsizetype MaximumPathBytes = 4096;
        constexpr int MaximumDepth = 64;
        const auto bytes = path.toUtf8().size();
        return !expired() && ++_entries <= MaximumEntries
            && bytes <= MaximumPathBytes && depth <= MaximumDepth && addBytes(bytes);
    }
    bool addBytes(qsizetype bytes)
    {
        constexpr qsizetype MaximumStoredBytes = 8 * 1024 * 1024;
        if (bytes > MaximumStoredBytes - _bytes) return false;
        _bytes += bytes;
        return true;
    }
private:
    QElapsedTimer _clock;
    qsizetype _entries{0};
    qsizetype _bytes{0};
};

QString directoryScanLimitError()
{
    return SftpSession::tr("Directory scan limit exceeded; choose a smaller directory.");
}

using SshSessionPtr =
    std::unique_ptr<ssh_session_struct, decltype(&ssh_free)>;
using SftpSessionPtr =
    std::unique_ptr<sftp_session_struct, decltype(&sftp_free)>;
using SftpDirectoryPtr =
    std::unique_ptr<sftp_dir_struct, decltype(&sftp_closedir)>;
using SftpFilePtr =
    std::unique_ptr<sftp_file_struct, decltype(&sftp_close)>;
using SftpAttributesPtr =
    std::unique_ptr<sftp_attributes_struct, decltype(&sftp_attributes_free)>;

QString knownHostsPath()
{
    return QDir::homePath() + QStringLiteral("/.ssh/known_hosts");
}

QString remotePathJoin(const QString& directory, const QString& name)
{
    if (directory == QStringLiteral("/"))
        return directory + name;
    return directory + QLatin1Char('/') + name;
}

struct RemoteDirectoryIdentity { quint32 uid, gid, permissions; };

bool trustedRemoteOwners(const QVector<quint32>& owners)
{
    if (owners.isEmpty()) return false;
    const quint32 scopeOwner = owners.constLast();
    for (const auto owner : owners) {
        if (owner != 0 && owner != scopeOwner) return false;
    }
    return true;
}

// SFTPv3 has no directory-relative open/NOFOLLOW or inode identity guarantee.
// Both directions require the same trusted owner/admin hierarchy and compare
// every supplied identity field again after blocking operations.
bool authorizedRemoteRoot(sftp_session sftp, const QString& root,
    QVector<RemoteDirectoryIdentity>& original, bool establish,
    const std::function<bool()>& allowed)
{
    if (!allowed()) return false;
    const auto encodedRoot = root.toUtf8();
    char* canonical = sftp_canonicalize_path(sftp, encodedRoot.constData());
    if (!canonical) return false;
    const bool exact = QString::fromUtf8(canonical) == root;
    ssh_string_free_char(canonical);
    if (!exact || !allowed()) return false;
    QStringList components{QStringLiteral("/")};
    QString path;
    for (const auto& component : root.split(QLatin1Char('/'), Qt::SkipEmptyParts)) {
        path += QLatin1Char('/') + component;
        components.append(path);
    }
    QVector<quint32> owners;
    for (qsizetype index = 0; index < components.size(); ++index) {
        if (!allowed()) return false;
        SftpAttributesPtr attributes{sftp_lstat(sftp,
            components.at(index).toUtf8().constData()), &sftp_attributes_free};
        if (!allowed()) return false;
        const auto required = SSH_FILEXFER_ATTR_UIDGID | SSH_FILEXFER_ATTR_PERMISSIONS;
        if (!attributes || attributes->type != SSH_FILEXFER_TYPE_DIRECTORY
            || (attributes->flags & required) != required)
            return false;
        const bool writable = (attributes->permissions & 0022) != 0;
        const bool scopeRoot = index == components.size() - 1;
        if (writable && (scopeRoot || !(attributes->permissions & 01000))) return false;
        owners.append(attributes->uid);
        const RemoteDirectoryIdentity identity{attributes->uid, attributes->gid, attributes->permissions};
        if (establish) original.append(identity);
        else if (index >= original.size() || original.at(index).uid != identity.uid
            || original.at(index).gid != identity.gid
            || original.at(index).permissions != identity.permissions)
            return false;
    }
    return trustedRemoteOwners(owners) && (establish || original.size() == components.size());
}

QString temporaryRemotePath(const QString& remotePath)
{
    // 先写同目录临时文件，完成并关闭后再重命名，避免目标暴露半文件。
    return remotePath + QStringLiteral(".novaterm-upload-")
        + QUuid::createUuid().toString(QUuid::WithoutBraces);
}

QString resolveRemoteLinkTarget(const QString& directory,
                                const QString& linkTarget)
{
    if (linkTarget.startsWith(QLatin1Char('/')))
        return QDir::cleanPath(linkTarget);
    return QDir::cleanPath(remotePathJoin(directory, linkTarget));
}

QString sessionError(ssh_session session, const QString& context)
{
    return QStringLiteral("%1: %2")
        .arg(context, QString::fromUtf8(ssh_get_error(session)));
}

QString sftpError(sftp_session sftp, ssh_session session,
                  const QString& context)
{
    return QStringLiteral("%1: %2 (SFTP status %3)")
        .arg(context, QString::fromUtf8(ssh_get_error(session)))
        .arg(sftp_get_error(sftp));
}

QString serverFingerprint(ssh_session session)
{
    ssh_key key = nullptr;
    if (ssh_get_server_publickey(session, &key) != SSH_OK || !key)
        return {};
    unsigned char* hash = nullptr;
    size_t length = 0;
    const int result = ssh_get_publickey_hash(key, SSH_PUBLICKEY_HASH_SHA256,
                                               &hash, &length);
    ssh_key_free(key);
    if (result != SSH_OK || !hash)
        return {};
    const auto fingerprint = QString::fromLatin1(QByteArray(
        reinterpret_cast<const char*>(hash), qsizetype(length)).toHex());
    ssh_clean_pubkey_hash(&hash);
    return fingerprint;
}

bool authenticate(ssh_session session, const SshConfig& config,
                  QString& error)
{
    const QByteArray user = config.username.trimmed().toUtf8();
    if (config.authMethod == QStringLiteral("publickey")) {
        ssh_key privateKey = nullptr;
        const QByteArray keyPath =
            QDir::toNativeSeparators(config.privateKeyPath.trimmed()).toUtf8();
        const QByteArray passphrase = config.keyPassphrase.toUtf8();
        const int importResult = ssh_pki_import_privkey_file(
            keyPath.constData(),
            passphrase.isEmpty() ? nullptr : passphrase.constData(),
            nullptr, nullptr, &privateKey);
        if (importResult != SSH_OK || !privateKey) {
            error = sessionError(session,
                SftpSession::tr("Failed to load the SSH private key"));
            return false;
        }

        const int authResult =
            ssh_userauth_publickey(session, user.constData(), privateKey);
        ssh_key_free(privateKey);
        if (authResult != SSH_AUTH_SUCCESS) {
            error = sessionError(session,
                SftpSession::tr("SFTP public-key authentication failed"));
            return false;
        }
        return true;
    }

    const QByteArray password = config.password.toUtf8();
    if (ssh_userauth_password(session, user.constData(), password.constData())
        != SSH_AUTH_SUCCESS) {
        error = sessionError(session,
            SftpSession::tr("SFTP password authentication failed"));
        return false;
    }
    return true;
}

bool isHardLinkFromLongName(const sftp_attributes attributes)
{
    if (!attributes || attributes->type != SSH_FILEXFER_TYPE_REGULAR
        || !attributes->longname) {
        return false;
    }

    // SFTP v3 没有标准硬链接计数字段；仅接受严格的 OpenSSH ls -l 格式。
    static const QRegularExpression whitespace(QStringLiteral("\\s+"));
    const QStringList fields = QString::fromUtf8(attributes->longname)
        .split(whitespace, Qt::SkipEmptyParts);
    if (fields.size() < 2 || fields.constFirst().size() < 10
        || !fields.constFirst().startsWith(QLatin1Char('-'))) {
        return false;
    }
    bool valid = false;
    const uint linkCount = fields.at(1).toUInt(&valid);
    return valid && linkCount > 1;
}

struct OpenedSftpConnection
{
    SshSessionPtr session{nullptr, &ssh_free};
    SftpSessionPtr sftp{nullptr, &sftp_free};
    QString homePath;
};

std::optional<OpenedSftpConnection> openSftpConnection(
    const SshConfig& config,
    const QString& expectedHostKeyFingerprint,
    const QString& trustedKnownHostsPath,
    int connectTimeoutSeconds,
    QString& error)
{
    SshSessionPtr session{ssh_new(), &ssh_free};
    if (!session) {
        error = SftpSession::tr("Failed to create the SFTP SSH session.");
        return std::nullopt;
    }

    const QByteArray host = config.host.trimmed().toUtf8();
    const QByteArray user = config.username.trimmed().toUtf8();
    const QString knownHostsFile = trustedKnownHostsPath.isEmpty()
        ? knownHostsPath() : trustedKnownHostsPath;
    const QByteArray knownHosts =
        QDir::toNativeSeparators(knownHostsFile).toUtf8();
    int port = static_cast<int>(config.port);
    long timeout = connectTimeoutSeconds;
    const char* hostKeyAlgorithms =
        "ssh-ed25519,ecdsa-sha2-nistp256,rsa-sha2-512,rsa-sha2-256,ssh-rsa";

    ssh_options_set(session.get(), SSH_OPTIONS_HOST, host.constData());
    ssh_options_set(session.get(), SSH_OPTIONS_PORT, &port);
    ssh_options_set(session.get(), SSH_OPTIONS_USER, user.constData());
    ssh_options_set(session.get(), SSH_OPTIONS_KNOWNHOSTS,
                    knownHosts.constData());
    ssh_options_set(session.get(), SSH_OPTIONS_TIMEOUT, &timeout);
    ssh_options_set(session.get(), SSH_OPTIONS_HOSTKEYS, hostKeyAlgorithms);

    if (ssh_connect(session.get()) != SSH_OK) {
        error = sessionError(session.get(),
            SftpSession::tr("SFTP SSH connection failed"));
        return std::nullopt;
    }

    // SFTP 只在对应终端已完成主机密钥确认后启动；独立连接必须得到相同结果。
    // 若密钥发生变化、本机记录冲突或无法读取记录，一律拒绝，绝不在后台
    // 静默信任。
    //
    // 终端已确认但 known_hosts 可能写不进去（只读、被占用或目录 ACL 受限），
    // 此时本机记录仍是“未知”。这种情况只有在本连接服务端密钥与活动终端
    // 已确认的指纹完全一致时才放行；没有指纹可核对时仍按未知处理。
    const enum ssh_known_hosts_e knownState =
        ssh_session_is_known_server(session.get());
    const bool recorded = knownState == SSH_KNOWN_HOSTS_OK;
    const bool unrecorded = knownState == SSH_KNOWN_HOSTS_UNKNOWN
        || knownState == SSH_KNOWN_HOSTS_NOT_FOUND;
    const QString fingerprint = serverFingerprint(session.get());
    const bool pinned = !expectedHostKeyFingerprint.isEmpty()
        && !fingerprint.isEmpty() && fingerprint == expectedHostKeyFingerprint;
    if (!expectedHostKeyFingerprint.isEmpty() && !pinned) {
        error = SftpSession::tr(
            "The SFTP host key does not match the active SSH session.");
        ssh_disconnect(session.get());
        return std::nullopt;
    }
    if (!recorded && !(unrecorded && pinned)) {
        error = SftpSession::tr(
            "The SFTP host key is not trusted or has changed. "
            "Reconnect the SSH terminal and verify the host key.");
        ssh_disconnect(session.get());
        return std::nullopt;
    }

    if (!authenticate(session.get(), config, error)) {
        ssh_disconnect(session.get());
        return std::nullopt;
    }

    SftpSessionPtr sftp{sftp_new(session.get()), &sftp_free};
    if (!sftp || sftp_init(sftp.get()) != SSH_OK) {
        error = sessionError(session.get(),
            SftpSession::tr("Failed to initialize SFTP"));
        // ssh_disconnect frees its channels; release SFTP while its channel is valid.
        sftp.reset();
        ssh_disconnect(session.get());
        return std::nullopt;
    }

    char* canonicalHome = sftp_canonicalize_path(sftp.get(), ".");
    const QString homePath = canonicalHome
        ? QString::fromUtf8(canonicalHome) : QStringLiteral(".");
    if (canonicalHome)
        ssh_string_free_char(canonicalHome);

    OpenedSftpConnection opened;
    opened.session = std::move(session);
    opened.sftp = std::move(sftp);
    opened.homePath = homePath;
    return opened;
}

using TransferProgressCallback =
    std::function<void(quint64 transferred, quint64 total)>;

bool ensureRemoteDirectory(sftp_session sftp, ssh_session session,
                           const QString& remotePath, QString& error)
{
    const QByteArray encodedPath = remotePath.toUtf8();
    SftpAttributesPtr attributes{
        sftp_stat(sftp, encodedPath.constData()), &sftp_attributes_free};
    if (attributes) {
        if (attributes->type == SSH_FILEXFER_TYPE_DIRECTORY)
            return true;
        error = SftpSession::tr("Remote path is not a directory: %1")
                    .arg(remotePath);
        return false;
    }
    if (sftp_mkdir(sftp, encodedPath.constData(), 0755) == SSH_OK)
        return true;

    // 某些服务器在目录已存在时返回通用 FAILURE，再次 stat 可消除歧义。
    attributes.reset(sftp_stat(sftp, encodedPath.constData()));
    if (attributes && attributes->type == SSH_FILEXFER_TYPE_DIRECTORY)
        return true;
    error = sftpError(sftp, session,
        SftpSession::tr("Cannot create remote directory %1")
            .arg(remotePath));
    return false;
}

bool uploadRegularFile(sftp_session sftp, ssh_session session,
                       const QString& localPath, const QString& remotePath,
                       const std::atomic<bool>& running,
                       quint64& transferred,
                       std::optional<quint64> totalOverride,
                       quint64& lastReported,
                       const TransferProgressCallback& reportProgress,
                       QString& error)
{
    QFile localFile(localPath);
    if (!localFile.open(QIODevice::ReadOnly)) {
        error = SftpSession::tr("Cannot open local file %1: %2")
                    .arg(localPath, localFile.errorString());
        return false;
    }

    const quint64 total = totalOverride.value_or(
        static_cast<quint64>(localFile.size()));
    const QString temporaryPath = temporaryRemotePath(remotePath);
    const QByteArray encodedPath = temporaryPath.toUtf8();
    // sftp_open() 的 accesstype 是本机 POSIX O_* 标志，libssh 会在内部
    // 转换为 SSH_FXF_*；直接传协议常量在 Windows 上会产生错误访问模式。
    SftpFilePtr remoteFile{
        sftp_open(sftp, encodedPath.constData(),
                  O_WRONLY | O_CREAT | O_EXCL, 0644),
        &sftp_close};
    if (!remoteFile) {
        error = sftpError(sftp, session,
            SftpSession::tr("Cannot open remote file %1").arg(remotePath));
        return false;
    }

    // 缓冲区提到循环外复用，与下载路径一致；否则每轮新建一个 256 KiB 的
    // QByteArray，整文件上传就是 N 次分配 + 丢弃。
    QByteArray chunkBuffer(TransferChunkBytes, Qt::Uninitialized);
    while (running.load(std::memory_order_acquire)) {
        const qsizetype chunk = localFile.read(chunkBuffer.data(),
                                               TransferChunkBytes);
        if (chunk <= 0) {
            if (localFile.error() != QFileDevice::NoError) {
                error = SftpSession::tr("Failed to read local file %1: %2")
                            .arg(localPath, localFile.errorString());
                sftp_close(remoteFile.release());
                sftp_unlink(sftp, encodedPath.constData());
                return false;
            }
            break;
        }
        qsizetype offset = 0;
        while (offset < chunk
               && running.load(std::memory_order_acquire)) {
            const auto written = sftp_write(
                remoteFile.get(), chunkBuffer.constData() + offset,
                static_cast<size_t>(chunk - offset));
            if (written <= 0) {
                error = sftpError(sftp, session,
                    SftpSession::tr("Failed to upload %1").arg(remotePath));
                sftp_close(remoteFile.release());
                sftp_unlink(sftp, encodedPath.constData());
                return false;
            }
            offset += static_cast<qsizetype>(written);
            transferred += static_cast<quint64>(written);
            // 限制进度事件频率，避免高速传输用大量 queued event 淹没 GUI。
            if (transferred - lastReported >= ProgressIntervalBytes
                || transferred == total) {
                lastReported = transferred;
                reportProgress(transferred, total);
            }
        }
    }
    if (!running.load(std::memory_order_acquire)) {
        sftp_close(remoteFile.release());
        sftp_unlink(sftp, encodedPath.constData());
        return false;
    }
    if (sftp_close(remoteFile.release()) != SSH_OK) {
        error = sftpError(sftp, session,
            SftpSession::tr("Failed to finalize remote file %1")
                .arg(remotePath));
        sftp_unlink(sftp, encodedPath.constData());
        return false;
    }
    const QByteArray encodedTarget = remotePath.toUtf8();
    if (sftp_rename(sftp, encodedPath.constData(), encodedTarget.constData())
        != SSH_OK) {
        error = sftpError(sftp, session,
            SftpSession::tr("Failed to replace remote file %1")
                .arg(remotePath));
        sftp_unlink(sftp, encodedPath.constData());
        return false;
    }
    return true;
}

struct RemoteDownloadEntry
{
    QString remotePath;
    QString relativePath;
    quint64 size{0};
    bool directory{false};
};

bool collectRemoteDirectory(sftp_session sftp, ssh_session session,
                            const QString& rootRemotePath,
                            QVector<RemoteDownloadEntry>& entries,
                            quint64& totalBytes,
                            const std::atomic<bool>& running,
                            QString& error)
{
    DirectoryScanBudget budget;
    QQueue<QPair<QString, QString>> pendingDirectories;
    pendingDirectories.enqueue({rootRemotePath, {}});
    while (!pendingDirectories.isEmpty()
           && running.load(std::memory_order_acquire)) {
        const auto [remoteDirectory, relativeDirectory] =
            pendingDirectories.dequeue();
        const QByteArray encodedDirectory = remoteDirectory.toUtf8();
        SftpDirectoryPtr directory{
            sftp_opendir(sftp, encodedDirectory.constData()),
            &sftp_closedir};
        if (!directory) {
            error = sftpError(sftp, session,
                SftpSession::tr("Cannot open remote directory %1")
                    .arg(remoteDirectory));
            return false;
        }

        for (;;) {
            if (!running.load(std::memory_order_acquire)) return false;
            if (budget.expired()) { error = directoryScanLimitError(); return false; }
            SftpAttributesPtr attributes{
                sftp_readdir(sftp, directory.get()),
                &sftp_attributes_free};
            if (!running.load(std::memory_order_acquire)) return false;
            if (budget.expired()) { error = directoryScanLimitError(); return false; }
            if (!attributes)
                break;
            const QByteArray rawName = attributes->name ? attributes->name : "";
            const QString name = QString::fromUtf8(rawName);
            const bool dot = name == QStringLiteral(".") || name == QStringLiteral("..");
            const int depth = relativeDirectory.isEmpty() ? 1 : int(relativeDirectory.count(QLatin1Char('/'))) + 2;
            if (!budget.take(dot ? remoteDirectory : remotePathJoin(remoteDirectory, name), dot ? 0 : depth)) {
                error = directoryScanLimitError(); return false;
            }
            if (dot)
                continue;
            if (!isSafeSftpEntryName(name) || name.toUtf8() != rawName) {
                error = SftpSession::tr("Unsafe remote entry name in %1")
                            .arg(remoteDirectory);
                return false;
            }

            const QString remotePath = remotePathJoin(remoteDirectory, name);
            const QString relativePath = relativeDirectory.isEmpty()
                ? name
                : relativeDirectory + QLatin1Char('/') + name;
            if (!budget.addBytes(relativePath.toUtf8().size())) {
                error = directoryScanLimitError(); return false;
            }
            // 不跟随软链接，避免递归环和下载到目标目录之外。
            if (attributes->type == SSH_FILEXFER_TYPE_SYMLINK)
                continue;
            if (attributes->type == SSH_FILEXFER_TYPE_DIRECTORY) {
                entries.push_back({remotePath, relativePath, 0, true});
                pendingDirectories.enqueue({remotePath, relativePath});
                continue;
            }
            if (attributes->type != SSH_FILEXFER_TYPE_REGULAR
                && attributes->type != SSH_FILEXFER_TYPE_UNKNOWN) {
                continue;
            }
            entries.push_back(
                {remotePath, relativePath, attributes->size, false});
            totalBytes += attributes->size;
        }
        if (!sftp_dir_eof(directory.get())) {
            error = sftpError(sftp, session,
                SftpSession::tr("Failed while reading remote directory %1")
                    .arg(remoteDirectory));
            return false;
        }
    }
    if (budget.expired()) { error = directoryScanLimitError(); return false; }
    return running.load(std::memory_order_acquire);
}

bool downloadRegularFile(sftp_session sftp, ssh_session session,
                         const QString& remotePath, const QString& localPath,
                         const std::atomic<bool>& running,
                         quint64& transferred,
                         std::optional<quint64> totalOverride,
                         quint64& lastReported,
                         const TransferProgressCallback& reportProgress,
                         QString& error)
{
    const QByteArray encodedPath = remotePath.toUtf8();
    SftpFilePtr remoteFile{
        sftp_open(sftp, encodedPath.constData(), O_RDONLY, 0), &sftp_close};
    if (!remoteFile) {
        error = sftpError(sftp, session,
            SftpSession::tr("Cannot open remote file %1").arg(remotePath));
        return false;
    }
    quint64 total = 0;
    if (totalOverride.has_value()) {
        total = *totalOverride;
    } else {
        SftpAttributesPtr attributes{
            sftp_fstat(remoteFile.get()), &sftp_attributes_free};
        total = attributes ? attributes->size : 0;
    }
    QSaveFile localFile(localPath);
    if (!localFile.open(QIODevice::WriteOnly)) {
        error = SftpSession::tr("Cannot create local file %1: %2")
                    .arg(localPath, localFile.errorString());
        return false;
    }

    QByteArray buffer(TransferChunkBytes, Qt::Uninitialized);
    while (running.load(std::memory_order_acquire)) {
        const auto bytesRead = sftp_read(
            remoteFile.get(), buffer.data(),
            static_cast<size_t>(buffer.size()));
        if (bytesRead == 0)
            break;
        if (bytesRead < 0) {
            error = sftpError(sftp, session,
                SftpSession::tr("Failed to download %1").arg(remotePath));
            return false;
        }
        if (localFile.write(buffer.constData(), bytesRead) != bytesRead) {
            error = SftpSession::tr("Failed to write local file %1: %2")
                        .arg(localPath, localFile.errorString());
            return false;
        }
        transferred += static_cast<quint64>(bytesRead);
        if (transferred - lastReported >= ProgressIntervalBytes
            || transferred == total) {
            lastReported = transferred;
            reportProgress(transferred, total);
        }
    }
    if (!running.load(std::memory_order_acquire))
        return false;
    if (!localFile.commit()) {
        error = SftpSession::tr("Failed to finalize local file %1: %2")
                    .arg(localPath, localFile.errorString());
        return false;
    }
    return true;
}

bool removeRemoteDirectoryRecursively(
    sftp_session sftp, ssh_session session, const QString& rootPath,
    const std::atomic<bool>& running, QString& error,
    const std::function<void(quint64, quint64, bool)>& progress)
{
    DirectoryScanBudget budget;
    QQueue<QString> pendingDirectories;
    QVector<QString> directories{rootPath};
    QVector<QString> entriesToUnlink;
    pendingDirectories.enqueue(rootPath);
    QElapsedTimer progressClock;
    progressClock.start();
    progress(0, 0, false);

    // 先完整枚举再开始删除，尽量在权限或读取失败时避免留下半删目录。
    while (!pendingDirectories.isEmpty()
           && running.load(std::memory_order_acquire)) {
        const QString directoryPath = pendingDirectories.dequeue();
        const QByteArray encodedDirectory = directoryPath.toUtf8();
        // 列表可能已经过期。opendir 会跟随目录链接，递归前先核实条目自身的类型。
        SftpAttributesPtr dirInfo{sftp_lstat(sftp, encodedDirectory.constData()), &sftp_attributes_free};
        if (!dirInfo || dirInfo->type != SSH_FILEXFER_TYPE_DIRECTORY) {
            error = SftpSession::tr("Cannot open remote directory %1").arg(directoryPath);
            return false;
        }
        SftpDirectoryPtr directory{
            sftp_opendir(sftp, encodedDirectory.constData()),
            &sftp_closedir};
        if (!directory) {
            error = sftpError(sftp, session,
                SftpSession::tr("Cannot open remote directory %1")
                    .arg(directoryPath));
            return false;
        }

        for (;;) {
            if (!running.load(std::memory_order_acquire)) return false;
            if (budget.expired()) { error = directoryScanLimitError(); return false; }
            SftpAttributesPtr attributes{
                sftp_readdir(sftp, directory.get()),
                &sftp_attributes_free};
            if (!running.load(std::memory_order_acquire)) return false;
            if (budget.expired()) { error = directoryScanLimitError(); return false; }
            if (!attributes)
                break;
            const QByteArray rawName = attributes->name ? attributes->name : "";
            const QString name = QString::fromUtf8(rawName);
            const bool dot = name == QStringLiteral(".") || name == QStringLiteral("..");
            const auto entryPath = remotePathJoin(directoryPath, name);
            const int depth = entryPath.split(QLatin1Char('/'), Qt::SkipEmptyParts).size()
                - rootPath.split(QLatin1Char('/'), Qt::SkipEmptyParts).size();
            if (!budget.take(dot ? directoryPath : entryPath, dot ? 0 : depth)) {
                error = directoryScanLimitError(); return false;
            }
            if (dot)
                continue;
            if (!isSafeSftpEntryName(name) || name.toUtf8() != rawName) {
                error = SftpSession::tr("Unsafe remote entry name in %1")
                            .arg(directoryPath);
                return false;
            }

            if (attributes->type == SSH_FILEXFER_TYPE_DIRECTORY) {
                directories.push_back(entryPath);
                pendingDirectories.enqueue(entryPath);
            } else {
                // 软链接只删除链接自身，绝不跟随到目录外的目标。
                entriesToUnlink.push_back(entryPath);
            }
            if (progressClock.elapsed() >= 200) {
                progress(static_cast<quint64>(entriesToUnlink.size() + directories.size()), 0, false);
                progressClock.restart();
            }
        }
        if (!sftp_dir_eof(directory.get())) {
            error = sftpError(sftp, session,
                SftpSession::tr("Failed while reading remote directory %1")
                    .arg(directoryPath));
            return false;
        }
    }
    if (!running.load(std::memory_order_acquire))
        return false;

    if (budget.expired()) { error = directoryScanLimitError(); return false; }

    quint64 completed = 0;
    const quint64 total = static_cast<quint64>(entriesToUnlink.size() + directories.size());
    progress(0, total, true);
    progressClock.restart();
    for (const QString& entryPath : entriesToUnlink) {
        if (!running.load(std::memory_order_acquire)) return false;
        const QByteArray encodedEntry = entryPath.toUtf8();
        if (sftp_unlink(sftp, encodedEntry.constData()) != SSH_OK) {
            error = sftpError(sftp, session,
                SftpSession::tr("Cannot delete remote entry %1")
                    .arg(entryPath));
            return false;
        }
        ++completed;
        if (progressClock.elapsed() >= 200) {
            progress(completed, total, true);
            progressClock.restart();
        }
    }
    // 子目录必须从最深层向根目录逆序删除。
    for (qsizetype index = directories.size(); index > 0; --index) {
        if (!running.load(std::memory_order_acquire)) return false;
        const QString& directoryPath = directories.at(index - 1);
        const QByteArray encodedDirectory = directoryPath.toUtf8();
        if (sftp_rmdir(sftp, encodedDirectory.constData()) != SSH_OK) {
            error = sftpError(sftp, session,
                SftpSession::tr("Cannot delete remote directory %1")
                    .arg(directoryPath));
            return false;
        }
        ++completed;
        if (progressClock.elapsed() >= 200) {
            progress(completed, total, true);
            progressClock.restart();
        }
    }
    progress(completed, total, true);
    return true;
}

} // namespace

SftpSession::WorkerControl::WorkerControl()
{
    ssh_init();
}

SftpSession::WorkerControl::~WorkerControl()
{
    // 放弃的 worker 仍持有控制块，libssh 必须等它结束后才能回收。
    ssh_finalize();
}

SftpSession::SftpSession(QObject* parent)
    : QObject(parent)
    , _control(std::make_shared<WorkerControl>())
{
    _control->receiver = this;
}

SftpSession::~SftpSession()
{
    {
        QMutexLocker lock(&_control->notificationMutex);
        _control->receiver = nullptr;
    }
    disconnectFromHost(true);
}

void SftpSession::connectToHost(const SshConfig& config,
                                const QString& expectedHostKeyFingerprint,
                                const QString& trustedKnownHostsPath)
{
    disconnectFromHost();
    if (!config.isValid()) {
        emit errorOccurred(tr("Invalid SSH configuration for SFTP."));
        return;
    }

    // SSH 终端连接成功后 known_hosts 目录通常已存在，此处仍保证独立使用安全。
    const QString effectiveKnownHostsPath = trustedKnownHostsPath.isEmpty()
        ? knownHostsPath() : trustedKnownHostsPath;
    QDir().mkpath(QFileInfo(effectiveKnownHostsPath).absolutePath());
    if (_workerAbandoned) {
        // 上一任 worker 还在收尾（见 disconnectFromHost 的放弃路径），
        // 保持原有重连约束，避免同时保留多个停滞连接。
        emit errorOccurred(tr("The previous SFTP session is still shutting "
                              "down; please try again shortly."));
        return;
    }
    // 每次连接换一个控制块：旧的仍被上一任 worker 持有（若有），互不影响。
    {
        QMutexLocker lock(&_control->notificationMutex);
        _control->receiver = nullptr;
    }
    _control = std::make_shared<WorkerControl>();
    _control->receiver = this;
    const quint64 generation = ++_control->generation;
    _control->running.store(true, std::memory_order_release);
    _control->connected.store(false, std::memory_order_release);
    // 控制块按值捕获：被放弃的 worker 可能在本对象析构后仍读它。
    std::shared_ptr<WorkerControl> control = _control;
    _thread = QThread::create(
        [control, config, expectedHostKeyFingerprint,
         trustedKnownHostsPath, generation]() mutable {
            workerMain(std::move(control), std::move(config),
                       expectedHostKeyFingerprint, trustedKnownHostsPath,
                       generation);
        });
    _thread->setObjectName(QString::fromLatin1(SftpWorkerThreadName));
    _thread->start();
}

void SftpSession::disconnectFromHost(bool shuttingDown)
{
    stopWorker(shuttingDown ? TeardownDestructorWaitMs : TeardownWaitMs);
}

bool SftpSession::hasPendingOperations() const
{
    const auto control = _control;
    if (!control->queueMutex.tryLock()) return true;
    const auto unlock = qScopeGuard([control] { control->queueMutex.unlock(); });
    return control->commandActive || !control->commands.isEmpty();
}

bool SftpSession::isCommandQueueIdle() const
{
    QMutexLocker lock(&_control->queueMutex);
    return !_control->commandActive && _control->commands.isEmpty();
}

void SftpSession::stopWorker(int waitMs)
{
    ++_control->generation; // 使已排队的旧会话 GUI 回调失效。
    _control->running.store(false, std::memory_order_release);
    _control->connected.store(false, std::memory_order_release);
    QVector<SftpFileUploadResult> cancelledFiles;
    QList<quint64> cancelledDirectories;
    {
        QMutexLocker lock(&_control->queueMutex);
        if (_control->activeFileUpload) {
            if (!_control->activeFileUpload->cancel())
                _control->activeFileUpload->notify();
        }
        for (const auto& command : std::as_const(_control->commands)) {
            if (command.type == CommandType::UploadAuthorizedFile) {
                command.fileUpload.control->cancel();
                SftpFileUploadResult result;
                result.requestId = command.fileUpload.requestId;
                result.errorCode = QStringLiteral("TRANSFER_CANCELLED");
                cancelledFiles.append(result);
            }
        }
        _control->commands.clear();
        cancelledDirectories = _control->directoryRequests.values();
        _control->directoryRequests.clear();
        _control->cancelledDirectoryRequests.clear();
        _control->queueReady.wakeAll();
    }

    for (const auto& result : cancelledFiles)
        emit authorizedFileFinished(result);
    for (const auto request : cancelledDirectories)
        emit directoryRequestFinished(request, {{}, {}, tr("SFTP disconnected."), false});

    if (_thread) {
        // Vendored libssh 0.12.2 uses SSH_TIMEOUT_DEFAULT for channel data and
        // window waits. A synchronous operation can nevertheless span multiple
        // waits (for example a trickled packet), and cannot observe cancellation
        // inside those calls. Keep GUI teardown bounded independently.
        if (_thread->wait(waitMs)) {
            delete _thread;
            _thread = nullptr;
        } else {
            // 线程仍卡在不可中止的阻塞调用里。绝不能 delete 仍在运行的 QThread
            // （UB）：让它结束后自毁，并标记本对象不可再启动新会话。
            // 停止标志与世代号在 WorkerControl 里（按值捕获），因此僵尸线程读到
            // 的不是已释放内存；它会在下一次控制点自行退出。
            qWarning("SftpSession: worker did not stop within %d ms; "
                     "deferring thread teardown", waitMs);
            _thread->disconnect();
            _workerAbandoned = true;
            const quint64 abandonedGeneration = ++_abandonedGeneration;
            QObject::connect(_thread, &QThread::finished, this,
                             [this, abandonedGeneration] {
                if (_abandonedGeneration == abandonedGeneration)
                    _workerAbandoned = false;
            });
            QObject::connect(_thread, &QThread::finished,
                             _thread, &QObject::deleteLater);
            if (_thread->isFinished()) {
                _workerAbandoned = false;
                _thread->deleteLater();
            }
            _thread = nullptr;
        }
    }
}

bool SftpSession::isConnected() const noexcept
{
    return _control->connected.load(std::memory_order_acquire);
}

bool SftpSession::canStartConnection() const noexcept
{
    return !_workerAbandoned && (!_thread || _thread->isFinished());
}

void SftpSession::enqueue(Command command)
{
    bool accepted = false;
    {
        QMutexLocker lock(&_control->queueMutex);
        if (_control->running.load(std::memory_order_acquire)
            && _control->connected.load(std::memory_order_acquire)
            && _control->commands.size() < MaxQueuedCommands) {
            _control->commands.enqueue(std::move(command));
            _control->queueReady.wakeOne();
            accepted = true;
        }
    }
    if (!accepted)
        postError(_control, _control->generation.load(std::memory_order_acquire),
                  tr("SFTP is disconnected or busy; please try again."));
}

void SftpSession::listDirectory(const QString& remotePath)
{
    enqueue({CommandType::List, remotePath, {}});
}

quint64 SftpSession::requestDirectory(const QString& path)
{
    const auto bytes = path.toUtf8();
    if (bytes.isEmpty() || bytes.size() > 4096 || QString::fromUtf8(bytes) != path
        || (path != "." && !path.startsWith('/'))) return 0;
    for (const auto ch : path) if (ch.unicode() < 32 || ch.unicode() == 127) return 0;
    QMutexLocker lock(&_control->queueMutex);
    if (!_control->running || !_control->connected || _workerAbandoned
        || _control->commands.size() >= MaxQueuedCommands
        || _control->directoryRequests.size() >= 16
        || _nextDirectoryRequestId == (std::numeric_limits<quint64>::max)()) return 0;
    Command command{CommandType::List, path, {}};
    command.requestId = ++_nextDirectoryRequestId;
    _control->directoryRequests.insert(command.requestId);
    _control->commands.enqueue(command);
    _control->queueReady.wakeOne();
    return command.requestId;
}

void SftpSession::cancelDirectoryRequest(quint64 request)
{
    QMutexLocker lock(&_control->queueMutex);
    for (qsizetype i = 0; i < _control->commands.size(); ++i) {
        if (_control->commands.at(i).type == CommandType::List
            && _control->commands.at(i).requestId == request) {
            _control->commands.removeAt(i);
            _control->directoryRequests.remove(request);
            _control->cancelledDirectoryRequests.remove(request);
            return;
        }
    }
    if (_control->directoryRequests.contains(request))
        _control->cancelledDirectoryRequests.insert(request);
}

void SftpSession::uploadFile(const QString& localPath,
                             const QString& remotePath)
{
    enqueue({CommandType::Upload, localPath, remotePath});
}

void SftpSession::uploadDirectory(const QString& localPath,
                                  const QString& remotePath)
{
    enqueue({CommandType::UploadDirectory, localPath, remotePath});
}

void SftpSession::downloadFile(const QString& remotePath,
                               const QString& localPath)
{
    enqueue({CommandType::Download, remotePath, localPath});
}

void SftpSession::downloadDirectory(const QString& remotePath,
                                    const QString& localPath)
{
    enqueue({CommandType::DownloadDirectory, remotePath, localPath});
}

void SftpSession::createDirectory(const QString& remotePath)
{
    enqueue({CommandType::MakeRemoteDirectory, remotePath, {}});
}

void SftpSession::createFile(const QString& remotePath)
{
    enqueue({CommandType::CreateRemoteFile, remotePath, {}});
}

void SftpSession::changePermissions(const QString& remotePath,
                                    quint32 permissions)
{
    enqueue({CommandType::ChangePermissions, remotePath, {}, permissions});
}

void SftpSession::removeEntry(const QString& remotePath, bool directory)
{
    enqueue({directory ? CommandType::DeleteRemoteDirectory
                       : CommandType::RemoveFile,
             remotePath, {}});
}

void SftpSession::renameEntry(const QString& oldRemotePath,
                              const QString& newRemotePath)
{
    enqueue({CommandType::Rename, oldRemotePath, newRemotePath});
}

void SftpSession::postNotification(
    const std::shared_ptr<WorkerControl>& control, quint64 generation,
    std::function<void(SftpSession&)> callback)
{
    QMutexLocker lock(&control->notificationMutex);
    auto* receiver = control->receiver;
    if (!receiver || control->generation != generation)
        return;
    // 析构先在同一锁下撤销 receiver。入队后由 QObject context 负责移除
    // 未交付事件，因此 worker 无需持有或访问已经销毁的 SftpSession。
    QMetaObject::invokeMethod(receiver,
        [control, generation, receiver, callback = std::move(callback)] {
            if (control->generation == generation)
                callback(*receiver);
        }, Qt::QueuedConnection);
}

void SftpSession::postError(const std::shared_ptr<WorkerControl>& control,
                            quint64 generation, const QString& message)
{
    postNotification(control, generation,
        [message](SftpSession& receiver) {
            emit receiver.errorOccurred(message);
        });
}

void SftpSession::postDirectoryResult(const std::shared_ptr<WorkerControl>& control,
    quint64 generation, quint64 request, SftpDirectoryResult result)
{
    postNotification(control, generation,
        [request, result = std::move(result)](SftpSession& receiver) {
            emit receiver.directoryRequestFinished(request, result);
        });
}

void SftpSession::finishWorker(const std::shared_ptr<WorkerControl>& control,
                              quint64 generation)
{
    QVector<SftpFileUploadResult> unfinishedFiles;
    QList<quint64> unfinishedDirectories;
    {
        // Serialize natural exit with admission. Requests accepted before this
        // point must either have run or receive a terminal result from here.
        QMutexLocker lock(&control->queueMutex);
        control->connected.store(false, std::memory_order_release);
        control->running.store(false, std::memory_order_release);
        unfinishedDirectories = control->directoryRequests.values();
        control->directoryRequests.clear();
        control->cancelledDirectoryRequests.clear();
        for (auto it = control->commands.begin(); it != control->commands.end();) {
            if (it->type != CommandType::UploadAuthorizedFile) { ++it; continue; }
            it->fileUpload.control->cancel();
            SftpFileUploadResult result;
            result.requestId = it->fileUpload.requestId;
            result.errorCode = QStringLiteral("SESSION_NOT_AVAILABLE");
            unfinishedFiles.append(result);
            it = control->commands.erase(it);
        }
    }
    for (const auto& result : unfinishedFiles) postFileUploadResult(control, result);
    for (const auto request : unfinishedDirectories)
        postDirectoryResult(control, generation, request, {{}, {}, tr("SFTP disconnected."), false});
    postNotification(control, generation,
        [](SftpSession& receiver) {
            emit receiver.disconnected();
        });
}

void SftpSession::postFileUploadResult(const std::shared_ptr<WorkerControl>& control,
                                      const SftpFileUploadResult& result)
{
    QMutexLocker lock(&control->notificationMutex);
    if (auto* receiver = control->receiver) {
        QMetaObject::invokeMethod(receiver, [receiver, result] {
            emit receiver->authorizedFileFinished(result);
        }, Qt::QueuedConnection);
    }
}

void SftpSession::workerMain(std::shared_ptr<WorkerControl> control,
                             SshConfig config,
                             QString expectedHostKeyFingerprint,
                             QString trustedKnownHostsPath,
                             quint64 generation)
{
    NovaTerm::setCurrentThreadName(SftpWorkerThreadName);
    // 无论连接在哪个阶段退出，都统一清理原子状态并通知 GUI，避免失败路径漏状态。
    const auto workerCleanup = qScopeGuard([control, generation]() {
        finishWorker(control, generation);
    });

    QString connectError;
    auto connection = openSftpConnection(
        config, expectedHostKeyFingerprint, trustedKnownHostsPath,
        ConnectTimeoutSeconds, connectError);
    if (!connection) {
        postError(control, generation, connectError);
        return;
    }

    ssh_session session = connection->session.get();
    sftp_session sftp = connection->sftp.get();
    const QString homePath = connection->homePath;

    control->connected.store(true, std::memory_order_release);
    postNotification(control, generation,
        [homePath](SftpSession& receiver) {
            emit receiver.connected(homePath);
        });

    QElapsedTimer keepaliveTimer;
    keepaliveTimer.start();
    const qint64 keepaliveMs = config.keepAliveSeconds > 0
        ? qint64(config.keepAliveSeconds) * 1000 : 0;
    while (control->running.load(std::memory_order_acquire)
           && ssh_is_connected(session)
           && !ssh_channel_is_closed(sftp->channel)
           && !ssh_channel_is_eof(sftp->channel)) {
        Command command;
        {
            QMutexLocker lock(&control->queueMutex);
            if (control->commands.isEmpty()
                && control->running.load(std::memory_order_acquire)) {
                if (keepaliveMs > 0) {
                    const qint64 remaining = keepaliveMs - keepaliveTimer.elapsed();
                    if (remaining > 0) {
                        control->queueReady.wait(
                            &control->queueMutex,
                            QDeadlineTimer(std::chrono::milliseconds(remaining)));
                    }
                } else {
                    control->queueReady.wait(&control->queueMutex);
                }
            }
            if (!control->running.load(std::memory_order_acquire)
                || !ssh_is_connected(session)
                || ssh_channel_is_closed(sftp->channel)
                || ssh_channel_is_eof(sftp->channel)) {
                break;
            }
            if (control->commands.isEmpty()) {
                lock.unlock();
                if (keepaliveMs > 0 && keepaliveTimer.elapsed() >= keepaliveMs) {
                    if (ssh_send_ignore(session, "") != SSH_OK)
                        break;
                    keepaliveTimer.restart();
                }
                continue;
            }
            command = control->commands.dequeue();
            control->commandActive = true;
            if (command.type == CommandType::UploadAuthorizedFile)
                control->activeFileUpload = command.fileUpload.control;
        }

        const auto commandFinished = qScopeGuard([&] {
            finishCommand(control, generation, command.type == CommandType::List ? command.requestId : 0);
        });

        if (!dispatchWorkerCommand(sftp, session, control, generation, command))
            break;
    }

    // SFTP channel 必须先于底层 SSH session 关闭。
    connection->sftp.reset();
    ssh_disconnect(session);
}

void SftpSession::finishCommand(const std::shared_ptr<WorkerControl>& control,
                                quint64 generation, quint64 directoryRequest)
{
    {
        QMutexLocker lock(&control->queueMutex);
        control->commandActive = false;
        control->activeFileUpload.reset();
        control->directoryRequests.remove(directoryRequest);
        control->cancelledDirectoryRequests.remove(directoryRequest);
        if (!control->commands.isEmpty()) return;
    }
    postNotification(control, generation, [](SftpSession& session) { emit session.commandQueueIdle(); });
}

bool SftpSession::dispatchWorkerCommand(
    sftp_session_struct* sftp, ssh_session_struct* session,
    const std::shared_ptr<WorkerControl>& control, quint64 generation,
    const Command& command)
{
    switch (command.type) {
    case CommandType::List:
        executeListCommand(sftp, session, control, generation, command);
        return true;
    case CommandType::Upload:
        executeUploadFileCommand(sftp, session, control, generation, command);
        return true;
    case CommandType::UploadDirectory:
        executeUploadDirectoryCommand(sftp, session, control, generation, command);
        return true;
    case CommandType::UploadAuthorizedFile:
        return !executeAuthorizedTransferCommand(
            sftp, session, control, generation, command);
    case CommandType::Download:
        executeDownloadFileCommand(sftp, session, control, generation, command);
        return true;
    case CommandType::DownloadDirectory:
        executeDownloadDirectoryCommand(sftp, session, control, generation, command);
        return true;
    case CommandType::DeleteRemoteDirectory:
        executeDeleteRemoteDirectoryCommand(
            sftp, session, control, generation, command);
        return true;
    case CommandType::CreateRemoteFile:
        executeCreateRemoteFileCommand(sftp, session, control, generation, command);
        return true;
    case CommandType::MakeRemoteDirectory:
    case CommandType::ChangePermissions:
    case CommandType::RemoveFile:
    case CommandType::Rename:
        executeSimpleRemoteCommand(sftp, session, control, generation, command);
        return true;
    }
    return true;
}

void SftpSession::executeListCommand(
    sftp_session_struct* sftp, ssh_session_struct* session,
    const std::shared_ptr<WorkerControl>& control, quint64 generation,
    const Command& command)
{
    const bool browser = command.requestId != 0;
    const auto cancelled = [&] {
        QMutexLocker lock(&control->queueMutex);
        return !control->running || control->generation != generation
            || control->cancelledDirectoryRequests.contains(command.requestId);
    };
    const auto reportError = [&](const QString& error) {
        if (browser) {
            postDirectoryResult(control, generation, command.requestId,
                                {command.source, {}, error, false});
        } else {
            postError(control, generation, error);
        }
    };
    if (cancelled()) {
        reportError(tr("Directory browsing was cancelled."));
        return;
    }

    const QByteArray requested = command.source.toUtf8();
    char* canonical = sftp_canonicalize_path(sftp, requested.constData());
    if (!canonical) {
        reportError(sftpError(sftp, session,
            tr("Cannot resolve the remote directory")));
        return;
    }
    const QString directoryPath = QString::fromUtf8(canonical);
    ssh_string_free_char(canonical);

    const QByteArray encodedPath = directoryPath.toUtf8();
    SftpDirectoryPtr directory{
        sftp_opendir(sftp, encodedPath.constData()), &sftp_closedir};
    if (!directory) {
        reportError(sftpError(sftp, session,
            tr("Cannot open remote directory %1").arg(directoryPath)));
        return;
    }

    QVector<SftpFileInfo> entries;
    bool truncated = false;
    bool interrupted = false;
    qsizetype scanned = 0;
    QElapsedTimer browseClock;
    browseClock.start();
    DirectoryScanBudget budget;
    QString scanError;
    for (;;) {
        if (cancelled() || (browser && browseClock.elapsed() >= 10000)) {
            interrupted = true;
            break;
        }
        if (budget.expired()) {
            scanError = directoryScanLimitError();
            break;
        }
        if (browser && (entries.size() >= 1024 || scanned >= 8192)) {
            truncated = true;
            break;
        }
        SftpAttributesPtr attributes{
            sftp_readdir(sftp, directory.get()), &sftp_attributes_free};
        if (cancelled()) {
            interrupted = true;
            break;
        }
        if (budget.expired()) {
            scanError = directoryScanLimitError();
            break;
        }
        if (!attributes)
            break;
        ++scanned;

        const QByteArray rawName = attributes->name ? attributes->name : "";
        const QString name = QString::fromUtf8(rawName);
        if (!budget.take(remotePathJoin(directoryPath, name))) {
            scanError = directoryScanLimitError();
            break;
        }
        if (name == QStringLiteral(".") || name == QStringLiteral(".."))
            continue;
        if (!isSafeSftpEntryName(name) || name.toUtf8() != rawName) {
            scanError = tr("Unsafe remote entry name in %1").arg(directoryPath);
            break;
        }

        SftpFileInfo info;
        info.name = name;
        info.path = remotePathJoin(directoryPath, name);
        info.size = attributes->size;
        info.modifiedSeconds = static_cast<qint64>(
            attributes->mtime64 != 0 ? attributes->mtime64 : attributes->mtime);
        info.permissions = attributes->permissions;
        info.directory = attributes->type == SSH_FILEXFER_TYPE_DIRECTORY;
        info.symbolicLink = attributes->type == SSH_FILEXFER_TYPE_SYMLINK;
        info.hardLink = isHardLinkFromLongName(attributes.get());
        if (info.symbolicLink) {
            const QByteArray encodedLinkPath = info.path.toUtf8();
            char* rawTarget = sftp_readlink(sftp, encodedLinkPath.constData());
            if (rawTarget) {
                info.linkTarget = resolveRemoteLinkTarget(
                    directoryPath, QString::fromUtf8(rawTarget));
                ssh_string_free_char(rawTarget);
                const QByteArray encodedTarget = info.linkTarget.toUtf8();
                SftpAttributesPtr targetAttributes{
                    sftp_stat(sftp, encodedTarget.constData()),
                    &sftp_attributes_free};
                if (targetAttributes) {
                    info.linkTargetDirectory =
                        targetAttributes->type == SSH_FILEXFER_TYPE_DIRECTORY;
                } else {
                    info.brokenSymbolicLink = true;
                }
            } else {
                info.brokenSymbolicLink = true;
            }
        }
        if (!budget.addBytes(info.name.toUtf8().size() + info.linkTarget.toUtf8().size())) {
            scanError = directoryScanLimitError();
            break;
        }
        if (!browser || info.directory || info.linkTargetDirectory)
            entries.push_back(std::move(info));
    }

    if (!scanError.isEmpty()) {
        reportError(scanError);
        return;
    }
    if (interrupted) {
        reportError(tr("Directory browsing was cancelled or timed out."));
        return;
    }
    if (!truncated && !sftp_dir_eof(directory.get())) {
        reportError(sftpError(sftp, session,
            tr("Failed while reading remote directory %1").arg(directoryPath)));
        return;
    }

    if (browser) {
        postDirectoryResult(control, generation, command.requestId,
                            {directoryPath, std::move(entries), {}, truncated});
        return;
    }
    postNotification(control, generation,
        [directoryPath, entries = std::move(entries)](SftpSession& receiver) {
            emit receiver.directoryListed(directoryPath, entries);
        });
}

void SftpSession::executeUploadFileCommand(
    sftp_session_struct* sftp, ssh_session_struct* session,
    const std::shared_ptr<WorkerControl>& control, quint64 generation,
    const Command& command)
{
    quint64 transferred = 0;
    quint64 lastReported = 0;
    QString error;
    const auto reportProgress =
        [control, generation, path = command.target](
            quint64 current, quint64 totalBytes) {
            postNotification(control, generation,
                [path, current, totalBytes](SftpSession& receiver) {
                    emit receiver.transferProgress(path, current, totalBytes);
                });
        };
    if (!uploadRegularFile(sftp, session, command.source, command.target,
                           control->running, transferred, std::nullopt,
                           lastReported, reportProgress, error)) {
        if (!error.isEmpty() && control->running.load(std::memory_order_acquire))
            postError(control, generation, error);
        return;
    }
    postNotification(control, generation,
        [path = command.target](SftpSession& receiver) {
            emit receiver.operationFinished(QStringLiteral("upload"), path);
        });
}

void SftpSession::executeUploadDirectoryCommand(
    sftp_session_struct* sftp, ssh_session_struct* session,
    const std::shared_ptr<WorkerControl>& control, quint64 generation,
    const Command& command)
{
    const QFileInfo rootInfo(command.source);
    if (!rootInfo.exists() || !rootInfo.isDir() || rootInfo.isSymLink()) {
        postError(control, generation,
            tr("Local path is not a directory: %1").arg(command.source));
        return;
    }

    const QDir rootDirectory(rootInfo.absoluteFilePath());
    const QDir::Filters filters = QDir::AllEntries
        | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System;
    quint64 total = 0;
    QDirIterator sizeIterator(
        rootInfo.absoluteFilePath(), filters, QDirIterator::Subdirectories);
    while (sizeIterator.hasNext()) {
        sizeIterator.next();
        const QFileInfo info = sizeIterator.fileInfo();
        if (!info.isSymLink() && info.isFile())
            total += static_cast<quint64>(info.size());
    }

    QString error;
    bool succeeded = ensureRemoteDirectory(sftp, session, command.target, error);
    QSet<QString> createdDirectories{command.target};
    quint64 transferred = 0;
    quint64 lastReported = 0;
    const auto reportProgress =
        [control, generation, path = command.target](
            quint64 current, quint64 totalBytes) {
            postNotification(control, generation,
                [path, current, totalBytes](SftpSession& receiver) {
                    emit receiver.transferProgress(path, current, totalBytes);
                });
        };

    QDirIterator iterator(
        rootInfo.absoluteFilePath(), filters, QDirIterator::Subdirectories);
    while (succeeded && iterator.hasNext()
           && control->running.load(std::memory_order_acquire)) {
        iterator.next();
        const QFileInfo info = iterator.fileInfo();
        // 上传目录时不跟随本地软链接，避免形成递归环。
        if (info.isSymLink())
            continue;
        QString relativePath = rootDirectory.relativeFilePath(
            info.absoluteFilePath());
        relativePath.replace(QLatin1Char('\\'), QLatin1Char('/'));
        const QStringList parts = relativePath.split(
            QLatin1Char('/'), Qt::SkipEmptyParts);
        if (parts.isEmpty())
            continue;

        QString parentPath = command.target;
        for (qsizetype index = 0; index + 1 < parts.size(); ++index) {
            parentPath = remotePathJoin(parentPath, parts.at(index));
            if (!createdDirectories.contains(parentPath)) {
                succeeded = ensureRemoteDirectory(sftp, session, parentPath, error);
                if (!succeeded)
                    break;
                createdDirectories.insert(parentPath);
            }
        }
        if (!succeeded)
            break;

        const QString remotePath = remotePathJoin(parentPath, parts.constLast());
        if (info.isDir()) {
            succeeded = ensureRemoteDirectory(sftp, session, remotePath, error);
            if (succeeded)
                createdDirectories.insert(remotePath);
        } else if (info.isFile()) {
            succeeded = uploadRegularFile(
                sftp, session, info.absoluteFilePath(), remotePath,
                control->running, transferred, total, lastReported,
                reportProgress, error);
        }
    }
    if (!succeeded) {
        if (control->running.load(std::memory_order_acquire))
            postError(control, generation, error);
        return;
    }
    if (control->running.load(std::memory_order_acquire)) {
        postNotification(control, generation,
            [path = command.target](SftpSession& receiver) {
                emit receiver.operationFinished(QStringLiteral("upload"), path);
            });
    }
}

bool SftpSession::executeAuthorizedTransferCommand(
    sftp_session_struct* sftp, ssh_session_struct* session,
    const std::shared_ptr<WorkerControl>& control, quint64 generation,
    const Command& command)
{
    const auto requestId = command.fileUpload.requestId;
    const auto transfer =
        command.fileUpload.direction == SftpFileTransferDirection::Download
        ? &downloadAuthorizedFileWorker : &uploadAuthorizedFileWorker;
    const auto result = transfer(
        sftp, session, command.fileUpload,
        [control] { return !control->running.load(std::memory_order_acquire); },
        [control, generation, requestId](quint64 transferred, quint64 total) {
            postNotification(control, generation,
                [requestId, transferred, total](SftpSession& receiver) {
                    emit receiver.authorizedFileProgress(
                        requestId, transferred, total);
                });
        },
        [control, generation, requestId] {
            postNotification(control, generation,
                [requestId](SftpSession& receiver) {
                    emit receiver.authorizedFilePublicationReady(requestId);
                });
        });
    // Results retain original publication facts even after disconnect.
    postFileUploadResult(control, result);
    if (command.fileUpload.control->ioInterrupted.load(std::memory_order_acquire)) {
        postError(control, generation,
            tr("SFTP connection interrupted during transfer; reconnect to continue."));
        return true;
    }
    return false;
}

void SftpSession::executeDownloadFileCommand(
    sftp_session_struct* sftp, ssh_session_struct* session,
    const std::shared_ptr<WorkerControl>& control, quint64 generation,
    const Command& command)
{
    quint64 transferred = 0;
    quint64 lastReported = 0;
    QString error;
    const auto reportProgress =
        [control, generation, path = command.source](
            quint64 current, quint64 totalBytes) {
            postNotification(control, generation,
                [path, current, totalBytes](SftpSession& receiver) {
                    emit receiver.transferProgress(path, current, totalBytes);
                });
        };
    if (!downloadRegularFile(sftp, session, command.source, command.target,
                             control->running, transferred, std::nullopt,
                             lastReported, reportProgress, error)) {
        if (!error.isEmpty() && control->running.load(std::memory_order_acquire))
            postError(control, generation, error);
        return;
    }
    postNotification(control, generation,
        [path = command.source](SftpSession& receiver) {
            emit receiver.operationFinished(QStringLiteral("download"), path);
        });
}

void SftpSession::executeDownloadDirectoryCommand(
    sftp_session_struct* sftp, ssh_session_struct* session,
    const std::shared_ptr<WorkerControl>& control, quint64 generation,
    const Command& command)
{
    QVector<RemoteDownloadEntry> entries;
    quint64 total = 0;
    QString error;
    bool succeeded = collectRemoteDirectory(
        sftp, session, command.source, entries, total, control->running, error);
    if (succeeded && !QDir().mkpath(command.target)) {
        error = tr("Cannot create local directory %1").arg(command.target);
        succeeded = false;
    }

    quint64 transferred = 0;
    quint64 lastReported = 0;
    const auto reportProgress =
        [control, generation, path = command.source](
            quint64 current, quint64 totalBytes) {
            postNotification(control, generation,
                [path, current, totalBytes](SftpSession& receiver) {
                    emit receiver.transferProgress(path, current, totalBytes);
                });
        };
    const QDir localRoot(command.target);
    for (const RemoteDownloadEntry& entry : entries) {
        if (!succeeded || !control->running.load(std::memory_order_acquire))
            break;
        const auto checkedPath =
            sftpDownloadChildPath(localRoot.absolutePath(), entry.relativePath);
        if (!checkedPath) {
            error = tr("Unsafe remote entry name in %1").arg(command.source);
            succeeded = false;
            break;
        }
        const QString localPath = *checkedPath;
        if (entry.directory) {
            if (!QDir().mkpath(localPath)) {
                error = tr("Cannot create local directory %1").arg(localPath);
                succeeded = false;
            }
            continue;
        }
        if (!QDir().mkpath(QFileInfo(localPath).absolutePath())) {
            error = tr("Cannot create local directory %1")
                        .arg(QFileInfo(localPath).absolutePath());
            succeeded = false;
            break;
        }
        succeeded = downloadRegularFile(
            sftp, session, entry.remotePath, localPath, control->running,
            transferred, total, lastReported, reportProgress, error);
    }
    if (!succeeded) {
        if (control->running.load(std::memory_order_acquire))
            postError(control, generation, error);
        return;
    }
    if (control->running.load(std::memory_order_acquire)) {
        postNotification(control, generation,
            [path = command.source](SftpSession& receiver) {
                emit receiver.operationFinished(QStringLiteral("download"), path);
            });
    }
}

void SftpSession::executeDeleteRemoteDirectoryCommand(
    sftp_session_struct* sftp, ssh_session_struct* session,
    const std::shared_ptr<WorkerControl>& control, quint64 generation,
    const Command& command)
{
    QString error;
    const auto reportProgress =
        [control, generation, path = command.source](
            quint64 done, quint64 total, bool removing) {
            postNotification(control, generation,
                [path, done, total, removing](SftpSession& receiver) {
                    emit receiver.directoryRemovalProgress(
                        path, done, total, removing);
                });
        };
    if (!removeRemoteDirectoryRecursively(
            sftp, session, command.source, control->running, error,
            reportProgress)) {
        if (control->running.load(std::memory_order_acquire))
            postError(control, generation, error);
        return;
    }
    postNotification(control, generation,
        [path = command.source](SftpSession& receiver) {
            emit receiver.operationFinished(QStringLiteral("remove"), path);
        });
}

void SftpSession::executeCreateRemoteFileCommand(
    sftp_session_struct* sftp, ssh_session_struct* session,
    const std::shared_ptr<WorkerControl>& control, quint64 generation,
    const Command& command)
{
    const QByteArray source = command.source.toUtf8();
    // O_EXCL 防止误覆盖远端同名文件，新建文件默认使用常见的 0644 权限。
    SftpFilePtr remoteFile{
        sftp_open(sftp, source.constData(), O_WRONLY | O_CREAT | O_EXCL, 0644),
        &sftp_close};
    if (!remoteFile) {
        postError(control, generation, sftpError(sftp, session,
            tr("Cannot create remote file %1").arg(command.source)));
        return;
    }
    if (sftp_close(remoteFile.release()) != SSH_OK) {
        postError(control, generation, sftpError(sftp, session,
            tr("Failed to finalize remote file %1").arg(command.source)));
        return;
    }
    postNotification(control, generation,
        [path = command.source](SftpSession& receiver) {
            emit receiver.operationFinished(
                QStringLiteral("create-file"), path);
        });
}

void SftpSession::executeSimpleRemoteCommand(
    sftp_session_struct* sftp, ssh_session_struct* session,
    const std::shared_ptr<WorkerControl>& control, quint64 generation,
    const Command& command)
{
    const QByteArray source = command.source.toUtf8();
    bool succeeded = false;
    QString operation;
    switch (command.type) {
    case CommandType::MakeRemoteDirectory:
        operation = QStringLiteral("mkdir");
        succeeded = sftp_mkdir(sftp, source.constData(), 0755) == SSH_OK;
        break;
    case CommandType::ChangePermissions:
        operation = QStringLiteral("chmod");
        succeeded = sftp_chmod(sftp, source.constData(),
                               command.permissions) == SSH_OK;
        break;
    case CommandType::RemoveFile:
        operation = QStringLiteral("remove");
        succeeded = sftp_unlink(sftp, source.constData()) == SSH_OK;
        break;
    case CommandType::Rename: {
        operation = QStringLiteral("rename");
        const QByteArray target = command.target.toUtf8();
        succeeded = sftp_rename(sftp, source.constData(),
                                target.constData()) == SSH_OK;
        break;
    }
    default:
        return;
    }

    if (!succeeded) {
        postError(control, generation, sftpError(sftp, session,
            tr("Remote operation failed for %1").arg(command.source)));
        return;
    }
    postNotification(control, generation,
        [operation, path = command.source](SftpSession& receiver) {
            emit receiver.operationFinished(operation, path);
        });
}

bool SftpSession::authorizedUploadOwners(const QVector<quint32>& owners)
{
    return trustedRemoteOwners(owners);
}

SftpSession::AuthorizedPublication SftpSession::authorizedUploadPublication(
    bool overwrite, const sftp_attributes_struct* target, int lookupStatus,
    quint32 scopeOwner, bool hardlinkSupported, bool renameSupported, QString& error)
{
    if (overwrite && target) {
        if (!authorizedDownloadSource(target, scopeOwner)) {
            error = QStringLiteral("TRANSFER_UNSAFE_REMOTE_TARGET");
            return AuthorizedPublication::Rejected;
        }
        if (!renameSupported) {
            error = QStringLiteral("TRANSFER_REPLACE_UNSUPPORTED");
            return AuthorizedPublication::Rejected;
        }
        return AuthorizedPublication::ReplaceExisting;
    }
    if (overwrite && lookupStatus != SSH_FX_NO_SUCH_FILE) {
        error = QStringLiteral("TRANSFER_REMOTE_TARGET_UNAVAILABLE");
        return AuthorizedPublication::Rejected;
    }
    if (!hardlinkSupported) {
        error = QStringLiteral("TRANSFER_NO_REPLACE_UNSUPPORTED");
        return AuthorizedPublication::Rejected;
    }
    return AuthorizedPublication::CreateNew;
}

void SftpSession::finalizeAuthorizedUpload(
    const std::shared_ptr<SftpFileUploadControl>& control,
    const std::function<void()>& ready,
    const std::function<bool()>& guard,
    const std::function<UploadPublicationOutcome()>& publish,
    const std::function<QString()>& cleanup, SftpFileUploadResult& result,
    bool consumesTemporary)
{
    using State = SftpFileUploadControl::State;
    auto expected = State::Active;
    if (!control || !control->state.compare_exchange_strong(
            expected, State::AwaitingPublication, std::memory_order_acq_rel)) {
        result.errorCode = QStringLiteral("TRANSFER_CANCELLED");
        result.temporary = cleanup();
        return;
    }
    ready();
    const auto publicationDeadline = std::chrono::steady_clock::now()
        + NovaTerm::Mcp::Budget::FileUploadPublicationTimeout;
    control->waitUntil(publicationDeadline, [&] {
        return control->state.load(std::memory_order_acquire) != State::AwaitingPublication;
    });
    if (!guard()) {
        control->cancel();
        result.errorCode = QStringLiteral("TRANSFER_PATH_CHANGED");
    }
    expected = State::Approved;
    if (!control->state.compare_exchange_strong(expected, State::Publishing,
                                               std::memory_order_acq_rel)) {
        control->cancel();
        if (result.errorCode.isEmpty())
            result.errorCode = QStringLiteral("TRANSFER_CANCELLED");
        result.temporary = cleanup();
        return;
    }
    const UploadPublicationOutcome outcome = publish();
    if (outcome == UploadPublicationOutcome::Acknowledged) {
        result.published = true;
        result.publication = QStringLiteral("published");
    } else if (outcome == UploadPublicationOutcome::Refused) {
        result.errorCode = QStringLiteral("TRANSFER_PUBLICATION_REFUSED");
    } else {
        result.publication = QStringLiteral("unknown");
        result.errorCode = QStringLiteral("TRANSFER_PUBLICATION_UNKNOWN");
    }
    // 已确认的 rename 会消费受控临时文件名，此后不得再检查或 unlink 该名称：
    // 另一条目可能已占用同名路径。
    result.temporary = outcome == UploadPublicationOutcome::Acknowledged && consumesTemporary
        ? QStringLiteral("removed") : cleanup();
}

bool SftpSession::uploadAuthorizedFile(const SftpFileUploadRequest& request)
{
    if ((request.direction != SftpFileTransferDirection::Upload
            && request.direction != SftpFileTransferDirection::Download)
        || !request.requestId || !request.control || request.localRoot.isEmpty()
        || request.localRelativePath.isEmpty() || request.remoteRoot.isEmpty()
        || request.remoteName.isEmpty() || request.remoteName == QStringLiteral(".")
        || request.remoteName == QStringLiteral("..")
        || request.remoteName.contains(QLatin1Char('/'))
        || request.remoteName.contains(QLatin1Char('\\'))
        || request.remoteName.contains(QChar::Null)
        || request.remoteRoot.contains(QChar::Null)
        || !request.remoteRoot.startsWith(QLatin1Char('/'))
        || request.remoteRoot != QDir::cleanPath(request.remoteRoot)
        || request.remoteRoot.size() > 4096 || request.remoteName.size() > 255
        || request.control->state.load() != SftpFileUploadControl::State::Active)
        return false;
    QMutexLocker lock(&_control->queueMutex);
    if (!_control->running.load(std::memory_order_acquire)
        || !_control->connected.load(std::memory_order_acquire)
        || _control->commandActive || !_control->commands.isEmpty())
        return false;
    Command command;
    command.type = CommandType::UploadAuthorizedFile;
    command.fileUpload = request;
    _control->commands.enqueue(std::move(command));
    _control->queueReady.wakeOne();
    return true;
}

SftpFileUploadResult SftpSession::uploadAuthorizedFileWorker(
    sftp_session sftp, ssh_session session, const SftpFileUploadRequest& request,
    const std::function<bool()>& stopped,
    const std::function<void(quint64, quint64)>& progress,
    const std::function<void()>& ready)
{
    TransferIoWatch watch(session, request.control, stopped);
    if (!watch.valid()) {
        SftpFileUploadResult result; result.requestId = request.requestId;
        result.errorCode = QStringLiteral("TRANSFER_SFTP_WATCH_UNAVAILABLE"); return result;
    }
    auto result = uploadAuthorizedFileWorkerImpl(sftp, session, request, stopped,
        [&](quint64 bytes, quint64 total) { watch.progress(bytes); progress(bytes, total); }, ready);
    const auto reason = watch.finish();
    // Once the remote connection is interrupted its temporary path cannot be
    // independently inspected; a previous observation cannot prove retention.
    if (reason != TransferIoWatch::Reason::None && result.temporary == QStringLiteral("retained"))
        result.temporary = QStringLiteral("unknown");
    return interruptedResult(std::move(result), reason);
}

SftpFileUploadResult SftpSession::uploadAuthorizedFileWorkerImpl(
    sftp_session sftp, ssh_session session, const SftpFileUploadRequest& request,
    const std::function<bool()>& stopped,
    const std::function<void(quint64, quint64)>& progress,
    const std::function<void()>& ready)
{
    using namespace NovaTerm::Mcp::Files;
    namespace Budget = NovaTerm::Mcp::Budget;
    using State = SftpFileUploadControl::State;
    SftpFileUploadResult result;
    result.requestId = request.requestId;
    QElapsedTimer elapsed;
    elapsed.start();
    qint64 lastProgress = 0;
    // Vendored libssh 0.12.2 honors this for channel reads and window waits.
    // Total/no-progress budgets are checked between synchronous calls; a peer
    // trickling a partial SFTP packet can extend one call past these budgets.
    long dataTimeout = long(std::chrono::duration_cast<std::chrono::seconds>(Budget::FileUploadStallTimeout).count());
    ssh_options_set(session, SSH_OPTIONS_TIMEOUT, &dataTimeout);
    const auto restoreTimeout = qScopeGuard([session] {
        long timeout = ConnectTimeoutSeconds;
        ssh_options_set(session, SSH_OPTIONS_TIMEOUT, &timeout);
    });
    const auto cancelled = [&] {
        if (stopped() || !request.control
            || request.control->state.load(std::memory_order_acquire) == State::Cancelled) {
            result.errorCode = QStringLiteral("TRANSFER_CANCELLED");
            return true;
        }
        if (elapsed.elapsed() >= Budget::FileUploadTimeout.count()
            || elapsed.elapsed() - lastProgress >= Budget::FileUploadStallTimeout.count()) {
            result.errorCode = QStringLiteral("TRANSFER_TIMEOUT");
            request.control->cancel();
            return true;
        }
        return false;
    };
    if (cancelled()) return result;
    // Keep the default no-replace path independent of target lookup.
    const bool hardlinkSupported = sftp_extension_supported(sftp, "hardlink@openssh.com", "1");
    if (!request.overwrite && !hardlinkSupported) {
        result.errorCode = QStringLiteral("TRANSFER_NO_REPLACE_UNSUPPORTED");
        return result;
    }
    QVector<RemoteDirectoryIdentity> original;
    const auto rootGuard = [&](bool establish) {
        // Cleanup still validates its owned temporary after cancellation. The
        // cancel flag stops transfer/publication, not this bounded path check.
        return authorizedRemoteRoot(sftp, request.remoteRoot, original, establish,
            [&] { return elapsed.elapsed() < Budget::FileUploadTimeout.count(); });
    };
    if (!rootGuard(true) || cancelled()) {
        if (result.errorCode.isEmpty()) result.errorCode = QStringLiteral("TRANSFER_UNSAFE_REMOTE_ROOT");
        return result;
    }
    const QByteArray target = remotePathJoin(request.remoteRoot, request.remoteName).toUtf8();
    SftpAttributesPtr originalTarget{nullptr, &sftp_attributes_free};
    int lookupStatus = -1;
    if (request.overwrite) {
        // libssh may leave an earlier status intact after a transport failure.
        sftp->errnum = -1;
        originalTarget.reset(sftp_lstat(sftp, target.constData()));
        lookupStatus = sftp_get_error(sftp);
        if (cancelled()) return result;
    }
    const auto publication = authorizedUploadPublication(request.overwrite, originalTarget.get(),
        lookupStatus, original.constLast().uid, hardlinkSupported,
        request.overwrite && sftp_extension_supported(sftp, "posix-rename@openssh.com", "1"),
        result.errorCode);
    if (publication == AuthorizedPublication::Rejected) return result;
    const bool replaceExisting = publication == AuthorizedPublication::ReplaceExisting;
    const auto targetGuard = [&] {
        if (!replaceExisting) return true; // Hardlink will reject a competing create.
        SftpAttributesPtr current{sftp_lstat(sftp, target.constData()), &sftp_attributes_free};
        return authorizedDownloadSource(current.get(), original.constLast().uid, originalTarget.get());
    };
    auto opened = LocalFileReader::open(request.localRoot, request.localRelativePath);
    if (const auto* error = std::get_if<FileIoError>(&opened)) {
        result.errorCode = localFileTransferErrorCode(*error);
        return result;
    }
    auto local = std::move(std::get<std::unique_ptr<LocalFileReader>>(opened));
    const auto totalBytes = local->size();
    result.totalBytes = totalBytes;
    if (totalBytes > Budget::MaxLocalTransferFileBytes) {
        result.errorCode = QStringLiteral("TRANSFER_SIZE_LIMIT");
        return result;
    }
    if (cancelled() || !rootGuard(false)) {
        if (result.errorCode.isEmpty()) result.errorCode = QStringLiteral("TRANSFER_PATH_CHANGED");
        return result;
    }
    const QByteArray temporary = remotePathJoin(request.remoteRoot,
        QStringLiteral(".novaterm-upload-") + QUuid::createUuid().toString(QUuid::WithoutBraces)).toUtf8();
    SftpFilePtr remote{sftp_open(sftp, temporary.constData(), O_WRONLY | O_CREAT | O_EXCL, 0600), &sftp_close};
    if (!remote) {
        // The server could have created it before an open acknowledgement was lost.
        result.temporary = QStringLiteral("unknown");
        result.errorCode = QStringLiteral("TRANSFER_REMOTE_OPEN_FAILED");
        return result;
    }
    result.temporary = QStringLiteral("retained");
    SftpAttributesPtr initial{sftp_fstat(remote.get()), &sftp_attributes_free};
    const auto tempGuard = [&] {
        if (!initial || initial->type != SSH_FILEXFER_TYPE_REGULAR
            || (initial->permissions & 0777) != 0600 || !rootGuard(false)) return false;
        SftpAttributesPtr current{sftp_lstat(sftp, temporary.constData()), &sftp_attributes_free};
        const auto required = SSH_FILEXFER_ATTR_UIDGID | SSH_FILEXFER_ATTR_PERMISSIONS | SSH_FILEXFER_ATTR_SIZE;
        return current && (current->flags & required) == required
            && current->type == SSH_FILEXFER_TYPE_REGULAR
            && current->uid == initial->uid && current->gid == initial->gid
            && current->permissions == initial->permissions
            && current->size == result.transferredBytes;
    };
    const auto cleanup = [&] {
        if (remote && sftp_close(remote.release()) != SSH_OK)
            return QStringLiteral("unknown");
        if (!tempGuard()) {
            // A lost rename acknowledgement can leave this path absent. That
            // cannot establish either publication or temporary retention.
            return replaceExisting ? QStringLiteral("unknown") : QStringLiteral("retained");
        }
        if (sftp_unlink(sftp, temporary.constData()) == SSH_OK)
            return QStringLiteral("removed");
        return QStringLiteral("unknown");
    };
    const auto fail = [&](const QString& error) {
        if (result.errorCode.isEmpty()) result.errorCode = error;
        result.temporary = cleanup();
        return result;
    };
    const auto requiredTemporary = SSH_FILEXFER_ATTR_UIDGID
        | SSH_FILEXFER_ATTR_PERMISSIONS | SSH_FILEXFER_ATTR_SIZE;
    if (!initial || (initial->flags & requiredTemporary) != requiredTemporary
        || initial->type != SSH_FILEXFER_TYPE_REGULAR
        || (initial->permissions & 0777) != 0600 || initial->size != 0)
        return fail(QStringLiteral("TRANSFER_UNSAFE_TEMPORARY"));
    progress(0, totalBytes);
    while (result.transferredBytes < totalBytes) {
        if (cancelled()) return fail(result.errorCode);
        if (!rootGuard(false)) return fail(QStringLiteral("TRANSFER_PATH_CHANGED"));
        auto read = local->read(Budget::LocalTransferChunkBytes);
        if (const auto* error = std::get_if<FileIoError>(&read))
            return fail(localFileTransferErrorCode(*error));
        const QByteArray& bytes = std::get<QByteArray>(read);
        if (bytes.isEmpty() || quint64(bytes.size()) > totalBytes - result.transferredBytes)
            return fail(QStringLiteral("TRANSFER_LOCAL_SIZE_CHANGED"));
        qsizetype offset = 0;
        while (offset < bytes.size()) {
            if (cancelled()) return fail(result.errorCode);
            const auto written = sftp_write(remote.get(), bytes.constData() + offset,
                                             size_t(bytes.size() - offset));
            if (written <= 0) return fail(QStringLiteral("TRANSFER_REMOTE_WRITE_FAILED"));
            offset += qsizetype(written);
            result.transferredBytes += quint64(written);
            lastProgress = elapsed.elapsed();
            progress(result.transferredBytes, totalBytes);
        }
    }
    // EOF 也复核固定源句柄，不能仅按初始长度返回空数据。
    auto eof = local->read(1);
    if (const auto* error = std::get_if<FileIoError>(&eof))
        return fail(localFileTransferErrorCode(*error));
    if (!std::get<QByteArray>(eof).isEmpty())
        return fail(QStringLiteral("TRANSFER_LOCAL_SIZE_CHANGED"));
    if (sftp_close(remote.release()) != SSH_OK)
        return fail(QStringLiteral("TRANSFER_REMOTE_CLOSE_FAILED"));
    if (cancelled()) return fail(result.errorCode);
    finalizeAuthorizedUpload(request.control, ready,
        [&] {
            if (cancelled() || !tempGuard() || !targetGuard() || cancelled()) return false;
            return std::holds_alternative<std::monostate>(local->verifyUnchanged());
        },
        [&] {
            // Status values not produced by packet/transport errors are definite
            // refusals. Ambiguous generic failures remain unknown conservatively.
            sftp->errnum = -1;
            // The selected mode is frozen at admission. No unlink/fallback and
            // no late upgrade from absent to replacement. SFTPv3 attributes are
            // not inode identity/CAS; the trusted directory writer boundary applies.
            const int code = replaceExisting
                ? sftp_rename(sftp, temporary.constData(), target.constData())
                : sftp_hardlink(sftp, temporary.constData(), target.constData());
            if (code == SSH_OK)
                return UploadPublicationOutcome::Acknowledged;
            const int status = sftp_get_error(sftp);
            const bool refusal = status == SSH_FX_NO_SUCH_FILE
                || status == SSH_FX_PERMISSION_DENIED || status == SSH_FX_OP_UNSUPPORTED
                || status == SSH_FX_FILE_ALREADY_EXISTS || status == SSH_FX_WRITE_PROTECT
                || status == SSH_FX_NO_SUCH_PATH;
            return refusal ? UploadPublicationOutcome::Refused
                           : UploadPublicationOutcome::Unknown;
        }, cleanup, result, replaceExisting);
    return result;
}

bool SftpSession::authorizedDownloadSource(const sftp_attributes_struct* attributes,
    quint32 scopeOwner, const sftp_attributes_struct* original)
{
    const auto required = SSH_FILEXFER_ATTR_SIZE | SSH_FILEXFER_ATTR_UIDGID
        | SSH_FILEXFER_ATTR_PERMISSIONS | SSH_FILEXFER_ATTR_ACMODTIME;
    if (!attributes || attributes->type != SSH_FILEXFER_TYPE_REGULAR
        || (attributes->flags & required) != required || (attributes->permissions & 0022)
        || (attributes->uid != 0 && attributes->uid != scopeOwner)) return false;
    return !original || (authorizedDownloadSource(original, scopeOwner)
        && attributes->uid == original->uid && attributes->gid == original->gid
        && attributes->permissions == original->permissions && attributes->size == original->size
        && attributes->mtime == original->mtime);
}

SftpFileUploadResult SftpSession::copyAuthorizedDownload(
    const SftpFileUploadRequest& request, quint64 totalBytes,
    const std::function<qint64(char*, qsizetype)>& read,
    const std::function<bool()>& close,
    const std::function<bool()>& guard, const std::function<bool()>& stopped,
    const std::function<void(quint64, quint64)>& progress,
    const std::function<void()>& ready)
{
    using namespace NovaTerm::Mcp::Files;
    namespace Budget = NovaTerm::Mcp::Budget;
    using State = SftpFileUploadControl::State;
    SftpFileUploadResult result; result.requestId = request.requestId;
    bool closed = false;
    const auto closeSource = [&] {
        if (closed) return true;
        closed = true;
        return close && close();
    };
    const auto sourceCleanup = qScopeGuard([&] { if (!closed) closeSource(); });
    if (!request.control || !read || !close || !guard || !stopped || !progress || !ready) {
        result.errorCode = QStringLiteral("TRANSFER_INVALID_REQUEST"); return result;
    }
    if (totalBytes > Budget::MaxLocalTransferFileBytes) {
        result.errorCode = QStringLiteral("TRANSFER_SIZE_LIMIT"); return result;
    }
    result.totalBytes = totalBytes;
    QElapsedTimer elapsed; elapsed.start();
    qint64 lastProgress = 0;
    QString blockedCode;
    const auto cancelled = [&] {
        if (stopped() || request.control->state.load(std::memory_order_acquire) == State::Cancelled) {
            blockedCode = QStringLiteral("TRANSFER_CANCELLED"); return true;
        }
        if (elapsed.elapsed() >= Budget::FileUploadTimeout.count()
            || elapsed.elapsed() - lastProgress >= Budget::FileUploadStallTimeout.count()) {
            blockedCode = QStringLiteral("TRANSFER_TIMEOUT"); request.control->cancel(); return true;
        }
        return false;
    };
    const auto allowed = [&] {
        if (cancelled()) return false;
        const bool valid = guard();
        if (cancelled()) return false;
        if (!valid) blockedCode = QStringLiteral("TRANSFER_PATH_CHANGED");
        return valid;
    };
    if (!allowed()) { result.errorCode = blockedCode; return result; }
    auto opened = LocalFileWriter::create(request.localRoot, request.localRelativePath, totalBytes,
        request.overwrite);
    if (const auto* error = std::get_if<FileIoError>(&opened)) {
        result.errorCode = localFileTransferErrorCode(*error);
        return result;
    }
    auto local = std::move(std::get<std::unique_ptr<LocalFileWriter>>(opened));
    result.temporary = QStringLiteral("retained");
    const auto cleanup = [&] {
        if (!local->cancel()) return QStringLiteral("retained");
        return result.published ? QStringLiteral("none") : QStringLiteral("removed");
    };
    const auto fail = [&](const QString& code) {
        result.errorCode = code;
        closeSource();
        result.temporary = cleanup();
        return result;
    };
    if (!allowed()) return fail(blockedCode);
    progress(0, totalBytes);
    QByteArray bytes;
    bytes.reserve(Budget::LocalTransferChunkBytes);
    while (result.transferredBytes < totalBytes) {
        if (!allowed()) return fail(blockedCode);
        const auto count = qsizetype(std::min<quint64>(Budget::LocalTransferChunkBytes,
            totalBytes - result.transferredBytes));
        bytes.resize(count);
        const auto received = read(bytes.data(), count);
        if (!allowed()) return fail(blockedCode);
        if (received < 0 || received > count) return fail(QStringLiteral("TRANSFER_REMOTE_READ_FAILED"));
        if (!received) return fail(QStringLiteral("TRANSFER_REMOTE_SIZE_CHANGED"));
        bytes.resize(qsizetype(received));
        auto appended = local->append(bytes);
        if (const auto* error = std::get_if<FileIoError>(&appended))
            return fail(localFileTransferErrorCode(*error));
        result.transferredBytes += quint64(received);
        lastProgress = elapsed.elapsed();
        if (cancelled()) return fail(blockedCode);
        progress(result.transferredBytes, totalBytes);
    }
    if (!allowed()) return fail(blockedCode);
    char extra = 0;
    const auto eof = read(&extra, 1);
    if (!allowed()) return fail(blockedCode);
    if (eof < 0 || eof > 1) return fail(QStringLiteral("TRANSFER_REMOTE_READ_FAILED"));
    if (eof) return fail(QStringLiteral("TRANSFER_REMOTE_SIZE_CHANGED"));
    if (!closeSource()) return fail(QStringLiteral("TRANSFER_REMOTE_CLOSE_FAILED"));
    if (!allowed()) return fail(blockedCode);
    QString publicationError;
    finalizeAuthorizedUpload(request.control, ready, allowed,
        [&] {
            auto published = local->publish();
            if (const auto* error = std::get_if<FileIoError>(&published)) {
                publicationError = localFileTransferErrorCode(*error);
                return UploadPublicationOutcome::Refused;
            }
            return UploadPublicationOutcome::Acknowledged;
        }, cleanup, result);
    if (!result.published) {
        if (!blockedCode.isEmpty()) result.errorCode = blockedCode;
        else if (!publicationError.isEmpty()) result.errorCode = publicationError;
    }
    return result;
}

SftpFileUploadResult SftpSession::downloadAuthorizedFileWorker(
    sftp_session sftp, ssh_session session, const SftpFileUploadRequest& request,
    const std::function<bool()>& stopped,
    const std::function<void(quint64, quint64)>& progress,
    const std::function<void()>& ready)
{
    TransferIoWatch watch(session, request.control, stopped);
    if (!watch.valid()) {
        SftpFileUploadResult result; result.requestId = request.requestId;
        result.errorCode = QStringLiteral("TRANSFER_SFTP_WATCH_UNAVAILABLE"); return result;
    }
    auto result = downloadAuthorizedFileWorkerImpl(sftp, session, request, stopped,
        [&](quint64 bytes, quint64 total) { watch.progress(bytes); progress(bytes, total); }, ready);
    return interruptedResult(std::move(result), watch.finish());
}

SftpFileUploadResult SftpSession::downloadAuthorizedFileWorkerImpl(
    sftp_session sftp, ssh_session session, const SftpFileUploadRequest& request,
    const std::function<bool()>& stopped,
    const std::function<void(quint64, quint64)>& progress,
    const std::function<void()>& ready)
{
    namespace Budget = NovaTerm::Mcp::Budget;
    using State = SftpFileUploadControl::State;
    SftpFileUploadResult result; result.requestId = request.requestId;
    QElapsedTimer elapsed; elapsed.start();
    qint64 lastProgress = 0;
    bool timedOut = false;
    long dataTimeout = long(std::chrono::duration_cast<std::chrono::seconds>(Budget::FileUploadStallTimeout).count());
    ssh_options_set(session, SSH_OPTIONS_TIMEOUT, &dataTimeout);
    const auto restoreTimeout = qScopeGuard([session] {
        long timeout = ConnectTimeoutSeconds;
        ssh_options_set(session, SSH_OPTIONS_TIMEOUT, &timeout);
    });
    const auto cancelled = [&] {
        if (stopped() || !request.control
            || request.control->state.load(std::memory_order_acquire) == State::Cancelled) {
            result.errorCode = QStringLiteral("TRANSFER_CANCELLED"); return true;
        }
        if (elapsed.elapsed() >= Budget::FileUploadTimeout.count()
            || elapsed.elapsed() - lastProgress >= Budget::FileUploadStallTimeout.count()) {
            timedOut = true; request.control->cancel();
            result.errorCode = QStringLiteral("TRANSFER_TIMEOUT"); return true;
        }
        return false;
    };
    if (cancelled()) return result;
    QVector<RemoteDirectoryIdentity> original;
    const auto rootGuard = [&](bool establish) {
        return authorizedRemoteRoot(sftp, request.remoteRoot, original, establish,
            [&] { return !cancelled(); });
    };
    if (!rootGuard(true) || cancelled()) {
        if (result.errorCode.isEmpty()) result.errorCode = QStringLiteral("TRANSFER_UNSAFE_REMOTE_ROOT");
        return result;
    }
    const auto target = remotePathJoin(request.remoteRoot, request.remoteName).toUtf8();
    SftpAttributesPtr initial{sftp_lstat(sftp, target.constData()), &sftp_attributes_free};
    if (cancelled()) return result;
    const auto owner = original.constLast().uid;
    if (!authorizedDownloadSource(initial.get(), owner)) {
        result.errorCode = QStringLiteral("TRANSFER_UNSAFE_REMOTE_SOURCE"); return result;
    }
    if (initial->size > Budget::MaxLocalTransferFileBytes) {
        result.errorCode = QStringLiteral("TRANSFER_SIZE_LIMIT"); return result;
    }
    result.totalBytes = initial->size;
    if (!rootGuard(false) || cancelled()) {
        if (result.errorCode.isEmpty()) result.errorCode = QStringLiteral("TRANSFER_PATH_CHANGED");
        return result;
    }
    SftpFilePtr remote{sftp_open(sftp, target.constData(), O_RDONLY, 0), &sftp_close};
    if (cancelled()) return result;
    if (!remote) { result.errorCode = QStringLiteral("TRANSFER_REMOTE_OPEN_FAILED"); return result; }
    const auto sourceGuard = [&] {
        if (!rootGuard(false)) return false;
        SftpAttributesPtr current{sftp_lstat(sftp, target.constData()), &sftp_attributes_free};
        if (cancelled() || !authorizedDownloadSource(current.get(), owner, initial.get())) return false;
        // Once close releases the handle, only the path and directory snapshots
        // remain available. Never fstat a released handle during publication.
        if (remote) {
            SftpAttributesPtr pinned{sftp_fstat(remote.get()), &sftp_attributes_free};
            if (cancelled() || !authorizedDownloadSource(pinned.get(), owner, initial.get())) return false;
        }
        return !cancelled();
    };
    auto copied = copyAuthorizedDownload(request, initial->size,
        [&](char* bytes, qsizetype count) -> qint64 { return sftp_read(remote.get(), bytes, size_t(count)); },
        [&] { return !remote || sftp_close(remote.release()) == SSH_OK; }, sourceGuard, cancelled,
        [&](quint64 transferred, quint64 total) {
            if (transferred) lastProgress = elapsed.elapsed();
            progress(transferred, total);
        }, ready);
    if (timedOut && !copied.published) copied.errorCode = QStringLiteral("TRANSFER_TIMEOUT");
    return copied;
}
