/**
 * @file   TerminalPage.h
 * @brief  承载终端的导航页面。
 *
 * 中心直接是一个铺满的 TerminalTabWidget（不经过 ElaScrollPage 的滚动包装），
 * 用于管理多个终端标签页和标签上下文菜单，每个标签页内含一个 TerminalView；
 * 构造时自动启动第一个本地终端。
 */
#pragma once

#include "ui/terminal/TerminalView.h"
#include "session/SessionTypes.h"
#include <QHash>
#include <QPointer>
#include <QWidget>
#include <functional>

class SerialFileTransferController;
class SshTransport;
class TerminalTabWidget;

// 承载终端的导航页面。中心直接就是一个铺满的 TerminalTabWidget（不经过
// ElaScrollPage 的滚动包装），用于管理多个终端标签页，每个标签页内含
// 一个 TerminalView；构造时自动启动第一个本地终端。
class TerminalPage : public QWidget
{
    Q_OBJECT
public:
    explicit TerminalPage(QWidget* parent = nullptr, std::shared_ptr<NovaTerm::HistoryCompressionService> history = {});
    ~TerminalPage() override;

    /**
     * @brief 在内嵌的 TerminalView 中启动（或重启）本地终端。
     */
    void openLocalTerminal();

    /** @brief 当前标签页的终端视图。 */
    TerminalView* currentTerminal() const;
    void showHistoryRecording();

    /**
     * @brief 添加一个新的终端标签页。
     * @param title 标签页标题。
     * @param type  本地 Shell 类型（cmd 关联 Clink / PowerShell / WSL）。
     * @param wslDistribution WSL 发行版名称；其他类型忽略。
     * @return 新建的 TerminalView。
     */
    TerminalView* addTerminalTab(
        const QString& title = QString(),
        TerminalView::LocalShellType type = TerminalView::LocalShellType::Cmd,
        const QString& wslDistribution = {},
        const QString& workingDirectory = {}, SessionId historyId = {});
    TerminalView* addSerialTerminalTab(const SerialConfig& config, SessionId historyId = {});
    TerminalView* addSshTerminalTab(const SshConfig& config, SessionId historyId = {});
    TerminalView* addTelnetTerminalTab(const TelnetConfig& config, SessionId historyId = {});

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
    };

    void retranslateUi();
    void emitCurrentSessionContext();
    /** 按会话状态刷新指定终端标签的断开/重连动作。 */
    void updateTerminalTabConnectionAction(TerminalView* terminalView);
    [[nodiscard]] TerminalView* currentConnectedSshTerminal() const;
    std::shared_ptr<NovaTerm::HistoryCompressionService> _historyRuntime;
    void registerTerminalView(TerminalView* terminalView, SessionId historyId);
    /** @brief 将标签名称同步到工具面板上下文与 MCP 会话目录。 */
    void setTerminalTabTitle(TerminalView* terminalView, const QString& title);
    void restartTerminalWhenClosed(TerminalView* terminalView,
                                   std::function<void()> restart);

    TerminalTabWidget* _tabWidget{nullptr};
    QList<TerminalView*> _terminalViews;
    QHash<TerminalView*, SessionEditSnapshot> _sessionEditSnapshots;
    /**
     * @brief 析构已开始，期间不得再触碰 _tabWidget。
     * @note  控件销毁顺序是 _tabWidget 先拆（连带 deleteLater 的
     *        TerminalView），而视图析构里的 session 关闭还会发信号回到本页；
     *        那时 _tabWidget 已不可用，`indexOf()` 直接段错误。
     */
    bool _shuttingDown{false};
};
