/**
 * @file SftpPanelController.h
 * @brief M4 SFTP 文件浏览与传输 QML 控制器（NTQ-401）。
 *
 * 按 SshTransport 指针保留独立的 SftpSession 与目录状态（对应原 SshPanelStack<SftpPanel>），
 * 切换标签不销毁后台连接与传输；同时为 MCP 提供受授权文件上传/下载入口。
 */
#pragma once

#include "session/SftpDirectoryListing.h"
#include "session/SftpFileUpload.h"

#include <QAbstractListModel>
#include <functional>
#include <QHash>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QUrl>
#include <QVector>

class SftpSession;
class SshTransport;

namespace NovaTerm::Ui {

class PromptService;

class SftpFileListModel : public QAbstractListModel
{
    Q_OBJECT
    Q_PROPERTY(int count READ rowCount NOTIFY countChanged)
    Q_PROPERTY(int sortColumn READ sortColumn NOTIFY sortChanged)
    Q_PROPERTY(bool sortAscending READ sortAscending NOTIFY sortChanged)

public:
    enum Roles
    {
        NameRole = Qt::UserRole + 1,
        RemotePathRole,
        SizeBytesRole,
        SizeTextRole,
        IsDirectoryRole,  ///< 实际目录，决定是否递归删除。
        CanEnterRole,     ///< 仅用于导航，包含指向目录的链接。
        IsSymbolicLinkRole,
        PermissionsRole,
        PermissionsOctalRole,
        ModifiedSecondsRole, ///< Unix 时间戳（秒），0 表示未提供。
    };

    explicit SftpFileListModel(QObject* parent = nullptr);

    int rowCount(const QModelIndex& parent = QModelIndex()) const override;
    QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
    QHash<int, QByteArray> roleNames() const override;

    void setEntries(QVector<SftpFileInfo> entries);
    void clear();
    [[nodiscard]] const QVector<SftpFileInfo>& entries() const noexcept { return _entries; }

    [[nodiscard]] int sortColumn() const noexcept { return _sortColumn; }
    [[nodiscard]] bool sortAscending() const noexcept { return _sortAscending; }
    Q_INVOKABLE void toggleSort(int column);
    /** @brief 返回指定行的条目元数据（name/remotePath/isDirectory/canEnter/permissions）。 */
    Q_INVOKABLE QVariantMap entryAt(int row) const;
    /** @brief 按远端路径查找当前行号，未找到返回 -1。 */
    Q_INVOKABLE int rowForPath(const QString& remotePath) const;

signals:
    void countChanged();
    void sortChanged();

private:
    void sortEntries();

    QVector<SftpFileInfo> _entries;
    int _sortColumn{0};
    bool _sortAscending{true};
};

class SftpPanelController : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool available READ available NOTIFY stateChanged)
    Q_PROPERTY(bool connected READ connected NOTIFY stateChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY stateChanged)
    Q_PROPERTY(QString sessionLabel READ sessionLabel NOTIFY stateChanged)
    Q_PROPERTY(QString currentPath READ currentPath NOTIFY stateChanged)
    Q_PROPERTY(QString statusMessage READ statusMessage NOTIFY stateChanged)
    Q_PROPERTY(QString hintText READ hintText NOTIFY stateChanged)
    Q_PROPERTY(bool transferActive READ transferActive NOTIFY transferChanged)
    Q_PROPERTY(bool showTransferBar READ showTransferBar NOTIFY transferChanged)
    Q_PROPERTY(double transferProgress READ transferProgress NOTIFY transferChanged)
    Q_PROPERTY(QString transferText READ transferText NOTIFY transferChanged)
    Q_PROPERTY(NovaTerm::Ui::SftpFileListModel* fileModel READ fileModel CONSTANT)

public:
    explicit SftpPanelController(PromptService* promptService = nullptr, QObject* parent = nullptr);
    ~SftpPanelController() override;

    /** @brief 切换当前活动标签对应的 SSH 上下文（nullptr 表示非 SSH 标签）。 */
    void setSessionContext(const QString& sessionLabel, SshTransport* transport);

    [[nodiscard]] bool available() const noexcept;
    [[nodiscard]] bool connected() const noexcept;
    [[nodiscard]] bool busy() const noexcept;
    [[nodiscard]] QString sessionLabel() const { return _activeLabel; }
    [[nodiscard]] QString currentPath() const;
    [[nodiscard]] QString statusMessage() const;
    [[nodiscard]] QString hintText() const;
    [[nodiscard]] bool transferActive() const noexcept;
    [[nodiscard]] bool showTransferBar() const noexcept { return _showTransferBar && transferActive(); }
    [[nodiscard]] double transferProgress() const noexcept;
    [[nodiscard]] QString transferText() const;
    [[nodiscard]] SftpFileListModel* fileModel() const noexcept { return _fileModel; }

    /** @brief MCP 文件传输桥接：确保该 SSH 连接拥有 SftpSession 并触发连接。 */
    [[nodiscard]] SftpSession* prepareFileTransferSession(SshTransport* transport, const QString& title);
    [[nodiscard]] SftpSession* fileTransferSession(SshTransport* transport) const;
    [[nodiscard]] bool uploadAuthorizedFile(SshTransport* transport, const SftpFileUploadRequest& request);

    Q_INVOKABLE void navigateTo(const QString& remotePath);
    Q_INVOKABLE void navigateUp();
    Q_INVOKABLE void refresh();
    Q_INVOKABLE void uploadLocalPaths(const QStringList& localPaths);
    Q_INVOKABLE void uploadLocalUrls(const QList<QUrl>& urls);
    Q_INVOKABLE void downloadRemoteEntry(const QString& remotePath,
                                         bool isDirectory,
                                         const QString& localDirPath);
    /** @brief 只下载当前目录中选定的条目，整批确认覆盖后逐项调度。 */
    Q_INVOKABLE void downloadEntries(const QStringList& paths, const QUrl& localDirUrl);
    Q_INVOKABLE void createDirectory(const QString& folderName);
    Q_INVOKABLE void createFile(const QString& fileName);
    Q_INVOKABLE void renameEntry(const QString& remotePath, const QString& newName);
    Q_INVOKABLE void changePermissions(const QString& remotePath, quint32 permissions);
    Q_INVOKABLE void removeEntry(const QString& remotePath, bool isDirectory);
    Q_INVOKABLE void copyPathToClipboard(const QString& remotePath) const;

    Q_INVOKABLE void requestPastePathToTerminal();
    Q_INVOKABLE void requestSyncTerminalToSftpPath();
    Q_INVOKABLE void requestSyncSftpFromTerminalPath();

    /** @brief 语言切换后刷新依赖 tr() 的状态与提示绑定。 */
    void retranslate() { emit stateChanged(); }

    /** @brief 由终端页回调：终端当前目录解析结果。 */
    void onTerminalPathResolved(SshTransport* transport, const QString& path);
    void onTerminalPathLookupFailed(SshTransport* transport);

signals:
    void actionTargetChanged();
    void stateChanged();
    void transferChanged();
    void fileTransferReadinessChanged(SshTransport* transport);
    void pastePathToTerminalRequested(const QString& path);
    void syncTerminalPathRequested(const QString& path);
    void syncSftpFromTerminalRequested();

private:
    struct TransferItem {
        QString localPath;
        QString remotePath;
        bool directory;
        bool download{false};
        bool overwrite{false};
    };

    struct Context
    {
        QPointer<SshTransport> transport;
        SftpSession* session{nullptr};
        QString label;
        QString currentPath{QStringLiteral("/")};
        QString statusMessage;
        QVector<SftpFileInfo> entries;
        quint64 generation{0};
        bool connected{false};
        bool busy{false};
        bool transferActive{false};
        double transferProgress{0.0};
        QString transferText;
        QVector<TransferItem> transfers;
        qsizetype transferIndex{0};
        QString batchError;

        bool canOperate() const { return connected && session && transfers.isEmpty(); }
    };

    void queueDownloads(Context* ctx, const QVector<SftpFileInfo>& entries, const QString& directory);
    void startBatch(Context* ctx, const QVector<TransferItem>& items);
    void startNextTransfer(Context* ctx);
    void invalidateActions();
    void confirmAction(const QString& title, const QString& message, const QString& accept,
                       std::function<void(Context*)> action);
    QString _promptOwner;
    Context* ensureContext(SshTransport* transport, const QString& label);
    Context* activeContext() const;
    void connectSftp(Context* ctx);
    void syncActiveModel();
    void removeContext(SshTransport* transport);
    static QString parentRemotePath(const QString& path);
    static QString joinRemotePath(const QString& dir, const QString& name);

    QPointer<PromptService> _prompts;
    SftpFileListModel* _fileModel{nullptr};
    QHash<SshTransport*, Context*> _contexts;
    QPointer<SshTransport> _activeTransport;
    QString _activeLabel;
    QTimer _progressDelayTimer;
    bool _showTransferBar{false};
};

} // namespace NovaTerm::Ui
