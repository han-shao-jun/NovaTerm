/**
 * @file   MainWindow.cpp
 * @brief  主窗口实现：一体化 36px 顶部标题栏、3 栏停靠工作区、历史会话浮层与弹窗编排。
 */
#include "MainWindow.h"
#include "UiThemeApplier.h"
#include <utility>
#include "ElaAppBar.h"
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
#include "ui/widgets/TitleBarTabStrip.h"
#include "ui/app/Application.h"
#include "mcp/McpService.h"
#include "service/LanguageManager.h"
#include "service/ConfigManager.h"

#include <QAbstractButton>
#include <QApplication>
#include <QCloseEvent>
#include <QCursor>
#include <QDockWidget>
#include <QEvent>
#include <QGraphicsDropShadowEffect>
#include <QHBoxLayout>
#include <QIcon>
#include <QKeyEvent>
#include <QLabel>
#include <QMainWindow>
#include <QMouseEvent>
#include <QPainter>
#include <QPalette>
#include <QPointer>
#include <QResizeEvent>
#include <QShowEvent>
#include <QStackedWidget>
#include <QThread>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <limits>

namespace {

// 升级到 3 栏工作区（移除左侧固定 _sessionDock）后递增停靠布局版本号，
// 避免旧 4 栏布局状态恢复异常。
constexpr int DockLayoutStateVersion = 2;
constexpr int UnifiedTitleBarHeight = 36;

QString dockAreaToString(Qt::DockWidgetArea area)
{
    switch (area) {
    case Qt::RightDockWidgetArea:  return QStringLiteral("right");
    case Qt::TopDockWidgetArea:    return QStringLiteral("top");
    case Qt::BottomDockWidgetArea: return QStringLiteral("bottom");
    case Qt::LeftDockWidgetArea:
    default:                       return QStringLiteral("left");
    }
}

Qt::DockWidgetArea stringToDockArea(const QString& area, Qt::DockWidgetArea fallback)
{
    if (area == QStringLiteral("left"))   return Qt::LeftDockWidgetArea;
    if (area == QStringLiteral("right"))  return Qt::RightDockWidgetArea;
    if (area == QStringLiteral("top"))    return Qt::TopDockWidgetArea;
    if (area == QStringLiteral("bottom")) return Qt::BottomDockWidgetArea;
    return fallback;
}

/** @brief 对齐 QML AppShell.qml 的标题栏工具图标按钮（28×28，圆角 4px，激活态为强调色半透明底 + 强调色图标）。 */
class TitleBarToolButton final : public QAbstractButton
{
public:
    TitleBarToolButton(ElaIconType::IconName icon, QWidget* parent)
        : QAbstractButton(parent), _icon(icon)
    {
        setFixedSize(28, 28);
        setFocusPolicy(Qt::NoFocus);
        setCursor(Qt::PointingHandCursor);
        setAttribute(Qt::WA_Hover, true);
    }

    void setWindowActive(bool active)
    {
        if (_windowActive != active) {
            _windowActive = active;
            update();
        }
    }

protected:
    void paintEvent(QPaintEvent* event) override
    {
        Q_UNUSED(event);
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);

        const auto mode = eTheme->getThemeMode();
        const bool dark = (mode == ElaThemeType::Dark);
        const QColor primary = ElaThemeColor(mode, PrimaryNormal);
        const QColor primaryText = ElaThemeColor(mode, BasicText);
        const QColor secondaryText = ElaThemeColor(mode, BasicDetailsText);
        const QColor titleBarFg = _windowActive ? primaryText : secondaryText;
        const QColor titleBarMuted = _windowActive
            ? secondaryText : NovaTerm::Ui::withAlpha(secondaryText, 0.60);
        const QColor hoverBg = NovaTerm::Ui::withAlpha(titleBarFg, dark ? 0.10 : 0.08);
        const QColor activeBg = NovaTerm::Ui::withAlpha(primary, dark ? 0.18 : 0.14);

        const bool hovered = underMouse();
        const bool selected = isCheckable() && isChecked();

        QColor bg = Qt::transparent;
        if (hovered)
            bg = hoverBg;
        else if (selected)
            bg = activeBg;

        if (bg.alpha() > 0) {
            painter.setPen(Qt::NoPen);
            painter.setBrush(bg);
            painter.drawRoundedRect(rect(), 4, 4);
        }

        const QColor iconColor = selected ? primary : (hovered ? titleBarFg : titleBarMuted);
        QFont f(QStringLiteral("ElaAwesome"));
        f.setPixelSize(15);
        painter.setFont(f);
        painter.setPen(iconColor);
        painter.drawText(rect(), Qt::AlignCenter, QChar(static_cast<ushort>(_icon)));
    }

private:
    ElaIconType::IconName _icon;
    bool _windowActive{true};
};

/** @brief 对齐 QML AppShell.qml 的满高 40×36 窗口控制按钮（顶部 8px 内边距使图标与底部 28px 标签行基线对齐）。 */
class TitleBarWindowButton final : public QAbstractButton
{
public:
    enum class Role { Minimize, Maximize, Close };

    TitleBarWindowButton(Role role, QWidget* parent)
        : QAbstractButton(parent), _role(role)
    {
        setFixedSize(40, UnifiedTitleBarHeight);
        setFocusPolicy(Qt::NoFocus);
        setCursor(Qt::ArrowCursor);
        setAttribute(Qt::WA_Hover, true);
    }

    void setMaximized(bool maximized)
    {
        if (_maximized != maximized) {
            _maximized = maximized;
            update();
        }
    }

    void setWindowActive(bool active)
    {
        if (_windowActive != active) {
            _windowActive = active;
            update();
        }
    }

protected:
    void paintEvent(QPaintEvent* event) override
    {
        Q_UNUSED(event);
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);

        const auto mode = eTheme->getThemeMode();
        const bool dark = (mode == ElaThemeType::Dark);
        const QColor primaryText = ElaThemeColor(mode, BasicText);
        const QColor secondaryText = ElaThemeColor(mode, BasicDetailsText);
        const QColor titleBarFg = _windowActive ? primaryText : secondaryText;
        const QColor titleBarMuted = _windowActive
            ? secondaryText : NovaTerm::Ui::withAlpha(secondaryText, 0.60);
        const QColor hoverBg = NovaTerm::Ui::withAlpha(titleBarFg, dark ? 0.10 : 0.08);
        const QColor danger = ElaThemeColor(mode, StatusDanger);

        const bool hovered = underMouse();
        const bool down = isDown();

        if (_role == Role::Close) {
            if (down)
                painter.fillRect(rect(), danger.darker(115));
            else if (hovered)
                painter.fillRect(rect(), danger);
        } else if (down || hovered) {
            painter.fillRect(rect(), hoverBg);
        }

        ElaIconType::IconName glyph = ElaIconType::Dash;
        int iconSize = 14;
        if (_role == Role::Maximize) {
            glyph = _maximized ? ElaIconType::WindowRestore : ElaIconType::Square;
            iconSize = 12;
        } else if (_role == Role::Close) {
            glyph = ElaIconType::Xmark;
            iconSize = 14;
        }

        QColor iconColor = hovered ? titleBarFg : titleBarMuted;
        if (_role == Role::Close && (hovered || down))
            iconColor = NovaTerm::Ui::readableTextOn(danger);

        QFont f(QStringLiteral("ElaAwesome"));
        f.setPixelSize(iconSize);
        painter.setFont(f);
        painter.setPen(iconColor);
        // topPadding: 8 对齐底部 28px 标签与工具行基线
        painter.drawText(rect().adjusted(0, 8, 0, 0), Qt::AlignCenter,
                         QChar(static_cast<ushort>(glyph)));
    }

private:
    Role _role;
    bool _maximized{false};
    bool _windowActive{true};
};

/** @brief 历史会话浮层外框卡片（圆角 10px、主题弹窗底色与细边框）。 */
class SessionPopoverFrame final : public QWidget
{
public:
    explicit SessionPopoverFrame(QWidget* parent)
        : QWidget(parent)
    {
        setAttribute(Qt::WA_StyledBackground, false);
        setAutoFillBackground(false);
        auto* shadow = new QGraphicsDropShadowEffect(this);
        shadow->setBlurRadius(24);
        shadow->setOffset(0, 6);
        setGraphicsEffect(shadow);
        updateShadowColor();

        connect(eTheme, &ElaTheme::themeModeChanged, this, [this](ElaThemeType::ThemeMode) {
            updateShadowColor();
            update();
        });
        connect(&NovaTerm::Ui::UiThemeApplier::instance(),
                &NovaTerm::Ui::UiThemeApplier::themeChanged,
                this, [this](const NovaTerm::Ui::ResolvedUiTheme&) {
                    updateShadowColor();
                    update();
                });
    }

protected:
    void paintEvent(QPaintEvent* event) override
    {
        Q_UNUSED(event);
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        const auto mode = eTheme->getThemeMode();
        const QRectF r = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
        painter.setPen(QPen(ElaThemeColor(mode, PopupBorder), 1.0));
        painter.setBrush(ElaThemeColor(mode, PopupBase));
        painter.drawRoundedRect(r, 10, 10);
    }

private:
    void updateShadowColor()
    {
        if (auto* shadow = qobject_cast<QGraphicsDropShadowEffect*>(graphicsEffect())) {
            const bool dark = (eTheme->getThemeMode() == ElaThemeType::Dark);
            shadow->setColor(dark ? QColor(0, 0, 0, 150) : QColor(15, 23, 42, 65));
        }
    }
};

/**
 * @brief 协调单次 MCP SFTP 上传在等待面板通道就绪、转发进度与最终结算的生命周期。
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

    void start() { attempt(); }

private:
    void attempt()
    {
        if (_settled || _started)
            return;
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
        if (!_panel->fileTransferSession(_transport))
            return;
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
        if (_settled)
            return;
        _settled = true;
        if (_request.control)
            _request.control->clearCancelCallback();
        for (const auto& connection : _connections)
            QObject::disconnect(connection);
        _connections.clear();
        auto done = std::move(_delivery.finished);
        deleteLater();
        if (done)
            done(result);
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

MainWindow::MainWindow(QWidget* parent,
                       std::shared_ptr<NovaTerm::HistoryCompressionService> history)
    : ElaWindow(parent), _historyRuntime(std::move(history))
{
    qDebug() << "main id: " << QThread::currentThreadId();

    const auto syncPaletteAndTitleBar = [this](ElaThemeType::ThemeMode mode) {
        if (!SettingsPage::s_themeProgrammaticChange) {
            ConfigManager::set("ui.theme",
                               mode == ElaThemeType::Dark ? "dark" : "light");
        }
        auto* app = static_cast<QApplication*>(QCoreApplication::instance());
        const QPalette palette = Application::makePalette(mode == ElaThemeType::Dark);
        app->setPalette(palette);
        setPalette(palette);
        applyTitleBarTheme();
    };
    connect(eTheme, &ElaTheme::themeModeChanged, this, syncPaletteAndTitleBar);
    connect(&NovaTerm::Ui::UiThemeApplier::instance(),
            &NovaTerm::Ui::UiThemeApplier::themeChanged,
            this, [this](const NovaTerm::Ui::ResolvedUiTheme& theme) {
                auto* app = static_cast<QApplication*>(QCoreApplication::instance());
                const QPalette palette = NovaTerm::Ui::UiThemeApplier::makePalette(theme);
                app->setPalette(palette);
                setPalette(palette);
                applyTitleBarTheme();
            });

    initWindow();

    connect(&LanguageManager::instance(), &LanguageManager::languageChanged,
            this, [this](const QString&) { retranslateUi(); });

    // ── 关闭确认对话框 ──────────────────────────────────────────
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
    applyCloseDialogTexts();

    connect(_closeDialog, &ElaContentDialog::rightButtonClicked, this, [this]() {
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
        if (!ConfigManager::get<bool>(QStringLiteral("window.confirmExit"), true)) {
            close();
            return;
        }
        _closeDontAskAgainCheck->setChecked(false);
        _closeDialog->exec();
    });
}

MainWindow::~MainWindow()
{
    saveWindowLayout();
    disconnect(_sftpPanels, &QWidget::windowTitleChanged,
               this, &MainWindow::updateSftpDockTitle);
    disconnect(_systemMonitorPanels, &QWidget::windowTitleChanged,
               this, &MainWindow::updateSystemMonitorDockTitle);
    if (_terminalPage)
        disconnect(_terminalPage, &TerminalPage::currentSerialTransferContextChanged,
                   this, nullptr);
}

void MainWindow::saveWindowLayout()
{
    if (_windowLayoutSaved)
        return;

    const QSize savedSize = isMaximized() ? _normalWindowSize : size();
    QVariantMap windowState{
        {QStringLiteral("window.width"), savedSize.width()},
        {QStringLiteral("window.height"), savedSize.height()},
        {QStringLiteral("window.maximized"), isMaximized()},
        {QStringLiteral("window.dockState"),
         QString::fromLatin1(saveState(DockLayoutStateVersion).toBase64())}
    };
    if (_sftpDock) {
        windowState.insert(QStringLiteral("window.sftpPanelVisible"), _sftpDock->isVisible());
        windowState.insert(QStringLiteral("window.sftpDockArea"),
                           dockAreaToString(dockWidgetArea(_sftpDock)));
    }
    if (_systemMonitorDock) {
        windowState.insert(QStringLiteral("window.systemMonitorPanelVisible"),
                           _systemMonitorDock->isVisible());
        windowState.insert(QStringLiteral("window.systemMonitorDockArea"),
                           dockAreaToString(dockWidgetArea(_systemMonitorDock)));
    }
    const auto saveToolPanel = [&windowState](QDockWidget* dock, const QString& keyPrefix) {
        if (!dock)
            return;
        const auto* toolDock = static_cast<const DraggableDockWidget*>(dock);
        windowState.insert(keyPrefix + QStringLiteral("Collapsed"), toolDock->isCollapsed());
        windowState.insert(keyPrefix + QStringLiteral("ExpandedWidth"), toolDock->expandedWidth());
        windowState.insert(keyPrefix + QStringLiteral("ExpandedHeight"), toolDock->expandedHeight());
    };
    saveToolPanel(_sftpDock, QStringLiteral("window.sftpPanel"));
    saveToolPanel(_systemMonitorDock, QStringLiteral("window.systemMonitorPanel"));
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
        if (!isMaximized() && !isMinimized() && width() >= 800 && height() >= 520)
            _normalWindowSize = size();
        if (_sessionPopover && _sessionPopover->isVisible())
            updateSessionPopoverGeometry();
        scheduleDockResizeHoverCheck();
        break;
    case QEvent::WindowActivate:
        if (_tabStrip)
            _tabStrip->setWindowActive(true);
        applyTitleBarTheme();
        break;
    case QEvent::WindowDeactivate:
        _activeDockResizeKind = DockResizeKind::None;
        if (_dockResizeHighlight)
            _dockResizeHighlight->hide();
        if (_tabStrip)
            _tabStrip->setWindowActive(false);
        applyTitleBarTheme();
        break;
    case QEvent::WindowStateChange:
        if (auto* maxBtn = dynamic_cast<TitleBarWindowButton*>(_maximizeButton))
            maxBtn->setMaximized(isMaximized());
        if (_maximizeButton) {
            const QString maxText = isMaximized() ? tr("Restore") : tr("Maximize");
            _maximizeButton->setAccessibleName(maxText);
        }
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
    qApp->installEventFilter(this);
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
    // 点击浮层外部或按 Esc 自动收起历史会话浮层（对齐 AppShell.qml）
    if (_sessionPopover && _sessionPopover->isVisible()) {
        if (event->type() == QEvent::KeyPress) {
            const auto* key = static_cast<const QKeyEvent*>(event);
            if (key->key() == Qt::Key_Escape) {
                const auto* w = qobject_cast<const QWidget*>(watched);
                if (w && w->window() == this) {
                    setSessionPopoverOpen(false);
                    return true;
                }
            }
        } else if (event->type() == QEvent::MouseButtonPress) {
            const auto* w = qobject_cast<const QWidget*>(watched);
            // 仅处理主窗口内点击；右键菜单等独立弹窗（ElaMenu）属于其他顶层窗口，不误关浮层。
            if (w && w->window() == this) {
                const QPoint globalPos = QCursor::pos();
                const QRect popRect(_sessionPopover->mapToGlobal(QPoint(0, 0)),
                                    _sessionPopover->size());
                bool onSessionsButton = false;
                if (!_titleBarButtons.isEmpty() && _titleBarButtons.first()) {
                    const auto* btn = _titleBarButtons.first();
                    const QRect btnRect(btn->mapToGlobal(QPoint(0, 0)), btn->size());
                    onSessionsButton = btnRect.contains(globalPos);
                }
                if (!popRect.contains(globalPos) && !onSessionsButton) {
                    setSessionPopoverOpen(false);
                }
            }
        }
    }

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
    const bool dragging = QApplication::mouseButtons().testFlag(Qt::LeftButton);
    const QPoint globalPosition = QCursor::pos();
    if (!isVisible() || isMinimized() || !isActiveWindow()
        || !frameGeometry().contains(globalPosition)) {
        if (!dragging)
            _activeDockResizeKind = DockResizeKind::None;
        _dockResizeHighlight->hide();
        return;
    }
    updateDockResizeHighlight(mapFromGlobal(globalPosition));
    if (dragging && _activeDockResizeKind != DockResizeKind::None)
        scheduleDockResizeHoverCheck();
}

void MainWindow::closeEvent(QCloseEvent* event)
{
    ElaWindow::closeEvent(event);
    if (event->isAccepted())
        saveWindowLayout();
}

void MainWindow::showEvent(QShowEvent* event)
{
    ElaWindow::showEvent(event);
    if (_dockStateRestoredAfterShow || _dockStateForFirstShow.isEmpty())
        return;

    _dockStateRestoredAfterShow = true;
    QTimer::singleShot(0, this, [this]() {
        if (!restoreState(_dockStateForFirstShow, DockLayoutStateVersion)) {
            _dockStateForFirstShow.clear();
            ConfigManager::set(QStringLiteral("window.dockState"), QString{});
            qWarning() << "首次显示后恢复面板布局失败，已清除无效状态";
            return;
        }
        if (_toggleSftpPanelAction && _sftpDock)
            _toggleSftpPanelAction->setChecked(_sftpDock->isVisible());
        if (_toggleSystemMonitorAction && _systemMonitorDock)
            _toggleSystemMonitorAction->setChecked(_systemMonitorDock->isVisible());
    });
}

void MainWindow::applyCloseDialogTexts()
{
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

    if (_toggleSessionsAction) _toggleSessionsAction->setText(tr("Session history"));
    if (_toggleSftpPanelAction) _toggleSftpPanelAction->setText(tr("SFTP panel"));
    if (_toggleSystemMonitorAction) _toggleSystemMonitorAction->setText(tr("System resources panel"));
    if (_actMcp) _actMcp->setText(tr("AI MCP access"));
    if (_actHistoryRecording) _actHistoryRecording->setText(tr("History recording"));
    if (_actSettings) _actSettings->setText(tr("Settings"));
    if (_actAbout) _actAbout->setText(tr("About"));
    if (_minimizeButton) _minimizeButton->setAccessibleName(tr("Minimize"));
    if (_maximizeButton) _maximizeButton->setAccessibleName(isMaximized() ? tr("Restore") : tr("Maximize"));
    if (_closeWindowButton) _closeWindowButton->setAccessibleName(tr("Close"));
    if (_localSessionAction) _localSessionAction->setText(tr("Local"));
    if (_sshSessionAction) _sshSessionAction->setText(tr("SSH"));
    if (_serialSessionAction) _serialSessionAction->setText(tr("Serial"));
    if (_telnetSessionAction) _telnetSessionAction->setText(tr("Telnet"));

    updateSftpDockTitle();
    updateSystemMonitorDockTitle();

    applyCloseDialogTexts();
}

void MainWindow::applyTitleBarTheme()
{
    const auto mode = eTheme->getThemeMode();
    const QColor titleBarBg = ElaThemeColor(mode, BasicBaseDeep);
    const bool activeWin = isActiveWindow();

    if (auto* appBar = findChild<ElaAppBar*>()) {
        appBar->setAttribute(Qt::WA_StyledBackground, true);
        appBar->setAutoFillBackground(true);
        QPalette pal = appBar->palette();
        pal.setColor(QPalette::Window, titleBarBg);
        appBar->setPalette(pal);
        appBar->setStyleSheet(
            QStringLiteral("#ElaAppBar{background-color:%1;}").arg(titleBarBg.name()));
        appBar->update();
    }

    for (auto* button : _titleBarButtons) {
        if (auto* toolBtn = dynamic_cast<TitleBarToolButton*>(button))
            toolBtn->setWindowActive(activeWin);
        if (button)
            button->update();
    }

    for (auto* button : _windowControlButtons) {
        if (auto* winBtn = dynamic_cast<TitleBarWindowButton*>(button))
            winBtn->setWindowActive(activeWin);
        if (button)
            button->update();
    }

    if (_tabStrip)
        _tabStrip->update();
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
    _systemMonitorDock->setWindowTitle(
        tr("System resources") + QStringLiteral(" — ") + _systemMonitorPanels->windowTitle());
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

    const int w = ConfigManager::get<int>("window.width", 1280);
    const int h = ConfigManager::get<int>("window.height", 800);
    _normalWindowSize = QSize(std::max(800, w), std::max(520, h));
    resize(_normalWindowSize);
    if (ConfigManager::get<bool>("window.maximized", false))
        setWindowState(windowState() | Qt::WindowMaximized);

    setAppBarHeight(UnifiedTitleBarHeight);
    setUserInfoCardVisible(false);
    setIsNavigationBarEnable(false);
    setDockNestingEnabled(true);
    setCorner(Qt::TopLeftCorner, Qt::LeftDockWidgetArea);
    setCorner(Qt::BottomLeftCorner, Qt::LeftDockWidgetArea);
    setCorner(Qt::TopRightCorner, Qt::RightDockWidgetArea);
    setCorner(Qt::BottomRightCorner, Qt::RightDockWidgetArea);

    initTitleBar();

    _terminalPage = new TerminalPage(this, _historyRuntime);
    _terminalPage->setTabStrip(_tabStrip);
    connect(_actHistoryRecording, &QAction::triggered,
            _terminalPage, &TerminalPage::showHistoryRecording);
    connect(_terminalPage, &TerminalPage::newSessionRequested,
            this, qOverload<>(&MainWindow::showSessionDialog));
    connect(_terminalPage, &TerminalPage::newLocalShellRequested, this, [this]() {
        _terminalPage->addTerminalTab();
    });

    setupSessionPopover();
    setupDocks();
    connectSessionAndPanelSignals();
    restoreInitialDockLayout();
    applyTitleBarTheme();
}

void MainWindow::initTitleBar()
{
    setWindowIcon(QIcon(":/icons/app_logo.svg"));

    setWindowButtonFlag(ElaAppBarType::NavigationButtonHint, false);
    setWindowButtonFlag(ElaAppBarType::RouteBackButtonHint, false);
    setWindowButtonFlag(ElaAppBarType::RouteForwardButtonHint, false);
    setWindowButtonFlag(ElaAppBarType::StayTopButtonHint, false);
    setWindowButtonFlag(ElaAppBarType::ThemeChangeButtonHint, false);
    // 禁用 ElaAppBar 默认顶对齐 40×30 窗口按钮，改用对齐 QML AppShell.qml 的满高 40×36 按钮（topPadding=8）。
    setWindowButtonFlag(ElaAppBarType::MinimizeButtonHint, false);
    setWindowButtonFlag(ElaAppBarType::MaximizeButtonHint, false);
    setWindowButtonFlag(ElaAppBarType::CloseButtonHint, false);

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

    // ── 左侧 + 中央一体化区：22×22 Logo（底对齐）+ 底部对齐圆角标签条(“+”紧随末尾) ──
    auto* leftContainer = new QWidget(this);
    leftContainer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    leftContainer->setFixedHeight(UnifiedTitleBarHeight);
    auto* leftLayout = new QHBoxLayout(leftContainer);
    leftLayout->setContentsMargins(10, 0, 6, 0);
    leftLayout->setSpacing(6);

    auto* logoWrap = new QWidget(leftContainer);
    logoWrap->setFixedSize(22, UnifiedTitleBarHeight);
    auto* logoCol = new QVBoxLayout(logoWrap);
    logoCol->setContentsMargins(0, 0, 0, 3);
    logoCol->setSpacing(0);
    logoCol->addStretch(1);
    auto* logoLabel = new QLabel(logoWrap);
    logoLabel->setPixmap(QIcon(":/icons/app_logo.svg").pixmap(22, 22));
    logoLabel->setFixedSize(22, 22);
    logoLabel->setAlignment(Qt::AlignCenter);
    logoCol->addWidget(logoLabel);
    leftLayout->addWidget(logoWrap, 0, Qt::AlignBottom);

    _tabStrip = new TitleBarTabStrip(leftContainer);
    leftLayout->addWidget(_tabStrip, 1);

    buildNewSessionMenu();
    connect(_tabStrip, &TitleBarTabStrip::newSessionRequested, this,
            [this](const QPoint& globalAnchor) {
        if (_newSessionMenu)
            _newSessionMenu->exec(globalAnchor);
    });

    setCustomWidget(ElaAppBarType::LeftArea, leftContainer, this, "processHitTest");

    // ── 右侧工具条 + 满高 40×36 窗口按钮（严格对齐 QML AppShell.qml）──
    auto* rightContainer = new QWidget(this);
    rightContainer->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    rightContainer->setFixedHeight(UnifiedTitleBarHeight);
    auto* rightLayout = new QHBoxLayout(rightContainer);
    rightLayout->setContentsMargins(0, 0, 0, 0);
    rightLayout->setSpacing(0);

    auto* toolsWrap = new QWidget(rightContainer);
    toolsWrap->setFixedHeight(UnifiedTitleBarHeight);
    auto* toolsLayout = new QHBoxLayout(toolsWrap);
    toolsLayout->setContentsMargins(0, 8, 6, 0);
    toolsLayout->setSpacing(2);
    buildTitleBarActions(toolsLayout);
    rightLayout->addWidget(toolsWrap);

#ifndef Q_OS_MACOS
    auto* minBtn = new TitleBarWindowButton(TitleBarWindowButton::Role::Minimize, rightContainer);
    minBtn->setAccessibleName(tr("Minimize"));
    connect(minBtn, &QAbstractButton::clicked, this, &QWidget::showMinimized);
    _minimizeButton = minBtn;

    auto* maxBtn = new TitleBarWindowButton(TitleBarWindowButton::Role::Maximize, rightContainer);
    maxBtn->setMaximized(isMaximized());
    maxBtn->setAccessibleName(isMaximized() ? tr("Restore") : tr("Maximize"));
    connect(maxBtn, &QAbstractButton::clicked, this, [this]() {
        isMaximized() ? showNormal() : showMaximized();
    });
    _maximizeButton = maxBtn;

    auto* closeBtn = new TitleBarWindowButton(TitleBarWindowButton::Role::Close, rightContainer);
    closeBtn->setAccessibleName(tr("Close"));
    connect(closeBtn, &QAbstractButton::clicked, this, [this]() {
        emit closeButtonClicked();
    });
    _closeWindowButton = closeBtn;

    for (QAbstractButton* btn : {_minimizeButton, _maximizeButton, _closeWindowButton}) {
        rightLayout->addWidget(btn);
        _windowControlButtons.append(btn);
    }
#endif

    setCustomWidget(ElaAppBarType::RightArea, rightContainer, this, "processHitTest");
}

void MainWindow::setupSessionPopover()
{
    _sessionPopover = new SessionPopoverFrame(this);
    _sessionPopover->hide();
    auto* popLayout = new QVBoxLayout(_sessionPopover);
    popLayout->setContentsMargins(0, 0, 0, 0);
    popLayout->setSpacing(0);

    _sessionPanel = new SessionPanel(_sessionPopover);
    _sessionPanel->setPopoverMode(true);
    _sessionPanel->setCursor(Qt::ArrowCursor);
    popLayout->addWidget(_sessionPanel);

    connect(_sessionPanel, &SessionPanel::closeRequested, this, [this]() {
        setSessionPopoverOpen(false);
    });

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
}

void MainWindow::toggleSessionPopover()
{
    setSessionPopoverOpen(!(_sessionPopover && _sessionPopover->isVisible()));
}

void MainWindow::setSessionPopoverOpen(bool open)
{
    if (!_sessionPopover)
        return;
    if (open) {
        updateSessionPopoverGeometry();
        _sessionPopover->show();
        _sessionPopover->raise();
        if (_sessionPanel)
            _sessionPanel->focusSearch();
    } else {
        _sessionPopover->hide();
        if (_terminalPage)
            _terminalPage->restoreTerminalFocus();
    }
    if (_toggleSessionsAction)
        _toggleSessionsAction->setChecked(open);
    applyTitleBarTheme();
}

void MainWindow::updateSessionPopoverGeometry()
{
    if (!_sessionPopover)
        return;
    const int popW = std::clamp(static_cast<int>(width() * 0.25), 260, 320);
    const int popH = std::clamp(height() - UnifiedTitleBarHeight - 24, 220, 540);
    const int x = std::max(8, width() - popW - 12);
    const int y = UnifiedTitleBarHeight + 6;
    _sessionPopover->setGeometry(x, y, popW, popH);
}

void MainWindow::setupDocks()
{
    // 1 号停靠区（默认左侧）：SFTP / 串口传输面板，可拖拽停靠四边或关闭。
    _sftpDock = new DraggableDockWidget(tr("SFTP transfer"), this);
    _sftpDock->setObjectName(QStringLiteral("sftpDock"));
    _sftpDock->setAllowedAreas(Qt::AllDockWidgetAreas);
    _sftpDock->setFeatures(QDockWidget::DockWidgetClosable | QDockWidget::DockWidgetMovable);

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

    const Qt::DockWidgetArea defaultSftpArea = stringToDockArea(
        ConfigManager::get<QString>(QStringLiteral("window.sftpDockArea"), QStringLiteral("left")),
        Qt::LeftDockWidgetArea);
    addDockWidget(defaultSftpArea, _sftpDock);

    // 3 号停靠区（默认右侧）：系统资源监视，可拖拽停靠四边或关闭；2 号中央为终端视口。
    _systemMonitorDock = new DraggableDockWidget(tr("System resources"), this);
    _systemMonitorDock->setObjectName(QStringLiteral("systemMonitorDock"));
    _systemMonitorDock->setAllowedAreas(Qt::AllDockWidgetAreas);
    _systemMonitorDock->setFeatures(QDockWidget::DockWidgetClosable | QDockWidget::DockWidgetMovable);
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

    const Qt::DockWidgetArea defaultMonitorArea = stringToDockArea(
        ConfigManager::get<QString>(QStringLiteral("window.systemMonitorDockArea"), QStringLiteral("right")),
        Qt::RightDockWidgetArea);
    addDockWidget(defaultMonitorArea, _systemMonitorDock);

    resizeDocks({_sftpDock, _systemMonitorDock}, {260, 290}, Qt::Horizontal);

    _dockResizeHighlight = new DockResizeHighlight(this);
    installDockResizeHoverTracking();
}

void MainWindow::connectSessionAndPanelSignals()
{
    connect(_sessionPanel, &SessionPanel::newSessionRequested, this, [this]() {
        setSessionPopoverOpen(false);
        showSessionDialog();
    });
    connect(_sessionPanel, &SessionPanel::editSessionRequested, this,
            [this](const SessionId& id, const RuntimeConfig& runtime, const QByteArray& secret) {
        setSessionPopoverOpen(false);
        editSession(id, runtime, secret);
    });
    connect(_terminalPage, &TerminalPage::editSessionRequested, this,
            &MainWindow::editTerminalSession);
    connect(_sessionPanel, &SessionPanel::localReconnectRequested, this,
            [this](TerminalView::LocalShellType type,
                   const QString& wslDistribution, const QString& label,
                   const QString& workingDirectory, SessionId id) {
        setSessionPopoverOpen(false);
        const QString title = label.trimmed().isEmpty() ? tr("Terminal") : label.trimmed();
        _terminalPage->addTerminalTab(title, type, wslDistribution, workingDirectory, id);
    });
    connect(_sessionPanel, &SessionPanel::serialReconnectRequested, this,
            [this](const SerialConfig& config, SessionId id) {
        setSessionPopoverOpen(false);
        _terminalPage->addSerialTerminalTab(config, id);
    });
    connect(_sessionPanel, &SessionPanel::sshReconnectRequested, this,
            [this](const SshConfig& config, SessionId id) {
        setSessionPopoverOpen(false);
        _terminalPage->addSshTerminalTab(config, id);
    });
    connect(_sessionPanel, &SessionPanel::telnetReconnectRequested, this,
            [this](const TelnetConfig& config, SessionId id) {
        setSessionPopoverOpen(false);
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
    addPageNode(tr("Terminal"), _terminalPage, ElaIconType::Terminal);

    const QByteArray defaultDockState = saveState(DockLayoutStateVersion);
    const QString savedDockState = ConfigManager::get<QString>(
        QStringLiteral("window.dockState"));
    bool restoredFromBlob = false;
    if (!savedDockState.isEmpty()) {
        const auto decodedState = QByteArray::fromBase64Encoding(
            savedDockState.toLatin1(),
            QByteArray::AbortOnBase64DecodingErrors);
        const bool restored = decodedState && !decodedState.decoded.isEmpty()
            && restoreState(decodedState.decoded, DockLayoutStateVersion);
        if (restored) {
            _dockStateForFirstShow = decodedState.decoded;
            restoredFromBlob = true;
        } else {
            restoreState(defaultDockState, DockLayoutStateVersion);
            ConfigManager::set(QStringLiteral("window.dockState"), QString{});
        }
    }

    if (!restoredFromBlob) {
        _sftpDock->setVisible(
            ConfigManager::get<bool>(QStringLiteral("window.sftpPanelVisible"), true));
        _systemMonitorDock->setVisible(
            ConfigManager::get<bool>(QStringLiteral("window.systemMonitorPanelVisible"), true));
    }

    const auto restoreToolPanel = [](QDockWidget* dock, const QString& keyPrefix, int defaultW) {
        if (!dock)
            return;
        auto* toolDock = static_cast<DraggableDockWidget*>(dock);
        toolDock->setExpandedSize(
            ConfigManager::get<int>(
                keyPrefix + QStringLiteral("ExpandedWidth"),
                std::max(160, defaultW)),
            ConfigManager::get<int>(
                keyPrefix + QStringLiteral("ExpandedHeight"),
                std::max(160, toolDock->height())));
        toolDock->setCollapsed(ConfigManager::get<bool>(
            keyPrefix + QStringLiteral("Collapsed"), false));
    };
    restoreToolPanel(_sftpDock, QStringLiteral("window.sftpPanel"), 260);
    restoreToolPanel(_systemMonitorDock, QStringLiteral("window.systemMonitorPanel"), 290);

    const auto bindPanelAction = [this](QAction* action, QDockWidget* dock) {
        QObject::connect(action, &QAction::triggered, dock, &QWidget::setVisible);
        QObject::connect(dock, &QDockWidget::visibilityChanged, action,
                         [this, action](bool visible) {
            action->setChecked(visible);
            applyTitleBarTheme();
        });
        action->setChecked(dock->isVisible());
    };
    bindPanelAction(_toggleSftpPanelAction, _sftpDock);
    bindPanelAction(_toggleSystemMonitorAction, _systemMonitorDock);
}

void MainWindow::updateDockResizeHighlight(const QPoint& position)
{
    if (!_dockResizeHighlight)
        return;

    QList<QWidget*> layoutWidgets;
    if (QWidget* const central = QMainWindow::centralWidget();
        central && central->isVisible()) {
        layoutWidgets.append(central);
    }
    const auto docks = findChildren<QDockWidget*>(QString(), Qt::FindDirectChildrenOnly);
    for (QDockWidget* dock : docks) {
        if (dock->isVisible() && !dock->isFloating())
            layoutWidgets.append(dock);
    }

    if (layoutWidgets.size() < 2) {
        _dockResizeHighlight->hide();
        return;
    }

    const int separatorExtent = std::max(
        1, style()->pixelMetric(QStyle::PM_DockWidgetSeparatorExtent, nullptr, this));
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

    for (qsizetype first = 0; first < layoutWidgets.size(); ++first) {
        const QWidget* const firstWidget = layoutWidgets.at(first);
        const QRect firstRect(firstWidget->mapTo(this, QPoint()), firstWidget->size());

        for (qsizetype second = first + 1; second < layoutWidgets.size(); ++second) {
            const QWidget* const secondWidget = layoutWidgets.at(second);
            const QRect secondRect(secondWidget->mapTo(this, QPoint()), secondWidget->size());

            const QRect& leftRect = firstRect.center().x() <= secondRect.center().x()
                ? firstRect : secondRect;
            const QRect& rightRect = firstRect.center().x() <= secondRect.center().x()
                ? secondRect : firstRect;
            const int gap = rightRect.left() - leftRect.right() - 1;
            if (gap >= -1 && gap <= maximumSeparatorGap) {
                const int sharedTop = std::max(leftRect.top(), rightRect.top());
                const int sharedBottom = std::min(leftRect.bottom(), rightRect.bottom());
                const int sharedHeight = sharedBottom - sharedTop + 1;
                if (sharedHeight >= minimumSharedExtent) {
                    const int separatorX = (leftRect.right() + rightRect.left()) / 2;
                    const QRect hoverRect(
                        separatorX - hitHalfWidth, sharedTop,
                        hitHalfWidth * 2 + 1, sharedHeight);
                    resizeAnchors.append({DockResizeKind::Width,
                                          separatorX, sharedTop, sharedBottom, hoverRect});
                }
            }

            const QRect& upperRect = firstRect.center().y() <= secondRect.center().y()
                ? firstRect : secondRect;
            const QRect& lowerRect = firstRect.center().y() <= secondRect.center().y()
                ? secondRect : firstRect;
            const int verticalGap = lowerRect.top() - upperRect.bottom() - 1;
            if (verticalGap >= -1 && verticalGap <= maximumSeparatorGap) {
                const int sharedLeft = std::max(upperRect.left(), lowerRect.left());
                const int sharedRight = std::min(upperRect.right(), lowerRect.right());
                const int sharedWidth = sharedRight - sharedLeft + 1;
                if (sharedWidth >= minimumSharedExtent) {
                    const int separatorY = (upperRect.bottom() + lowerRect.top()) / 2;
                    const QRect horizontalHoverRect(
                        sharedLeft, separatorY - hitHalfWidth,
                        sharedWidth, hitHalfWidth * 2 + 1);
                    resizeAnchors.append({DockResizeKind::Height,
                                          separatorY, sharedLeft, sharedRight,
                                          horizontalHoverRect});
                }
            }
        }
    }

    const bool leftButtonDown = QApplication::mouseButtons().testFlag(Qt::LeftButton);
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

    _dockResizeHighlight->hide();
}

void MainWindow::buildTitleBarActions(QHBoxLayout* layout)
{
    const auto addAction = [this, layout](ElaIconType::IconName icon,
                                          const QString& text, bool checkable = false,
                                          bool initialChecked = false) {
        auto* action = new QAction(text, this);
        action->setCheckable(checkable);
        action->setChecked(initialChecked);
        auto* button = new TitleBarToolButton(icon, layout->parentWidget());
        button->setCheckable(checkable);
        auto* tip = new ElaToolTip(button);
        const auto syncAction = [action, button, tip]() {
            button->setEnabled(action->isEnabled());
            button->setChecked(action->isChecked());
            button->setAccessibleName(action->text());
            tip->setToolTip(action->text());
            button->update();
        };
        connect(action, &QAction::changed, button, syncAction);
        connect(button, &QAbstractButton::clicked, action, &QAction::trigger);
        syncAction();
        layout->addWidget(button);
        _titleBarButtons.append(button);
        return action;
    };

    // 严格按 QML AppShell.qml 右侧工具栏顺序排列：
    // 1. 历史会话 | 2. SFTP | 3. 资源监视 | 4. AI MCP | 5. 历史录制 | 6. 设置 | 7. 关于
    _toggleSessionsAction = addAction(ElaIconType::List, tr("Session history"), true, false);
    connect(_toggleSessionsAction, &QAction::triggered, this, [this](bool checked) {
        setSessionPopoverOpen(checked);
    });

    _toggleSftpPanelAction = addAction(ElaIconType::FolderOpen, tr("SFTP panel"), true, true);
    _toggleSystemMonitorAction = addAction(ElaIconType::Gauge, tr("System resources panel"), true, true);

    _actMcp = addAction(ElaIconType::Robot, tr("AI MCP access"));
    connect(_actMcp, &QAction::triggered, this, &MainWindow::showMcpSettingsDialog);

    _actHistoryRecording = addAction(ElaIconType::ClockRotateLeft, tr("History recording"));

    _actSettings = addAction(ElaIconType::Gear, tr("Settings"));
    connect(_actSettings, &QAction::triggered, this, &MainWindow::showSettingsDialog);

    _actAbout = addAction(ElaIconType::CircleInfo, tr("About"));
    connect(_actAbout, &QAction::triggered, this, &MainWindow::showAboutDialog);
}

void MainWindow::showMcpSettingsDialog()
{
    setSessionPopoverOpen(false);
    if (!_mcpDialog)
        _mcpDialog = new McpSettingsDialog(Application::instance().mcpService(), this);
    _mcpDialog->show();
    _mcpDialog->raise();
    _mcpDialog->activateWindow();
}

void MainWindow::buildNewSessionMenu()
{
    _newSessionMenu = new ElaMenu(this);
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
    // 仅实际标签、“+”新建按钮、右侧工具按钮与窗口按钮拦截鼠标，其余空白与顶部 8px 保留原生窗口拖拽。
    if (_tabStrip && _tabStrip->isInteractiveAt(QCursor::pos()))
        return false;
    for (auto* button : _titleBarButtons) {
        if (ElaApplication::containsCursorToItem(button))
            return false;
    }
    for (auto* button : _windowControlButtons) {
        if (ElaApplication::containsCursorToItem(button))
            return false;
    }
    return true;
}

// ═══════════════════════════════════════════════════════════════════
//  会话选择器 — 模态 ElaDialog + SessionPage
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
    runSessionDialog(runtime.transportKind, std::nullopt, runtime, secret, terminalView);
}

void MainWindow::runSessionDialog(
    TransportKind initialKind,
    const std::optional<SessionId>& editingSessionId,
    const std::optional<RuntimeConfig>& initialConfig,
    const QByteArray& secret,
    TerminalView* editingTerminal)
{
    setSessionPopoverOpen(false);
    const QPointer<TerminalView> terminalToEdit(editingTerminal);
    if (!_sessionDialog) {
        _sessionDialog = new ElaDialog(this);
        _sessionDialog->setWindowTitle(
            (editingSessionId || editingTerminal) ? tr("Edit session") : tr("New session"));
        _sessionDialog->setIsStayTop(false);
        _sessionDialog->setMinimumSize(780, 520);
        _sessionDialog->setWindowModality(Qt::ApplicationModal);
        _sessionDialog->setWindowButtonFlags(ElaAppBarType::CloseButtonHint);
        constexpr int SessionDialogAppBarHeight = NovaTerm::Ui::Metrics::DialogBarHeight;
        _sessionDialog->setAppBarHeight(SessionDialogAppBarHeight);

        auto* sessionPage = new SessionPage(_sessionDialog);
        sessionPage->setTitleVisible(false);
        sessionPage->selectTransport(initialKind);
        if (initialConfig)
            sessionPage->applyRuntimeConfig(*initialConfig, secret);

        const int preferredHeight = sessionPage->requiredContentHeight() + SessionDialogAppBarHeight;
        NovaTerm::Ui::clampDialogToScreen(_sessionDialog, QSize(940, preferredHeight));

        connect(sessionPage, &SessionPage::localSessionRequested, this,
                [this](TerminalView::LocalShellType type,
                       const QString& wslDistribution,
                       const QString& label,
                       const QString& workingDirectory) {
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
    delete _sessionDialog;
    _sessionDialog = nullptr;

    if (result != QDialog::Accepted || (editingTerminal && !terminalToEdit))
        return;
    std::optional<SessionId> targetHistoryId = editingSessionId;
    if (terminalToEdit) {
        const SessionId tabHistory = _terminalPage->tabHistoryId(terminalToEdit);
        if (!tabHistory.isNull()) {
            const SessionId bound = _sessionPanel->boundHistoryId(terminalToEdit->transport());
            if (bound != tabHistory) {
                NovaTerm::Ui::warn(this, tr("Edit session"),
                                   tr("The saved session changed. Open it again."));
                return;
            }
            targetHistoryId = bound;
        }
    }
    applySessionDialogResult(targetHistoryId, terminalToEdit);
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
        }
        if (editingTerminal) {
            static_cast<void>(_terminalPage->replaceTerminalTab(
                editingTerminal, parameters.type,
                parameters.wslDistribution, parameters.label,
                parameters.workingDirectory));
        } else if (!editingSessionId) {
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
            }
            if (index == 0 && editingTerminal) {
                static_cast<void>(_terminalPage->replaceTerminalTab(
                    editingTerminal, config));
            } else if (index != 0 || !editingSessionId) {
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
        }
        if (editingTerminal) {
            static_cast<void>(_terminalPage->replaceTerminalTab(
                editingTerminal, config));
        } else if (!editingSessionId) {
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
        }
        if (editingTerminal) {
            static_cast<void>(_terminalPage->replaceTerminalTab(
                editingTerminal, config));
        } else if (!editingSessionId) {
            const auto historyId = _sessionPanel->recordTelnet(config);
            _terminalPage->addTelnetTerminalTab(config, historyId);
        }
    }
}

// ═══════════════════════════════════════════════════════════════════
//  设置 — 模态 ElaDialog 内嵌双栏 SettingsPage（对齐 QML SettingsDialog）
// ═══════════════════════════════════════════════════════════════════

void MainWindow::showSettingsDialog()
{
    setSessionPopoverOpen(false);
    auto* dialog = new ElaDialog(this);
    dialog->setWindowTitle(tr("Settings"));
    dialog->setIsStayTop(false);
    dialog->setMinimumSize(780, 540);
    NovaTerm::Ui::clampDialogToScreen(dialog, QSize(940, 680));
    dialog->setWindowModality(Qt::ApplicationModal);
    dialog->setWindowButtonFlags(ElaAppBarType::CloseButtonHint);
    dialog->setAppBarHeight(NovaTerm::Ui::Metrics::DialogBarHeight);
    connect(&LanguageManager::instance(), &LanguageManager::languageChanged,
            dialog, [dialog](const QString&) {
        dialog->setWindowTitle(MainWindow::tr("Settings"));
    });

    auto* settingsPage = new SettingsPage(this);
    settingsPage->setTitleVisible(false);

    connect(settingsPage, &SettingsPage::closeRequested, dialog, &QDialog::accept);
    connect(settingsPage, &SettingsPage::openMcpSettingsRequested, this, [this, dialog]() {
        dialog->accept();
        QTimer::singleShot(0, this, &MainWindow::showMcpSettingsDialog);
    });
    connect(settingsPage, &SettingsPage::openAboutRequested, this, [this, dialog]() {
        dialog->accept();
        QTimer::singleShot(0, this, &MainWindow::showAboutDialog);
    });

    auto* mainLayout = new QVBoxLayout(dialog);
    mainLayout->setContentsMargins(0, 0, 0, 0);
    mainLayout->addWidget(settingsPage);

    dialog->exec();
    dialog->deleteLater();
}

// ═══════════════════════════════════════════════════════════════════
//  关于 — 模态对话框
// ═══════════════════════════════════════════════════════════════════

void MainWindow::showAboutDialog()
{
    setSessionPopoverOpen(false);
    if (_aboutDialog) {
        _aboutDialog->raise();
        _aboutDialog->activateWindow();
        return;
    }

    auto* dialog = new ElaContentDialog(this);
    dialog->setWindowTitle(tr("About"));
    dialog->setRightButtonText(tr("OK"));

    auto buttons = dialog->findChildren<ElaPushButton*>();
    if (buttons.size() >= 3) {
        buttons[0]->hide();
        buttons[1]->hide();
    }

    auto* aboutPage = new AboutPage(dialog);
    aboutPage->setTitleVisible(false);
    aboutPage->setMinimumWidth(440);
    dialog->setCentralWidget(aboutPage);

    connect(&LanguageManager::instance(), &LanguageManager::languageChanged,
            dialog, [dialog]() {
        dialog->setWindowTitle(MainWindow::tr("About"));
        dialog->setRightButtonText(MainWindow::tr("OK"));
    });

    connect(dialog, &ElaContentDialog::rightButtonClicked, dialog, [dialog]() {
        dialog->done(QDialog::Accepted);
    });

    _aboutDialog = dialog;
    connect(dialog, &QObject::destroyed, this, [this]() {
        _aboutDialog = nullptr;
    });

    dialog->exec();
    dialog->deleteLater();
}
