/**
 * @file   MainWindow.h
 * @brief  无边框主窗口（ElaWindow），采用 Netcatty 风格一体化 36px 标题栏与 3 栏工作区。
 *
 * 顶部 36px 标题栏集成应用 Logo、底部对齐圆角终端标签条、“+”新建下拉与右侧工具按钮；
 * 历史会话以右侧浮层面板展开，主工作区保留左（SFTP/串口）、中（终端）、右（资源监视）三栏停靠结构。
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
#include <QPointer>
#include <QSize>
#include <optional>
#include "session/SessionTypes.h"

class ElaDialog;
class ElaCheckBox;
class ElaText;
class QAbstractButton;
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
class TitleBarTabStrip;
template<class Panel> class SshPanelStack;
class McpSettingsDialog;
class QWidget;

class MainWindow : public ElaWindow
{
    Q_OBJECT
public:
    explicit MainWindow(QWidget* parent = nullptr,
                        std::shared_ptr<NovaTerm::HistoryCompressionService> history = {});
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
    void setupSessionPopover();
    void connectSessionAndPanelSignals();
    void restoreInitialDockLayout();
    void retranslateUi();
    void applyTitleBarTheme();
    void toggleSessionPopover();
    void setSessionPopoverOpen(bool open);
    void updateSessionPopoverGeometry();
    void updateSftpDockTitle();
    void updateSystemMonitorDockTitle();
    void updateMonitorPresentation();
    void showMcpSettingsDialog();
    void saveWindowLayout();
    void updateDockResizeHighlight(const QPoint& position);
    void refreshDockResizeHighlight();
    void scheduleDockResizeHoverCheck();
    void installDockResizeHoverTracking();
    void applyCloseDialogTexts();

    // ── 一体化 36px 顶部标题栏：Logo + 标签条(“+”紧随末尾) + 右侧平铺工具 + 满高窗口按钮 ──
    TitleBarTabStrip* _tabStrip{nullptr};
    QList<QAbstractButton*> _titleBarButtons;
    QList<QAbstractButton*> _windowControlButtons;
    QAbstractButton* _minimizeButton{nullptr};
    QAbstractButton* _maximizeButton{nullptr};
    QAbstractButton* _closeWindowButton{nullptr};
    ElaMenu* _newSessionMenu{nullptr};
    QAction* _toggleSessionsAction{nullptr};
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

    // ── 3 栏主工作区 + 历史会话浮层 ──
    TerminalPage* _terminalPage{nullptr};
    QWidget* _sessionPopover{nullptr};
    SessionPanel* _sessionPanel{nullptr};
    SshPanelStack<SftpPanel>* _sftpPanels{nullptr};
    QStackedWidget* _fileTransferStack{nullptr};
    SerialTransferPanel* _serialTransferPanel{nullptr};
    SshPanelStack<SystemMonitorPanel>* _systemMonitorPanels{nullptr};
    QDockWidget* _sftpDock{nullptr};
    QDockWidget* _systemMonitorDock{nullptr};
    QWidget* _dockResizeHighlight{nullptr};
    DockResizeKind _activeDockResizeKind{DockResizeKind::None};
    QTimer* _dockResizeHoverTimer{nullptr};
    bool _windowLayoutSaved{false};
    QSize _normalWindowSize{1280, 800};
    QByteArray _dockStateForFirstShow;
    bool _dockStateRestoredAfterShow{false};

    struct LocalSessionParameters
    {
        TerminalView::LocalShellType type{TerminalView::LocalShellType::Cmd};
        QString wslDistribution;
        QString label;
        QString workingDirectory;
    };

    // ── 关闭确认对话框 ──
    ElaContentDialog* _closeDialog{nullptr};
    ElaText* _closeLabel{nullptr};
    ElaCheckBox* _closeDontAskAgainCheck{nullptr};

    ElaDialog* _sessionDialog{nullptr};
    std::optional<LocalSessionParameters> _pendingLocalSession;
    QList<SerialConfig> _pendingSerialSessions;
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

    // ── 设置（模态 ElaDialog，内嵌双栏 SettingsPage）──
    void showSettingsDialog();

    // ── 关于（模态对话框）──
    ElaContentDialog* _aboutDialog{nullptr};
    void showAboutDialog();

public:
    /**
     * @brief 处理标题栏命中测试（Q_INVOKABLE，供 ElaAppBar 命中测试回调）。
     * @return true 表示命中可拖拽空白区域。
     */
    Q_INVOKABLE bool processHitTest();
};
