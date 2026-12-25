/**
 * @file SessionHistoryModel.h
 * @brief 快速连接侧栏的历史会话列表模型（M3 NTQ-302）。
 *
 * 复用既有 SessionStore 持久化 JSON 格式与 RuntimeConfigCodec 编解码，
 * 支持忽略大小写的名称/主机/端口搜索过滤，绝不写入明文密码（仅存 credentialRef）。
 *
 * 模型行即侧栏展示行：按协议分组的组头（isGroup=true）+ 展开组内的会话行，
 * 只保留这一套表示。标题/副标题/搜索键在载入或修改时缓存，过滤与折叠
 * 只重排行，不重新解码 RuntimeConfig。
 */
#pragma once

#include "session/SessionStore.h"
#include "session/SessionTypes.h"

#include <QAbstractListModel>
#include <QList>
#include <QSet>
#include <QString>
#include <QVariantMap>
#include <QVector>
#include <optional>

class CredentialStore;

namespace NovaTerm::Ui {

class SessionHistoryModel : public QAbstractListModel
{
    Q_OBJECT
    Q_PROPERTY(QString filterText READ filterText WRITE setFilterText NOTIFY filterTextChanged)
    Q_PROPERTY(int totalCount READ totalCount NOTIFY countChanged)
    Q_PROPERTY(bool loadFailed READ loadFailed NOTIFY loadFailedChanged)

public:
    enum Roles
    {
        SessionIdRole = Qt::UserRole + 1,
        TitleRole,
        SubtitleRole,
        ProtocolNameRole,
        TransportKindRole,
        CredentialRefRole,
        RelaxedPermissionsRole,
        IsGroupRole,      ///< 组头行为 true
        ExpandedRole,     ///< 组头是否展开（搜索时恒为展开）
        GroupCountRole,   ///< 组头下匹配的会话数
    };

    explicit SessionHistoryModel(const QString& storeFilePath = {}, QObject* parent = nullptr);
    ~SessionHistoryModel() override = default;

    int rowCount(const QModelIndex& parent = QModelIndex()) const override;
    QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
    QHash<int, QByteArray> roleNames() const override;

    [[nodiscard]] QString filterText() const { return _filterText; }
    void setFilterText(const QString& text);
    [[nodiscard]] int totalCount() const noexcept { return static_cast<int>(_allSessions.size()); }
    [[nodiscard]] bool loadFailed() const noexcept { return _loadFailed; }

    /** @brief 强制从磁盘重读；读取或解析失败时清空缓存并返回 false。 */
    Q_INVOKABLE bool reload();
    /** @brief 语言切换后刷新组头标题（会话行文本不含可翻译内容）。 */
    Q_INVOKABLE void retranslate();
    Q_INVOKABLE void toggleGroup(int transportKind);
    Q_INVOKABLE QVariantMap sessionDataForEdit(const QString& sessionId) const;
    // 由应用持有密钥存储，凭据字节不暴露给 QML 模型角色。
    void setCredentialStore(CredentialStore* store) { _credentials = store; }
    [[nodiscard]] QString sshSecret(const RuntimeConfig& runtime) const;
    QString recordSession(const RuntimeConfig& runtime,
                          const QString& credentialRef = {}, const QString& secret = {});
    bool updateSession(const QString& sessionId, const RuntimeConfig& runtime,
                       const QString& secret = {}, bool keepCredential = true);
    Q_INVOKABLE bool removeSession(const QString& sessionId);
    Q_INVOKABLE bool setRelaxedPermissions(const QString& sessionId, bool enabled);
    /** @brief 判断指定会话当前是否处于可见列表行（未因折叠或过滤隐藏）。 */
    Q_INVOKABLE bool containsVisibleSession(const QString& sessionId) const;
    /** @brief 按当前显示顺序返回所有可见会话 ID（不含组头）。 */
    Q_INVOKABLE QStringList visibleSessionIds() const;
    /** @brief 返回可见会话在扁平列表中的行号，不可见时返回 -1。 */
    Q_INVOKABLE int rowForSessionId(const QString& sessionId) const;
    /** @brief 返回指定扁平行元数据（isGroup/expanded/transportKind/sessionId）。 */
    Q_INVOKABLE QVariantMap rowAt(int row) const;

    [[nodiscard]] std::optional<SessionRestoreMetadata> findById(const QString& sessionId) const;
    /** @brief 是否为普通启动所用的默认本地终端参数；该条目由所有默认标签共用。 */
    [[nodiscard]] static bool isDefaultLocalShell(const QVariantMap& transport);
    /** @brief 连接目标与认证方式未变时才可沿用已保存的 SSH 凭据，避免把凭据用于其他目标。 */
    [[nodiscard]] static bool sameSshCredentialTarget(const SshConfig& before, const SshConfig& after);
    [[nodiscard]] static QString displayTitleFor(const SessionRestoreMetadata& meta);
    [[nodiscard]] static QString displaySubtitleFor(const SessionRestoreMetadata& meta);
    [[nodiscard]] static QString protocolNameFor(TransportKind kind);
    [[nodiscard]] static QString groupTitleFor(TransportKind kind);

signals:
    void filterTextChanged();
    void countChanged();
    void loadFailedChanged();

private:
    /** @brief 会话的缓存展示文本，载入或修改该会话时计算一次。 */
    struct DisplayCache
    {
        QString sessionId;
        QString title;
        QString subtitle;
        QString searchKey; ///< 小写的 title/subtitle/协议拼接，用于过滤
    };

    /** @brief 一行展示数据：组头（srcIndex = -1）或会话（srcIndex 指向 _allSessions）。 */
    struct Row
    {
        bool header{false};
        int kind{0};
        int srcIndex{-1};
        int memberCount{0};
        bool expanded{true};
    };

    static QString defaultStorePath();
    static QString runtimeKey(const RuntimeConfig& runtime);
    static DisplayCache makeDisplayCache(const SessionRestoreMetadata& meta);
    void rebuildCaches();
    /** @brief 按当前会话、过滤与折叠状态重建展示行。 */
    void rebuildRows();
    bool saveAll();

    CredentialStore* _credentials{nullptr};
    SessionStore _store;
    bool _loadFailed{false}; ///< 读取失败时禁止用空列表覆盖原历史。
    QString _filterText;
    QList<SessionRestoreMetadata> _allSessions;
    QList<DisplayCache> _display;
    QSet<int> _collapsedGroups;
    QVector<Row> _rows;
};

} // namespace NovaTerm::Ui
