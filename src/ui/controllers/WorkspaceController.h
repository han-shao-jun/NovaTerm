/**
 * @file WorkspaceController.h
 * @brief 工作台多标签窗格模型与控制器（M3 NTQ-302 / M2 NTQ-205 集成）。
 *
 * 按 1 Tab : 1 TerminalPaneController 管理当前窗口内的终端窗格（非全局 SessionManager）。
 * 支持 LocalShell / SSH / Telnet / Serial 四类连接创建、历史会话重连、重名标签
 * `:2`/`:3` 去重（仅作用于显示标题）及外观热更新（不重建 Session）。
 */
#pragma once

#include "renderer/TerminalColorScheme.h"

#include <QAbstractListModel>
#include <QFont>
#include <QHash>
#include <QPointer>
#include <QSet>
#include <QString>
#include <QVariantMap>
#include <QVector>
#include <memory>

enum class TransportKind;
class ITransport;
class SerialFileTransferController;
class SessionDirectory;
class SshTransport;
struct RuntimeConfig;
struct SerialConfig;
struct SshConfig;
struct TelnetConfig;
class TerminalSession;

namespace NovaTerm {
class HistoryCompressionService;
}

namespace NovaTerm::Ui {

class PromptService;
class SessionHistoryModel;
class TerminalPaneController;

class WorkspaceController final : public QAbstractListModel
{
    Q_OBJECT
    Q_MOC_INCLUDE("ui/controllers/TerminalPaneController.h")
    Q_PROPERTY(int count READ rowCount NOTIFY countChanged)
    Q_PROPERTY(int activeIndex READ activeIndex NOTIFY activePaneChanged)
    Q_PROPERTY(QString activePaneId READ activePaneId NOTIFY activePaneChanged)
    Q_PROPERTY(NovaTerm::Ui::TerminalPaneController* activePane READ activePane NOTIFY activePaneChanged)

public:
    enum Roles
    {
        PaneIdRole = Qt::UserRole + 1,
        TitleRole,
        ConnectedRole,
        ConnectingRole,
        CanReconnectRole,
        SessionStateRole,
        LastErrorRole,
        PaneObjectRole,
        TransportKindRole,
        HasActivityRole,
    };

    explicit WorkspaceController(
        PromptService* promptService,
        SessionDirectory* directory = nullptr,
        std::shared_ptr<NovaTerm::HistoryCompressionService> history = {},
        SessionHistoryModel* historyModel = nullptr,
        QObject* parent = nullptr);
    ~WorkspaceController() override;

    int rowCount(const QModelIndex& parent = QModelIndex()) const override;
    QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
    QHash<int, QByteArray> roleNames() const override;

    [[nodiscard]] int activeIndex() const noexcept { return _activeIndex; }
    [[nodiscard]] QString activePaneId() const;
    [[nodiscard]] TerminalPaneController* activePane() const;
    /** @brief 最近一次新建/保存会话因参数校验失败而被拒绝的原因（成功时为空），供表单显示。 */
    Q_INVOKABLE QString lastCreateError() const { return _lastCreateError; }

    /**
     * @brief MCP 宽松权限偏好读取：按 transport 找到所属窗格及其历史会话记录。
     *
     * 仅当窗格由历史记录打开（或新建时写入历史）且该记录的连接参数未被编辑时返回记录值。
     */
    [[nodiscard]] bool relaxedPreference(ITransport* transport) const;
    /** @brief 将 MCP 宽松权限变化写回历史记录；保存失败时模型回滚并经 PromptService 提示。 */
    void setRelaxedPreference(ITransport* transport, bool enabled);

    void applyAppearance(const TerminalColorScheme& scheme, const QFont& font);
    /** @brief 将历史压缩开关应用到所有已打开及后续新建的终端窗格。 */
    void applyHistoryCompression(bool enabled);

    /** @brief 将 SFTP 路径粘贴或 cd 同步到当前已连接 SSH 终端。 */
    void pastePathToActiveSsh(const QString& path);
    void syncActiveSshPath(const QString& path);
    void requestActiveSshWorkingDirectory();

    /**
     * @brief 返回当前标签的非敏感编辑参数。
     *
     * 创建接口传入 replacePaneId 时替换原标签，并同步更新其关联的历史条目；默认本地终端条目
     * 由多个标签共用，改出或改回默认参数时按新会话登记。条目已被改写或删除时只替换标签并解除关联。
     */
    Q_INVOKABLE QVariantMap paneDataForEdit(const QString& paneId) const;

    Q_INVOKABLE QString createLocalShellTab(const QString& label = {},
                                            const QString& workingDir = {},
                                            bool saveHistory = true,
                                            int shellType = 0,
                                            const QString& wslDistribution = {},
                                            const QString& replacePaneId = {});

    /** @brief 补输仅接受凭据，连接参数来自发起请求时的历史记录。 */
    Q_INVOKABLE QString reconnectSavedSsh(const QString& sessionId, const QString& secret);

    /** @brief 替换标签时凭据留空且连接目标未变则沿用原凭据；clearSecret 为 true 时改为清除。 */
    Q_INVOKABLE QString createSshTab(const QString& host,
                                     int port,
                                     const QString& username,
                                     const QString& password,
                                     const QString& privateKeyPath,
                                     int keepAliveSeconds,
                                     const QString& label,
                                     bool saveHistory = true,
                                     const QString& authMethod = {},
                                     const QString& keyPassphrase = {},
                                     const QString& terminalType = {},
                                     const QString& replacePaneId = {},
                                     bool clearSecret = false);

    Q_INVOKABLE QString createTelnetTab(const QString& host,
                                        int port,
                                        int keepAliveSeconds,
                                        const QString& label,
                                        bool saveHistory = true,
                                        const QString& terminalType = {},
                                        bool naws = true,
                                        bool binaryMode = false,
                                        const QString& replacePaneId = {});

    Q_INVOKABLE QString createSerialTab(const QString& portName,
                                        int baudRate,
                                        int dataBits,
                                        int parity,
                                        int stopBits,
                                        int flowControl,
                                        bool lfImpliesCr,
                                        int reconnectSeconds,
                                        const QString& label,
                                        bool saveHistory = true,
                                        const QString& interactivePromptPattern = {},
                                        const QString& interactiveLineEnding = {},
                                        bool interactiveRemoteEcho = true,
                                        const QString& replacePaneId = {});

    Q_INVOKABLE bool updateSavedLocalShell(const QString& sessionId,
                                           const QString& label,
                                           const QString& workingDir,
                                           int shellType = 0,
                                           const QString& wslDistribution = {});
    /** @brief secret 留空且连接目标未变则保留已存凭据；clearSecret 为 true 时改为清除。 */
    Q_INVOKABLE bool updateSavedSsh(const QString& sessionId,
                                    const QString& host,
                                    int port,
                                    const QString& username,
                                    const QString& privateKeyPath,
                                    int keepAliveSeconds,
                                    const QString& label,
                                    const QString& authMethod,
                                    const QString& terminalType,
                                    const QString& secret = {},
                                    bool clearSecret = false);
    Q_INVOKABLE bool updateSavedTelnet(const QString& sessionId,
                                       const QString& host,
                                       int port,
                                       int keepAliveSeconds,
                                       const QString& label,
                                       const QString& terminalType,
                                       bool naws,
                                       bool binaryMode);
    Q_INVOKABLE bool updateSavedSerial(const QString& sessionId,
                                       const QString& portName,
                                       int baudRate,
                                       int dataBits,
                                       int parity,
                                       int stopBits,
                                       int flowControl,
                                       bool lfImpliesCr,
                                       int reconnectSeconds,
                                       const QString& label,
                                       const QString& interactivePromptPattern,
                                       const QString& interactiveLineEnding,
                                       bool interactiveRemoteEcho);

    /** @brief 从磁盘重新加载历史记录后按会话 ID 打开。 */
    Q_INVOKABLE QString openSavedSession(const QString& sessionId);
    /**
     * @brief 经 PromptService 危险确认后删除已保存会话（同时清除密钥环凭据）。
     *        确认回调内按 sessionId 重新定位；删除失败时提示用户。
     */
    Q_INVOKABLE void requestRemoveSavedSession(const QString& sessionId);
    /**
     * @brief 经 PromptService 单次危险确认后批量删除已保存会话（同时清除密钥环凭据）。
     *        确认回调内逐条按 sessionId 重新定位；部分失败时提示用户。
     */
    Q_INVOKABLE void requestRemoveSavedSessions(const QStringList& sessionIds);

    Q_INVOKABLE void movePane(int from, int to);
    Q_INVOKABLE void activateIndex(int index);
    Q_INVOKABLE void activatePane(const QString& paneId);
    Q_INVOKABLE void disconnectPane(const QString& paneId);
    /** @brief 按标签自身参数重连；已绑定历史时先重读偏好，条目已改变则不沿用其授权。 */
    Q_INVOKABLE void reconnectPane(const QString& paneId);
    Q_INVOKABLE void closePane(const QString& paneId);
    Q_INVOKABLE void closeOtherPanes(const QString& paneId);
    Q_INVOKABLE void closeIndex(int index);
    Q_INVOKABLE void closeAllPanes();

    [[nodiscard]] QString deduplicateDisplayTitle(const QString& baseTitle,
                                                  const TerminalPaneController* excluded = nullptr) const;

signals:
    void sshAuthenticationRequired(const QString& sessionId);
    void countChanged();
    void activePaneChanged();
    void sessionCreated(TerminalSession* session);
    void activeSshContextChanged(const QString& label, SshTransport* transport);
    void activeSerialContextChanged(bool isSerial, const QString& label,
                                    SerialFileTransferController* controller);
    void activeRecordingTargetChanged(TerminalSession* session,
                                      const QString& title,
                                      const QString& transportName);
    void sshWorkingDirectoryResolved(SshTransport* transport, const QString& path);
    void sshWorkingDirectoryFailed(SshTransport* transport);

private:
    /** @brief 窗格与历史记录的绑定；transport 快照用于识别记录被编辑为其他目标。 */
    struct HistoryBinding
    {
        QString sessionId;
        QVariantMap transport;
    };

    HistoryBinding _pendingSsh;
    QString startLocalShell(const RuntimeConfig& runtime, const QString& historyId,
                            const QString& replacePaneId = {});
    QString startSsh(SshConfig cfg, bool saveHistory, const QString& savedId = {},
                     const QString& replacePaneId = {}, bool clearSecret = false);
    QString startTelnet(const TelnetConfig& cfg, bool saveHistory, const QString& savedId = {},
                        const QString& replacePaneId = {});
    QString startSerial(const SerialConfig& cfg, bool saveHistory, const QString& savedId = {},
                        const QString& replacePaneId = {});
    /** @brief label 非空时锁定自定义标签；replacePaneId 非空时只允许同类型原位替换。 */
    TerminalPaneController* allocatePane(const QString& label, const QString& defaultTitle,
                                         const QString& replacePaneId, const RuntimeConfig& runtime,
                                         const QString& secret = {}, bool keepCredential = true);
    int indexOfPaneId(const QString& paneId) const;
    void notifyRowChanged(TerminalPaneController* pane);
    void emitActivePanelContexts();
    bool reloadHistoryForConnection(bool notify = true);
    void bindHistory(TerminalPaneController* pane, const QString& historySessionId);
    void markPaneActivity(TerminalPaneController* pane);
    void clearPaneActivity(TerminalPaneController* pane);
    [[nodiscard]] const HistoryBinding* historyBindingFor(ITransport* transport) const;

    QPointer<PromptService> _promptService;
    QPointer<SessionDirectory> _directory;
    std::shared_ptr<NovaTerm::HistoryCompressionService> _historyRuntime;
    QPointer<SessionHistoryModel> _historyModel;
    TerminalColorScheme _scheme{TerminalColorScheme::defaultDark()};
    QFont _font;
    bool _hasAppearance{false};
    bool _historyCompressionEnabled{false};

    QVector<TerminalPaneController*> _panes;
    QSet<const TerminalPaneController*> _activityPanes;
    int _activeIndex{-1};
    QString _lastCreateError;
    QHash<const TerminalPaneController*, HistoryBinding> _historyBindings;
};

} // namespace NovaTerm::Ui
