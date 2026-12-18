/**
 * @file   MainWindow.cpp
 * @brief  主窗口实现：标题栏动作、会话对话框与语言切换。
 *
 * 构建标题栏平铺图标，连接 TerminalPage 的会话请求信号弹出 SessionPage
 * 对话框。语言切换经 LanguageManager::languageChanged 广播驱动 retranslateUi()
 * 刷新动作提示 —— 与子面板/页面一致，不依赖顶层窗口的 LanguageChange 事件。
 */
#include "MainWindow.h"
#include <utility>
#include "ElaCheckBox.h"
#include "ElaDialog.h"
#include "ElaIconButton.h"
#include "ElaMenu.h"
#include "ElaPushButton.h"
#include "ElaText.h"
#include "ElaToolTip.h"
#include "ElaTheme.h"
#include "ElaContentDialog.h"
#include "ElaApplication.h"
#include "ElaTabWidget.h"
#include "ElaTabBar.h"
#include "ui/pages/TerminalPage.h"
#include "ui/pages/SettingsPage.h"
#include "ui/pages/SessionPage.h"
#include "ui/pages/AboutPage.h"
#include "ui/widgets/DialogThemeHelper.h"
#include "ui/widgets/DraggableDockWidget.h"
#include "ui/widgets/MessagePrompts.h"
#include "ui/widgets/SessionPanel.h"
#include "ui/widgets/SerialTransferPanel.h"
#include "ui/widgets/SftpPanel.h"
#include "session/SftpSession.h"
#include "ui/widgets/SshPanelStack.h"
#include "ui/widgets/SystemMonitorPanel.h"
#include "ui/widgets/McpSettingsDialog.h"
#include "ui/app/Application.h"
#include "mcp/McpService.h"
#include "service/LanguageManager.h"
#include "service/ConfigManager.h"
#include <QStackedWidget>
#include <QApplication>
#include <QCloseEvent>
#include <QCursor>
#include <QDockWidget>
#include <QEvent>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QMainWindow>
#include <QMouseEvent>
#include <QPainter>
#include <QPalette>
#include <QPointer>
#include <QResizeEvent>
#include <QShowEvent>
#include <QTimerEvent>
#include <QVBoxLayout>
#include <QThread>
#include <QTimer>

#include <algorithm>
#include <limits>

namespace {

constexpr int DockLayoutStateVersion = 1;

/**
 * @brief 协调单次 MCP SFTP 上传在等待面板通道就绪、转发进度与最终结算的生命周期。
 *
 * 挂在 MCP Service 下：结算完成或宿主销毁时自动停止定时器并断开全部外部信号。
 */
class PendingMcpSftpTransfer final : public QObject
{
public:
    PendingMcpSftpTransfer(NovaTerm::Mcp::Service* owner,
                           SftpPanel* panel,
                           SshTransport* transport,
                           TerminalSession* session,
                           SftpSession* backend,
                           NovaTerm::Mcp::SessionBinding expected,
                           SftpFileUploadRequest request,
                           NovaTerm::Mcp::FileTransfers::Delivery delivery)
        : QObject(owner)
        , _owner(owner)
        , _panel(panel)
        , _transport(transport)
        , _session(session)
        , _expected(std::move(expected))
        , _request(std::move(request))
        , _delivery(std::move(delivery))
    {
        _connections.append(connect(backend, &SftpSession::authorizedFileProgress, this,
            [this](quint64 current, quint64 bytes, quint64 total) {
                if (_request.requestId == current && _delivery.progress) {
                    _delivery.progress(bytes, total);
                }
            }));
        _connections.append(connect(backend, &SftpSession::authorizedFilePublicationReady, this,
            [this](quint64 current) {
                if (_request.requestId == current && _delivery.publicationReady) {
                    _delivery.publicationReady();
                }
            }));
        _connections.append(connect(backend, &SftpSession::authorizedFileFinished, this,
            [this](const SftpFileUploadResult& result) {
                if (_request.requestId == result.requestId) {
                    finish(result);
                }
            }));
        _connections.append(connect(backend, &SftpSession::connected, this, [this] { attempt(); }));
        _connections.append(connect(backend, &SftpSession::commandQueueIdle, this, [this] { attempt(); }));
        _connections.append(connect(panel, &SftpPanel::fileTransferReadinessChanged, this, [this] { attempt(); }));
        _connections.append(connect(&owner->directory(), &SessionDirectory::changed, this, [this] { attempt(); }));
        _connections.append(connect(&owner->directory(), &SessionDirectory::invalidated, this, [this] { attempt(); }));
        _connections.append(connect(backend, &QObject::destroyed, this, [this] {
            fail(QStringLiteral("SESSION_NOT_AVAILABLE"));
        }));
        _connections.append(connect(panel, &QObject::destroyed, this, [this] {
            fail(QStringLiteral("SESSION_NOT_AVAILABLE"));
        }));
        _connections.append(connect(session, &QObject::destroyed, this, [this] {
            fail(QStringLiteral("SESSION_NOT_AVAILABLE"));
        }));
        _connections.append(panel->onFileTransferConnectionFailure(this, [this] {
            if (!_started) {
                fail(QStringLiteral("SESSION_NOT_AVAILABLE"));
            }
        }));
        _connections.append(connect(backend, &SftpSession::disconnected, this, [this] {
            if (!_started) {
                fail(QStringLiteral("SESSION_NOT_AVAILABLE"));
            }
        }));
        if (_request.control) {
            QPointer<PendingMcpSftpTransfer> guard(this);
            _request.control->setCancelCallback([guard] {
                if (!guard) return;
                QMetaObject::invokeMethod(guard.data(), &PendingMcpSftpTransfer::attempt, Qt::QueuedConnection);
            });
        }
    }

    ~PendingMcpSftpTransfer() override
    {
        if (_request.control)
            _request.control->clearCancelCallback();
    }

    void start()
    {
        attempt();
    }

private:
    void attempt()
    {
        if (_settled || _started) {
            return;
        }
        if (_request.control->state.load() == SftpFileUploadControl::State::Cancelled) {
            fail(QStringLiteral("CANCELLED"));
            return;
        }
        if (!_owner || !_panel || !_transport || !_session || _session->transport() != _transport) {
            fail(QStringLiteral("SESSION_NOT_AVAILABLE"));
            return;
        }
        const auto current = NovaTerm::Mcp::FileTransfers::liveBinding(
            _owner->directory(), _expected.session.str());
        if (!current || !NovaTerm::Mcp::sameTransferBinding(*current, _expected)) {
            fail(QStringLiteral("SESSION_NOT_AVAILABLE"));
            return;
        }
        if (!_panel->fileTransferSession(_transport)) {
            return;
        }
        // 队列准入复用面板自身的互斥锁与忙碌检查，与人工传输一致。
        _started = true;
        if (_request.control)
            _request.control->clearCancelCallback();
        if (!_panel->uploadAuthorizedFile(_request)) {
            fail(QStringLiteral("FILE_TRANSFER_BUSY"));
        }
    }

    void fail(const QString& error)
    {
        SftpFileUploadResult result;
        result.requestId = _request.requestId;
        result.publication = _request.control->state.load() == SftpFileUploadControl::State::Publishing
            ? QStringLiteral("unknown")
            : QStringLiteral("not_started");
        result.temporary = _started ? QStringLiteral("unknown") : QStringLiteral("none");
        result.errorCode = error;
        finish(result);
    }

    void finish(const SftpFileUploadResult& result)
    {
        if (_settled) {
            return;
        }
        _settled = true;
        if (_request.control)
            _request.control->clearCancelCallback();
        for (const auto& connection : _connections) {
            QObject::disconnect(connection);
        }
        _connections.clear();
        auto done = std::move(_delivery.finished);
        deleteLater();
        if (done) {
            done(result);
        }
    }

    QPointer<NovaTerm::Mcp::Service> _owner;
    QPointer<SftpPanel> _panel;
    QPointer<SshTransport> _transport;
    QPointer<TerminalSession> _session;
    NovaTerm::Mcp::SessionBinding _expected;
    SftpFileUploadRequest _request;
    NovaTerm::Mcp::FileTransfers::Delivery _delivery;
    QList<QMetaObject::Connection> _connections;
    bool _started{false};
    bool _settled{false};
};

} // namespace

MainWindow::MainWindow(QWidget* parent, std::shared_ptr<NovaTerm::HistoryCompressionService> history)
    : ElaWindow(parent), _historyRuntime(std::move(history))
{
    qDebug() << "main id: " << QThread::currentThreadId();
    // 主题切换 → 持久化到配置 + 同步 QPalette（必须在 initContent 之前
    // 连接，因为 TerminalView 在构造时也会连接 themeModeChanged，
    // Qt 按连接顺序调用处理函数；若本处理器后连接，TerminalView
    // 的 applyThemeColorScheme() 会先执行，此时 QApplication::palette()
    // 仍为旧主题色，导致滚动条捕获错误的调色板，呈现白色边框）
    connect(eTheme, &ElaTheme::themeModeChanged, this,
            [this](ElaThemeType::ThemeMode mode) {
        // 配置持久化：仅在用户手动切换时写入；程序化切换（auto 模式 /
        // 跟随系统）不应把配置里的 "auto" 覆盖成具体的 light/dark。
        if (!SettingsPage::s_themeProgrammaticChange) {
            ConfigManager::set("ui.theme",
                               mode == ElaThemeType::Dark ? "dark" : "light");
        }

        // QPalette 同步必须无条件执行（手动与程序化切换都要同步）：终端右侧
        // 的原生 QScrollBar 由 QApplication 调色板绘制，QTermWidget 在
        // setColorScheme() 时执行 _scrollBar->setPalette(QApplication::palette())。
        // 此前该同步与 ConfigManager 写入一起被 s_themeProgrammaticChange 的
        // return 跳过，导致 auto / 跟随系统切换时右侧滚动条残留旧主题色。

        // 同步 QPalette — 必须以干净的 QPalette() 为基准构造，
        // 不能从 app->palette() 复制，否则在上一次已切换为对端
        // 主题的调色板基础上修改，未覆盖的角色（Mid / Dark / Shadow
        // 等，恰为 QScrollBar 所使用）会残留旧主题色，表现为右侧黑边
        // 或白边。
        auto* app = static_cast<QApplication*>(QCoreApplication::instance());
        // **两个分支必须设置同一套角色。** `QPalette p;` 不是"干净基准"——
        // 它会拷贝当前 QGuiApplication::palette()，也就是上一次切换留下的对端
        // 主题调色板。早期版本的浅色分支只覆盖 Window / Base 两个角色，于是
        // WindowText 残留深色分支的 #F0F0F0，所有**靠 palette 继承取色的
        // QLabel** 在浅色主题下都变成白底白字：SFTP 面板的「会话 / N 项」、
        // 快速连接面板标题、各停靠面板的标题栏文字。自绘控件与显式设了 palette
        // 的标签（如 SystemMonitorPanel::applyTheme）不受影响，所以故障只吃掉
        // 一部分文字，很容易被误判成个别控件的问题。
        const QPalette palette = Application::makePalette(mode == ElaThemeType::Dark);
        app->setPalette(palette);
        setPalette(palette); // 同步 MainWindow 独立 palette
    });
    initWindow();

    // 语言切换
    connect(&LanguageManager::instance(), &LanguageManager::languageChanged,
            this, [this](const QString&) { retranslateUi(); });

    // ── 关闭确认对话框 ──────────────────────────────────────────
    // 构造期创建一次并复用，语言切换时经 applyCloseDialogTexts() 刷新文案。
    _closeDialog = new ElaContentDialog(this);

    auto* closeCentral = new QWidget(_closeDialog);
    auto* closeLayout = new QVBoxLayout(closeCentral);
    closeLayout->setContentsMargins(24, 20, 24, 16);
    closeLayout->setSpacing(12);
    _closeLabel = new ElaText(closeCentral);
    _closeLabel->setTextStyle(ElaTextType::BodyStrong);
    _closeLabel->setTextPixelSize(14);
    _closeLabel->setWordWrap(true);
    closeLayout->addWidget(_closeLabel);
    _closeDontAskAgainCheck = new ElaCheckBox(closeCentral);
    closeLayout->addWidget(_closeDontAskAgainCheck);
    closeLayout->addStretch();
    _closeDialog->setCentralWidget(closeCentral);
    // setCentralWidget() 内部已调用 adjustSize()，基于当前内容
    // 重新计算正确的 sizeHint，避免 exec() 时触发 QWindowsWindow 几何体警告。
    applyCloseDialogTexts();

    connect(_closeDialog, &ElaContentDialog::rightButtonClicked, this, [this]() {
        // 仅在用户明确确认退出时保存“不再提示”，取消或最小化不改变配置。
        if (_closeDontAskAgainCheck->isChecked()) {
            ConfigManager::set(QStringLiteral("window.confirmExit"), false);
        }
        _closeDialog->done(QDialog::Accepted);
        QTimer::singleShot(0, this, &QWidget::close);
    });
    connect(_closeDialog, &ElaContentDialog::middleButtonClicked, this, [this]() {
        _closeDialog->done(QDialog::Accepted);
        showMinimized();
    });
    connect(_closeDialog, &ElaContentDialog::leftButtonClicked, _closeDialog,
            &ElaContentDialog::close);
    setIsDefaultClosed(false);
    connect(this, &MainWindow::closeButtonClicked, this, [this]() {
        // 配置关闭确认后直接退出；仍需走 QWidget::close()，以保存最终窗口布局。
        if (!ConfigManager::get<bool>(
                QStringLiteral("window.confirmExit"), true)) {
            close();
            return;
        }

        // 对话框实例会复用，取消后再次打开时不沿用尚未确认的勾选状态。
        _closeDontAskAgainCheck->setChecked(false);
        _closeDialog->exec();
    });
}

MainWindow::~MainWindow()
{
    // 正常关闭会在 closeEvent 中保存；这里作为应用直接销毁窗口时的兜底。
    saveWindowLayout();
    // QWidget 析构先销毁布局，再删除包含 SSH transport 的中央页面。
    // transport 的 destroyed 会更新面板标题；必须在主窗口仍完整时
    // 解除标题转发，避免子对象清理时回调已经析构的 MainWindow。
    disconnect(_sftpPanels, &QWidget::windowTitleChanged,
               this, &MainWindow::updateSftpDockTitle);
    disconnect(_systemMonitorPanels, &QWidget::windowTitleChanged,
               this, &MainWindow::updateSystemMonitorDockTitle);
    // 终端页析构时关闭标签仍可能发出串口上下文；同样在主窗口完整时解除。
    if (_terminalPage)
        disconnect(_terminalPage, &TerminalPage::currentSerialTransferContextChanged,
                   this, nullptr);
}

void MainWindow::saveWindowLayout()
{
    if (_windowLayoutSaved)
        return;

    // 停靠状态包含各面板的停靠边、尺寸、顺序和可见性；使用固定版本号
    // 保存，后续若布局格式调整可递增版本并安全忽略旧数据。
    QVariantMap windowState{
        {QStringLiteral("window.width"), width()},
        {QStringLiteral("window.height"), height()},
        {QStringLiteral("window.dockState"),
         QString::fromLatin1(
             saveState(DockLayoutStateVersion).toBase64())}
    };
    // QMainWindow 只保存 Dock 的几何与可见性；快捷连接面板内部的折叠状态
    // 和折叠前宽度需要单独持久化，才能在下次启动时完整恢复。
    if (_sessionPanel) {
        windowState.insert(QStringLiteral("window.sessionPanelCollapsed"),
                           _sessionPanel->userCollapsed());
        windowState.insert(QStringLiteral("window.sessionPanelExpandedWidth"),
                           _sessionPanel->expandedWidth());
    }
    // 可拖动工具面板的折叠状态不属于 QMainWindow::saveState 数据，需单独保存。
    const auto saveToolPanel = [&windowState](
                                   QDockWidget* dock,
                                   const QString& keyPrefix) {
        if (!dock)
            return;
        const auto* toolDock = static_cast<const DraggableDockWidget*>(dock);
        windowState.insert(keyPrefix + QStringLiteral("Collapsed"),
                           toolDock->isCollapsed());
        windowState.insert(keyPrefix + QStringLiteral("ExpandedWidth"),
                           toolDock->expandedWidth());
        windowState.insert(keyPrefix + QStringLiteral("ExpandedHeight"),
                           toolDock->expandedHeight());
    };
    saveToolPanel(_sftpDock, QStringLiteral("window.sftpPanel"));
    saveToolPanel(_systemMonitorDock,
                  QStringLiteral("window.systemMonitorPanel"));
    // 关闭时统一写入一次，防止多个字段分别保存造成布局状态不一致。
    ConfigManager::setValues(windowState);
    _windowLayoutSaved = true;
}

bool MainWindow::event(QEvent* event)
{
    const bool handled = ElaWindow::event(event);

    switch (event->type()) {
    case QEvent::HoverMove:
    case QEvent::MouseMove:
    case QEvent::MouseButtonPress:
    case QEvent::MouseButtonRelease:
        scheduleDockResizeHoverCheck();
        break;
    case QEvent::LayoutRequest:
    case QEvent::Resize:
        if (isVisible() && !isMinimized() && _sessionPanel && _sessionPanel->isVisible()
            && QMainWindow::centralWidget()) {
            _sessionPanel->adaptToAvailableWidth(
                QMainWindow::centralWidget()->width() + _sessionPanel->width());
        }
        scheduleDockResizeHoverCheck();
        break;
    case QEvent::WindowDeactivate:
        _activeDockResizeKind = DockResizeKind::None;
        if (_dockResizeHighlight)
            _dockResizeHighlight->hide();
        break;
    case QEvent::WindowStateChange:
        updateMonitorPresentation();
        scheduleDockResizeHoverCheck();
        break;
    default:
        break;
    }

    return handled;
}

void MainWindow::installDockResizeHoverTracking()
{
    // 应用级过滤器：面板与 QMainWindow 内部的分隔条会消费自己的鼠标事件，
    // 装到 MainWindow 或某个 dock 上都看不到它们；过滤器里只处理属于本窗口
    // 子树的事件，其他窗口的事件立即返回。
    qApp->installEventFilter(this);
    // 合并同一批移动事件，避免每个 MouseMove 都重算一次锚点几何；
    // 单次触发意味着没有后续事件时不会再有唤醒。
    constexpr int DockResizeHoverIntervalMs = 40;
    _dockResizeHoverTimer = new QTimer(this);
    _dockResizeHoverTimer->setSingleShot(true);
    _dockResizeHoverTimer->setInterval(DockResizeHoverIntervalMs);
    connect(_dockResizeHoverTimer, &QTimer::timeout, this,
            &MainWindow::refreshDockResizeHighlight);
}

void MainWindow::scheduleDockResizeHoverCheck()
{
    if (_dockResizeHoverTimer && !_dockResizeHoverTimer->isActive())
        _dockResizeHoverTimer->start();
}

bool MainWindow::eventFilter(QObject* watched, QEvent* event)
{
    switch (event->type()) {
    case QEvent::MouseMove:
    case QEvent::HoverMove:
    case QEvent::MouseButtonPress:
    case QEvent::MouseButtonRelease:
    case QEvent::Leave:
    case QEvent::Resize:
    case QEvent::Move: {
        const QWidget* widget = qobject_cast<const QWidget*>(watched);
        if (widget && widget->window() == this)
            scheduleDockResizeHoverCheck();
        break;
    }
    default:
        break;
    }
    return ElaWindow::eventFilter(watched, event);
}

void MainWindow::refreshDockResizeHighlight()
{
    if (!_dockResizeHighlight)
        return;
    const bool dragging =
        QApplication::mouseButtons().testFlag(Qt::LeftButton);
    const QPoint globalPosition = QCursor::pos();
    if (!isVisible() || isMinimized() || !isActiveWindow()
        || !frameGeometry().contains(globalPosition)) {
        if (!dragging)
            _activeDockResizeKind = DockResizeKind::None;
        _dockResizeHighlight->hide();
        return;
    }
    updateDockResizeHighlight(mapFromGlobal(globalPosition));
    // 拖动分隔条时 Qt 进入鼠标抓取循环，移动事件可能不再派发到窗口内的
    // 控件；仅在分隔条拖动期间持续安排单次检查。
    if (dragging && _activeDockResizeKind != DockResizeKind::None)
        scheduleDockResizeHoverCheck();
}

void MainWindow::closeEvent(QCloseEvent* event)
{
    ElaWindow::closeEvent(event);
    if (event->isAccepted()) {
        // 在窗口及 Dock 仍保持最终可见几何时保存，避免析构阶段取得已隐藏
        // 或已被 Qt 清理后的布局状态。
        saveWindowLayout();
    }
}

void MainWindow::showEvent(QShowEvent* event)
{
    ElaWindow::showEvent(event);
    if (_dockStateRestoredAfterShow || _dockStateForFirstShow.isEmpty())
        return;

    _dockStateRestoredAfterShow = true;
    QTimer::singleShot(0, this, [this]() {
        // ElaWindow/平台窗口在首次 show 后才完成最终中央区域几何。此时再
        // 恢复一次可防止构造阶段已经生效的 Dock 布局被晚期布局覆盖。
        if (!restoreState(_dockStateForFirstShow,
                          DockLayoutStateVersion)) {
            _dockStateForFirstShow.clear();
            ConfigManager::set(QStringLiteral("window.dockState"),
                               QString{});
            qWarning() << "首次显示后恢复面板布局失败，已清除无效状态";
            return;
        }

        // 快捷连接固定存在于左侧；旧状态中的隐藏标记不能覆盖该约束。
        _sessionDock->setVisible(true);
        // 保存时可能处于自动折叠状态，Qt 记录的是窄栏宽度。
        _sessionPanel->setExpandedWidth(ConfigManager::get<int>(
            QStringLiteral("window.sessionPanelExpandedWidth"), 260));
    });
}

void MainWindow::applyCloseDialogTexts()
{
    // 退出确认对话框在构造期创建并复用（成员持有），初始语言与运行时语言切换
    // 都从这里统一重设文案，避免构造时 tr() 的一次性文本在切换后残留旧语言。
    if (_closeDialog) {
        _closeDialog->setWindowTitle(tr("Exit"));
        _closeDialog->setLeftButtonText(tr("Cancel"));
        _closeDialog->setMiddleButtonText(tr("Minimize"));
        _closeDialog->setRightButtonText(tr("Exit"));
    }
    if (_closeLabel)
        _closeLabel->setText(tr("Are you sure you want to exit NovaTerm?"));
    if (_closeDontAskAgainCheck)
        _closeDontAskAgainCheck->setText(tr("Do not ask again"));
}

void MainWindow::retranslateUi()
{
    setWindowTitle(tr("NovaTerm"));

    if (_newSessionTip) _newSessionTip->setToolTip(tr("New session"));
    if (_newSessionButton) {
        _newSessionButton->setAccessibleName(tr("New session"));
    }

    // 动作文本变化同步更新标题栏图标的提示与无障碍名称。
    if (_actSettings) _actSettings->setText(tr("Settings"));
    if (_actMcp) _actMcp->setText(tr("AI MCP access"));
    if (_actHistoryRecording) _actHistoryRecording->setText(tr("History recording"));
    if (_actAbout)    _actAbout->setText(tr("About"));
    if (_localSessionAction)  _localSessionAction->setText(tr("Local"));
    if (_sshSessionAction)    _sshSessionAction->setText(tr("SSH"));
    if (_serialSessionAction) _serialSessionAction->setText(tr("Serial"));
    if (_telnetSessionAction) _telnetSessionAction->setText(tr("Telnet"));
    if (_sessionDock) _sessionDock->setWindowTitle(tr("Sessions"));
    updateSftpDockTitle();
    updateSystemMonitorDockTitle();
    for (QDockWidget* dock : {_sftpDock, _systemMonitorDock}) {
        if (!dock)
            continue;
        if (auto* closeButton = dock->findChild<ElaIconButton*>(
                QStringLiteral("dockCloseButton"))) {
            closeButton->setAccessibleName(tr("Close panel"));
            closeButton->setToolTip(tr("Close panel"));
        }
    }
    if (_toggleSftpPanelAction)
        _toggleSftpPanelAction->setText(tr("SFTP panel"));
    if (_toggleSystemMonitorAction)
        _toggleSystemMonitorAction->setText(tr("System resources panel"));

    // 退出确认框文案同样跟随语言切换（对话框为构造期复用的成员实例）。
    applyCloseDialogTexts();
}

void MainWindow::updateSftpDockTitle()
{
    if (!_sftpDock || !_sftpPanels)
        return;
    if (_fileTransferStack && _serialTransferPanel
        && _fileTransferStack->currentWidget() == _serialTransferPanel) {
        const QString label = _serialTransferPanel->windowTitle();
        _sftpDock->setWindowTitle(label.isEmpty()
            ? tr("Serial file transfer")
            : tr("Serial file transfer") + QStringLiteral(" — ") + label);
        return;
    }
    _sftpDock->setWindowTitle(tr("SFTP transfer") + QStringLiteral(" — ")
                             + _sftpPanels->windowTitle());
}

void MainWindow::updateSystemMonitorDockTitle()
{
    if (!_systemMonitorDock || !_systemMonitorPanels)
        return;
    _systemMonitorDock->setWindowTitle(tr("System resources")
        + QStringLiteral(" — ") + _systemMonitorPanels->windowTitle());
}

void MainWindow::updateMonitorPresentation()
{
    if (!_systemMonitorPanels || !_systemMonitorDock)
        return;
    for (auto* panel : _systemMonitorPanels->findChildren<SystemMonitorPanel*>(
             QString{}, Qt::FindDirectChildrenOnly)) {
        panel->setBackgroundSamplingEnabled(_systemMonitorDock->isVisible());
        panel->setPresentationActive(!isMinimized());
    }
}

void MainWindow::initWindow()
{
    setWindowTitle(tr("NovaTerm"));
    setMinimumSize(800, 520);
    setAttribute(Qt::WA_Hover);

    int w = ConfigManager::get<int>("window.width", 1280);
    int h = ConfigManager::get<int>("window.height", 800);
    resize(w, h);

    setAppBarHeight(32);
    setUserInfoCardVisible(false);
    setIsNavigationBarEnable(false);
    // 开启嵌套后，SFTP 与资源监视面板才能在同一侧横向或纵向组合。
    setDockNestingEnabled(true);
    setCorner(Qt::TopLeftCorner, Qt::LeftDockWidgetArea);
    setCorner(Qt::BottomLeftCorner, Qt::LeftDockWidgetArea);
    setCorner(Qt::TopRightCorner, Qt::RightDockWidgetArea);
    setCorner(Qt::BottomRightCorner, Qt::RightDockWidgetArea);

    initTitleBar();

    _terminalPage = new TerminalPage(this, _historyRuntime);
    // 标题栏动作先于终端页创建，接收者就绪后再连接历史录制入口。
    connect(_actHistoryRecording, &QAction::triggered,
            _terminalPage, &TerminalPage::showHistoryRecording);

    setupDocks();
    connectSessionAndPanelSignals();
    restoreInitialDockLayout();
}

void MainWindow::initTitleBar()
{
    // 保留窗口图标用于任务栏 / Alt-Tab；标题栏上可见的 Logo 由下方 QLabel 绘制以便控尺寸。
    setWindowIcon(QIcon(":/icons/app_logo.svg"));

    setWindowButtonFlag(ElaAppBarType::NavigationButtonHint, false);
    setWindowButtonFlag(ElaAppBarType::RouteBackButtonHint, false);
    setWindowButtonFlag(ElaAppBarType::RouteForwardButtonHint, false);
    if (auto* appBar = findChild<ElaAppBar*>()) {
        auto hideAppBarLabels = [appBar]() {
            const auto labels = appBar->findChildren<QLabel*>(
                QString(), Qt::FindDirectChildrenOnly);
            for (auto* label : labels)
                label->hide();
        };
        hideAppBarLabels();
        connect(this, &QWidget::windowTitleChanged, appBar,
                [hideAppBarLabels](const QString&) { hideAppBarLabels(); });
    }

    _newSessionButton = new ElaIconButton(
        ElaIconType::Plus, 14, 32, 32, this);
    _newSessionButton->setAccessibleName(tr("New session"));
    _newSessionTip = new ElaToolTip(_newSessionButton);
    _newSessionTip->setToolTip(tr("New session"));
    buildNewSessionMenu();
    _newSessionButton->setMenu(_newSessionMenu);

    QWidget* customWidget = new QWidget(this);
    QHBoxLayout* customLayout = new QHBoxLayout(customWidget);
    customLayout->setContentsMargins(0, 0, 0, 0);
    customLayout->setSpacing(6);

    auto* logoLabel = new QLabel(customWidget);
    logoLabel->setPixmap(QIcon(":/icons/app_logo.svg").pixmap(26, 26));
    logoLabel->setFixedSize(26, 32);
    logoLabel->setAlignment(Qt::AlignCenter);
    customLayout->addWidget(logoLabel);

    customLayout->addWidget(_newSessionButton);
    buildTitleBarActions(customLayout);
    customLayout->addStretch();
    setCustomWidget(ElaAppBarType::LeftArea, customWidget, this, "processHitTest");
}

void MainWindow::setupDocks()
{
    // 1 号区域：会话面板固定在左侧；标题由面板内部绘制。
    _sessionDock = new QDockWidget(tr("Sessions"), this);
    _sessionDock->setObjectName(QStringLiteral("sessionDock"));
    _sessionDock->setAllowedAreas(Qt::LeftDockWidgetArea);
    _sessionDock->setFeatures(QDockWidget::NoDockWidgetFeatures);
    auto* hiddenSessionTitleBar = new QWidget(_sessionDock);
    hiddenSessionTitleBar->setFixedHeight(0);
    _sessionDock->setTitleBarWidget(hiddenSessionTitleBar);

    _sessionPanel = new SessionPanel(_sessionDock);
    connect(_terminalPage, &TerminalPage::historyTransportAttached,
            _sessionPanel, &SessionPanel::bindHistory);
    if (auto* mcp = Application::instance().mcpService()) {
        mcp->access().setRelaxedPreferenceReader(
            [panel = QPointer<SessionPanel>(_sessionPanel)](ITransport* transport) {
                return panel && panel->relaxedPreference(transport);
            });
        connect(&mcp->access(), &NovaTerm::Mcp::AccessStore::relaxedPreferenceChanged,
                _sessionPanel, &SessionPanel::setRelaxedPreference);
        mcp->setFileUploadStarter(
            [window = QPointer<MainWindow>(this), owner = QPointer<NovaTerm::Mcp::Service>(mcp)]
            (TerminalSession& session, const SftpFileUploadRequest& request,
             NovaTerm::Mcp::FileTransfers::Delivery delivery) {
                if (!window || !owner || !window->_sftpPanels)
                    return false;
                auto* ssh = qobject_cast<SshTransport*>(session.transport());
                const auto id = session.id().toString(QUuid::WithoutBraces);
                const auto entry = owner->directory().find(id);
                const auto binding = NovaTerm::Mcp::FileTransfers::liveBinding(
                    owner->directory(), id);
                if (!ssh || !entry || !binding || entry->transport != ssh)
                    return false;
                auto* panel = window->_sftpPanels->ensurePanelFor(entry->title, ssh);
                auto* backend = panel ? panel->prepareFileTransferSession(ssh) : nullptr;
                if (!backend)
                    return false;
                auto* transfer = new PendingMcpSftpTransfer(
                    owner, panel, ssh, &session, backend, *binding, request, std::move(delivery));
                transfer->start();
                return true;
            });
    }
    _sessionPanel->setCursor(Qt::ArrowCursor);
    _sessionDock->setWidget(_sessionPanel);
    addDockWidget(Qt::LeftDockWidgetArea, _sessionDock);

    // 2 号区域：SFTP 允许停靠到窗口任意一边，也允许关闭。
    _sftpDock = new DraggableDockWidget(tr("SFTP transfer"), this);
    _sftpDock->setObjectName(QStringLiteral("sftpDock"));
    _sftpDock->setAllowedAreas(Qt::AllDockWidgetAreas);
    _sftpDock->setFeatures(QDockWidget::DockWidgetClosable
                           | QDockWidget::DockWidgetMovable);
    // 停靠区内容：0 页为每个 SSH 连接的 SFTP 面板栈，1 页为当前串口标签的文件传输入口。
    _fileTransferStack = new QStackedWidget(_sftpDock);
    _fileTransferStack->setFrameShape(QFrame::NoFrame);
    _sftpPanels = new SshPanelStack<SftpPanel>(_fileTransferStack, [this](SftpPanel* panel) {
        connect(panel, &SftpPanel::pastePathToTerminalRequested,
                _terminalPage, &TerminalPage::pastePathToCurrentSshTerminal);
        connect(panel, &SftpPanel::synchronizeTerminalPathRequested,
                _terminalPage, &TerminalPage::synchronizeCurrentSshTerminalPath);
        connect(panel, &SftpPanel::synchronizeSftpPathFromTerminalRequested,
                _terminalPage, &TerminalPage::requestCurrentSshTerminalPath);
        connect(_terminalPage, &TerminalPage::sshTerminalPathResolved,
                panel, &SftpPanel::synchronizePathFromTerminal);
        connect(_terminalPage, &TerminalPage::sshTerminalPathLookupFailed,
                panel, &SftpPanel::terminalPathLookupFailed);
    });
    _serialTransferPanel = new SerialTransferPanel(_fileTransferStack);
    connect(_serialTransferPanel, &SerialTransferPanel::transferRequested,
            _terminalPage, &TerminalPage::openSerialFileTransfer);
    _fileTransferStack->addWidget(_sftpPanels);
    _fileTransferStack->addWidget(_serialTransferPanel);
    _fileTransferStack->setCurrentWidget(_sftpPanels);
    _sftpDock->setWidget(_fileTransferStack);
    static_cast<DraggableDockWidget*>(_sftpDock)->setFitTitleWidth(true);
    connect(_sftpPanels, &QWidget::windowTitleChanged,
            this, &MainWindow::updateSftpDockTitle);
    updateSftpDockTitle();
    addDockWidget(Qt::LeftDockWidgetArea, _sftpDock);
    splitDockWidget(_sessionDock, _sftpDock, Qt::Horizontal);

    // 4 号区域：系统资源监视默认停靠右侧；3 号终端固定中央。
    _systemMonitorDock = new DraggableDockWidget(tr("System resources"), this);
    _systemMonitorDock->setObjectName(QStringLiteral("systemMonitorDock"));
    _systemMonitorDock->setAllowedAreas(Qt::AllDockWidgetAreas);
    _systemMonitorDock->setFeatures(QDockWidget::DockWidgetClosable
                                    | QDockWidget::DockWidgetMovable);
    _systemMonitorPanels = new SshPanelStack<SystemMonitorPanel>(
        _systemMonitorDock, [this](SystemMonitorPanel* panel) {
            panel->setPresentationActive(!isMinimized());
            panel->setBackgroundSamplingEnabled(_systemMonitorDock->isVisible());
        });
    _systemMonitorDock->setWidget(_systemMonitorPanels);
    static_cast<DraggableDockWidget*>(_systemMonitorDock)->setFitTitleWidth(true);
    connect(_systemMonitorPanels, &QWidget::windowTitleChanged,
            this, &MainWindow::updateSystemMonitorDockTitle);
    connect(_systemMonitorDock, &QDockWidget::visibilityChanged,
            this, [this] { updateMonitorPresentation(); });
    updateSystemMonitorDockTitle();
    addDockWidget(Qt::RightDockWidgetArea, _systemMonitorDock);

    resizeDocks({_sessionDock, _sftpDock, _systemMonitorDock},
                {260, 260, 290}, Qt::Horizontal);

    _dockResizeHighlight = new DockResizeHighlight(this);
    installDockResizeHoverTracking();
}

void MainWindow::connectSessionAndPanelSignals()
{
    connect(_sessionPanel, &SessionPanel::newSessionRequested,
            this, qOverload<>(&MainWindow::showSessionDialog));
    connect(_sessionPanel, &SessionPanel::panelWidthChangeRequested, this,
            [this](int width) {
        resizeDocks({_sessionDock}, {width}, Qt::Horizontal);
    });
    connect(_sessionPanel, &SessionPanel::editSessionRequested, this,
            &MainWindow::editSession);
    connect(_terminalPage, &TerminalPage::editSessionRequested, this,
            &MainWindow::editTerminalSession);
    connect(_sessionPanel, &SessionPanel::localReconnectRequested, this,
            [this](TerminalView::LocalShellType type,
                   const QString& wslDistribution, const QString& label,
                   const QString& workingDirectory, SessionId id) {
        const QString title = label.trimmed().isEmpty()
            ? tr("Terminal") : label.trimmed();
        _terminalPage->addTerminalTab(title, type, wslDistribution, workingDirectory, id);
    });
    connect(_sessionPanel, &SessionPanel::serialReconnectRequested, this,
            [this](const SerialConfig& config, SessionId id) {
        _terminalPage->addSerialTerminalTab(config, id);
    });
    connect(_sessionPanel, &SessionPanel::sshReconnectRequested, this,
            [this](const SshConfig& config, SessionId id) {
        _terminalPage->addSshTerminalTab(config, id);
    });
    connect(_sessionPanel, &SessionPanel::telnetReconnectRequested, this,
            [this](const TelnetConfig& config, SessionId id) {
        _terminalPage->addTelnetTerminalTab(config, id);
    });
    connect(_sessionPanel, &SessionPanel::reconnectUnavailable, this,
            [this](const QString& message) {
        NovaTerm::Ui::warn(this, tr("Reconnect session"), message);
    });
    connect(_terminalPage, &TerminalPage::currentSftpContextChanged, this,
            [this](const QString& label, SshTransport* transport) {
        _sftpPanels->setSessionContext(label, transport);
        _systemMonitorPanels->setSessionContext(label, transport);
    });
    // 串口标签上 SFTP 无意义，停靠区换成串口文件传输入口；其余标签回到 SFTP 面板。
    connect(_terminalPage, &TerminalPage::currentSerialTransferContextChanged, this,
            [this](bool serialSession, const QString& label,
                   SerialFileTransferController* controller) {
        if (!_fileTransferStack || !_serialTransferPanel)
            return;
        _serialTransferPanel->setSessionContext(serialSession ? label : QString{},
                                                serialSession ? controller : nullptr);
        _fileTransferStack->setCurrentWidget(serialSession
            ? static_cast<QWidget*>(_serialTransferPanel)
            : static_cast<QWidget*>(_sftpPanels));
        updateSftpDockTitle();
    });
}

void MainWindow::restoreInitialDockLayout()
{
    // 用户折叠偏好独立于 Qt 保存的停靠布局。
    _sessionPanel->setCollapsed(ConfigManager::get<bool>(
        QStringLiteral("window.sessionPanelCollapsed"), false));

    // 先完成中央页面注册，确保恢复布局之后不再有初始化操作重排主窗口。
    addPageNode(tr("Terminal"), _terminalPage, ElaIconType::Terminal);

    const QByteArray defaultDockState = saveState(DockLayoutStateVersion);
    const QString savedDockState = ConfigManager::get<QString>(
        QStringLiteral("window.dockState"));
    if (!savedDockState.isEmpty()) {
        const auto decodedState = QByteArray::fromBase64Encoding(
            savedDockState.toLatin1(),
            QByteArray::AbortOnBase64DecodingErrors);
        const bool restored = decodedState && !decodedState.decoded.isEmpty()
            && restoreState(decodedState.decoded, DockLayoutStateVersion);
        if (restored) {
            // 首次 show 后 ElaWindow 还会完成内部几何调整，因此保留一份
            // 已校验状态，待窗口真正显示后再进行最终恢复。
            _dockStateForFirstShow = decodedState.decoded;
        } else {
            // Base64 损坏、Qt 状态版本不匹配或内容不完整时，回退到创建
            // Dock 后保存的默认布局，并清除无效值，避免每次启动重复失败。
            restoreState(defaultDockState, DockLayoutStateVersion);
            ConfigManager::set(QStringLiteral("window.dockState"), QString{});
            qWarning() << "面板布局配置无效，已恢复默认布局";
        }
    }

    if (_dockStateForFirstShow.isEmpty())
        _sessionPanel->setExpandedWidth(ConfigManager::get<int>(
            QStringLiteral("window.sessionPanelExpandedWidth"), 260));

    // 先恢复 Qt Dock 布局，再应用自定义收起约束，防止 restoreState 覆盖窄栏尺寸。
    const auto restoreToolPanel = [](QDockWidget* dock, const QString& keyPrefix) {
        if (!dock)
            return;
        auto* toolDock = static_cast<DraggableDockWidget*>(dock);
        toolDock->setExpandedSize(
            ConfigManager::get<int>(
                keyPrefix + QStringLiteral("ExpandedWidth"),
                std::max(160, toolDock->width())),
            ConfigManager::get<int>(
                keyPrefix + QStringLiteral("ExpandedHeight"),
                std::max(160, toolDock->height())));
        toolDock->setCollapsed(ConfigManager::get<bool>(
            keyPrefix + QStringLiteral("Collapsed"), false));
    };
    restoreToolPanel(_sftpDock, QStringLiteral("window.sftpPanel"));
    restoreToolPanel(_systemMonitorDock, QStringLiteral("window.systemMonitorPanel"));

    _sessionDock->setVisible(true);

    const auto bindPanelAction = [](QAction* action, QDockWidget* dock) {
        // 仅响应用户触发动作。主窗口最小化时 Dock 会暂时发出
        // visibilityChanged(false)，由此同步 QAction 的勾选状态不应再次
        // 反向隐藏 Dock，否则恢复窗口后面板会被误判为已由用户关闭。
        QObject::connect(action, &QAction::triggered, dock, &QWidget::setVisible);
        QObject::connect(dock, &QDockWidget::visibilityChanged, action,
                         &QAction::setChecked);
        action->setChecked(dock->isVisible());
    };
    bindPanelAction(_toggleSftpPanelAction, _sftpDock);
    bindPanelAction(_toggleSystemMonitorAction, _systemMonitorDock);
}

void MainWindow::updateDockResizeHighlight(const QPoint& position)
{
    if (!_dockResizeHighlight) {
        return;
    }

    // 只使用当前可见、非浮动的 Dock 与中央区域计算相邻关系。旧实现直接
    // 取会话面板和中央区域的中点，二者之间插入 SFTP 后会把提示画进面板内部。
    QList<QWidget*> layoutWidgets;
    if (QWidget* const central = QMainWindow::centralWidget();
        central && central->isVisible()) {
        layoutWidgets.append(central);
    }
    const auto docks = findChildren<QDockWidget*>(
        QString(), Qt::FindDirectChildrenOnly);
    for (QDockWidget* dock : docks) {
        if (dock->isVisible() && !dock->isFloating())
            layoutWidgets.append(dock);
    }

    if (layoutWidgets.size() < 2) {
        _dockResizeHighlight->hide();
        return;
    }

    const int separatorExtent = std::max(
        1, style()->pixelMetric(QStyle::PM_DockWidgetSeparatorExtent,
                                nullptr, this));
    const int maximumSeparatorGap = std::max(12, separatorExtent * 2);
    const int hitHalfWidth = std::max(2, (separatorExtent + 1) / 2);
    constexpr int minimumSharedExtent = 24;
    constexpr int highlightWidth = 3;

    struct ResizeAnchor {
        DockResizeKind kind{DockResizeKind::None};
        int coordinate = 0;
        int rangeStart = 0;
        int rangeEnd = 0;
        QRect hoverRect;
    };
    QList<ResizeAnchor> resizeAnchors;

    // 分别检查左右相邻与上下相邻关系：前者调整宽度，后者调整高度。
    // 两类锚点独立收集，不能因其中一个方向不相邻而跳过另一个方向。
    for (qsizetype first = 0; first < layoutWidgets.size(); ++first) {
        const QWidget* const firstWidget = layoutWidgets.at(first);
        const QRect firstRect(firstWidget->mapTo(this, QPoint()),
                              firstWidget->size());

        for (qsizetype second = first + 1;
             second < layoutWidgets.size(); ++second) {
            const QWidget* const secondWidget = layoutWidgets.at(second);
            const QRect secondRect(secondWidget->mapTo(this, QPoint()),
                                   secondWidget->size());

            const QRect& leftRect = firstRect.center().x()
                <= secondRect.center().x() ? firstRect : secondRect;
            const QRect& rightRect = firstRect.center().x()
                <= secondRect.center().x() ? secondRect : firstRect;
            const int gap = rightRect.left() - leftRect.right() - 1;
            if (gap >= -1 && gap <= maximumSeparatorGap) {
                const int sharedTop = std::max(leftRect.top(),
                                               rightRect.top());
                const int sharedBottom = std::min(leftRect.bottom(),
                                                  rightRect.bottom());
                const int sharedHeight = sharedBottom - sharedTop + 1;
                if (sharedHeight >= minimumSharedExtent) {
                    const int separatorX = (leftRect.right()
                                            + rightRect.left()) / 2;
                    const QRect hoverRect(
                        separatorX - hitHalfWidth, sharedTop,
                        hitHalfWidth * 2 + 1, sharedHeight);
                    resizeAnchors.append({DockResizeKind::Width,
                                          separatorX, sharedTop,
                                          sharedBottom, hoverRect});
                }
            }

            const QRect& upperRect = firstRect.center().y()
                <= secondRect.center().y() ? firstRect : secondRect;
            const QRect& lowerRect = firstRect.center().y()
                <= secondRect.center().y() ? secondRect : firstRect;
            const int verticalGap = lowerRect.top() - upperRect.bottom() - 1;
            if (verticalGap >= -1
                && verticalGap <= maximumSeparatorGap) {
                const int sharedLeft = std::max(upperRect.left(),
                                                lowerRect.left());
                const int sharedRight = std::min(upperRect.right(),
                                                 lowerRect.right());
                const int sharedWidth = sharedRight - sharedLeft + 1;
                if (sharedWidth >= minimumSharedExtent) {
                    const int separatorY = (upperRect.bottom()
                                            + lowerRect.top()) / 2;
                    const QRect horizontalHoverRect(
                        sharedLeft, separatorY - hitHalfWidth,
                        sharedWidth, hitHalfWidth * 2 + 1);
                    resizeAnchors.append({DockResizeKind::Height,
                                          separatorY, sharedLeft,
                                          sharedRight,
                                          horizontalHoverRect});
                }
            }
        }
    }

    const bool leftButtonDown = QApplication::mouseButtons().testFlag(
        Qt::LeftButton);
    if (!leftButtonDown)
        _activeDockResizeKind = DockResizeKind::None;

    const ResizeAnchor* selectedAnchor = nullptr;
    int selectedDistance = std::numeric_limits<int>::max();
    for (const ResizeAnchor& anchor : resizeAnchors) {
        if (!anchor.hoverRect.contains(position))
            continue;

        const int distance = anchor.kind == DockResizeKind::Width
            ? qAbs(position.x() - anchor.coordinate)
            : qAbs(position.y() - anchor.coordinate);
        if (distance < selectedDistance) {
            selectedAnchor = &anchor;
            selectedDistance = distance;
        }
    }

    // 开始拖动后，Qt 会持续改变 Dock 几何；即使指针短暂偏离窄小的
    // 悬浮命中区，也选择同方向且最近的分隔线，使提示在拖动期间不中断。
    if (leftButtonDown && _activeDockResizeKind != DockResizeKind::None) {
        selectedAnchor = nullptr;
        selectedDistance = std::numeric_limits<int>::max();
        for (const ResizeAnchor& anchor : resizeAnchors) {
            if (anchor.kind != _activeDockResizeKind)
                continue;

            const int rangePosition = anchor.kind == DockResizeKind::Width
                ? position.y() : position.x();
            if (rangePosition < anchor.rangeStart - hitHalfWidth
                || rangePosition > anchor.rangeEnd + hitHalfWidth) {
                continue;
            }

            const int distance = anchor.kind == DockResizeKind::Width
                ? qAbs(position.x() - anchor.coordinate)
                : qAbs(position.y() - anchor.coordinate);
            if (distance < selectedDistance) {
                selectedAnchor = &anchor;
                selectedDistance = distance;
            }
        }
    } else if (leftButtonDown && selectedAnchor) {
        _activeDockResizeKind = selectedAnchor->kind;
    }

    if (selectedAnchor) {
        int mergedStart = selectedAnchor->rangeStart;
        int mergedEnd = selectedAnchor->rangeEnd;
        const int sameSeparatorTolerance = std::max(1, separatorExtent / 2);

        // 同一侧的多个 Dock 上下堆叠时，它们和中央区域共享一条竖向分隔线。
        // 水平或竖直的同轴分段均合并，保证提示覆盖完整的可调整边框。
        for (const ResizeAnchor& anchor : resizeAnchors) {
            if (anchor.kind != selectedAnchor->kind
                || qAbs(anchor.coordinate - selectedAnchor->coordinate)
                > sameSeparatorTolerance) {
                continue;
            }
            mergedStart = std::min(mergedStart, anchor.rangeStart);
            mergedEnd = std::max(mergedEnd, anchor.rangeEnd);
        }

        if (selectedAnchor->kind == DockResizeKind::Width) {
            _dockResizeHighlight->setGeometry(
                selectedAnchor->coordinate - highlightWidth / 2,
                mergedStart, highlightWidth,
                mergedEnd - mergedStart + 1);
        } else {
            _dockResizeHighlight->setGeometry(
                mergedStart,
                selectedAnchor->coordinate - highlightWidth / 2,
                mergedEnd - mergedStart + 1, highlightWidth);
        }
        _dockResizeHighlight->show();
        _dockResizeHighlight->raise();
        return;
    }

    // 指针不在任何真实分隔锚点上时必须隐藏，不能保留上一次悬浮状态。
    _dockResizeHighlight->hide();
}

void MainWindow::buildTitleBarActions(QHBoxLayout* layout)
{
    const auto addAction = [this, layout](ElaIconType::IconName icon,
                                         const QString& text, bool checkable = false) {
        auto* action = new QAction(text, this);
        action->setCheckable(checkable);
        action->setChecked(checkable);
        auto* button = new ElaIconButton(icon, 18, 32, 32, layout->parentWidget());
        button->setBorderRadius(4);
        button->setFocusPolicy(Qt::NoFocus);
        button->setCheckable(checkable);
        auto* tip = new ElaToolTip(button);
        const auto syncAction = [action, button, tip]() {
            button->setEnabled(action->isEnabled());
            button->setChecked(action->isChecked());
            button->setIsSelected(action->isChecked());
            button->setAccessibleName(action->text());
            // ElaToolTip 独立处理悬停，不能再设置 QWidget 的原生提示。
            tip->setToolTip(action->text());
        };
        connect(action, &QAction::changed, button, syncAction);
        connect(button, &QPushButton::clicked, action, &QAction::trigger);
        syncAction();
        layout->addWidget(button);
        _titleBarButtons.append(button);
        return action;
    };

    // Dock 的实际可见状态仍经 QAction 回写，关闭面板与恢复布局会同步图标。
    _toggleSftpPanelAction = addAction(
        ElaIconType::FolderArrowUp, tr("SFTP panel"), true);
    _toggleSystemMonitorAction = addAction(
        ElaIconType::Gauge, tr("System resources panel"), true);

    // ── 设置：ElaDialog 内嵌现有 SettingsPage ──
    _actSettings = addAction(ElaIconType::GearComplex, tr("Settings"));
    connect(_actSettings, &QAction::triggered, this, &MainWindow::showSettingsDialog);
    _actMcp = addAction(ElaIconType::Robot, tr("AI MCP access"));
    connect(_actMcp, &QAction::triggered, this, &MainWindow::showMcpSettingsDialog);
    _actHistoryRecording = addAction(ElaIconType::ClockRotateLeft, tr("History recording"));

    // ── 关于：模态对话框（行为不变）──
    _actAbout = addAction(ElaIconType::CircleInfo, tr("About"));
    connect(_actAbout, &QAction::triggered, this, &MainWindow::showAboutDialog);
}

void MainWindow::showMcpSettingsDialog()
{
    if (!_mcpDialog)
        _mcpDialog = new McpSettingsDialog(Application::instance().mcpService(), this);
    _mcpDialog->show();
    _mcpDialog->raise();
    _mcpDialog->activateWindow();
}

void MainWindow::buildNewSessionMenu()
{
    _newSessionMenu = new ElaMenu(_newSessionButton);
    _newSessionMenu->setMenuItemHeight(32);
    _localSessionAction = _newSessionMenu->addElaIconAction(
        ElaIconType::Terminal, tr("Local"));
    _sshSessionAction = _newSessionMenu->addElaIconAction(
        ElaIconType::NetworkWired, tr("SSH"));
    _serialSessionAction = _newSessionMenu->addElaIconAction(
        ElaIconType::UsbDrive, tr("Serial"));
    _telnetSessionAction = _newSessionMenu->addElaIconAction(
        ElaIconType::Globe, tr("Telnet"));

    connect(_localSessionAction, &QAction::triggered, this,
            [this]() { showSessionDialog(TransportKind::LocalShell); });
    connect(_sshSessionAction, &QAction::triggered, this,
            [this]() { showSessionDialog(TransportKind::Ssh); });
    connect(_serialSessionAction, &QAction::triggered, this,
            [this]() { showSessionDialog(TransportKind::Serial); });
    connect(_telnetSessionAction, &QAction::triggered, this,
            [this]() { showSessionDialog(TransportKind::Telnet); });
}


bool MainWindow::processHitTest()
{
    // 图标接收点击，其余空白区域仍可用于拖动窗口。
    for (auto* button : _titleBarButtons) {
        if (ElaApplication::containsCursorToItem(button))
            return false;
    }
    return !_newSessionButton
        || !ElaApplication::containsCursorToItem(_newSessionButton);
}

// ═══════════════════════════════════════════════════════════════════
//  会话选择器 — 与 Settings 同模式的 ElaDialog + ElaTabWidget
// ═══════════════════════════════════════════════════════════════════

void MainWindow::showSessionDialog()
{
    showSessionDialog(TransportKind::LocalShell);
}

void MainWindow::showSessionDialog(TransportKind initialKind)
{
    runSessionDialog(initialKind, std::nullopt, std::nullopt, {}, nullptr);
}

void MainWindow::editSession(const SessionId& id,
                             const RuntimeConfig& runtime,
                             const QByteArray& secret)
{
    runSessionDialog(runtime.transportKind, id, runtime, secret, nullptr);
}

void MainWindow::editTerminalSession(TerminalView* terminalView,
                                     const RuntimeConfig& runtime,
                                     const QByteArray& secret)
{
    runSessionDialog(runtime.transportKind, std::nullopt, runtime, secret,
                     terminalView);
}

void MainWindow::runSessionDialog(
    TransportKind initialKind,
    const std::optional<SessionId>& editingSessionId,
    const std::optional<RuntimeConfig>& initialConfig,
    const QByteArray& secret,
    TerminalView* editingTerminal)
{
    const QPointer<TerminalView> terminalToEdit(editingTerminal);
    if (!_sessionDialog) {
        _sessionDialog = new ElaDialog(this);
        _sessionDialog->setWindowTitle(tr("Session"));
        _sessionDialog->setIsStayTop(false);
        _sessionDialog->setMinimumSize(780, 520);
        _sessionDialog->setWindowModality(Qt::ApplicationModal);
        _sessionDialog->setWindowButtonFlags(ElaAppBarType::CloseButtonHint);
        constexpr int SessionDialogAppBarHeight = NovaTerm::Ui::Metrics::DialogBarHeight;
        _sessionDialog->setAppBarHeight(SessionDialogAppBarHeight);

        // SessionPage 属于本次对话框调用。对话框在 exec() 返回后、终端/RHI
        // 控件创建前销毁，二者的字体与图形资源清理不会重叠。
        auto* sessionPage = new SessionPage(_sessionDialog);
        sessionPage->setTitleVisible(false);
        sessionPage->selectTransport(initialKind);
        if (initialConfig)
            sessionPage->applyRuntimeConfig(*initialConfig, secret);

        // 按 4 种协议表单最高内容动态设定弹窗高度，确保所有表单项一屏完整可见。
        const int preferredHeight = sessionPage->requiredContentHeight() + SessionDialogAppBarHeight;
        NovaTerm::Ui::clampDialogToScreen(_sessionDialog, QSize(940, preferredHeight));

        connect(sessionPage, &SessionPage::localSessionRequested, this,
                [this](TerminalView::LocalShellType type,
                       const QString& wslDistribution,
                       const QString& label,
                       const QString& workingDirectory) {
            qDebug() << "localSessionRequested, type =" << static_cast<int>(type)
                     << "wslDistribution =" << wslDistribution;
            // 在构造 QRhiWidget 前结束模态事件循环，避免顶层窗口切换到
            // RHI 合成时重入字体布局。
            _pendingLocalSession = LocalSessionParameters{
                type, wslDistribution, label, workingDirectory};
            _sessionDialog->accept();
        });
        connect(sessionPage, &SessionPage::serialSessionRequested, this,
                [this](const SerialConfig& config) {
            _pendingSerialSessions.append(config);
            _sessionDialog->accept();
        });
        connect(sessionPage, &SessionPage::sshSessionRequested, this,
                [this](const SshConfig& config) {
            _pendingSshSession = config;
            _sessionDialog->accept();
        });
        connect(sessionPage, &SessionPage::telnetSessionRequested, this,
                [this](const TelnetConfig& config) {
            _pendingTelnetSession = config;
            _sessionDialog->accept();
        });
        connect(sessionPage, &SessionPage::dialogRejected,
                _sessionDialog, &QDialog::reject);

        auto* mainLayout = new QVBoxLayout(_sessionDialog);
        mainLayout->setContentsMargins(0, 0, 0, 0);
        mainLayout->addWidget(sessionPage);
    }

    _pendingLocalSession.reset();
    _pendingSerialSessions.clear();
    _pendingSshSession.reset();
    _pendingTelnetSession.reset();
    const int result = _sessionDialog->exec();
    // ElaDialog 及其自定义控件在 accept() 后复用不可靠：后续 QDialog::exec()
    // 在递归查找默认按钮时可能遇到残留项。在终端/RHI 初始化前同步销毁已隐藏
    // 的对话框。
    delete _sessionDialog;
    _sessionDialog = nullptr;

    if (result == QDialog::Accepted)
        applySessionDialogResult(editingSessionId, terminalToEdit);
}

void MainWindow::applySessionDialogResult(
    const std::optional<SessionId>& editingSessionId,
    TerminalView* editingTerminal)
{
    if (_pendingLocalSession) {
        const LocalSessionParameters parameters = *_pendingLocalSession;
        _pendingLocalSession.reset();
        if (editingSessionId) {
            _sessionPanel->updateLocal(*editingSessionId, parameters.type,
                                       parameters.wslDistribution,
                                       parameters.label,
                                       parameters.workingDirectory);
        } else if (editingTerminal) {
            static_cast<void>(_terminalPage->replaceTerminalTab(
                editingTerminal, parameters.type,
                parameters.wslDistribution, parameters.label,
                parameters.workingDirectory));
        } else {
            const auto historyId = _sessionPanel->recordLocal(parameters.type,
                                       parameters.wslDistribution,
                                       parameters.label,
                                       parameters.workingDirectory);
            const QString title = parameters.label.isEmpty()
                ? tr("Terminal") : parameters.label;
            _terminalPage->addTerminalTab(
                title, parameters.type, parameters.wslDistribution,
                parameters.workingDirectory, historyId);
        }
        return;
    }
    if (!_pendingSerialSessions.isEmpty()) {
        const QList<SerialConfig> configs = std::exchange(_pendingSerialSessions, {});
        for (int index = 0; index < configs.size(); ++index) {
            const SerialConfig& config = configs.at(index);
            if (index == 0 && editingSessionId) {
                _sessionPanel->updateSerial(*editingSessionId, config);
            } else if (index == 0 && editingTerminal) {
                static_cast<void>(_terminalPage->replaceTerminalTab(
                    editingTerminal, config));
            } else {
                const auto historyId = _sessionPanel->recordSerial(config);
                _terminalPage->addSerialTerminalTab(config, historyId);
            }
        }
        return;
    }
    if (_pendingSshSession) {
        const SshConfig config = *_pendingSshSession;
        _pendingSshSession.reset();
        if (editingSessionId) {
            _sessionPanel->updateSsh(*editingSessionId, config);
        } else if (editingTerminal) {
            static_cast<void>(_terminalPage->replaceTerminalTab(
                editingTerminal, config));
        } else {
            const auto historyId = _sessionPanel->recordSsh(config);
            _terminalPage->addSshTerminalTab(config, historyId);
        }
        return;
    }
    if (_pendingTelnetSession) {
        const TelnetConfig config = *_pendingTelnetSession;
        _pendingTelnetSession.reset();
        if (editingSessionId) {
            _sessionPanel->updateTelnet(*editingSessionId, config);
        } else if (editingTerminal) {
            static_cast<void>(_terminalPage->replaceTerminalTab(
                editingTerminal, config));
        } else {
            const auto historyId = _sessionPanel->recordTelnet(config);
            _terminalPage->addTelnetTerminalTab(config, historyId);
        }
    }
}

// ═══════════════════════════════════════════════════════════════════
//  设置 — ElaDialog 内嵌现有 SettingsPage
// ═══════════════════════════════════════════════════════════════════

void MainWindow::showSettingsDialog()
{
    auto* dialog = new ElaDialog(this);
    dialog->setWindowTitle(tr("Settings"));
    dialog->setIsStayTop(false);
    dialog->setMinimumSize(760, 520);
    NovaTerm::Ui::clampDialogToScreen(dialog, QSize(900, 660));
    dialog->setWindowModality(Qt::ApplicationModal);
    dialog->setWindowButtonFlags(ElaAppBarType::CloseButtonHint);
    dialog->setAppBarHeight(NovaTerm::Ui::Metrics::DialogBarHeight);
    connect(&LanguageManager::instance(), &LanguageManager::languageChanged,
            dialog, [dialog](const QString&) {
        dialog->setWindowTitle(MainWindow::tr("Settings"));
    });

    // 以 MainWindow 作为父对象构造，使窗口相关控件
    // （绘制模式 / 窗口特效 / 页面切换模式）仍能定位到它；
    // 捕获的窗口指针在控件被移入对话框布局后仍然有效。
    auto* settingsPage = new SettingsPage(this);
    settingsPage->setTitleVisible(false);

    auto* mainLayout = new QVBoxLayout(dialog);
    // ElaDialog 的 app bar 已通过窗口 contentsMargins 预留标题栏高度。
    mainLayout->setContentsMargins(0, 0, 0, 0);
    mainLayout->addWidget(settingsPage);

    dialog->exec();
    dialog->deleteLater();
}

// ═══════════════════════════════════════════════════════════════════
//  关于 — 模态对话框（行为保持原有逻辑）
// ═══════════════════════════════════════════════════════════════════

void MainWindow::showAboutDialog()
{
    // 若已打开，直接将其前置
    if (_aboutDialog)
    {
        _aboutDialog->raise();
        _aboutDialog->activateWindow();
        return;
    }

    auto* dialog = new ElaContentDialog(this);
    dialog->setWindowTitle(tr("About"));
    dialog->setRightButtonText(tr("OK"));

    // 隐藏左侧和中间按钮 — 关于对话框仅需一个确定按钮
    auto buttons = dialog->findChildren<ElaPushButton*>();
    if (buttons.size() >= 3)
    {
        buttons[0]->hide(); // 左侧按钮
        buttons[1]->hide(); // 中间按钮
    }

    // ── 使用 AboutPage 构建关于内容 ──
    auto* aboutPage = new AboutPage(dialog);
    aboutPage->setTitleVisible(false);
    aboutPage->setMinimumWidth(440);
    dialog->setCentralWidget(aboutPage);

    // ── 语言切换支持：仅更新对话框外框，内容由 AboutPage 自行管理 ──
    connect(&LanguageManager::instance(), &LanguageManager::languageChanged,
            dialog, [dialog]() {
        dialog->setWindowTitle(MainWindow::tr("About"));
        dialog->setRightButtonText(MainWindow::tr("OK"));
    });

    // ── 确定按钮：使用 QDialog::done() 避免动画冲突 ──
    connect(dialog, &ElaContentDialog::rightButtonClicked, dialog, [dialog]() {
        dialog->done(QDialog::Accepted);
    });

    // ── 跟踪对话框生命周期 ──
    _aboutDialog = dialog;
    connect(dialog, &QObject::destroyed, this, [this]() {
        _aboutDialog = nullptr;
    });

    dialog->exec();
    dialog->deleteLater();
}
