/**
 * @file   MainWindow.h
 * @brief  无边框主窗口（ElaWindow）。
 *
 * 左侧导航栏已禁用；标题栏显示应用 Logo、平铺功能图标和新建连接入口。
 * 设置和关于以对话框形式打开，而非导航页面。
 * 持有终端页面并连接实时语言切换。
 */
#pragma once
#include "ElaWindow.h"
#include "ui/pages/TerminalPage.h"
#include <ElaContentDialog.h>
#include <ElaIconButton.h>
#include <ElaMenu.h>
#include <ElaToolTip.h>
#include <QByteArray>
#include <QList>
#include <optional>
#include "session/SessionTypes.h"

class ElaDialog;
class ElaCheckBox;
class ElaText;
class QCloseEvent;
class QDockWidget;
class QHBoxLayout;
class QLabel;
class QShowEvent;
class QStackedWidget;
class SessionPanel;
class SerialTransferPanel;
class SftpPanel;
class SystemMonitorPanel;
template<class Panel> class SshPanelStack;
class McpSettingsDialog;
class QWidget;

/**
 * @brief 无边框主窗口。
 *
 * 标题栏平铺面板开关与功能入口；会话/设置/关于均以对话框形式打开。
 */
class MainWindow : public ElaWindow
{
    Q_OBJECT
public:
    explicit MainWindow(QWidget* parent = nullptr, std::shared_ptr<NovaTerm::HistoryCompressionService> history = {});
    ~MainWindow() override;

protected:
    bool event(QEvent* event) override;
    void closeEvent(QCloseEvent* event) override;
    void showEvent(QShowEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    enum class DockResizeKind {
        None,
        Width,
        Height
    };

    std::shared_ptr<NovaTerm::HistoryCompressionService> _historyRuntime;
    void initWindow();
    void initTitleBar();
    void setupDocks();
    void connectSessionAndPanelSignals();
    void restoreInitialDockLayout();
    void retranslateUi();
    /** @brief 将 SFTP 会话文案合并到停靠面板标题。 */
    void updateSftpDockTitle();
    /** @brief 将资源监控的连接信息合并到停靠面板标题。 */
    void updateSystemMonitorDockTitle();
    void updateMonitorPresentation();
    void showMcpSettingsDialog();
    void saveWindowLayout();
    void updateDockResizeHighlight(const QPoint& position);
    /**
     * @brief 按需重新评估 dock 分隔条高亮（取全局指针位置）。
     * @note  只在鼠标移动/离开/几何变化/窗口状态变化时被调度，空闲时没有
     *        任何定时器唤醒（旧实现是常驻 40 ms 轮询）。
     */
    void refreshDockResizeHighlight();
    /**
     * @brief 合并同一批事件，最多每 DockResizeHoverIntervalMs 评估一次。
     * @note  仅当已有请求时才启动单次定时器；拖动分隔条期间由刷新函数续订。
     */
    void scheduleDockResizeHoverCheck();
    /// 安装应用级事件过滤器（面板/分隔条会消费鼠标事件，MainWindow 收不到）。
    void installDockResizeHoverTracking();
    // 运行时语言切换需要重设关闭确认框文案；对话框在构造期创建并复用，
    // 其标题/按钮/正文不能在每次语言切换时重新翻译，故集中在此刷新。
    void applyCloseDialogTexts();

    // ── 标题栏平铺动作与新建连接菜单 ──
    QList<ElaIconButton*> _titleBarButtons;
    ElaIconButton* _newSessionButton{nullptr};
    ElaToolTip* _newSessionTip{nullptr};
    ElaMenu* _newSessionMenu{nullptr};
    QAction* _toggleSftpPanelAction{nullptr};
    QAction* _toggleSystemMonitorAction{nullptr};
    QAction* _actSettings{nullptr};
    QAction* _actMcp{nullptr};
    QAction* _actHistoryRecording{nullptr};
    QPointer<McpSettingsDialog> _mcpDialog;
    QAction* _actAbout{nullptr};
    QAction* _localSessionAction{nullptr};
    QAction* _sshSessionAction{nullptr};
    QAction* _serialSessionAction{nullptr};
    QAction* _telnetSessionAction{nullptr};

    void buildTitleBarActions(QHBoxLayout* layout);
    void buildNewSessionMenu();

    // 主页面与四区布局：终端固定中央，会话固定左侧，SFTP/监视可停靠。
    TerminalPage* _terminalPage{nullptr};
    SessionPanel* _sessionPanel{nullptr};
    SshPanelStack<SftpPanel>* _sftpPanels{nullptr};
    // SFTP 停靠区按当前标签在 SFTP 面板与串口文件传输面板之间切换。
    QStackedWidget* _fileTransferStack{nullptr};
    SerialTransferPanel* _serialTransferPanel{nullptr};
    SshPanelStack<SystemMonitorPanel>* _systemMonitorPanels{nullptr};
    QDockWidget* _sessionDock{nullptr};
    QDockWidget* _sftpDock{nullptr};
    QDockWidget* _systemMonitorDock{nullptr};
    // 原生分隔条较窄，仅悬停在实际相邻区域的调整锚点时显示主题强调色。
    QWidget* _dockResizeHighlight{nullptr};
    // 左键拖动分隔条时锁定调整方向，避免布局变化导致提示短暂消失。
    DockResizeKind _activeDockResizeKind{DockResizeKind::None};
    // 单次触发的悬停检查定时器：只在有事件请求或拖动期间活动，空闲不唤醒。
    QTimer* _dockResizeHoverTimer{nullptr};
    bool _windowLayoutSaved{false};
    // ElaWindow 在首次显示时还会完成一次内部布局，保留状态用于显示后复原。
    QByteArray _dockStateForFirstShow;
    bool _dockStateRestoredAfterShow{false};

    // ── 会话选择器（ElaDialog）──
    // 仅保持当前活跃的选择器；每次接受/拒绝后重建。
    struct LocalSessionParameters
    {
        TerminalView::LocalShellType type{TerminalView::LocalShellType::Cmd};
        QString wslDistribution;
        QString label;
        QString workingDirectory;
    };

    // ── 关闭确认对话框 ──
    // 构造期创建一次并复用（与 _aboutDialog 相同模式）；切换语言时由
    // applyCloseDialogTexts() 重设文案，避免构造时 tr() 的一次性文本残留旧语言。
    ElaContentDialog* _closeDialog{nullptr};
    ElaText* _closeLabel{nullptr};
    ElaCheckBox* _closeDontAskAgainCheck{nullptr};

    ElaDialog* _sessionDialog{nullptr};
    std::optional<LocalSessionParameters> _pendingLocalSession;
    QList<SerialConfig> _pendingSerialSessions; ///< 一次确认的串口会话创建快照
    std::optional<SshConfig> _pendingSshSession;
    std::optional<TelnetConfig> _pendingTelnetSession;
    void showSessionDialog();
    void showSessionDialog(TransportKind initialKind);
    void editSession(const SessionId& id, const RuntimeConfig& runtime,
                     const QByteArray& secret);
    void editTerminalSession(TerminalView* terminalView,
                             const RuntimeConfig& runtime,
                             const QByteArray& secret);
    void runSessionDialog(TransportKind initialKind,
                          const std::optional<SessionId>& editingSessionId,
                          const std::optional<RuntimeConfig>& initialConfig,
                          const QByteArray& secret,
                          TerminalView* editingTerminal = nullptr);
    void applySessionDialogResult(const std::optional<SessionId>& editingSessionId,
                                  TerminalView* editingTerminal);

    // ── 设置（模态 ElaDialog，内嵌现有 SettingsPage）──
    void showSettingsDialog();

    // ── 关于（模态对话框，行为保持原有逻辑）──
    ElaContentDialog* _aboutDialog{nullptr};
    void showAboutDialog();

public:
    /**
     * @brief 处理标题栏命中测试（Q_INVOKABLE，供导航命中测试回调）。
     * @return true 表示命中可拖拽区域。
     */
    Q_INVOKABLE bool processHitTest();
};
