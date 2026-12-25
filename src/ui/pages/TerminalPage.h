/**
 * @file   TerminalPage.h
 * @brief  承载终端的中央工作区页面。
 *
 * 终端标签条集成在主窗口一体化 36px 顶部标题栏（TitleBarTabStrip）中；
 * 本页面内部使用 QStackedWidget 切换当前活动 TerminalView 与空工作区欢迎页，
 * 四周零边距铺满中央视口。
 */
#pragma once

#include "ui/terminal/TerminalView.h"
#include "session/SessionTypes.h"
#include <QHash>
#include <QPointer>
#include <QWidget>
#include <functional>

class ElaPushButton;
class ElaText;
class QStackedWidget;
class SerialFileTransferController;
class SshTransport;
class TitleBarTabStrip;

class TerminalPage : public QWidget
{
    Q_OBJECT
public:
    explicit TerminalPage(QWidget* parent = nullptr,
                          std::shared_ptr<NovaTerm::HistoryCompressionService> history = {});
    ~TerminalPage() override;

    /** @brief 绑定位于主窗口一体化标题栏内的标签条控件。 */
    void setTabStrip(TitleBarTabStrip* tabStrip);

    /** @brief 在当前终端中启动（或重启）本地终端。 */
    void openLocalTerminal();

    /** @brief 当前标签页的终端视图；无活动标签时返回 nullptr。 */
    TerminalView* currentTerminal() const;
    void showHistoryRecording();

    /** @brief 将键盘焦点还给当前活动终端渲染器。 */
    void restoreTerminalFocus();

    TerminalView* addTerminalTab(
        const QString& title = QString(),
        TerminalView::LocalShellType type = TerminalView::LocalShellType::Cmd,
        const QString& wslDistribution = {},
        const QString& workingDirectory = {}, SessionId historyId = {});
    TerminalView* addSerialTerminalTab(const SerialConfig& config, SessionId historyId = {});
    TerminalView* addSshTerminalTab(const SshConfig& config, SessionId historyId = {});
    TerminalView* addTelnetTerminalTab(const TelnetConfig& config, SessionId historyId = {});

    SessionId tabHistoryId(TerminalView* view) const;
    /** 解除标签与历史条目的关联，之后接入的传输不再绑定该条目。 */
    void clearTabHistory(TerminalView* view);

    /** 用新参数重建指定运行标签；确认编辑后由 MainWindow 调用。 */
    bool replaceTerminalTab(TerminalView* terminalView,
                            TerminalView::LocalShellType type,
                            const QString& wslDistribution,
                            const QString& label,
                            const QString& workingDirectory);
    bool replaceTerminalTab(TerminalView* terminalView,
                            const SerialConfig& config);
    bool replaceTerminalTab(TerminalView* terminalView,
                            const SshConfig& config);
    bool replaceTerminalTab(TerminalView* terminalView,
                            const TelnetConfig& config);

    /** @brief 关闭指定终端标签页。 */
    void closeTerminalTab(TerminalView* terminalView);
    /** @brief 关闭除 keepView 外的全部终端标签页。 */
    void closeOtherTerminalTabs(TerminalView* keepView);

    /** 将 SFTP 当前目录粘贴到已连接的当前 SSH 终端。 */
    void pastePathToCurrentSshTerminal(const QString& path);
    /** 将已连接的当前 SSH 终端切换到 SFTP 当前目录。 */
    void synchronizeCurrentSshTerminalPath(const QString& path);
    /** 请求用当前 SSH 终端目录切换 SFTP 面板路径。 */
    void requestCurrentSshTerminalPath();
    /** 为当前串口标签打开文件传输窗口；当前标签不是串口时忽略。 */
    void openSerialFileTransfer(NovaTerm::FileTransfer::Direction direction);

signals:
    void historyTransportAttached(ITransport* transport, SessionId id);
    void localSessionConnected(TerminalView::LocalShellType type);
    void serialSessionConnected(const SerialConfig& config);
    void sshSessionConnected(const SshConfig& config);
    void telnetSessionConnected(const TelnetConfig& config);
    /** 空工作区按钮请求打开新建会话对话框或直接新建本地终端。 */
    void newSessionRequested();
    void newLocalShellRequested();
    /** 当前标签或 SSH 连接状态变化，供远端工具面板更新可用性。 */
    void currentSessionContextChanged(const QString& label,
                                      bool connectedSshSession);
    /** 当前已连接 SSH 传输，专供 SFTP 面板建立辅助文件通道。 */
    void currentSftpContextChanged(const QString& label,
                                   SshTransport* transport);
    /**
     * 当前标签的串口文件传输上下文，在 currentSftpContextChanged 之后发出。
     * @param serialSession 当前标签是否串口会话（未连接也为 true）。
     * @param controller    可传输时的会话控制器，否则为 nullptr；由 Session 持有。
     */
    void currentSerialTransferContextChanged(bool serialSession, const QString& label,
                                             SerialFileTransferController* controller);
    /** 工作目录查询终态绑定请求时的 SSH 传输，不取决于当前标签。 */
    void sshTerminalPathResolved(SshTransport* source, const QString& path);
    void sshTerminalPathLookupFailed(SshTransport* source);
    /** 与历史条目“编辑”一致：请求用当前参数打开会话编辑对话框。 */
    void editSessionRequested(TerminalView* terminalView,
                              const RuntimeConfig& runtime,
                              const QByteArray& secret);

private:
    QHash<TerminalView*, QPointer<SshTransport>> _workingDirectoryRequests;
    struct SessionEditSnapshot
    {
        RuntimeConfig runtime;
        QByteArray secret;
        SessionId historyId;
    };

    QWidget* buildEmptyState();
    void retranslateUi();
    void emitCurrentSessionContext();
    void updateTerminalTabConnectionAction(TerminalView* terminalView);
    [[nodiscard]] TerminalView* currentConnectedSshTerminal() const;
    [[nodiscard]] QString uniqueTabTitle(const QString& baseTitle,
                                         const QWidget* excludedPage = nullptr) const;
    void attachTerminalTab(TerminalView* terminalView,
                           const QString& title,
                           TransportKind kind);
    void activateTerminal(TerminalView* terminalView);
    std::shared_ptr<NovaTerm::HistoryCompressionService> _historyRuntime;
    void setEditSnapshot(TerminalView* view, RuntimeConfig runtime, QByteArray secret = {});
    void registerTerminalView(TerminalView* terminalView, SessionId historyId);
    void setTerminalTabTitle(TerminalView* terminalView, const QString& title);
    void restartTerminalWhenClosed(TerminalView* terminalView,
                                   std::function<void()> restart);

    QStackedWidget* _stack{nullptr};
    QWidget* _emptyState{nullptr};
    ElaText* _emptyTitle{nullptr};
    ElaPushButton* _emptyNewButton{nullptr};
    ElaPushButton* _emptyLocalButton{nullptr};
    QPointer<TitleBarTabStrip> _tabStrip;
    QList<TerminalView*> _terminalViews;
    QHash<TerminalView*, SessionEditSnapshot> _sessionEditSnapshots;
    bool _shuttingDown{false};
};
